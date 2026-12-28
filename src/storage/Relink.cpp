#include "storage/Relink.h"

#include "audio/AudioReader.h"
#include "core/Validate.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/SourceFile.h"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace montaz::storage {
namespace {

using namespace core;
using Clips = std::vector<const Clip*>;

[[noreturn]] void reject(const char* reason)
{
    throw std::runtime_error(reason);
}

void checkStop(std::stop_token stop)
{
    if (stop.stop_requested()) {
        reject("Anulowano sprawdzanie źródła.");
    }
}

PreciseTimeUs requiredEnd(const Clip& clip)
{
    if (clip.trimTiming) {
        return clip.trimTiming->sourceOut;
    }
    if (clip.metadataSourceEnd && clip.outUs == clip.metadataSourceEnd->wholeUs) {
        return *clip.metadataSourceEnd;
    }
    return {clip.outUs, {}};
}

bool matches(const SourceFramePoint& point, const media::FrameIndexResult& actual,
             int timeBaseNum, int timeBaseDen)
{
    if (!actual.entry) {
        return false;
    }
    const auto& entry = *actual.entry;
    return entry.presentationIndex == point.presentationIndex && entry.pts == point.pts
        && (entry.bestEffortTimestamp ? entry.bestEffortTimestamp : entry.pts) == point.presentationPts
        && entry.presentationUs == point.timeUs
        && std::int64_t{entry.timeBase.num} * timeBaseDen
            == std::int64_t{entry.timeBase.den} * timeBaseNum;
}

bool matchesSavedMetadata(const Source& saved, const Source& actual)
{
    if ((saved.containerStartUs && actual.containerStartUs != saved.containerStartUs)
        || (saved.containerDurationUs && actual.containerDurationUs != saved.containerDurationUs)) {
        return false;
    }
    return std::ranges::all_of(saved.streams, [&actual](const Stream& old) {
        if (old.kind == StreamKind::Other) {
            return true;
        }
        const auto stream = std::ranges::find(actual.streams, old.index, &Stream::index);
        return stream != actual.streams.end() && stream->kind == old.kind
            && (!old.startUs || stream->startUs == old.startUs)
            && (!old.durationTicks || stream->durationTicks == old.durationTicks)
            && (old.width <= 0 || stream->width == old.width)
            && (old.height <= 0 || stream->height == old.height)
            && (old.sampleRate <= 0 || stream->sampleRate == old.sampleRate)
            && (old.channels <= 0 || stream->channels == old.channels);
    });
}

void checkVideo(Source& source, const Stream& stream, const Clips& clips, std::stop_token stop)
{
    media::VideoReader reader;
    const auto opened = reader.openInterruptibly(source.path, stream.index, stop);
    if (!opened) {
        throw std::runtime_error(opened.error);
    }
    const auto verified = reader.verifyPresentationIndex(stop);
    if (!verified) {
        throw std::runtime_error(verified.error);
    }
    const auto count = reader.indexedFrameCount().value_or(0);
    if (count == 0) {
        reject("Nie znaleziono żadnej klatki w wymaganym strumieniu.");
    }
    const auto first = reader.boundaryAfter(0, stop);
    const auto last = reader.boundaryAfter(static_cast<std::uint64_t>(count - 1), stop);
    if (!first.entry || !first.entry->presentationUs || !last.boundary) {
        reject("Nie można ustalić pierwszego PTS lub końca obrazu.");
    }
    const auto end = reader.indexedPresentationTime(last.boundary->pts, last.boundary->timeUs);
    source.durationUs = std::max(source.durationUs, end.wholeUs);
    for (const auto* clip : clips) {
        checkStop(stop);
        if (const auto& freeze = clip->freezeFrame) {
            const auto& frozen = freeze->source;
            const auto entry = reader.boundaryAfter(frozen.frame.presentationIndex, stop);
            if (!matches(frozen.frame, entry, frozen.timeBaseNum, frozen.timeBaseDen)) {
                reject("Klatka lub PTS zamrożenia różni się od wskazanego pliku.");
            }
            continue;
        }
        if (clip->track == TrackKind::Video
            && (end < requiredEnd(*clip)
                || (!clip->trimTiming && clip->outUs <= *first.entry->presentationUs))) {
            reject("Wskazany plik jest za krótki dla zakresu obrazu użytego na osi.");
        }
        if (clip->frameRange && clip->frameRange->streamIndex == stream.index) {
            const auto& range = *clip->frameRange;
            if (range.out.presentationIndex >= static_cast<std::uint64_t>(count)) {
                reject("Wskazany plik ma za mało klatek dla zapisanego zakresu I/O.");
            }
            const auto in = reader.boundaryAfter(range.in.presentationIndex, stop);
            const auto out = reader.boundaryAfter(range.out.presentationIndex, stop);
            if (!matches(range.in, in, range.timeBaseNum, range.timeBaseDen)
                || !matches(range.out, out, range.timeBaseNum, range.timeBaseDen)
                || !out.boundary || out.boundary->pts != range.end.pts
                || out.boundary->timeUs != range.end.timeUs) {
                reject("Klatki lub znaczniki PTS zapisanego zakresu I/O różnią się od wskazanego pliku.");
            }
        }
    }
}

PreciseTimeUs streamEnd(const Stream& stream, PreciseTimeUs fallback)
{
    const PreciseTimeUs start{stream.startUs.value_or(0), {}};
    if (stream.durationTicks && *stream.durationTicks > 0) {
        return addTimestampSpan(start, 0, *stream.durationTicks, stream.timeBaseNum, stream.timeBaseDen);
    }
    return stream.durationUs && *stream.durationUs > 0
        ? addTimestampSpan(start, 0, *stream.durationUs, 1, 1'000'000) : fallback;
}

void checkAudio(Source& source, Stream& stream, const Stream* saved,
                const Clips& clips, std::stop_token stop)
{
    const auto decoded = audio::AudioReader::inspectTimeline(source.path, stream.index, stop);
    if (!decoded) {
        throw std::runtime_error(decoded.error);
    }
    const auto end = preciseFrameStart(std::max<std::int64_t>(0, decoded.endSample),
        Rate(audio::AudioReader::sampleRate, 1));
    source.durationUs = std::max(source.durationUs, end.wholeUs);
    if (end.wholeUs > std::max(TimeUs{0}, stream.startUs.value_or(0))) {
        stream.decodedAudioEndUs = end.wholeUs;
    }
    // Kontener może zaokrąglać czasy o takt. Porównujemy próbki z tolerancją
    // jednego taktu lub próbki. Oryginał może z założenia kończyć się przed obrazem.
    const auto tolerance = std::max(addTimestampSpan({}, 0, 1, stream.timeBaseNum, stream.timeBaseDen),
        addTimestampSpan({}, 0, 1, 1, std::max(1, stream.sampleRate)));
    const auto availableEnd = addSignedPreciseTime(end, tolerance);
    for (const auto* clip : clips) {
        checkStop(stop);
        auto needed = requiredEnd(*clip);
        if (clip->track == TrackKind::Original && saved) {
            needed = std::min(needed, streamEnd(*saved, needed));
        }
        if (availableEnd < needed) {
            reject("Wskazany plik ma za krótki strumień dźwięku dla użytego zakresu.");
        }
        const auto start = std::max(clip->inUs, saved ? saved->startUs.value_or(0) : 0);
        if (PreciseTimeUs{start, {}} < needed
            && decoded.firstSample >= sampleIndexAtOrAfter(addSignedPreciseTime(needed, tolerance))) {
            reject("Brak zdekodowanych próbek dźwięku w zakresie użytym na osi.");
        }
    }
}

} // namespace

std::optional<std::filesystem::path> Relink::localPath(const QUrl& url)
{
    return media::localSourcePath(url);
}

RelinkResult Relink::checkFile(const std::filesystem::path& path,
                              const std::optional<SourceFileStamp>& expected)
{
    auto result = media::checkSourceFile(path, expected);
    return {result.availability, {}, result.stamp, std::move(result.error)};
}

RelinkResult Relink::inspect(const core::Project& project, const core::Id& id,
                           const std::filesystem::path& path, std::stop_token stop, Mode mode)
{
    if (stop.stop_requested()) {
        return {core::SourceAvailability::Unknown, {}, {}, QStringLiteral("Anulowano sprawdzanie źródła.")};
    }
    const auto file = media::checkSourceFile(path, {}, true);
    if (!file.stamp) {
        return {file.availability, {}, {}, file.error};
    }
    try {
        const auto saved = std::ranges::find(project.sources, id, &Source::id);
        if (saved == project.sources.end()) {
            reject("Nie znaleziono źródła w otwartym projekcie.");
        }
        if (mode == Mode::Existing && saved->stillFileStamp && saved->stillFileStamp != file.stamp) {
            reject("Plik zdjęcia zmienił się od zapisu. Użyj opcji „Wskaż plik”.");
        }
        checkStop(stop);
        auto probe = media::probeInterruptibly(path, stop);
        if (!probe) {
            throw std::runtime_error(probe.error);
        }
        auto& actual = probe.source;
        actual.id = id;
        if (actual.isStill != saved->isStill) {
            reject("Wybierz plik tego samego rodzaju co zapisane źródło.");
        }
        if (mode == Mode::Existing && !matchesSavedMetadata(*saved, actual)) {
            reject("Metadane pliku różnią się od zapisanych w projekcie. Użyj opcji „Wskaż plik”.");
        }
        std::map<int, Clips> used;
        for (const auto lane : project.clipLanes()) {
            for (const auto& clip : lane) {
                if (QString::fromStdString(clip.sourceId).compare(QString::fromStdString(id),
                                                               Qt::CaseInsensitive) != 0) {
                    continue;
                }
                used[clip.streamIndex].push_back(&clip);
                if (clip.frameRange && clip.frameRange->streamIndex != clip.streamIndex) {
                    used[clip.frameRange->streamIndex].push_back(&clip);
                }
            }
        }
        if (used.empty()) {
            for (const auto track : {TrackKind::Video, TrackKind::Original}) {
                if (const auto index = defaultStreamIndex(actual, track)) {
                    used.try_emplace(*index);
                } else if (defaultStreamIndex(*saved, track)) {
                    reject("W pliku brakuje strumienia obrazu lub dźwięku zapisanego dla źródła.");
                }
            }
        }
        if (used.empty()) {
            reject("W pliku nie ma ruchomego obrazu ani dźwięku.");
        }
        for (const auto& [index, clips] : used) {
            checkStop(stop);
            const auto old = std::ranges::find(saved->streams, index, &Stream::index);
            const auto stream = std::ranges::find(actual.streams, index, &Stream::index);
            if (stream == actual.streams.end() || stream->kind == StreamKind::Other
                || (!clips.empty() && (old == saved->streams.end() || stream->kind != old->kind))) {
                reject("Brak zgodnego strumienia pod indeksem użytym w projekcie.");
            }
            if (!clips.empty()) {
                if ((old->startUs && stream->startUs != old->startUs)
                    || (old->startPts && stream->startPts != old->startPts)
                    || (old->timeBaseNum > 0 && std::int64_t{old->timeBaseNum} * stream->timeBaseDen
                        != std::int64_t{stream->timeBaseNum} * old->timeBaseDen)
                    || (stream->kind == StreamKind::Audio && actual.ptsOriginUs != saved->ptsOriginUs)) {
                    reject("Podstawa czasu lub początek wymaganego strumienia PTS różni się od projektu.");
                }
                if (old->fpsNum > 0 && stream->fpsNum > 0
                    && std::ranges::any_of(clips, [](const Clip* clip) { return !clip->frameRange; })) {
                    const Rate savedRate(old->fpsNum, old->fpsDen);
                    const Rate actualRate(stream->fpsNum, stream->fpsDen);
                    if (savedRate.numerator() != actualRate.numerator()
                        || savedRate.denominator() != actualRate.denominator()) {
                        reject("Klatkaż wymaganego strumienia różni się od projektu.");
                    }
                }
            }
            if (stream->kind == StreamKind::Video) {
                if (!actual.isStill) {
                    checkVideo(actual, *stream, clips, stop);
                }
            } else {
                checkAudio(actual, *stream, old == saved->streams.end() ? nullptr : &*old, clips, stop);
            }
        }
        if (actual.isStill) {
            const auto checked = media::checkSourceFile(path, file.stamp, true);
            if (!checked.stamp) {
                return {checked.availability, {}, {}, checked.error};
            }
            actual.stillFileStamp = checked.stamp;
        }
        RelinkResult result{SourceAvailability::Available, std::move(actual), file.stamp, {}};
        auto candidate = project;
        QString error;
        if (!replace(candidate, id, result, &error)) {
            return {SourceAvailability::Unreadable, {}, {}, std::move(error)};
        }
        return result;
    } catch (const std::exception& error) {
        return {SourceAvailability::Unreadable, {}, {},
            QStringLiteral("Nie można użyć pliku. %1\n%2")
                .arg(QString::fromUtf8(error.what()), QString::fromStdWString(path.native()))};
    }
}

bool Relink::replace(Project& project, const Id& id, const RelinkResult& result, QString* error)
{
    const auto entry = std::ranges::find(project.sources, id, &Source::id);
    if (!result || !result.source || entry == project.sources.end() || result.source->id != id) {
        if (error) {
            *error = result.error.isEmpty()
                ? QStringLiteral("Nie znaleziono źródła do zastąpienia.") : result.error;
        }
        return false;
    }
    auto previous = *entry;
    *entry = *result.source;
    entry->fileStamp.reset();
    const auto validation = validateProject(project);
    if (!validation) {
        *entry = std::move(previous);
    }
    if (error) {
        *error = QString::fromStdString(validation.error);
    }
    return static_cast<bool>(validation);
}

} // namespace montaz::storage
