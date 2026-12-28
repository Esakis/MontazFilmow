#pragma once

#include "cache/CacheStore.h"
#include "cache/ProxyMap.h"

#include <functional>
#include <future>
#include <stop_token>

namespace montaz::cache {

struct ProxyResult {
    std::filesystem::path path;
    ProxyMap map;
    // Zachowaj wynik przez cały czas odczytu kopii.
    std::shared_ptr<void> lease;
};

class ProxyJob {
public:
    // Liczba prezentacji. Suma 0 oznacza, że koniec źródła jest jeszcze nieznany.
    using Progress = std::function<void(qint64 completed, qint64 total)>;

    // Weryfikuje gotowy wpis na wątku wywołującym. Zachowaj wynik na czas podglądu.
    [[nodiscard]] static std::optional<ProxyResult> find(CacheStore& cache,
        const std::filesystem::path& source, std::stop_token stop = {});
    // Synchroniczny punkt wejścia dla własnego wątku roboczego.
    [[nodiscard]] static ProxyResult run(CacheStore& cache,
        const std::filesystem::path& source, std::stop_token stop = {}, Progress progress = {});
    // Powiadomienia pochodzą z wątku roboczego. Błędy przekazuje future.
    // Zachowaj future do odebrania wyniku. Jego przedwczesne zniszczenie może czekać na wątek.
    [[nodiscard]] static std::future<ProxyResult> start(std::shared_ptr<CacheStore> cache,
        std::filesystem::path source, std::stop_token stop = {}, Progress progress = {});
};

} // namespace montaz::cache
