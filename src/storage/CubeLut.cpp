#include "storage/CubeLut.h"

#include "media/SourceFile.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QStringDecoder>

#include <charconv>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace montaz::storage {
namespace {

using core::ClipLut;
using core::Lut3D;
constexpr qint64 maxCubeBytes = 32 * 1024 * 1024;
constexpr std::string_view whitespace = " \t\v\f";

std::string_view trim(std::string_view text)
{
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

std::string_view uncomment(std::string_view line)
{
    const auto hash = line.find('#');
    const auto quote = line.find('"');
    if (quote < hash) {
        const auto endQuote = line.find('"', quote + 1);
        return line.substr(0, endQuote == std::string_view::npos ? endQuote : line.find('#', endQuote + 1));
    }
    return line.substr(0, hash);
}

std::string_view takeToken(std::string_view& text)
{
    const auto end = text.find_first_of(whitespace);
    const auto token = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : trim(text.substr(end));
    return token;
}

template<typename Number>
bool parseNumber(std::string_view token, Number& number)
{
    if (token.starts_with('+')) {
        token.remove_prefix(1);
        if (token.starts_with('-')) {
            return false;
        }
    }
    if (token.empty()) {
        return false;
    }
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end;
}

std::optional<Lut3D::Rgb> parseTriplet(std::string_view text)
{
    Lut3D::Rgb rgb{};
    for (auto& value : rgb) {
        if (!parseNumber(takeToken(text), value) || !std::isfinite(value)) {
            return {};
        }
    }
    return text.empty() ? std::optional{rgb} : std::nullopt;
}

CubeLutResult parseCube(std::string_view contents, const QString& fileName)
{
    if (contents.starts_with("\xef\xbb\xbf")) {
        contents.remove_prefix(3);
    }
    int size = 0;
    std::size_t sampleCount = 0;
    std::optional<Lut3D::Rgb> domainMin;
    std::optional<Lut3D::Rgb> domainMax;
    std::optional<QString> title;
    std::vector<Lut3D::Rgb> samples;
    qint64 lineNumber = 0;
    const auto error = [&lineNumber](const QString& reason) -> CubeLutResult {
        return {.error = QStringLiteral("Plik .cube, wiersz %1. %2").arg(lineNumber).arg(reason)};
    };

    while (!contents.empty()) {
        ++lineNumber;
        const auto end = contents.find_first_of("\r\n");
        const auto line = trim(uncomment(contents.substr(0, end)));
        if (end == std::string_view::npos) {
            contents = {};
        } else {
            const auto newlineLength = contents[end] == '\r' && contents.substr(end).starts_with("\r\n") ? 2 : 1;
            contents.remove_prefix(end + newlineLength);
        }
        if (line.empty()) {
            continue;
        }

        auto rest = line;
        const auto first = takeToken(rest);
        if (samples.empty() && first == "LUT_3D_SIZE") {
            if (size || !parseNumber(rest, size) || size < Lut3D::minSize || size > Lut3D::maxSize) {
                return error(QStringLiteral("Podaj jeden rozmiar LUT_3D_SIZE w zakresie 2–65."));
            }
            sampleCount = static_cast<std::size_t>(size * size * size);
            samples.reserve(sampleCount);
        } else if (samples.empty() && first == "TITLE") {
            if (title || rest.size() < 2 || rest.front() != '"' || rest.back() != '"') {
                return error(QStringLiteral("Podaj jeden tytuł LUT w cudzysłowie w tym samym wierszu."));
            }
            rest = rest.substr(1, rest.size() - 2);
            if (const auto* reason = ClipLut::nameError(rest)) {
                return error(QString::fromUtf8(reason));
            }
            if (rest.find('"') != std::string_view::npos) {
                return error(QStringLiteral("Tytuł LUT zawiera dodatkowy cudzysłów."));
            }
            QStringDecoder decode(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
            const QString decoded = decode(QByteArrayView(rest.data(), static_cast<qsizetype>(rest.size())));
            title = decoded.trimmed();
        } else if (samples.empty() && (first == "DOMAIN_MIN" || first == "DOMAIN_MAX")) {
            auto& domain = first == "DOMAIN_MIN" ? domainMin : domainMax;
            if (domain || !(domain = parseTriplet(rest))) {
                return error(QStringLiteral("Granica domeny LUT wymaga jednej trójki skończonych liczb."));
            }
        } else {
            if (!size) {
                return error(QStringLiteral("Plik wymaga nagłówka LUT_3D_SIZE przed próbkami."));
            }
            const auto rgb = parseTriplet(line);
            if (!rgb || samples.size() >= sampleCount) {
                return error(QStringLiteral("Oczekiwano dokładnie %1 trójek skończonych wartości RGB.")
                                 .arg(static_cast<qulonglong>(sampleCount)));
            }
            samples.push_back(*rgb);
        }
    }
    if (!size || samples.size() != sampleCount) {
        return {.error = QStringLiteral("Plik .cube nie zawiera pełnej tablicy próbek LUT 3D.")};
    }
    if (!title && !fileName.isValidUtf16()) {
        return {.error = QStringLiteral("Nazwa pliku .cube zawiera nieprawidłowy znak Unicode.")};
    }
    auto name = (title ? *title : fileName).toStdString();
    if (!title) {
        if (const auto* reason = ClipLut::nameError(name)) {
            return {.error = QString::fromUtf8(reason)};
        }
    }
    return {.lut = {std::make_shared<const Lut3D>(size, domainMin.value_or(Lut3D::Rgb{0, 0, 0}),
                      domainMax.value_or(Lut3D::Rgb{1, 1, 1}), std::move(samples)),
                    std::move(name), 1.0}};
}

} // namespace

CubeLutResult loadCubeLut(const QUrl& file)
{
    const auto path = media::localSourcePath(file);
    if (!path) {
        return {.error = QStringLiteral("Wybierz lokalny plik .cube.")};
    }
    const QFileInfo info(QString::fromStdWString(path->native()));
    QFile input(info.filePath());
    if (info.suffix().compare(QStringLiteral("cube"), Qt::CaseInsensitive) != 0
        || !info.isFile() || !input.open(QIODevice::ReadOnly)) {
        return {.error = QStringLiteral("Nie można otworzyć pliku .cube. Sprawdź nazwę i dostęp do odczytu.")};
    }
    if (input.size() > maxCubeBytes) {
        return {.error = QStringLiteral("Plik .cube przekracza limit rozmiaru 32 MiB.")};
    }
    const auto bytes = input.read(maxCubeBytes + 1);
    if (input.error() != QFileDevice::NoError) {
        return {.error = QStringLiteral("Odczyt pliku .cube został przerwany.")};
    }
    if (bytes.size() > maxCubeBytes) {
        return {.error = QStringLiteral("Plik .cube przekracza limit rozmiaru 32 MiB.")};
    }
    try {
        const auto baseName = info.completeBaseName();
        return parseCube({bytes.constData(), static_cast<std::size_t>(bytes.size())},
                         baseName.isEmpty() ? info.fileName() : baseName);
    } catch (const std::invalid_argument& failure) {
        return {.error = QString::fromUtf8(failure.what())};
    }
}

} // namespace montaz::storage
