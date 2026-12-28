#include "export/PacketCopier.h"

#include "export/Mp4Muxer.h"
#include "export/PacketCopyValidation.h"

#include <algorithm>
#include <map>
#include <new>

extern "C" {
#include <libavutil/avstring.h>
}

namespace montaz::exporting {
namespace {

using namespace detail;

void requireContinuous(bool condition, const char* reason)
{
    if (!condition) {
        throw CopyTimestampError(reason);
    }
}

struct Segment {
    const core::Clip* clip;
    const core::Source* source;
};

} // namespace

struct PacketCopier::Impl {
    Impl(const core::Project& project, Kind kind, core::PreciseTimeUs endTime,
         std::stop_token request)
        : stop(request), profile(project.profile), isVideo(kind == Kind::Video)
    {
        requireContinuous(project.videoTransitions.empty(), "Eksport z przejściami wymaga renderowania.");
        requireContinuous(!project.hasVideoLayers(), "Eksport z warstwami obrazu wymaga renderowania.");
        if (!isVideo) {
            const auto music = std::ranges::find(project.tracks, core::TrackKind::Music, &core::Track::kind);
            if (music != project.tracks.end() && !music->muted) {
                requireContinuous(!std::ranges::any_of(project.clips, [](const core::Clip& clip) {
                    return clip.track == core::TrackKind::Music && clip.audio.duckingDb > 0.0;
                }), "Ściszanie muzyki wymaga miksowania dźwięku.");
            }
        }
        std::map<core::Id, const core::Source*> sources;
        for (const auto& source : project.sources) {
            sources.emplace(idKey(source.id), &source);
        }
        const auto track = isVideo ? core::TrackKind::Video : core::TrackKind::Original;
        for (const auto& clip : project.clips) {
            if (clip.track == track) {
                requireContinuous(!clip.freezeFrame, "Zamrożenie klatki wymaga zakodowania obrazu.");
                requireContinuous(!clip.reversed, "Odtwarzanie wstecz wymaga ponownego zakodowania strumienia.");
                requireContinuous(!isVideo || clip.transformKeyframes.empty(),
                                  "Animacja transformacji wymaga zakodowania obrazu.");
                requireContinuous(!isVideo || !clip.stabilization.curve,
                                  "Stabilizacja wymaga zakodowania obrazu.");
                requireContinuous(!isVideo || !clip.backgroundRemoval.active(),
                                  "Usuwanie tła wymaga zakodowania obrazu.");
                requireContinuous(!isVideo || clip.videoTransform.isIdentity(),
                                  "Transformacja klipu wymaga zakodowania obrazu.");
                requireContinuous(!isVideo || !clip.fitOverride,
                                  "Dopasowanie obrazu klipu wymaga zakodowania obrazu.");
                requireContinuous(!isVideo || !clip.effects.hasActiveEffects(),
                                  "Filtry obrazu wymagają zakodowania obrazu.");
                segments.push_back({&clip, sources.at(idKey(clip.sourceId))});
            }
        }
        std::ranges::sort(segments, [](const Segment& left, const Segment& right) {
            return startOf(*left.clip) < startOf(*right.clip);
        });
        if (segments.empty() || (!isVideo && segments.size() != 1)) {
            throw std::logic_error("Brak zakresu zaakceptowanego przez planer kopiowania.");
        }
        // Dźwięk może pochodzić z niezależnego miksera. Oś kopiowanego
        // strumienia nadal musi pokryć dokładnie cały czas filmu.
        requireContinuous(core::clipEndTime(*segments.back().clip) == endTime,
            "Kopiowany strumień nie pokrywa końca osi eksportu.");
        openSegment();
    }

    void checkCancellation() const
    {
        if (stop.stop_requested()) {
            throw std::runtime_error("Anulowano odczyt pakietów do eksportu.");
        }
    }

    void openSegment()
    {
        checkCancellation();
        const auto& [clip, source] = segments[index];
        const auto path = source->path.u8string();
        const AVIOInterruptCB interrupt{
            [](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); },
            &stop
        };
        input = media::detail::openProbedInput(std::string(path.begin(), path.end()), interrupt);
        checkCancellation();
        if (!av_match_name("mov", input->iformat->name) || clip->streamIndex < 0
            || static_cast<unsigned>(clip->streamIndex) >= input->nb_streams) {
            throw std::runtime_error("Brak zatwierdzonego strumienia MP4/MOV w źródle.");
        }
        stream = input->streams[clip->streamIndex];
        if (isVideo) {
            video = std::make_unique<VideoPackets>();
            video->begin(*stream, profile);
            track = video.get();
        } else {
            audio.begin(*stream);
            track = &audio;
        }
        checkTrack();

        core::Source timing{.id = {}};
        media::detail::readStreams(timing, *input);
        media::detail::readTiming(timing, *input);
        const auto& actual = streamOf(timing, clip->streamIndex);
        requireContinuous(timing.ptsOriginUs == source->ptsOriginUs && actual.startUs == 0
                && timingMatches(streamOf(*source, clip->streamIndex), actual)
                && atCommonOrigin(timing, track->start, track->base),
            "Wspólny początek A/V lub czas strumienia zmienił się po analizie eksportu.");
        origin = track->start; // Planer i odczyt potwierdziły to samo dokładne zero A/V.
        end = sum(origin, track->duration);
        requireContinuous(core::addTimestampSpan({}, origin, end, track->base.num, track->base.den)
                == sourceEndOf(*clip),
            "Zmieniony koniec źródła nie odpowiada pełnemu zakresowi klipu.");

        const auto start = startOf(*clip);
        offset = 0;
        if (isVideo) {
            const auto frame = core::frameIndexAtOrAfter(start, core::Rate(profile.fpsNum, profile.fpsDen));
            offset = av_rescale(frame, video->period, 1);
        }
        requireContinuous(offset >= 0
                && core::addTimestampSpan({}, 0, offset, track->base.num, track->base.den) == start,
            "Początek segmentu nie mieści się dokładnie w podstawie czasu kopiowanego strumienia.");
        requireContinuous(start == nextStart,
            "Segment kopiowanego strumienia nie zaczyna się na końcu poprzedniego.");
        nextStart = core::addTimestampSpan(start, origin, end, track->base.num, track->base.den);
        requireContinuous(nextStart == core::clipEndTime(*clip),
            "Czas pakietów nie pokrywa dokładnej długości segmentu na osi.");
    }

    void checkTrack() const
    {
        if (!track->error.empty()) {
            if (track->timestampError) {
                throw CopyTimestampError(track->error);
            }
            throw std::runtime_error(track->error);
        }
    }

    void finishSegment()
    {
        if (isVideo) {
            video->finish();
        } else {
            audio.finish();
        }
        checkTrack();
        if (isVideo && !reference) {
            reference = std::move(video);
        }
        stream = nullptr;
        input.reset();
        ++index;
    }

    void preserveAacEnd(AVPacket& packet) const
    {
        const auto remaining = media::detail::relativeTime(end, packet.pts);
        requireContinuous(remaining > 0, "Pakiet AAC zaczyna się po końcu segmentu.");
        if (remaining >= aacFrame) {
            return;
        }
        // Zostaw pełną ramkę w stts. Muxer odtworzy granicę prezentacji
        // w liście edycji, z której demukser odzyska discard_padding.
        const auto padding = aacFrame - remaining;
        requireContinuous((packet.duration == remaining || packet.duration == aacFrame)
                && (audio.discard == 0 || audio.discard == padding),
            "Czas ostatniego pakietu AAC nie odpowiada dopełnieniu.");
        std::size_t size = 0;
        auto* side = av_packet_get_side_data(&packet, AV_PKT_DATA_SKIP_SAMPLES, &size);
        if (!side) {
            side = av_packet_new_side_data(&packet, AV_PKT_DATA_SKIP_SAMPLES, 10);
            if (!side) {
                throw std::bad_alloc();
            }
            std::fill_n(side, 10, std::uint8_t{0});
        }
        AV_WL32(side + 4, static_cast<std::uint32_t>(padding));
        packet.duration = aacFrame;
    }

    void prepare(AVPacket& packet)
    {
        if (isVideo) {
            video->read(packet);
        } else {
            audio.read(packet);
        }
        checkTrack();
        if (isVideo && reference && track->count == 1) {
            if (!reference->sameConfiguration(*video)) {
                throw std::runtime_error("Konfiguracja H.264 zmieniła się po analizie eksportu.");
            }
            requireContinuous(reference->sameTiming(*video),
                "Zmieniła się podstawa czasu lub względny początek DTS segmentu.");
        }
        if (!isVideo) {
            preserveAacEnd(packet);
        }
        packet.pts = sum(offset, media::detail::relativeTime(packet.pts, origin));
        packet.dts = sum(offset, media::detail::relativeTime(packet.dts, origin));
        requireContinuous(packet.dts != AV_NOPTS_VALUE && packet.pts != AV_NOPTS_VALUE
                && (!nextDts || packet.dts == *nextDts),
            "DTS kopiowanych pakietów jest nieciągły na osi eksportu.");
        nextDts = sum(packet.dts, packet.duration);
        packet.time_base = track->base;
    }

    std::stop_token stop;
    const core::Profile& profile;
    bool isVideo;
    std::vector<Segment> segments;
    std::size_t index = 0;
    media::AvInput input;
    const AVStream* stream = nullptr;
    std::unique_ptr<VideoPackets> video;
    std::unique_ptr<VideoPackets> reference;
    AudioPackets audio;
    TrackPackets* track = nullptr;
    Tick origin = 0;
    Tick end = 0;
    Tick offset = 0;
    core::PreciseTimeUs nextStart;
    std::optional<Tick> nextDts;
};

PacketCopier::PacketCopier(const core::Project& project, Kind kind, core::PreciseTimeUs endTime,
                           std::stop_token stop)
try : impl_(std::make_unique<Impl>(project, kind, endTime, stop))
{
} catch (const std::overflow_error& error) {
    throw CopyTimestampError(error.what());
}

PacketCopier::~PacketCopier() = default;

int PacketCopier::addStream(Mp4Muxer& muxer) const
{
    return muxer.addCopiedStream(*impl_->stream);
}

bool PacketCopier::next(AVPacket& packet)
try {
    auto& state = *impl_;
    av_packet_unref(&packet);
    while (state.index < state.segments.size()) {
        state.checkCancellation();
        if (!state.input) {
            state.openSegment();
        }
        const int status = av_read_frame(state.input.get(), &packet);
        state.checkCancellation();
        const int ioError = state.input->pb ? state.input->pb->error : 0;
        if (status == AVERROR_EOF && ioError >= 0) {
            state.finishSegment();
        } else if (status < 0) {
            throw media::AvInputError("Odczyt pakietu do kopiowania",
                                      status == AVERROR_EOF ? ioError : status);
        } else if (packet.stream_index == state.stream->index) {
            state.prepare(packet);
            return true;
        } else {
            av_packet_unref(&packet);
        }
    }
    return false;
} catch (const std::overflow_error& error) {
    throw CopyTimestampError(error.what());
}

} // namespace montaz::exporting
