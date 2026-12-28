#include "diagnostics/Metrics.h"

#include <utility>

namespace montaz::diagnostics {
namespace {

constexpr auto presentedBit = std::uint64_t{1} << 63;
constexpr auto closedSlot = ~std::uint64_t{0};

} // namespace

PlaybackFrameSlot::PlaybackFrameSlot(std::uint64_t session, std::int64_t firstIndex) noexcept
    : session_(session), slot_(static_cast<std::uint64_t>(firstIndex))
{
}

void PlaybackFrameSlot::presented(std::int64_t index) noexcept
{
    if (index >= 0) {
        auto expected = static_cast<std::uint64_t>(index);
        slot_.compare_exchange_strong(expected, expected | presentedBit);
    }
}

std::shared_ptr<PlaybackFrameSlot> PreviewMetrics::beginPlayback(std::int64_t firstIndex)
{
    endPlayback();
    if (firstIndex < 0) {
        return {};
    }
    playback_.reset(new PlaybackFrameSlot(++session_, firstIndex));
    ++counts_.expectedPlaybackFrames;
    return playback_;
}

void PreviewMetrics::expectThrough(std::int64_t index) noexcept
{
    if (!playback_ || index < 0) {
        return;
    }
    const auto target = static_cast<std::uint64_t>(index);
    if (target <= (playback_->slot_.load() & ~presentedBit)) {
        return;
    }
    const auto previous = playback_->slot_.exchange(target);
    const auto advance = target - (previous & ~presentedBit);
    counts_.expectedPlaybackFrames += advance;
    counts_.skippedPlaybackFrames += advance - ((previous & presentedBit) != 0);
}

void PreviewMetrics::endPlayback() noexcept
{
    if (playback_) {
        if (!(playback_->slot_.exchange(closedSlot) & presentedBit)) {
            ++counts_.skippedPlaybackFrames;
        }
        playback_.reset();
    }
}

void PreviewMetrics::recordPresentation(PreviewPresentation presentation)
{
    ++counts_.presentedFrames;
    if (presentation.playbackSession != 0) {
        ++counts_.playbackPresentedFrames;
    }
    counts_.lastPresentation = std::move(presentation);
}

PreviewMetricsSnapshot PreviewMetrics::snapshot(MetricsClock::time_point now) const
{
    auto snapshot = counts_;
    snapshot.sampledAt = now;
    snapshot.playbackFramePending = playback_ && !(playback_->slot_.load() & presentedBit);
    return snapshot;
}

PreviewGpuDiagnostics previewGpuDecision(gpu::DeviceInfo device, bool forceCpu, gpu::Override overrideMode)
{
    PreviewGpuDiagnostics result{std::move(device), overrideMode, forceCpu};
    const auto& info = result.device;
    using gpu::Override;
    using gpu::Support;
    result.effectiveRenderer = overrideMode == Override::NoHardware ? Support::Unsupported : info.renderer.d3d11;
    result.effectiveDecoder = overrideMode == Override::UnsupportedCodec ? Support::Unsupported : info.decoder;
    if (info.renderer.adapter && info.decoderAdapter) {
        result.adapterMatch = info.renderer.adapter->luid == info.decoderAdapter->luid
            ? Support::Supported : Support::Unsupported;
    }
    if (overrideMode == Override::DifferentAdapter) {
        result.adapterMatch = Support::Unsupported;
    }
    if (forceCpu) {
        result.reason = QStringLiteral("Włączono wymuszenie podglądu CPU.");
    } else if (overrideMode == Override::UnsupportedCodec) {
        result.reason = QStringLiteral("Diagnostyka wymusza brak obsługi kodeka przez dekoder sprzętowy.");
    } else if (result.adapterMatch == Support::Unsupported) {
        result.reason = overrideMode == Override::DifferentAdapter
            ? QStringLiteral("Diagnostyka wymusza różne LUID adapterów renderera i dekodera.")
            : QStringLiteral("LUID adapterów renderera i dekodera są różne.");
    } else if (result.effectiveRenderer == Support::Unsupported) {
        result.reason = overrideMode == Override::NoHardware
            ? QStringLiteral("Diagnostyka wymusza brak urządzenia sprzętowego.")
            : QStringLiteral("Aktywny backend Qt Quick (%1) nie udostępnia renderera D3D11.").arg(info.renderer.backend);
    } else if (result.effectiveRenderer == Support::Unchecked || !info.renderer.adapter) {
        result.reason = QStringLiteral("Nie potwierdzono urządzenia D3D11 i adaptera Qt Quick.");
    } else if (result.effectiveDecoder != Support::Supported || result.adapterMatch != Support::Supported) {
        result.reason = info.decoderReason.isEmpty()
            ? QStringLiteral("Trwa sprawdzanie obsługi strumienia.") : info.decoderReason;
    } else {
        result.hardwareEligible = true;
        result.reason = QStringLiteral("Potwierdzono konfigurację sprzętową. Dekodowanie podglądu działa na CPU.");
    }
    return result;
}

} // namespace montaz::diagnostics
