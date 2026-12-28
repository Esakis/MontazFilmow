#include "export/ExportPlanner.h"

#include "core/CueAnchor.h"
#include "core/Validate.h"
#include "export/PacketCopyValidation.h"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

extern "C" {
#include <libavutil/avstring.h>
}

namespace montaz::exporting {
namespace {

using namespace core;
using namespace detail;
constexpr auto cancelledReason = "Anulowano analizę eksportu.";

StreamDecision encode(std::string reason) { return {ExportMode::Encode, std::move(reason)}; }
StreamDecision copy(std::string reason) { return {ExportMode::Copy, std::move(reason)}; }

struct SourcePackets {
    Source timing{.id = {}};
    std::map<int, VideoPackets> video;
    std::map<int, AudioPackets> audio;
    std::string error;
};

// Przechowuje wyłącznie dowody zgodności i ograniczone okno kolejności PTS.
// Każdy użyty plik otwiera raz dla obu decyzji, bez współdzielenia demuksera
// z czytnikami edytora. Nie odczytuje strumieni plików nieużytych na osi.
class Analysis {
public:
    Analysis(const Project& project, std::stop_token stop) : profile_(project.profile), stop_(stop)
    {
        for (const auto& source : project.sources) {
            sources_.emplace(idKey(source.id), &source);
        }
    }

    void select(const Clip& clip)
    {
        auto& file = files_[&source(clip)];
        if (clip.track == TrackKind::Video) {
            file.video.try_emplace(clip.streamIndex);
        } else {
            file.audio.try_emplace(clip.streamIndex);
        }
    }

    [[nodiscard]] const Source& source(const Clip& clip) const
    {
        return *sources_.at(idKey(clip.sourceId));
    }

    void run()
    {
        for (auto& [source, file] : files_) {
            if (stop_.stop_requested()) {
                return;
            }
            try {
                scan(*source, file);
            } catch (const std::runtime_error& error) {
                file.error = error.what();
            } catch (const std::invalid_argument& error) {
                file.error = error.what();
            }
        }
    }

    [[nodiscard]] const SourcePackets& file(const Clip& clip) const
    {
        return files_.at(&source(clip));
    }

private:
    void scan(const Source& source, SourcePackets& file)
    {
        if (source.availability == SourceAvailability::Missing
            || source.availability == SourceAvailability::Unreadable) {
            file.error = "Źródło jest niedostępne. Sprawdź plik nagrania.";
            return;
        }
        const auto path = source.path.u8string();
        const AVIOInterruptCB interrupt{
            [](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); },
            &stop_
        };
        const std::string utf8Path(path.begin(), path.end());
        const auto input = media::detail::openProbedInput(utf8Path, interrupt);
        if (!av_match_name("mov", input->iformat->name)) {
            file.error = "Nie można potwierdzić układu pakietów MP4/MOV w źródle.";
            return;
        }
        media::detail::readStreams(file.timing, *input);
        // Z importu bierzemy wspólną bazę czasu. Klatkaż z metadanych (w tym
        // montazfilmow.video_rate) nie jest dowodem i nie bierze udziału w decyzji.
        media::detail::readTiming(file.timing, *input);
        if (source.ptsOriginUs != file.timing.ptsOriginUs) {
            file.error = "Wspólny początek A/V pliku różni się od początku zapisanego w projekcie.";
            return;
        }
        const auto selected = [&input](int index) -> const AVStream* {
            return index >= 0 && static_cast<unsigned>(index) < input->nb_streams
                ? input->streams[index] : nullptr;
        };
        const auto inspect = [this](auto& streams, const auto& init) {
            int active = 0;
            for (auto& [index, packets] : streams) {
                try {
                    init(packets, index);
                } catch (const std::overflow_error& error) {
                    packets.error = error.what();
                }
                active += packets.error.empty() ? 1 : 0;
                if (stop_.stop_requested()) {
                    break;
                }
            }
            return active;
        };
        int active = inspect(file.video, [&](VideoPackets& packets, int index) {
            const auto* stream = selected(index);
            if (stream) {
                packets.begin(*stream, profile_);
            } else {
                packets.error = "Brak wskazanego strumienia obrazu w pliku.";
            }
        });
        active += inspect(file.audio, [&](AudioPackets& packets, int index) {
            const auto* stream = selected(index);
            if (stream) {
                packets.begin(*stream);
            } else {
                packets.error = "Brak wskazanego strumienia dźwięku w pliku.";
            }
        });
        if (active == 0 || stop_.stop_requested()) {
            return;
        }

        const auto packet = media::makePacket();
        const auto readSelected = [&packet, &active](auto& streams) {
            const auto it = streams.find(packet->stream_index);
            if (it != streams.end() && it->second.error.empty()) {
                try {
                    it->second.read(*packet);
                } catch (const std::overflow_error& error) {
                    it->second.error = error.what();
                }
                active -= it->second.error.empty() ? 0 : 1;
            }
        };
        while (!stop_.stop_requested() && active > 0) {
            const int status = av_read_frame(input.get(), packet.get());
            if (status < 0) {
                if (status != AVERROR_EOF || (input->pb && input->pb->error < 0)) {
                    file.error = media::avError("Nie udało się odczytać wszystkich pakietów",
                        status == AVERROR_EOF ? input->pb->error : status);
                }
                break;
            }
            readSelected(file.video);
            readSelected(file.audio);
            av_packet_unref(packet.get());
        }
        if (!stop_.stop_requested() && file.error.empty()) {
            inspect(file.video, [](VideoPackets& packets, int) { packets.finish(); });
            inspect(file.audio, [](AudioPackets& packets, int) { packets.finish(); });
        }
    }

    const Profile& profile_;
    std::stop_token stop_;
    std::map<Id, const Source*> sources_;
    std::map<const Source*, SourcePackets> files_;
};

using Clips = std::vector<const Clip*>;

StreamDecision videoTimeline(const Clips& video, PreciseTimeUs end, bool burnIn)
{
    if (burnIn) {
        return encode("Wtopione napisy wymagają zakodowania obrazu.");
    }
    if (video.empty()) {
        return encode("Brak aktywnych klipów obrazu do kopiowania.");
    }
    PreciseTimeUs expectedStart;
    for (const auto* clip : video) {
        if (clip->freezeFrame) {
            return encode("Zamrożenie klatki wymaga zakodowania obrazu.");
        }
        if (clip->reversed) {
            return encode("Obraz odtwarzany wstecz wymaga ponownego zakodowania.");
        }
        if (!wholeUnchanged(*clip)) {
            return encode("Cięcie lub zmiana tempa klipu wymaga zakodowania obrazu.");
        }
        if (!clip->transformKeyframes.empty()) {
            return encode("Animacja transformacji wymaga zakodowania obrazu.");
        }
        if (clip->stabilization.curve) {
            return encode("Stabilizacja wymaga zakodowania obrazu.");
        }
        if (clip->backgroundRemoval.active()) {
            return encode("Usuwanie tła wymaga zakodowania obrazu.");
        }
        if (!clip->videoTransform.isIdentity()) {
            return encode("Transformacja klipu wymaga zakodowania obrazu.");
        }
        if (clip->fitOverride) {
            return encode("Dopasowanie obrazu klipu wymaga zakodowania obrazu.");
        }
        if (clip->effects.hasActiveEffects()) {
            return encode("Filtry obrazu wymagają zakodowania obrazu.");
        }
        if (startOf(*clip) != expectedStart) {
            return encode("Obraz ma przerwę lub nieciągłą granicę na osi.");
        }
        expectedStart = clipEndTime(*clip);
    }
    if (expectedStart != end) {
        return encode("Oś filmu trwa dłużej niż obraz. Eksport doda czarne klatki do końca filmu.");
    }
    return copy({});
}

StreamDecision audioTimeline(const Clips& audio, PreciseTimeUs end)
{
    if (audio.empty()) {
        return encode("Brak aktywnego oryginalnego dźwięku. Eksport wymaga ścieżki ciszy.");
    }
    if (std::ranges::any_of(audio, [](const Clip* clip) { return clip->audio.duckingDb > 0.0; })) {
        return encode("Ściszanie muzyki pod głosem wymaga miksowania i ponownego zakodowania dźwięku.");
    }
    if (std::ranges::any_of(audio, [](const Clip* clip) { return clip->audio.noiseReduction > 0.0; })) {
        return encode("Redukcja szumów wymaga miksowania i ponownego zakodowania dźwięku.");
    }
    if (std::ranges::any_of(audio, [](const Clip* clip) { return clip->track != TrackKind::Original; })) {
        return encode("Podkład muzyczny lub lektor wymaga miksowania dźwięku.");
    }
    if (audio.size() != 1) {
        return encode("Dźwięk AAC wymaga ponownego kodowania, aby odtwarzał się poprawnie na łączeniach klipów.");
    }
    const auto& clip = *audio.front();
    if (clip.reversed) {
        return encode("Dźwięk odtwarzany wstecz wymaga miksowania i ponownego zakodowania.");
    }
    if (!wholeUnchanged(clip) || clip.audio.gainDb != 0.0
        || clip.audio.fadeInUs != 0 || clip.audio.fadeOutUs != 0) {
        return encode("Cięcie, tempo, głośność lub przejście wymaga zakodowania dźwięku.");
    }
    if (startOf(clip) != PreciseTimeUs{} || clipEndTime(clip) != end) {
        return encode("Dźwięk nie obejmuje całej osi filmu. Trzeba uzupełnić brakujący czas ciszą.");
    }
    return copy({});
}

StreamDecision decideVideo(const Clips& video, const Analysis& analysis, std::stop_token stop)
{
    const VideoPackets* reference = nullptr;
    for (const auto* clip : video) {
        if (stop.stop_requested()) {
            return encode(cancelledReason);
        }
        const auto& saved = analysis.source(*clip);
        const auto& file = analysis.file(*clip);
        if (!file.error.empty()) {
            return encode(file.error);
        }
        const auto& packets = file.video.at(clip->streamIndex);
        if (!packets.error.empty()) {
            return encode(packets.error);
        }
        const auto& stored = streamOf(saved, clip->streamIndex);
        const auto& actual = streamOf(file.timing, clip->streamIndex);
        if (!timingMatches(stored, actual) || actual.startUs != 0
            || !atCommonOrigin(file.timing, packets.start, packets.base) || stored.isAttachedPicture) {
            return encode("Początek obrazu lub jego czas w projekcie nie zgadza się z plikiem.");
        }
        const bool defaultVideo = defaultStreamIndex(saved, TrackKind::Video) == stored.index;
        const bool legacyGeometry = (stored.width <= 0 || stored.height <= 0)
            && stored.rotationDegrees == 0 && defaultVideo;
        const int width = legacyGeometry ? saved.width : stored.width;
        const int height = legacyGeometry ? saved.height : stored.height;
        const int rotation = legacyGeometry ? saved.rotationDegrees : stored.rotationDegrees;
        const bool useSourceSar = defaultVideo && stored.sarNum == 0;
        const int sarNum = useSourceSar ? saved.sarNum : stored.sarNum;
        const int sarDen = useSourceSar ? saved.sarDen : stored.sarDen;
        if (rotation != 0 || !square(sarNum, sarDen) || !rec709(stored.color)
            || (width > 0 && width != actual.width) || (height > 0 && height != actual.height)) {
            return encode("Geometria lub kolor obrazu w projekcie wymaga przekształcenia.");
        }
        const auto sourceEnd = addTimestampSpan({}, 0, packets.duration, packets.base.num, packets.base.den);
        if (sourceEnd != sourceEndOf(*clip)) {
            return encode("Zakres klipu nie obejmuje pełnego, dokładnego czasu obrazu.");
        }
        if (reference && !reference->compatibleWith(packets)) {
            return encode("Klipy różnią się konfiguracją H.264, extradata, podstawą czasu lub przesunięciem DTS.");
        }
        reference = &packets;
    }
    return copy("Obraz H.264 ma zgodne parametry i ciągłe znaczniki czasu w całych klipach.");
}

StreamDecision decideAudio(const Clip& clip, const Analysis& analysis)
{
    const auto& saved = analysis.source(clip);
    const auto& file = analysis.file(clip);
    if (!file.error.empty()) {
        return encode(file.error);
    }
    const auto& packets = file.audio.at(clip.streamIndex);
    if (!packets.error.empty()) {
        return encode(packets.error);
    }
    const auto& actual = streamOf(file.timing, clip.streamIndex);
    if (!timingMatches(streamOf(saved, clip.streamIndex), actual) || !actual.startUs || *actual.startUs < 0) {
        return encode("Czas wybranego dźwięku w projekcie nie zgadza się z plikiem.");
    }
    if (*actual.startUs > 0) {
        return encode("Dźwięk AAC zaczyna się po początku filmu. Trzeba uzupełnić początek ciszą.");
    }
    if (!atCommonOrigin(file.timing, packets.start, packets.base)) {
        return encode("Nie można ustalić wspólnej fazy początku obrazu i dźwięku.");
    }
    const auto sourceEnd = addTimestampSpan({}, 0, packets.duration,
                                            packets.base.num, packets.base.den);
    if (sourceEnd != sourceEndOf(clip)) {
        return encode("Koniec AAC nie zgadza się z zakresem klipu. Wymagane jest dopełnienie lub cięcie.");
    }
    return copy("Cały strumień AAC ma ciągłe próbki oraz potwierdzony początek, opóźnienie i dopełnienie.");
}

} // namespace

bool hasStillClips(const core::Project& project)
{
    const auto lanes = project.clipLanes();
    return std::ranges::any_of(project.sources, [&](const core::Source& source) {
        if (!source.isStill) {
            return false;
        }
        const auto key = detail::idKey(source.id);
        return std::ranges::any_of(lanes, [&](auto lane) {
            return std::ranges::any_of(lane, [&](const core::Clip& clip) {
                return key == detail::idKey(clip.sourceId);
            });
        });
    });
}

ExportPlan ExportPlanner::plan(const core::Project& project, CaptionMode captions, std::stop_token stop,
                               VideoCodec codec)
{
    const auto cancelled = [] {
        return ExportPlan{encode(cancelledReason), encode(cancelledReason), true};
    };
    if (stop.stop_requested()) {
        return cancelled();
    }
    if (const auto validation = core::validateProject(project); !validation) {
        return stop.stop_requested() ? cancelled()
                                     : ExportPlan{encode(validation.error), encode(validation.error)};
    }

    Clips video;
    Clips audio;
    const auto muted = [&project](TrackKind kind) {
        return std::ranges::find(project.tracks, kind, &Track::kind)->muted;
    };
    for (const auto& clip : project.clips) {
        if (stop.stop_requested()) {
            return cancelled();
        }
        if (!muted(clip.track)) {
            (clip.track == TrackKind::Video ? video : audio).push_back(&clip);
        }
    }
    if (stop.stop_requested()) {
        return cancelled();
    }
    if (!project.videoTransitions.empty()) {
        const bool omit = audio.empty() && (project.hasVideoLayers() || hasStillClips(project));
        return {encode("Projekt zawiera przejścia między ujęciami."),
                omit ? StreamDecision{ExportMode::Omit, "Projekt nie zawiera aktywnych klipów dźwięku."}
                     : encode("Przejścia są uwzględniane w miksie dźwięku.")};
    }
    if (project.hasVideoLayers()) {
        const StreamDecision omit{ExportMode::Omit, "Projekt nie zawiera aktywnych klipów dźwięku."};
        return {encode("Ścieżki V2 i V3 wymagają kompozycji obrazu."),
                audio.empty() ? omit : encode("Dźwięk jest miksowany dla eksportu z warstwami obrazu.")};
    }
    const bool omitAudio = audio.empty() && hasStillClips(project);

    const auto end = core::projectEndTime(project);
    std::ranges::sort(video, [](const Clip* left, const Clip* right) {
        return startOf(*left) < startOf(*right);
    });

    const bool burnIn = captions == CaptionMode::BurnIn && !muted(TrackKind::Captions)
        && std::ranges::any_of(project.cues, [&](const Cue& cue) {
            return visibleCueRange(project, cue).has_value();
        });
    Analysis analysis(project, stop);
    const bool visibleStill = std::ranges::any_of(video, [&](const Clip* clip) {
        return analysis.source(*clip).isStill;
    });
    ExportPlan result{
        codec != VideoCodec::H264 ? encode("Wybrany kodek wymaga kodowania obrazu.")
            : visibleStill ? encode("Zdjęcia na osi wymagają renderowania obrazu.")
                           : videoTimeline(video, end, burnIn),
        omitAudio ? StreamDecision{ExportMode::Omit, "Projekt ze zdjęciami bez aktywnych klipów dźwięku."}
                  : audioTimeline(audio, end)
    };
    if (!result.video.canCopy() && !result.audio.canCopy()) {
        return stop.stop_requested() ? cancelled() : result;
    }
    if (result.video.canCopy()) {
        for (const auto* clip : video) {
            if (stop.stop_requested()) {
                return cancelled();
            }
            analysis.select(*clip);
        }
    }
    if (result.audio.canCopy()) {
        analysis.select(*audio.front());
    }
    analysis.run();
    if (stop.stop_requested()) {
        return cancelled();
    }
    const auto decide = [](const auto& evaluate) {
        try {
            return evaluate();
        } catch (const std::overflow_error& error) {
            return encode(error.what());
        } catch (const std::invalid_argument& error) {
            return encode(error.what());
        }
    };
    if (result.video.canCopy()) {
        result.video = decide([&] { return decideVideo(video, analysis, stop); });
    }
    if (result.audio.canCopy()) {
        result.audio = decide([&] { return decideAudio(*audio.front(), analysis); });
    }
    return stop.stop_requested() ? cancelled() : result;
}

} // namespace montaz::exporting
