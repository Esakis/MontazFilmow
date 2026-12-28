#pragma once

#include "cache/ProxyJob.h"
#include "core/Evaluate.h"

#include <QObject>

namespace montaz::media::detail { class SeekIndex; }

namespace montaz::preview {

enum class ProxyChoice { Automatic, Proxy, Original };
enum class ProxyState { Unavailable, Checking, Missing, Building, Ready, Failed };

struct ProxySource {
    std::filesystem::path original;
    std::filesystem::path path;
    cache::ProxyMap map;
    std::optional<core::TimeUs> endUs;
    std::optional<core::SourceFileStamp> originalStamp;
    std::optional<core::SourceFileStamp> proxyStamp;
    std::shared_ptr<const media::detail::SeekIndex> index;

    [[nodiscard]] const cache::ProxyFrame* frameFor(const core::PlannedClip& clip) const;
};

class SourceResolver final : public QObject {
    Q_OBJECT
public:
    explicit SourceResolver(QObject* parent = nullptr);
    ~SourceResolver() override;

    void configure(cache::CacheStore::Options options);
    void select(std::filesystem::path source, std::optional<core::SourceFileStamp> stamp = {});
    void create();
    void cancel();
    void setChoice(ProxyChoice choice);
    [[nodiscard]] ProxyState state() const noexcept { return state_; }
    [[nodiscard]] ProxyChoice choice() const noexcept { return choice_; }
    [[nodiscard]] qint64 completed() const noexcept { return completed_; }
    [[nodiscard]] qint64 total() const noexcept { return total_; }
    [[nodiscard]] QString error() const { return error_; }
    [[nodiscard]] std::shared_ptr<const ProxySource> playbackProxy(bool overloaded) const;
    void invalidate(const std::shared_ptr<const ProxySource>& source);

signals:
    void changed();

private:
    struct Work;
    void start(bool build);
    void poll();
    cache::CacheStore::Options options_;
    std::filesystem::path original_;
    std::optional<core::SourceFileStamp> selectedStamp_;
    std::shared_ptr<Work> work_;
    std::shared_ptr<const ProxySource> proxy_;
    ProxyState state_ = ProxyState::Unavailable;
    ProxyChoice choice_ = ProxyChoice::Automatic;
    qint64 completed_ = 0;
    qint64 total_ = 0;
    QString error_;
    int timer_ = 0;
    void timerEvent(QTimerEvent* event) override;
};

} // namespace montaz::preview
