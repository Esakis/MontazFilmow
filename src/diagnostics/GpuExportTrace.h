#pragma once

#include <QByteArray>
#include <QtCore/qtenvironmentvariables.h>

#include <cstdint>
#include <cstdio>

namespace montaz::diagnostics {

// Correlate synchronous calls on the export owner thread without tracing other jobs.
class GpuExportTrace {
public:
    explicit GpuExportTrace(bool gpuExport) : previous_(active_)
    {
        active_ = gpuExport && qgetenv("MONTAZ_GPU_EXPORT_TRACE") == "1" ? this : nullptr;
    }

    ~GpuExportTrace() { active_ = previous_; }
    GpuExportTrace(const GpuExportTrace&) = delete;
    GpuExportTrace& operator=(const GpuExportTrace&) = delete;

    static void frame(std::int64_t index) noexcept
    {
        if (active_) {
            active_->frame_ = index;
        }
    }
    static bool enabled() noexcept { return active_ != nullptr; }

    static void event(const char* operation, const char* phase) noexcept
    {
        if (active_) {
            std::fprintf(stderr, "GPU_EXPORT frame=%lld %s %s\n",
                         static_cast<long long>(active_->frame_), operation, phase);
            std::fflush(stderr);
        }
    }

    static void value(const char* field, std::int64_t number) noexcept
    {
        if (active_) {
            std::fprintf(stderr, "GPU_EXPORT frame=%lld %s=%lld\n",
                         static_cast<long long>(active_->frame_), field, static_cast<long long>(number));
            std::fflush(stderr);
        }
    }

private:
    static inline thread_local GpuExportTrace* active_ = nullptr;
    GpuExportTrace* previous_;
    std::int64_t frame_ = -1;
};

} // namespace montaz::diagnostics
