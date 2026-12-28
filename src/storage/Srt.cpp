#include "storage/Srt.h"

#include "core/CueAnchor.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <limits>
#include <string_view>
#include <utility>

namespace montaz::storage {
namespace {

namespace fs = std::filesystem;
using exporting::OutputError;
using core::TimeUs;

constexpr TimeUs usPerMs = 1000;
constexpr TimeUs msPerHour = 3'600'000;
constexpr TimeUs maxMs = std::numeric_limits<TimeUs>::max() / usPerMs;
constexpr QByteArrayView bom("\xef\xbb\xbf", 3);

void checkCancellation(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano operację na pliku SRT.");
    }
}

std::string_view trimSpaces(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t");
    if (first == value.npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

bool digit(char ch)
{
    return ch >= '0' && ch <= '9';
}

std::optional<TimeUs> timestamp(std::string_view value)
{
    value = trimSpaces(value);
    const auto colon = value.find(':');
    if (colon == value.npos || colon < 2 || value.size() - colon != 10
        || value[colon + 3] != ':' || value[colon + 6] != ',') {
        return std::nullopt;
    }
    const auto hours = value.substr(0, colon);
    const auto minutes = value.substr(colon + 1, 2);
    const auto seconds = value.substr(colon + 4, 2);
    const auto milliseconds = value.substr(colon + 7);
    if (!std::ranges::all_of(hours, digit) || !std::ranges::all_of(minutes, digit)
        || !std::ranges::all_of(seconds, digit) || !std::ranges::all_of(milliseconds, digit)
        || minutes.front() > '5' || seconds.front() > '5') {
        return std::nullopt;
    }
    TimeUs hour = 0;
    for (const char ch : hours) {
        if (hour > (maxMs / msPerHour - (ch - '0')) / 10) {
            return std::nullopt;
        }
        hour = hour * 10 + (ch - '0');
    }
    const auto two = [](std::string_view digits) { return (digits[0] - '0') * 10 + digits[1] - '0'; };
    const TimeUs ms = hour * msPerHour + two(minutes) * 60'000
        + two(seconds) * 1000 + two(milliseconds) * 10 + milliseconds.back() - '0';
    if (ms > maxMs) {
        return std::nullopt;
    }
    return ms * usPerMs;
}

class Lines {
public:
    explicit Lines(QByteArrayView bytes) : remaining_(bytes) {}
    [[nodiscard]] bool done() const { return remaining_.empty(); }
    QByteArrayView next(std::stop_token stop)
    {
        checkCancellation(stop);
        const auto newline = remaining_.indexOf('\n');
        auto line = remaining_.first(newline < 0 ? remaining_.size() : newline);
        remaining_ = newline < 0 ? QByteArrayView{} : remaining_.sliced(newline + 1);
        if (newline >= 0 && line.endsWith('\r')) {
            line.chop(1);
        }
        if (!line.isValidUtf8() || line.contains('\0')) {
            throw OutputError("Nieprawidłowy tekst UTF-8.");
        }
        if (line.contains('\r')) {
            throw OutputError("Użyj końców linii LF lub CRLF.");
        }
        return line;
    }

private:
    QByteArrayView remaining_;
};

std::string_view asString(QByteArrayView bytes)
{
    return {bytes.data(), static_cast<std::size_t>(bytes.size())};
}

QByteArray formatTimestamp(TimeUs ms)
{
    return QByteArray::number(ms / msPerHour).rightJustified(2, '0') + ':'
        + QByteArray::number(ms / 60'000 % 60).rightJustified(2, '0') + ':'
        + QByteArray::number(ms / 1000 % 60).rightJustified(2, '0') + ','
        + QByteArray::number(ms % 1000).rightJustified(3, '0');
}

} // namespace

SrtReadResult Srt::parse(QByteArrayView bytes, std::stop_token stop)
{
    if (bytes.startsWith(bom)) {
        bytes = bytes.sliced(bom.size());
    }
    Lines lines(bytes);
    std::vector<core::Cue> cues;
    try {
        checkCancellation(stop);
        while (!lines.done()) {
            const auto index = trimSpaces(asString(lines.next(stop)));
            if (index.empty()) {
                continue;
            }
            if (!std::ranges::all_of(index, digit) || index.find_first_not_of('0') == index.npos) {
                throw OutputError("Oczekiwano dodatniego numeru napisu.");
            }
            const auto timing = asString(lines.next(stop));
            const auto arrow = timing.find("-->");
            if (arrow == timing.npos) {
                throw OutputError("Oczekiwano przedziału w postaci HH:MM:SS,mmm --> HH:MM:SS,mmm.");
            }
            const auto start = timestamp(timing.substr(0, arrow));
            const auto end = timestamp(timing.substr(arrow + 3));
            if (!start || !end || *start >= *end) {
                throw OutputError("Czasy muszą być poprawne, a koniec musi następować po początku.");
            }
            core::Cue cue{.startUs = *start, .endUs = *end};
            while (!lines.done()) {
                const auto line = lines.next(stop);
                if (line.empty()) {
                    break;
                }
                if (!cue.text.empty()) {
                    cue.text += '\n';
                }
                cue.text += asString(line);
            }
            cues.push_back(std::move(cue));
        }
    } catch (const std::runtime_error& error) {
        if (stop.stop_requested()) {
            return {{}, QString::fromUtf8(error.what())};
        }
        const auto block = static_cast<qsizetype>(cues.size()) + 1;
        return {{}, QStringLiteral("Blok %1: %2").arg(block).arg(QString::fromUtf8(error.what())), block};
    }
    return {std::move(cues)};
}

SrtReadResult Srt::read(const fs::path& path, std::stop_token stop)
{
    QFile file(QString::fromStdWString(path.native()));
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly)) {
        return {{}, QStringLiteral("Nie można otworzyć pliku SRT. Wybierz dostępny plik.")};
    }
    QByteArray bytes;
    while (!stop.stop_requested()) {
        char buffer[64 * 1024];
        const auto count = file.read(buffer, sizeof(buffer));
        if (count < 0) {
            return {{}, QStringLiteral("Nie można odczytać całego pliku SRT.")};
        }
        if (count == 0) {
            return parse(bytes, stop);
        }
        bytes.append(buffer, static_cast<qsizetype>(count));
    }
    return {{}, QStringLiteral("Anulowano import SRT.")};
}

QByteArray Srt::serialize(const core::Project& project, std::stop_token stop, SrtFormat format)
{
    checkCancellation(stop);
    struct Entry {
        const core::Cue* cue;
        core::CueRange range;
    };
    std::vector<Entry> entries;
    for (const auto& cue : project.cues) {
        checkCancellation(stop);
        if (auto range = core::visibleCueRange(project, cue)) {
            entries.push_back({&cue, *range});
        }
    }
    std::ranges::stable_sort(entries, std::less<>{}, [](const Entry& entry) { return entry.range.start; });
    const QByteArrayView eol = format.lineEnding == SrtLineEnding::Crlf
        ? QByteArrayView("\r\n") : QByteArrayView("\n");
    QByteArray bytes;
    if (format.writeBom) {
        bytes.append(bom);
    }
    qsizetype block = 0;
    for (const auto& [cue, range] : entries) {
        checkCancellation(stop);
        ++block;
        const auto start = range.start.wholeUs / usPerMs;
        const auto end = range.end.wholeUs / usPerMs
            + (range.end.wholeUs % usPerMs != 0 || range.end.fraction.numerator() != 0);
        if (range.start.wholeUs < 0 || !(range.start < range.end) || end > maxMs) {
            throw OutputError(QStringLiteral("Blok %1: zakres napisu wykracza poza obsługiwany czas SRT.")
                                  .arg(block).toStdString());
        }
        QByteArray text(cue->text.data(), static_cast<qsizetype>(cue->text.size()));
        text.replace("\r\n", "\n");
        if (!QByteArrayView(text).isValidUtf8() || text.contains('\0') || text.contains('\r')
            || text.startsWith('\n') || text.endsWith('\n') || text.contains("\n\n")) {
            throw OutputError(QStringLiteral("Blok %1: SRT wymaga tekstu UTF-8 bez pustych wierszy w napisie.")
                                  .arg(block).toStdString());
        }
        bytes += QByteArray::number(block);
        bytes.append(eol);
        bytes += formatTimestamp(start) + " --> " + formatTimestamp(end);
        bytes.append(eol);
        if (!text.isEmpty()) {
            if (format.lineEnding == SrtLineEnding::Crlf) {
                text.replace("\n", eol);
            }
            bytes += text;
            bytes.append(eol);
        }
        bytes.append(eol);
    }
    // Pusty SRT bez BOM ma separator wiersza, dzięki czemu nadal przechodzi T24.
    if (bytes.isEmpty()) {
        bytes.append(eol);
    }
    return bytes;
}

std::unique_ptr<exporting::OutputTransaction> Srt::stage(const core::Project& project,
    const fs::path& path, std::span<const fs::path> protectedPaths,
    exporting::OutputOptions options, std::stop_token stop, SrtFormat format)
{
    checkCancellation(stop);
    std::vector<fs::path> paths(protectedPaths.begin(), protectedPaths.end());
    for (const auto& source : project.sources) {
        checkCancellation(stop);
        const auto sourcePath = fs::absolute(source.path).lexically_normal();
        const auto parent = QString::fromStdWString(sourcePath.parent_path().native());
        // Brakujący katalog nie może być katalogiem docelowym transakcji.
        if (QFileInfo(parent).exists()) {
            paths.push_back(sourcePath);
        }
    }
    auto output = std::make_unique<exporting::OutputTransaction>(path, paths, options);
    const auto bytes = serialize(project, stop, format);
    const auto expected = std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size())));
    constexpr std::size_t chunkSize = 64 * 1024;
    for (auto rest = expected; !rest.empty();) {
        checkCancellation(stop);
        const auto chunk = rest.first(std::min(rest.size(), chunkSize));
        output->write(chunk);
        rest = rest.subspan(chunk.size());
    }
    output->closeForVerification();
    checkCancellation(stop);
    output->verifyBytes(expected, stop);
    checkCancellation(stop);
    return output;
}

void Srt::save(const core::Project& project, const fs::path& path,
               std::span<const fs::path> protectedPaths, exporting::OutputOptions options,
               std::stop_token stop, SrtFormat format)
{
    auto output = stage(project, path, protectedPaths, options, stop, format);
    checkCancellation(stop);
    output->commit();
}

} // namespace montaz::storage
