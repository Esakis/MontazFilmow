#pragma once

#include <QByteArray>
#include <QString>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>

namespace montaz::exporting { class OutputTransaction; }

namespace montaz::cache {

class CacheStore {
public:
    static constexpr qint64 defaultLimitBytes = 20'000'000'000LL;
    static constexpr qint64 maxEntryBytes = 16 * 1024 * 1024;

    struct Options {
        QString directory;
        qint64 limitBytes = defaultLimitBytes;
        std::function<bool()> simulateDiskFull;
    };

    struct Entry {
        QByteArray data;
        // Keeping an Entry alive protects its file against eviction.
        std::shared_ptr<void> lease;
    };

    // An empty directory disables disk access. Operations belong on a worker thread.
    explicit CacheStore(Options options);
    ~CacheStore();

    [[nodiscard]] static QByteArray makeKey(const std::filesystem::path& source,
        const QByteArray& kind, quint32 version, const QByteArray& parameters);
    [[nodiscard]] std::optional<Entry> read(const QByteArray& key);
    [[nodiscard]] bool write(const QByteArray& key, const QByteArray& data);
    void setLimitBytes(qint64 bytes);
    [[nodiscard]] bool writeDisabled() const;

private:
    friend class ProxyJob;
    struct Movie {
        std::filesystem::path path;
        QByteArray metadata;
        std::shared_ptr<void> lease;
    };
    [[nodiscard]] std::optional<Movie> readMovie(const QByteArray& key, std::stop_token stop);
    [[nodiscard]] std::unique_ptr<exporting::OutputTransaction> beginMovie(
        const QByteArray& key, const std::filesystem::path& source);
    void sealMovie(exporting::OutputTransaction& output, const QByteArray& key,
                   const QByteArray& metadata, std::stop_token stop);
    [[nodiscard]] Movie publishMovie(exporting::OutputTransaction& output, const QByteArray& key,
        QByteArray metadata, std::stop_token stop, const std::function<bool()>& sourceUnchanged);

    struct State;
    std::unique_ptr<State> state_;
};

} // namespace montaz::cache
