#include "export/EncoderFactory.h"

#include <exception>

namespace montaz::exporting {
namespace {

void checkCancellation(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano eksport filmu.");
    }
}

} // namespace

OpenedVideoEncoder EncoderFactory::open(const core::Profile& profile, detail::VideoTiming timing,
                                        EncoderSettings settings, std::stop_token stop)
{
    checkCancellation(stop);
    OpenedVideoEncoder opened;
    opened.report.preference = settings.preference;
    if (settings.preference != EncoderPreference::Cpu) {
        try {
            if (!settings.allowNvenc) {
                throw NvidiaEncoderInitializationError(
                    "Dostęp do kodera NVIDIA NVENC wyłączono dla tego zadania.");
            }
            opened.encoder.reset(new VideoEncoder(profile, timing, settings.codec, true));
            opened.report.route = VideoEncodeRoute::NvencRam;
        } catch (const NvidiaEncoderInitializationError& error) {
            checkCancellation(stop);
            if (settings.preference == EncoderPreference::Nvidia) {
                throw;
            }
            opened.report.fallbackReason = error.what();
        }
    }
    checkCancellation(stop);
    if (!opened.encoder) {
        try {
            opened.encoder.reset(new VideoEncoder(profile, timing, settings.codec, false));
        } catch (const std::runtime_error&) {
            if (!opened.report.fallbackReason.empty()) {
                std::throw_with_nested(std::runtime_error(
                    std::string("Nie udało się uruchomić kodera ") + videoCodecName(settings.codec)
                    + " na CPU po przełączeniu z NVIDIA. "
                    + opened.report.fallbackReason));
            }
            throw;
        }
    }
    checkCancellation(stop);
    opened.report.name = opened.encoder->name();
    opened.report.parameters = opened.encoder->parameters();
    return opened;
}

} // namespace montaz::exporting
