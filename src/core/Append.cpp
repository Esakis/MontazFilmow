#include "core/Append.h"
#include "core/Time.h"
#include "core/Validate.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

bool sameId(std::string_view left, std::string_view right)
{
    const auto lower = [](char digit) {
        return digit >= 'A' && digit <= 'F' ? digit + ('a' - 'A') : digit;
    };
    return std::ranges::equal(left, right, {}, lower, lower);
}

} // namespace

void setFirstVideoProfile(Profile& profile, const Source& source, const Stream& video)
{
    if (source.isStill) {
        return;
    }
    const int width = video.width > 0 ? video.width : source.width;
    const int height = video.height > 0 ? video.height : source.height;
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("Brak rozdzielczości obrazu. Wybierz inne nagranie.");
    }

    double displayWidth = width;
    double displayHeight = height;
    if (video.sarNum > 0 && video.sarDen > 0) {
        displayWidth *= static_cast<double>(video.sarNum) / video.sarDen;
    } else if (source.sarNum > 0 && source.sarDen > 0) {
        displayWidth *= static_cast<double>(source.sarNum) / source.sarDen;
    }
    const bool legacyRotation = (video.width <= 0 || video.height <= 0) && video.rotationDegrees == 0;
    const int rotation = legacyRotation ? source.rotationDegrees : video.rotationDegrees;
    const int degrees = (rotation % 360 + 360) % 360;
    if (degrees == 90 || degrees == 270) {
        std::swap(displayWidth, displayHeight);
    } else if (degrees % 180 != 0) {
        const double radians = degrees * std::numbers::pi / 180;
        const double cosine = std::abs(std::cos(radians));
        const double sine = std::abs(std::sin(radians));
        const double rotatedWidth = cosine * displayWidth + sine * displayHeight;
        displayHeight = sine * displayWidth + cosine * displayHeight;
        displayWidth = rotatedWidth;
    }

    const auto pixels = [](double extent) {
        const double rounded = std::max(1.0, std::round(extent));
        if (rounded > std::numeric_limits<int>::max()) {
            throw std::overflow_error("Wymiary obrazu po obrocie i korekcji proporcji są za duże.");
        }
        return static_cast<int>(rounded);
    };
    profile.width = pixels(displayWidth);
    profile.height = pixels(displayHeight);

    const Rate fps = video.fpsNum > 0 && video.fpsDen > 0 ? Rate(video.fpsNum, video.fpsDen)
        : source.fpsNum > 0 && source.fpsDen > 0 ? Rate(source.fpsNum, source.fpsDen)
        : Rate(30, 1);
    profile.fpsNum = fps.numerator();
    profile.fpsDen = fps.denominator();
}

namespace {

PreciseTimeUs fullVideoEnd(const Source& source, const Stream& video)
{
    const TimeUs start = video.startUs.value_or(0);
    if (video.durationTicks && *video.durationTicks > 0) {
        // Ten sam względny początek A/V co w czytniku obrazu.
        return addTimestampSpan({start, {}}, 0, *video.durationTicks,
                                video.timeBaseNum, video.timeBaseDen);
    }
    if (!video.durationUs) {
        return {source.durationUs, {}};
    }

    const TimeUs duration = *video.durationUs;
    if (start < 0 || duration <= 0) {
        throw std::invalid_argument("Nieprawidłowy czas trwania obrazu. Wybierz inne nagranie.");
    }
    if (start > std::numeric_limits<TimeUs>::max() - duration) {
        throw std::overflow_error("Koniec obrazu przekracza zakres czasu.");
    }
    // Zachowaj wspólne zero PTS obu strumieni i zakończ ujęcie wraz z obrazem.
    return {start + duration, {}};
}

AppendFrameRangeResult failure(std::string reason)
{
    return {{std::nullopt, {}, "Nie udało się dodać klipu. " + std::move(reason)}, {}};
}

AppendFrameRangeResult append(const Project& project, std::string_view sourceId, const FrameRange* range,
                              int layer = 1, TimeUs layerStart = 0)
{
    const auto source = std::ranges::find_if(project.sources, [sourceId](const Source& candidate) {
        return sameId(candidate.id, sourceId);
    });
    if (source == project.sources.end()) {
        return failure("Wybierz nagranie z biblioteki.");
    }
    if (source->availability == SourceAvailability::Missing
        || source->availability == SourceAvailability::Unreadable) {
        return failure("Sprawdź dostęp do pliku lub zaimportuj działającą kopię nagrania.");
    }
    const auto videoIndex = defaultStreamIndex(*source, TrackKind::Video);
    if (!videoIndex) {
        return failure("Wybierz nagranie zawierające obraz.");
    }
    const auto video = std::ranges::find_if(source->streams, [videoIndex](const Stream& stream) {
        return stream.index == *videoIndex && stream.kind == StreamKind::Video;
    });
    if (source->isStill && range) {
        return failure("Zdjęcie dodaj jako cały klip.");
    }
    if (video->isAttachedPicture) {
        return failure("Wybierz nagranie zawierające ruchomy obraz.");
    }

    try {
        if (range) {
            if (auto error = validateFrameRange(*range); !error.empty()) {
                return failure(std::move(error));
            }
            if (range->streamIndex != *videoIndex) {
                return failure("Granice dotyczą innego strumienia obrazu. Ustaw je ponownie.");
            }
        }
        const auto sourceEnd = source->isStill ? PreciseTimeUs{defaultStillDurationUs, {}}
            : range ? PreciseTimeUs{range->end.timeUs, {}} : fullVideoEnd(*source, *video);
        const TimeUs outUs = sourceEnd.wholeUs;
        if (!range && !source->isStill && (outUs <= 0 || outUs > source->durationUs)) {
            return failure("Nie można ustalić pełnego czasu obrazu. Wybierz inne nagranie.");
        }

        Clip image;
        image.sourceId = source->id;
        image.streamIndex = *videoIndex;
        image.inUs = range ? range->in.timeUs : 0;
        image.outUs = outUs;
        if (range) {
            image.frameRange = *range;
        } else if (sourceEnd.fraction.numerator() != 0) {
            image.metadataSourceEnd = sourceEnd;
        }
        if (layer != 1) {
            image.startUs = layerStart;
            if (!source->isStill) {
                image.inUs = std::max(TimeUs{0}, video->startUs.value_or(0));
            }
            auto next = project;
            next.videoLayers[layer - 2].push_back(image);
            if (auto validation = validateProject(next); !validation) {
                return failure(std::move(validation.error));
            }
            return {{std::move(next), std::move(image.id), {}}, {}};
        }

        PreciseTimeUs start;
        for (const Clip& clip : project.clips) {
            if (clip.track == TrackKind::Video) {
                start = std::max(start, clipEndTime(clip));
            }
        }

        auto next = project;
        const bool firstVideo = !source->isStill && next.profile.automaticFormat
            && std::ranges::none_of(project.clips, [&](const Clip& clip) {
                if (clip.track != TrackKind::Video) {
                    return false;
                }
                const auto prior = std::ranges::find_if(project.sources, [&](const Source& item) {
                    return sameId(item.id, clip.sourceId);
                });
                return prior != project.sources.end() && !prior->isStill;
            });
        if (range) {
            start = mainTimelineEndTime(project);
            // Granica z indeksu może być wiarygodna mimo brakującego lub
            // zaniżonego czasu w metadanych kontenera.
            auto& indexedSource = next.sources[static_cast<std::size_t>(source - project.sources.begin())];
            indexedSource.durationUs = std::max(indexedSource.durationUs, outUs);
        }
        if (firstVideo) {
            setFirstVideoProfile(next.profile, *source, *video);
        }

        image.startUs = start.wholeUs;
        image.startFraction = start.fraction;
        const auto audioIndex = defaultStreamIndex(*source, TrackKind::Original);
        if (audioIndex) {
            image.linkId = newId();
        }
        next.clips.push_back(image);
        if (audioIndex) {
            Clip audio = image;
            audio.id = newId();
            audio.track = TrackKind::Original;
            audio.streamIndex = *audioIndex;
            // Czytnik dźwięku może dopełnić ten zakres ciszą, gdy plik ma krótsze audio.
            next.clips.push_back(std::move(audio));
        }

        if (auto validation = validateProject(next); !validation) {
            return failure(std::move(validation.error));
        }
        std::string warning;
        if (range) {
            const Rate fps(next.profile.fpsNum, next.profile.fpsDen);
            if (frameIndexAtOrAfter(start, fps) == frameIndexAtOrAfter(clipEndTime(image), fps)) {
                warning = "Zakres nie zawiera żadnej klatki wyjściowej przy klatkażu projektu.";
            }
        }
        return {{std::move(next), std::move(image.id), {}}, std::move(warning)};
    } catch (const std::runtime_error& error) {
        return failure(error.what());
    } catch (const std::invalid_argument& error) {
        return failure(error.what());
    }
}

} // namespace

AppendResult appendSource(const Project& project, std::string_view sourceId)
{
    return append(project, sourceId, nullptr);
}

AppendResult appendVideoLayerClip(const Project& project, std::string_view sourceId, int layer, TimeUs startUs)
{
    if (layer != 2 && layer != 3) {
        return failure("Wybierz ścieżkę V2 lub V3.");
    }
    return append(project, sourceId, nullptr, layer, startUs);
}

AppendFrameRangeResult appendFrameRange(const Project& project, std::string_view sourceId, const FrameRange& range)
{
    return append(project, sourceId, &range);
}

} // namespace montaz::core
