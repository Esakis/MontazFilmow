#include "storage/ProjectJson.h"
#include "core/Stabilization.h"

#include "core/Validate.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringDecoder>
#include <QStringList>
#include <QTemporaryDir>
#include <QtEndian>

#include <Windows.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace montaz::storage {
namespace {

using namespace core;
namespace fs = std::filesystem;

struct InvalidProject {
    QString reason;
};

void require(bool condition, QString reason)
{
    if (!condition) {
        throw InvalidProject{std::move(reason)};
    }
}

QString fieldError(const QString& field)
{
    return QStringLiteral("Brak pola %1 lub jego wartość wykracza poza dopuszczalny zakres.").arg(field);
}

constexpr qsizetype maxRows = 100000;
constexpr qsizetype maxStreams = 4096;
constexpr qsizetype maxPath = 32762;
constexpr auto sizeError = "Projekt przekracza limit rozmiaru 32 MiB.";

bool drivePath(const QString& path)
{
    return path.size() >= 4 && path[0].isLetter() && path[0].unicode() < 128
        && path[1] == u':' && path[2] == u'/';
}

bool validComponents(const QString& path)
{
    if (path.isEmpty() || path.size() > maxPath || path.startsWith(u'/')) {
        return false;
    }
    const auto parts = path.split(u'/');
    return std::ranges::all_of(parts, [](const QString& name) {
        if (name == u"." || name == u"..") {
            return true;
        }
        if (name.isEmpty() || name.size() > 255 || name.endsWith(u'.') || name.endsWith(u' ')) {
            return false;
        }
        const auto stem = name.section(u'.', 0, 0).trimmed().toUpper();
        if (stem == u"CON" || stem == u"PRN" || stem == u"AUX" || stem == u"NUL"
            || stem == u"CONIN$" || stem == u"CONOUT$"
            || (stem.size() == 4 && (stem.startsWith(u"COM") || stem.startsWith(u"LPT"))
                && QStringLiteral("0123456789¹²³").contains(stem.back()))) {
            return false;
        }
        return std::ranges::none_of(name, [](QChar c) {
            return c.unicode() < 32 || QStringLiteral("<>:\"|?*").contains(c);
        });
    });
}

QString resolvedPath(const QString& path, const QDir& base)
{
    const auto normalized = QDir::fromNativeSeparators(path);
    const bool absolute = drivePath(normalized);
    require(normalized.isValidUtf16() && validComponents(absolute ? normalized.mid(3) : normalized),
            QStringLiteral("Ścieżka musi wskazywać zwykły plik na lokalnym dysku."));
    const auto result = QDir::cleanPath(absolute ? normalized : base.absoluteFilePath(normalized));
    require(drivePath(result) && result.size() <= maxPath && validComponents(result.mid(3)),
            QStringLiteral("Nie można rozwiązać ścieżki do pliku na lokalnym dysku."));
    return result;
}

QString absoluteProjectPath(const QString& path)
{
    return resolvedPath(path, QDir::current());
}

class ProjectFields;

template<typename T>
void fields(ProjectFields& io, T& object) = delete;

template<typename T>
struct Optional : std::false_type {};
template<typename T>
struct Optional<std::optional<T>> : std::true_type {};

template<typename T>
struct Vector : std::false_type {};
template<typename T>
struct Vector<std::vector<T>> : std::true_type {};

template<typename T>
constexpr int lastEnum()
{
    if constexpr (std::is_same_v<T, Fit>) return static_cast<int>(Fit::Cover);
    if constexpr (std::is_same_v<T, ColorSpace>) return static_cast<int>(ColorSpace::SdrRec709);
    if constexpr (std::is_same_v<T, TrackKind>) return static_cast<int>(TrackKind::Captions);
    if constexpr (std::is_same_v<T, StreamKind>) return static_cast<int>(StreamKind::Other);
    if constexpr (std::is_same_v<T, SourceAvailability>) return static_cast<int>(SourceAvailability::Unreadable);
    if constexpr (std::is_same_v<T, HdrTransfer>) return static_cast<int>(HdrTransfer::Hlg);
    if constexpr (std::is_same_v<T, BackgroundMode>) return static_cast<int>(BackgroundMode::Color);
    return -1;
}

template<typename T>
T number(const QJsonValue& value, const QString& field)
{
    static_assert(sizeof(T) <= sizeof(std::uint32_t));
    const auto n = value.toDouble(std::numeric_limits<double>::quiet_NaN());
    require(std::isfinite(n) && std::trunc(n) == n && n >= std::numeric_limits<T>::min()
            && n <= std::numeric_limits<T>::max(), fieldError(field));
    return static_cast<T>(n);
}

template<typename T>
T decimal(const QJsonValue& value, const QString& field)
{
    const auto str = value.toString();
    require(!str.isEmpty() && str.size() <= 20, fieldError(field));
    const auto ascii = str.toLatin1();
    T n{};
    const auto end = ascii.constData() + ascii.size();
    const auto parsed = std::from_chars(ascii.constData(), end, n);
    require(parsed.ec == std::errc{} && parsed.ptr == end, fieldError(field));
    return n;
}

const char* skipJsonSpace(const char* cursor, const char* end)
{
    while (cursor != end && QByteArrayView(" \t\r\n").contains(*cursor)) {
        ++cursor;
    }
    return cursor;
}

void validateRateIntegerTokens(const QByteArray& json)
{
    // Po sprawdzeniu składni przez Qt sprawdź zapis liczb przed zaokrągleniem do double.
    const auto end = json.constData() + json.size();
    for (auto cursor = json.constData(); cursor != end;) {
        if (*cursor++ != '"') {
            continue;
        }
        const auto start = cursor;
        while (cursor != end && *cursor != '"') {
            if (*cursor++ == '\\' && cursor != end) {
                ++cursor;
            }
        }
        if (cursor == end) {
            break;
        }
        QByteArrayView key(start, cursor - start);
        cursor = skipJsonSpace(cursor + 1, end);
        if (cursor == end || *cursor != ':') {
            continue;
        }
        QByteArray decodedKey;
        if (key.contains('\\')) {
            const auto quotedKey = QByteArray(start - 1, key.size() + 2);
            decodedKey = QJsonDocument::fromJson(QByteArray("[") + quotedKey + ']')
                             .array().at(0).toString().toUtf8();
            key = decodedKey;
        }
        if (key != "fpsNum" && key != "fpsDen" && key != "rateNum" && key != "rateDen") {
            continue;
        }

        cursor = skipJsonSpace(cursor + 1, end);
        qint64 integer{};
        const auto parsed = std::from_chars(cursor, end, integer);
        cursor = skipJsonSpace(parsed.ptr, end);
        require(parsed.ec == std::errc{} && cursor != end && (*cursor == ',' || *cursor == '}'),
                fieldError(QString::fromLatin1(key.data(), key.size())));
    }
}

// Jedna tablica projektu przechowuje próbki wszystkich klipów. Rekord to
// bajt rozmiaru, dwie granice RGB i próbki RGB jako little-endian binary64.
class ProjectLuts {
public:
    QJsonArray rows;

    int index(const std::shared_ptr<const Lut3D>& lut)
    {
        require(bool(lut), fieldError(QStringLiteral("lut.table")));
        if (const auto found = pointers_.constFind(lut.get()); found != pointers_.cend()) {
            return *found;
        }
        QByteArray packed(recordBytes(lut->size()), Qt::Uninitialized);
        auto* next = packed.data();
        *next++ = static_cast<char>(lut->size());
        const auto append = [&next](const Lut3D::Rgb& rgb) {
            for (const double value : rgb) {
                qToLittleEndian(std::bit_cast<quint64>(value == 0.0 ? 0.0 : value), next);
                next += sizeof(quint64);
            }
        };
        append(lut->domainMin());
        append(lut->domainMax());
        for (const auto& rgb : lut->samples()) {
            append(rgb);
        }

        const auto existing = contents_.constFind(packed);
        const int position = existing == contents_.cend() ? static_cast<int>(rows.size()) : *existing;
        if (position == rows.size()) {
            const auto encodedBytes = 4 * ((packed.size() + 2) / 3);
            // Cudzysłowy i separator wpisu zajmują trzy bajty.
            bytes_ += encodedBytes + 3;
            require(bytes_ <= ProjectJson::maxFileBytes, QStringLiteral("Tablice LUT przekraczają limit projektu 32 MiB."));
            rows.append(QString::fromLatin1(packed.toBase64()));
            contents_.insert(std::move(packed), position);
        }
        pointers_.insert(lut.get(), position);
        return position;
    }

    void read()
    {
        const auto error = fieldError(QStringLiteral("luts"));
        require(rows.size() <= maxRows, error);
        data_.reserve(static_cast<std::size_t>(rows.size()));
        for (const auto& row : rows) {
            const auto encoded = row.toString();
            require(row.isString() && encoded.size() <= 4 * ((recordBytes(Lut3D::maxSize) + 2) / 3), error);
            const auto packed = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            require(bool(packed) && !packed.decoded.isEmpty(), error);
            const auto* next = packed.decoded.constData();
            const int size = static_cast<unsigned char>(*next++);
            require(size >= Lut3D::minSize && size <= Lut3D::maxSize
                    && packed.decoded.size() == recordBytes(size), error);
            const auto readRgb = [&next] {
                Lut3D::Rgb rgb{};
                for (auto& value : rgb) {
                    value = std::bit_cast<double>(qFromLittleEndian<quint64>(next));
                    next += sizeof(quint64);
                }
                return rgb;
            };
            const auto domainMin = readRgb();
            const auto domainMax = readRgb();
            std::vector<Lut3D::Rgb> samples(static_cast<std::size_t>(size * size * size));
            for (auto& rgb : samples) {
                rgb = readRgb();
            }
            data_.push_back(std::make_shared<const Lut3D>(size, domainMin, domainMax, std::move(samples)));
        }
    }

    std::shared_ptr<const Lut3D> at(int position) const
    {
        require(position >= 0 && static_cast<std::size_t>(position) < data_.size(),
                fieldError(QStringLiteral("lut.table")));
        return data_[position];
    }

private:
    static constexpr qsizetype recordBytes(int size)
    {
        return 1 + (2 + size * size * size) * 3 * sizeof(quint64);
    }

    qint64 bytes_ = 0;
    QHash<const Lut3D*, int> pointers_;
    QHash<QByteArray, int> contents_;
    std::vector<std::shared_ptr<const Lut3D>> data_;
};

struct ProjectTables {
    ProjectLuts luts;
    QJsonArray stabilizations;
    QHash<const StabilizationCurve*, int> stabilizationPositions;
    std::vector<std::shared_ptr<const StabilizationCurve>> stabilizationCurves;
    QHash<QByteArray, std::shared_ptr<const StabilizationCurve>> inlineStabilizations;
    qint64 stabilizationBytes = 0;
};

enum class SourcePathFormat { Relative, Absolute, Shortest };

class ProjectFields {
public:
    ProjectFields(const QDir& base, QJsonObject* output, ProjectTables& tables, QString prefix = {},
                  SourcePathFormat paths = SourcePathFormat::Relative)
        : base_(base), tables_(tables), output_(output), prefix_(std::move(prefix)), paths_(paths) {}
    ProjectFields(const QDir& base, const QJsonObject& input, ProjectTables& tables, QString prefix = {})
        : base_(base), tables_(tables), input_(&input), prefix_(std::move(prefix)) {}
    ProjectFields(const QDir& base, ProjectTables& tables, qint64& bytes)
        : base_(base), tables_(tables), paths_(SourcePathFormat::Absolute), bytes_(&bytes) {}

    template<bool JsonInteger = false, bool AllowMissing = false, typename T>
    void field(const char* name, T& member)
    {
        const auto key = QString::fromLatin1(name);
        const auto location = prefix_.isEmpty() ? key : prefix_ + u'.' + key;
        if constexpr (!std::is_const_v<T>) {
            if (input_) {
                const auto value = input_->value(key);
                if constexpr (AllowMissing) {
                    if (value.isUndefined()) {
                        return;
                    }
                }
                require(!value.isUndefined(), fieldError(location));
                read<JsonInteger>(value, member, location);
                ++fieldsRead_;
                return;
            }
        }
        if (bytes_) {
            measure<JsonInteger>(key, member, location);
        } else {
            output_->insert(key, write<JsonInteger>(member, location));
        }
    }

    void verifyComplete() const
    {
        require(fieldsRead_ == input_->size(),
                QStringLiteral("Projekt zawiera pola spoza schematu wersji 1."));
    }

    void lutReference(const std::shared_ptr<const Lut3D>& data)
    {
        const auto position = tables_.luts.index(data);
        field("table", position);
    }

    void lutReference(std::shared_ptr<const Lut3D>& data)
    {
        int position = -1;
        field("table", position);
        data = tables_.luts.at(position);
    }

    void readStabilizationTable();

private:
    int stabilizationIndex(const StabilizationCurve& curve, const QString& field);
    std::shared_ptr<const StabilizationCurve> readStabilization(const QJsonValue& value, const QString& field);

    template<typename T>
    void checkArraySize(const T& value, const QString& field)
    {
        require(value.size() <= (std::is_same_v<typename T::value_type, Stream> ? maxStreams : maxRows),
                fieldError(field));
    }

    template<bool JsonInteger, typename T>
    void measure(const QString& key, const T& value, const QString& field)
    {
        // Każde pole dolicza poprzedzający przecinek. Klucze schematu są ASCII.
        if constexpr (Vector<T>::value) {
            checkArraySize(value, field);
            *bytes_ += key.size() + 6; // ,"klucz":[]
            for (const auto& entry : value) {
                const QJsonArray row{write(entry, field)};
                *bytes_ += QJsonDocument(row).toJson(QJsonDocument::Compact).size() - 1;
            }
            if (!value.empty()) {
                --*bytes_;
            }
        } else {
            const QJsonObject entry{{key, write<JsonInteger>(value, field)}};
            *bytes_ += QJsonDocument(entry).toJson(QJsonDocument::Compact).size() - 1;
        }
    }

    template<bool JsonInteger = false, typename T>
    QJsonValue write(const T& value, const QString& field)
    {
        if constexpr (JsonInteger) {
            static_assert(std::is_same_v<T, std::int64_t>);
            return QJsonValue(static_cast<qint64>(value));
        } else if constexpr (Optional<T>::value) {
            return value ? write(*value, field) : QJsonValue(QJsonValue::Null);
        } else if constexpr (Vector<T>::value || std::is_same_v<T, std::span<const TransformKeyframe>>) {
            checkArraySize(value, field);
            QJsonArray array;
            for (const auto& entry : value) {
                array.append(write(entry, field));
            }
            return array;
        } else if constexpr (std::is_same_v<T, QJsonArray> || std::is_same_v<T, QString>) {
            return value;
        } else if constexpr (std::is_same_v<T, ClipStabilization>) {
            return stabilizationIndex(*value.curve, field);
        } else if constexpr (std::is_same_v<T, fs::path>) {
            const auto absolute = resolvedPath(QString::fromStdWString(value.native()), base_);
            if (paths_ == SourcePathFormat::Absolute) {
                return absolute;
            }
            const auto relative = base_.relativeFilePath(absolute);
            if (!validComponents(relative)) {
                return absolute;
            }
            if (paths_ == SourcePathFormat::Shortest && absolute.toUtf8().size() < relative.toUtf8().size()) {
                return absolute;
            }
            return relative;
        } else if constexpr (std::is_same_v<T, std::string>) {
            const auto str = QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
            require(str.toUtf8().toStdString() == value, fieldError(field));
            return str;
        } else if constexpr (std::is_same_v<T, Submicrosecond>) {
            return QJsonArray{double(value.numerator()), double(value.denominator())};
        } else if constexpr (std::is_enum_v<T>) {
            const auto n = static_cast<int>(value);
            require(n >= 0 && n <= lastEnum<T>(), fieldError(field));
            return n;
        } else if constexpr (std::is_same_v<T, std::int64_t>) {
            return QString::number(static_cast<qlonglong>(value));
        } else if constexpr (std::is_same_v<T, std::uint64_t>) {
            return QString::number(static_cast<qulonglong>(value));
        } else if constexpr (std::is_same_v<T, double>) {
            require(std::isfinite(value), fieldError(field));
            return value;
        } else if constexpr (std::is_same_v<T, std::uint32_t>) {
            return QJsonValue(static_cast<qint64>(value));
        } else if constexpr (std::is_same_v<T, int> || std::is_same_v<T, bool>) {
            return value;
        } else {
            QJsonObject object;
            ProjectFields nested(base_, &object, tables_, field, paths_);
            fields(nested, value);
            return object;
        }
    }

    template<bool JsonInteger = false, typename T>
    void read(const QJsonValue& value, T& result, const QString& field)
    {
        if constexpr (JsonInteger) {
            static_assert(std::is_same_v<T, std::int64_t>);
            const auto integer = value.toInteger();
            // Druga wartość domyślna odróżnia zapisane zero od nieudanej konwersji.
            require(value.isDouble() && (integer != 0 || value.toInteger(1) == 0), fieldError(field));
            result = integer;
        } else if constexpr (Optional<T>::value) {
            if (value.isNull()) {
                result.reset();
            } else {
                read(value, result.emplace(), field);
            }
        } else if constexpr (Vector<T>::value) {
            require(value.isArray(), fieldError(field));
            const auto array = value.toArray();
            require(array.size() <= (std::is_same_v<typename T::value_type, Stream> ? maxStreams : maxRows),
                    fieldError(field));
            result.clear();
            result.reserve(static_cast<std::size_t>(array.size()));
            for (qsizetype i = 0; i < array.size(); ++i) {
                read(array.at(i), result.emplace_back(), field + u'[' + QString::number(i) + u']');
            }
        } else if constexpr (std::is_same_v<T, QJsonArray>) {
            require(value.isArray(), fieldError(field));
            result = value.toArray();
        } else if constexpr (std::is_same_v<T, ClipStabilization>) {
            result.curve = readStabilization(value, field);
        } else if constexpr (std::is_same_v<T, fs::path>) {
            result = fs::path(resolvedPath(value.toString(), base_).toStdWString()).make_preferred();
        } else if constexpr (std::is_same_v<T, QString>) {
            result = value.toString();
            require(value.isString() && result.isValidUtf16(), fieldError(field));
        } else if constexpr (std::is_same_v<T, std::string>) {
            require(value.isString() && value.toString().isValidUtf16(), fieldError(field));
            result = value.toString().toUtf8().toStdString();
        } else if constexpr (std::is_same_v<T, Submicrosecond>) {
            const auto parts = value.toArray();
            require(parts.size() == 2, fieldError(field));
            const auto numerator = number<std::uint32_t>(parts.at(0), field);
            const auto denominator = number<std::uint32_t>(parts.at(1), field);
            require(denominator > 0 && numerator < denominator, fieldError(field));
            result = Submicrosecond(numerator, denominator);
        } else if constexpr (std::is_enum_v<T>) {
            const auto n = number<int>(value, field);
            require(n >= 0 && n <= lastEnum<T>(), fieldError(field));
            result = static_cast<T>(n);
        } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, std::uint64_t>) {
            result = decimal<T>(value, field);
        } else if constexpr (std::is_same_v<T, bool>) {
            require(value.isBool(), fieldError(field));
            result = value.toBool();
        } else if constexpr (std::is_same_v<T, double>) {
            require(value.isDouble() && std::isfinite(value.toDouble()), fieldError(field));
            result = value.toDouble();
        } else if constexpr (std::is_same_v<T, int> || std::is_same_v<T, std::uint32_t>) {
            result = number<T>(value, field);
        } else {
            require(value.isObject(), fieldError(field));
            const auto object = value.toObject();
            ProjectFields nested(base_, object, tables_, field);
            fields(nested, result);
            nested.verifyComplete();
        }
    }

    const QDir& base_;
    ProjectTables& tables_;
    QJsonObject* output_ = nullptr;
    const QJsonObject* input_ = nullptr;
    QString prefix_;
    SourcePathFormat paths_ = SourcePathFormat::Relative;
    qint64* bytes_ = nullptr;
    qsizetype fieldsRead_ = 0;
};

// Wspólna lista pól zapobiega rozbieżnościom zapisu i odczytu.
#define FIELD(name) io.field(#name, value.name)
#define INTEGER_FIELD(name) io.field<true>(#name, value.name)
#define FIELDS(type) template<typename T> requires std::is_same_v<std::remove_const_t<T>, type> \
    void fields(ProjectFields& io, T& value)

FIELDS(VideoColor)
{
    FIELD(primaries); FIELD(transfer); FIELD(matrix); FIELD(range); FIELD(hdr);
}

FIELDS(Profile)
{
    FIELD(width); FIELD(height); INTEGER_FIELD(fpsNum); INTEGER_FIELD(fpsDen); FIELD(fit); FIELD(colorSpace);
    io.field<false, true>("automaticFormat", value.automaticFormat);
}

FIELDS(Stream)
{
    FIELD(index); FIELD(kind); FIELD(isDefault); FIELD(startUs); FIELD(durationUs);
    FIELD(timeBaseNum); FIELD(timeBaseDen); FIELD(isAttachedPicture);
    FIELD(width); FIELD(height); FIELD(rotationDegrees); FIELD(sarNum); FIELD(sarDen);
    INTEGER_FIELD(fpsNum); INTEGER_FIELD(fpsDen); FIELD(color); FIELD(sampleRate); FIELD(channels);
    FIELD(startPts); FIELD(durationTicks);
    io.field<false, true>("decodedAudioEndUs", value.decodedAudioEndUs);
}

FIELDS(SourceFileStamp)
{
    FIELD(volume); FIELD(fileIdLow); FIELD(fileIdHigh); FIELD(size);
    FIELD(created); FIELD(modified); FIELD(extendedId);
}

FIELDS(Source)
{
    FIELD(id); FIELD(path); FIELD(durationUs); FIELD(streams);
    FIELD(width); FIELD(height); FIELD(rotationDegrees); INTEGER_FIELD(fpsNum); INTEGER_FIELD(fpsDen);
    FIELD(availability); FIELD(ptsOriginUs); FIELD(containerStartUs); FIELD(containerDurationUs);
    FIELD(sarNum); FIELD(sarDen); FIELD(color);
    if (!std::is_const_v<T> || value.isStill) {
        io.field<false, true>("isStill", value.isStill);
    }
    if (!std::is_const_v<T> || value.stillFileStamp) {
        io.field<false, true>("stillFileStamp", value.stillFileStamp);
    }
}

FIELDS(SourceFramePoint)
{
    FIELD(presentationIndex); FIELD(pts); FIELD(presentationPts); FIELD(timeUs);
}

FIELDS(SourceFrameEnd)
{
    FIELD(pts); FIELD(timeUs);
}

FIELDS(FrameRange)
{
    FIELD(streamIndex); FIELD(timeBaseNum); FIELD(timeBaseDen); FIELD(in); FIELD(out); FIELD(end);
}

FIELDS(ClipLut)
{
    io.lutReference(value.data);
    if constexpr (std::is_const_v<T>) {
        QStringDecoder decode(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
        const QString name = decode(QByteArrayView(value.name));
        io.field("name", name);
    } else {
        QString name;
        io.field("name", name);
        require(name.size() <= static_cast<qsizetype>(ClipLut::maxNameBytes),
                QStringLiteral("Nazwa LUT przekracza limit %1 bajtów UTF-8.").arg(ClipLut::maxNameBytes));
        value.name = name.toStdString();
    }
    FIELD(intensity);
}

FIELDS(VideoEffects)
{
    FIELD(grayscale);
    io.field<false, true>("grayscaleIntensity", value.grayscaleIntensity);
    io.field<false, true>("contrast", value.contrast);
    io.field<false, true>("brightness", value.brightness);
    io.field<false, true>("bypass", value.bypass);
    if (!std::is_const_v<T> || value.hasColorCorrection()) {
        io.field<false, true>("exposureEv", value.exposureEv);
        io.field<false, true>("saturation", value.saturation);
        io.field<false, true>("temperature", value.temperature);
    }
    if (!std::is_const_v<T> || value.lut.data) {
        io.field<false, true>("lut", value.lut);
    }
}

FIELDS(BackgroundRemoval)
{
    FIELD(mode); FIELD(color); FIELD(threshold); FIELD(softness);
}

FIELDS(VideoTransform)
{
    FIELD(x); FIELD(y); FIELD(scale); FIELD(rotation);
}

FIELDS(TransformKeyframe)
{
    FIELD(offsetUs);
    FIELD(transform);
}

FIELDS(AudioParameters)
{
    FIELD(gainDb); FIELD(fadeInUs); FIELD(fadeOutUs);
    if (!std::is_const_v<T> || value.noiseReduction != 0.0) {
        io.field<false, true>("noiseReduction", value.noiseReduction);
    }
    if (!std::is_const_v<T> || value.duckingDb != 0.0) {
        io.field<false, true>("duckingDb", value.duckingDb);
    }
    if (!std::is_const_v<T> || value.duckingAttackMs != AudioParameters::defaultDuckingAttackMs) {
        io.field<false, true>("duckingAttackMs", value.duckingAttackMs);
    }
    if (!std::is_const_v<T> || value.duckingReleaseMs != AudioParameters::defaultDuckingReleaseMs) {
        io.field<false, true>("duckingReleaseMs", value.duckingReleaseMs);
    }
}

FIELDS(ClipSourceAnchor)
{
    FIELD(inUs); FIELD(elapsedUs);
    io.field<false, true>("audioEndUs", value.audioEndUs);
}

FIELDS(PreciseTimeUs)
{
    FIELD(wholeUs); FIELD(fraction);
}

FIELDS(ClipTrimTiming)
{
    FIELD(sourceIn); FIELD(sourceOut); FIELD(frameIn);
    FIELD(audioSourceOrigin); FIELD(audioTimelineOrigin); FIELD(audioSourceEnd);
}

FIELDS(FrozenFrame)
{
    FIELD(frame); FIELD(timeBaseNum); FIELD(timeBaseDen);
}

FIELDS(FreezeFrame)
{
    FIELD(source); FIELD(duration);
}

FIELDS(StabilizationCurve)
{
    FIELD(stamp); FIELD(streamIndex); FIELD(sourceIn); FIELD(sourceOut);
    FIELD(strength); FIELD(firstIndex);
    QJsonArray samples;
    if constexpr (std::is_const_v<T>) {
        for (const auto& sample : value.samples) {
            samples.append(QJsonArray{QString::number(static_cast<qlonglong>(sample.timeUs)),
                                      sample.x, sample.y, sample.zoom});
        }
        io.field("samples", std::as_const(samples));
    } else {
        io.field("samples", samples);
        const auto error = QStringLiteral("Nieprawidłowe próbki stabilizacji obrazu.");
        require(samples.size() <= static_cast<qsizetype>(maxStabilizationFrames), error);
        value.samples.reserve(static_cast<std::size_t>(samples.size()));
        for (const auto row : samples) {
            const auto parts = row.toArray();
            require(parts.size() == 4 && parts.at(1).isDouble() && parts.at(2).isDouble()
                    && parts.at(3).isDouble(), error);
            value.samples.push_back({decimal<TimeUs>(parts.at(0), error), parts.at(1).toDouble(),
                                      parts.at(2).toDouble(), parts.at(3).toDouble()});
        }
        require(value.isValid(), QStringLiteral("Nieprawidłowe dane stabilizacji obrazu."));
    }
}

int ProjectFields::stabilizationIndex(const StabilizationCurve& curve, const QString& field)
{
    const auto found = tables_.stabilizationPositions.constFind(&curve);
    if (found != tables_.stabilizationPositions.cend()) {
        return *found;
    }
    require(tables_.stabilizations.size() < maxRows, fieldError(QStringLiteral("stabilizations")));
    const auto record = write(curve, field).toObject();
    // Ogranicz rozmiar tablicy przed zbudowaniem pełnego JSON projektu.
    tables_.stabilizationBytes += QJsonDocument(record).toJson(QJsonDocument::Compact).size();
    require(tables_.stabilizationBytes <= ProjectJson::maxFileBytes,
            QStringLiteral("Krzywe stabilizacji przekraczają limit projektu 32 MiB."));
    const auto index = static_cast<int>(tables_.stabilizations.size());
    tables_.stabilizations.append(record);
    tables_.stabilizationPositions.insert(&curve, index);
    return index;
}

void ProjectFields::readStabilizationTable()
{
    QJsonArray rows;
    field<false, true>("stabilizations", rows);
    const auto location = QStringLiteral("stabilizations");
    require(rows.size() <= maxRows, fieldError(location));
    tables_.stabilizationCurves.reserve(static_cast<std::size_t>(rows.size()));
    for (qsizetype i = 0; i < rows.size(); ++i) {
        auto curve = std::make_shared<StabilizationCurve>();
        read(rows.at(i), *curve, location + u'[' + QString::number(i) + u']');
        tables_.stabilizationCurves.push_back(std::move(curve));
    }
}

std::shared_ptr<const StabilizationCurve> ProjectFields::readStabilization(
    const QJsonValue& value, const QString& field)
{
    if (value.isObject()) {
        // Wewnętrzny zapis R14 umieszczał całą krzywą bezpośrednio w klipie.
        auto key = QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact);
        const auto found = tables_.inlineStabilizations.constFind(key);
        if (found != tables_.inlineStabilizations.cend()) {
            return *found;
        }
        auto curve = std::make_shared<StabilizationCurve>();
        read(value, *curve, field);
        tables_.inlineStabilizations.insert(std::move(key), curve);
        return curve;
    }
    const auto index = value.toInt(-1);
    require(index >= 0 && static_cast<std::size_t>(index) < tables_.stabilizationCurves.size(),
            QStringLiteral("Nieprawidłowe odwołanie do krzywej stabilizacji obrazu w polu %1.").arg(field));
    return tables_.stabilizationCurves[index];
}

FIELDS(Clip)
{
    FIELD(id); FIELD(sourceId); FIELD(streamIndex); FIELD(track); FIELD(startUs);
    FIELD(inUs); FIELD(outUs); INTEGER_FIELD(rateNum); INTEGER_FIELD(rateDen); FIELD(linkId);
    if (!std::is_const_v<T> || value.videoTransform != VideoTransform{}) {
        io.field<false, true>("videoTransform", value.videoTransform);
    }
    if (!std::is_const_v<T> || value.fitOverride) {
        io.field<false, true>("fitOverride", value.fitOverride);
    }
    if constexpr (std::is_const_v<T>) {
        if (!value.transformKeyframes.empty()) {
            const auto points = value.transformKeyframes.points();
            io.field("transformKeyframes", points);
        }
    } else {
        std::vector<TransformKeyframe> list;
        io.field<false, true>("transformKeyframes", list);
        value.transformKeyframes = TransformKeyframes(std::move(list));
    }
    FIELD(effects); FIELD(audio); FIELD(frameRange); FIELD(startFraction);
    io.field<false, true>("sourceAnchor", value.sourceAnchor);
    io.field<false, true>("metadataSourceEnd", value.metadataSourceEnd);
    // Starszy zapis v1 może nie zawierać kotwic próbek lub dokładnych granic.
    // Nowe zakresy tempa audio i par wykorzystują ten sam rekord co obraz.
    io.field<false, true>("trimTiming", value.trimTiming);
    if (!std::is_const_v<T> || value.freezeFrame) {
        io.field<false, true>("freezeFrame", value.freezeFrame);
    }
    if (!std::is_const_v<T> || value.stabilization.curve) {
        io.field<false, true>("stabilization", value.stabilization);
    }
    if (!std::is_const_v<T> || value.backgroundRemoval != BackgroundRemoval{}) {
        io.field<false, true>("backgroundRemoval", value.backgroundRemoval);
    }
    if constexpr (std::is_const_v<T>) {
        if (value.reversed) {
            FIELD(reversed);
        }
    } else {
        io.field<false, true>("reversed", value.reversed);
    }
}

FIELDS(CaptionStyle)
{
    io.field<false, true>("fontFamily", value.fontFamily);
    io.field<false, true>("sizeRelative", value.sizeRelative);
    io.field<false, true>("color", value.color);
    io.field<false, true>("outlineColor", value.outlineColor);
    io.field<false, true>("outlineRelative", value.outlineRelative);
    io.field<false, true>("positionX", value.positionX);
    io.field<false, true>("positionY", value.positionY);
}

FIELDS(CueAnchor)
{
    FIELD(clipId); FIELD(sourceIn); FIELD(sourceOut);
}

FIELDS(Cue)
{
    FIELD(id); FIELD(startUs); FIELD(endUs); FIELD(text); FIELD(style);
    if (!std::is_const_v<T> || value.anchor) {
        io.field<false, true>("anchor", value.anchor);
    }
    if (!std::is_const_v<T> || value.startFraction.numerator() != 0) {
        io.field<false, true>("startFraction", value.startFraction);
    }
    if (!std::is_const_v<T> || value.endFraction.numerator() != 0) {
        io.field<false, true>("endFraction", value.endFraction);
    }
}

FIELDS(Track)
{
    FIELD(kind); FIELD(id); FIELD(muted);
}

FIELDS(VideoTransition)
{
    FIELD(fromId);
    FIELD(toId);
    FIELD(kind);
    FIELD(durationUs);
    FIELD(fadeAudio);
}

FIELDS(Project)
{
    FIELD(schemaVersion); FIELD(id); FIELD(profile); FIELD(sources);
    FIELD(clips); FIELD(cues); FIELD(tracks);
    if (!std::is_const_v<T> || !value.videoTransitions.empty()) {
        io.field<false, true>("videoTransitions", value.videoTransitions);
    }
    if (!std::is_const_v<T> || !value.videoLayers[0].empty()) {
        io.field<false, true>("videoLayer2", value.videoLayers[0]);
    }
    if (!std::is_const_v<T> || !value.videoLayers[1].empty()) {
        io.field<false, true>("videoLayer3", value.videoLayers[1]);
    }
}

#undef FIELD
#undef INTEGER_FIELD
#undef FIELDS

void validateModel(const Project& project)
{
    const auto validation = validateProject(project);
    require(static_cast<bool>(validation), QString::fromStdString(validation.error));
    require(project.profile.width <= 16384 && project.profile.height <= 16384
            && std::int64_t{project.profile.width} * project.profile.height <= 33554432,
            QStringLiteral("Rozmiar obrazu projektu przekracza obsługiwany zakres."));
    (void)frameIndexAtOrAfter(projectEndTime(project), Rate(project.profile.fpsNum, project.profile.fpsDen));
    const auto canonical = [](const Id& id) {
        require(std::ranges::none_of(id, [](char c) { return c >= 'A' && c <= 'F'; }),
                QStringLiteral("Identyfikator UUID projektu lub elementu musi używać małych liter."));
    };
    canonical(project.id);
    for (const auto& track : project.tracks) canonical(track.id);
    for (const auto& cue : project.cues) {
        canonical(cue.id);
        if (cue.anchor) canonical(cue.anchor->clipId);
    }
    for (const auto& source : project.sources) {
        canonical(source.id);
        require(source.width >= 0 && source.height >= 0 && source.rotationDegrees >= 0
                && source.rotationDegrees < 360 && source.fpsNum >= 0 && source.fpsDen > 0
                && source.sarNum >= 0 && source.sarDen > 0
                && source.containerDurationUs.value_or(0) >= 0,
                QStringLiteral("Projekt zawiera nieprawidłowe metadane źródła."));
        for (const auto& stream : source.streams) {
            require(stream.width >= 0 && stream.height >= 0 && stream.rotationDegrees >= 0
                    && stream.rotationDegrees < 360 && stream.fpsNum >= 0 && stream.fpsDen > 0
                    && stream.sarNum >= 0 && stream.sarDen > 0 && stream.timeBaseNum >= 0
                    && stream.timeBaseDen > 0 && stream.sampleRate >= 0 && stream.channels >= 0
                    && stream.durationUs.value_or(0) >= 0 && stream.durationTicks.value_or(0) >= 0
                    && (!(stream.startPts || stream.durationTicks) || stream.timeBaseNum > 0),
                    QStringLiteral("Projekt zawiera nieprawidłowe metadane strumienia."));
        }
    }
    for (const auto lane : project.clipLanes()) {
        for (const auto& clip : lane) {
            canonical(clip.id);
            canonical(clip.sourceId);
            if (clip.linkId) canonical(*clip.linkId);
            require(clip.audio.fadeInUs >= 0 && clip.audio.fadeOutUs >= 0,
                    QStringLiteral("Czasy zanikania dźwięku muszą być nieujemne."));
        }
    }
}

class FileHandle {
public:
    explicit FileHandle(HANDLE value = INVALID_HANDLE_VALUE) : value_(value) {}
    ~FileHandle() { if (*this) CloseHandle(value_); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    explicit operator bool() const { return value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return value_; }

private:
    HANDLE value_;
};

enum class PathState { File, Directory, Missing, Unreadable, Unsafe };

std::wstring nativePath(const QString& path)
{
    return L"\\\\?\\" + QDir::toNativeSeparators(path).toStdWString();
}

PathState pathState(const QString& name)
{
    const auto path = QDir::fromNativeSeparators(name);
    const auto root = QDir::toNativeSeparators(path.left(3)).toStdWString();
    const auto drive = GetDriveTypeW(root.c_str());
    if (drive == DRIVE_REMOTE || drive == DRIVE_UNKNOWN) {
        return PathState::Unsafe;
    }
    if (drive == DRIVE_NO_ROOT_DIR) {
        return PathState::Missing;
    }
    for (qsizetype end = path.indexOf(u'/', 3);; end = path.indexOf(u'/', end + 1)) {
        const bool leaf = end < 0;
        const auto component = nativePath(leaf ? path : path.left(end));
        const auto attributes = GetFileAttributesW(component.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                ? PathState::Missing : PathState::Unreadable;
        }
        if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
            return PathState::Unsafe;
        }
        if (leaf) {
            return attributes & FILE_ATTRIBUTE_DIRECTORY ? PathState::Directory : PathState::File;
        }
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return PathState::Unreadable;
        }
    }
}

FileHandle openPath(const QString& path, DWORD access, DWORD sharing, DWORD flags = 0)
{
    return FileHandle(CreateFileW(nativePath(path).c_str(), access,
                                  sharing, nullptr, OPEN_EXISTING,
                                  flags | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}

constexpr DWORD shareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

} // namespace

struct ProjectJson::FileIdentity {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_ID_INFO id{};
    QString path;
    QByteArray digest;
};

namespace {

ProjectJson::FileIdentity identity(HANDLE handle, bool directory = false)
{
    ProjectJson::FileIdentity result;
    require(GetFileInformationByHandle(handle, &result.info)
            && GetFileInformationByHandleEx(handle, FileIdInfo, &result.id, sizeof(result.id))
            && !(result.info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            && (bool(result.info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory),
            QStringLiteral("Nie można potwierdzić tożsamości zwykłego pliku projektu."));
    return result;
}

bool sameFile(const ProjectJson::FileIdentity& left, const ProjectJson::FileIdentity& right)
{
    return left.id.VolumeSerialNumber == right.id.VolumeSerialNumber
        && std::memcmp(left.id.FileId.Identifier, right.id.FileId.Identifier,
                       sizeof(left.id.FileId.Identifier)) == 0;
}

bool sameVersion(const ProjectJson::FileIdentity& left, const ProjectJson::FileIdentity& right)
{
    return sameFile(left, right) && left.info.nFileSizeHigh == right.info.nFileSizeHigh
        && left.info.nFileSizeLow == right.info.nFileSizeLow
        && CompareFileTime(&left.info.ftLastWriteTime, &right.info.ftLastWriteTime) == 0
        && CompareFileTime(&left.info.ftCreationTime, &right.info.ftCreationTime) == 0;
}

SourceAvailability sourceAvailability(const QString& path)
{
    switch (pathState(path)) {
    case PathState::File:
        return openPath(path, GENERIC_READ, shareAll) ? SourceAvailability::Available
                                                      : SourceAvailability::Unreadable;
    case PathState::Missing:
        return SourceAvailability::Missing;
    default:
        return SourceAvailability::Unreadable;
    }
}

QString invalidData(const std::exception& error)
{
    return QStringLiteral("Nieprawidłowe dane projektu. %1").arg(QString::fromUtf8(error.what()));
}

bool protectedTarget(const QString& path, const ProjectJson::FileIdentity& parentId,
                     const ProjectJson::FileIdentity* previous, const QString& candidate)
{
    const auto candidateState = pathState(candidate);
    if (path.compare(candidate, Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (previous && candidateState == PathState::File) {
        const auto existing = openPath(candidate, FILE_READ_ATTRIBUTES, shareAll);
        if (existing && sameFile(*previous, identity(existing.get()))) {
            return true;
        }
    }
    const QFileInfo target(path);
    const QFileInfo other(candidate);
    if (other.fileName().compare(target.fileName(), Qt::CaseInsensitive) != 0
        || pathState(other.absolutePath()) != PathState::Directory) {
        return false;
    }
    const auto directory = openPath(other.absolutePath(), FILE_READ_ATTRIBUTES, shareAll,
                                    FILE_FLAG_BACKUP_SEMANTICS);
    return !directory || sameFile(parentId, identity(directory.get(), true));
}

void writeProjectFields(ProjectFields& io, const Project& project, const ProjectTables& tables)
{
    fields(io, project);
    if (!tables.luts.rows.isEmpty()) {
        io.field("luts", tables.luts.rows);
    }
    if (!tables.stabilizations.isEmpty()) {
        io.field("stabilizations", tables.stabilizations);
    }
}

qint64 projectSize(const Project& project, const QDir& base)
{
    validateModel(project);
    // Zapisuj po jednym rekordzie. Nawiasy obiektu zajmują dwa bajty,
    // pomniejszone o doliczany przy każdym polu przecinek przed pierwszym polem.
    qint64 bytes = 1;
    ProjectTables tables;
    ProjectFields io(base, tables, bytes);
    writeProjectFields(io, project, tables);
    return bytes;
}

enum class ProjectPaths { Relative, Absolute, ManualSave };

QByteArray encodeProject(const Project& project, const QDir& base, ProjectPaths paths)
{
    validateModel(project);
    QJsonObject object;
    ProjectTables tables;
    ProjectFields io(base, &object, tables, {}, paths == ProjectPaths::Absolute
        ? SourcePathFormat::Absolute : SourcePathFormat::Relative);
    writeProjectFields(io, project, tables);
    auto result = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (result.size() > ProjectJson::maxFileBytes
        && (paths == ProjectPaths::ManualSave || (paths == ProjectPaths::Relative && !tables.stabilizations.isEmpty()))) {
        // Długie ścieżki względne mogą przekroczyć limit po wybraniu innego katalogu zapisu.
        result.clear();
        const auto fallback = paths == ProjectPaths::ManualSave ? SourcePathFormat::Shortest : SourcePathFormat::Absolute;
        ProjectFields shorter(base, &object, tables, {}, fallback);
        shorter.field("sources", project.sources);
        result = QJsonDocument(object).toJson(QJsonDocument::Compact);
    }
    require(result.size() <= ProjectJson::maxFileBytes, QString::fromUtf8(sizeError));
    return result;
}

} // namespace

QByteArray ProjectJson::encode(const Project& project, const QString& projectFile, QString* error)
{
    if (error) error->clear();
    try {
        const QDir base = QFileInfo(absoluteProjectPath(projectFile)).dir();
        return encodeProject(project, base, ProjectPaths::Relative);
    } catch (const InvalidProject& failure) {
        if (error) *error = failure.reason;
    } catch (const std::exception& failure) {
        if (error) *error = invalidData(failure);
    }
    return {};
}

QString ProjectJson::checkSize(const Project& project)
{
    try {
        (void)encodeProject(project, QDir::current(), ProjectPaths::Absolute);
        return {};
    } catch (const InvalidProject& failure) {
        return failure.reason;
    } catch (const std::exception& failure) {
        return invalidData(failure);
    }
}

QString ProjectJson::checkEditSize(const Project& before, const Project& after)
{
    try {
        const auto base = QDir::current();
        const auto bytes = projectSize(after, base);
        if (bytes > maxFileBytes && bytes > projectSize(before, base)) {
            return QStringLiteral("Projekt przekroczyłby limit rozmiaru 32 MiB. Zmniejsz projekt i spróbuj ponownie.");
        }
        return {};
    } catch (const InvalidProject& failure) {
        return failure.reason;
    } catch (const std::exception& failure) {
        return invalidData(failure);
    }
}

ProjectJson::Result ProjectJson::decode(const QByteArray& json, const QString& projectFile)
{
    try {
        require(json.size() <= maxFileBytes, QString::fromUtf8(sizeError));
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(json, &parseError);
        require(parseError.error == QJsonParseError::NoError && document.isObject(),
                QStringLiteral("Uszkodzony JSON projektu. Sprawdź plik w pobliżu bajtu %1.").arg(parseError.offset));
        const auto object = document.object();
        require(number<int>(object.value(QStringLiteral("schemaVersion")), QStringLiteral("schemaVersion"))
                    == schemaVersion,
                QStringLiteral("Nieobsługiwana wersja projektu. Otwórz plik w zgodnej wersji programu."));
        validateRateIntegerTokens(json);
        const QDir base = QFileInfo(absoluteProjectPath(projectFile)).dir();
        Project project;
        ProjectTables tables;
        ProjectFields io(base, object, tables);
        io.field<false, true>("luts", tables.luts.rows);
        tables.luts.read();
        io.readStabilizationTable();
        fields(io, project);
        io.verifyComplete();
        validateModel(project);
        pruneVideoTransitions(project);
        Result result;
        result.project.emplace(std::move(project));
        return result;
    } catch (const InvalidProject& failure) {
        return {.error = failure.reason};
    } catch (const std::exception& failure) {
        return {.error = invalidData(failure)};
    }
}

ProjectJson::Result ProjectJson::readData(const QString& projectFile, qint64 limit, QByteArray& data)
{
    try {
        const auto path = absoluteProjectPath(projectFile);
        require(pathState(path) == PathState::File,
                QStringLiteral("Wskaż istniejący plik projektu na lokalnym dysku."));
        const auto guard = openPath(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ);
        require(static_cast<bool>(guard), QStringLiteral("Nie można odczytać pliku projektu. Sprawdź dostęp."));
        auto token = std::make_shared<FileIdentity>(identity(guard.get()));
        token->path = path;
        QFile file(path);
        require(file.open(QIODevice::ReadOnly),
                QStringLiteral("Nie można otworzyć pliku projektu. Sprawdź dostęp do odczytu."));
        data = file.read(limit + 1);
        require(file.error() == QFileDevice::NoError,
                QStringLiteral("Odczyt projektu został przerwany. Sprawdź plik i spróbuj ponownie."));
        require(data.size() <= limit, QStringLiteral("Plik przekracza dopuszczalny rozmiar."));
        token->digest = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        return {.identity = std::move(token)};
    } catch (const InvalidProject& failure) {
        return {.error = failure.reason};
    } catch (const std::exception& failure) {
        return {.error = invalidData(failure)};
    }
}

ProjectJson::Result ProjectJson::load(const QString& projectFile)
{
    QByteArray data;
    auto read = readData(projectFile, maxFileBytes, data);
    if (!read) {
        return read;
    }
    auto result = decode(data, read.identity->path);
    if (result) {
        result.identity = std::move(read.identity);
        result.availability.reserve(result.project->sources.size());
        for (const auto& source : result.project->sources) {
            result.availability.push_back(sourceAvailability(QString::fromStdWString(source.path.native())));
        }
    }
    return result;
}

QByteArray ProjectJson::versionKey(const std::shared_ptr<const FileIdentity>& version)
{
    if (!version) {
        return {};
    }
    const auto& id = version->id;
    const auto& info = version->info;
    QByteArray key = QByteArray::number(static_cast<qulonglong>(id.VolumeSerialNumber), 16);
    key += ':';
    key += QByteArray(reinterpret_cast<const char*>(id.FileId.Identifier),
                      sizeof(id.FileId.Identifier)).toHex();
    for (const auto value : {info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime,
                            info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime,
                            info.nFileSizeHigh, info.nFileSizeLow}) {
        key += ':';
        key += QByteArray::number(static_cast<qulonglong>(value), 16);
    }
    key += ':';
    key += version->digest.toHex();
    return key;
}

bool ProjectJson::singleLink(const std::shared_ptr<const FileIdentity>& version)
{
    return version && version->info.nNumberOfLinks == 1;
}

bool ProjectJson::versionAtPath(const std::shared_ptr<const FileIdentity>& version, const QString& file)
{
    try {
        return version && version->path.compare(absoluteProjectPath(file), Qt::CaseInsensitive) == 0;
    } catch (const InvalidProject&) {
        return false;
    }
}

bool ProjectJson::ordinaryDirectory(const QString& directory)
{
    try {
        return !directory.isEmpty() && pathState(absoluteProjectPath(directory)) == PathState::Directory;
    } catch (const InvalidProject&) {
        return false;
    }
}

bool ProjectJson::missingFile(const QString& file)
{
    try {
        return !file.isEmpty() && pathState(absoluteProjectPath(file)) == PathState::Missing;
    } catch (const InvalidProject&) {
        return false;
    }
}

QString ProjectJson::ensureDirectory(const QString& directory)
{
    try {
        require(!directory.isEmpty(), QStringLiteral("Katalog odzyskiwania jest niedostępny."));
        auto path = absoluteProjectPath(directory);
        QStringList missing;
        while (pathState(path) == PathState::Missing) {
            const QFileInfo entry(path);
            const auto parent = entry.absolutePath();
            require(!entry.fileName().isEmpty() && parent != path,
                    QStringLiteral("Dysk katalogu odzyskiwania jest niedostępny."));
            missing.prepend(entry.fileName());
            path = parent;
        }
        for (const auto& name : missing) {
            const auto parent = openPath(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         FILE_FLAG_BACKUP_SEMANTICS);
            require(parent && (path.size() == 3 || pathState(path) == PathState::Directory),
                    QStringLiteral("Katalog nadrzędny odzyskiwania jest niedostępny."));
            (void)identity(parent.get(), true);
            path = QDir(path).filePath(name);
            if (!CreateDirectoryW(nativePath(path).c_str(), nullptr)) {
                require(pathState(path) == PathState::Directory,
                        QStringLiteral("Nie można utworzyć katalogu odzyskiwania. Sprawdź dostęp."));
            }
        }
        require(pathState(path) == PathState::Directory,
                QStringLiteral("Katalog odzyskiwania musi być zwykłym katalogiem na lokalnym dysku."));
        return {};
    } catch (const InvalidProject& failure) {
        return failure.reason;
    }
}

ProjectJson::Result ProjectJson::save(const Project& project, const QString& projectFile,
                                     std::shared_ptr<const FileIdentity> previous,
                                     const std::vector<QString>& protectedPaths)
{
    try {
        const auto path = absoluteProjectPath(projectFile);
        require(path.endsWith(QStringLiteral(".montaz"), Qt::CaseInsensitive),
                QStringLiteral("Wybierz nazwę pliku z rozszerzeniem .montaz."));
        const auto data = encodeProject(project, QFileInfo(path).dir(), ProjectPaths::ManualSave);
        return writeData(project, path, path, data, std::move(previous), protectedPaths);
    } catch (const InvalidProject& failure) {
        return {.error = failure.reason};
    } catch (const std::exception& failure) {
        return {.error = invalidData(failure)};
    }
}

ProjectJson::Result ProjectJson::writeData(const Project& project, const QString& projectBase,
                                          const QString& filePath, const QByteArray& data,
                                          std::shared_ptr<const FileIdentity> previous,
                                          const std::vector<QString>& protectedPaths)
{
    try {
        const auto path = absoluteProjectPath(filePath);
        const auto state = pathState(path);
        require(state == PathState::File || state == PathState::Missing,
                QStringLiteral("Zapis wymaga zwykłego pliku na lokalnym dysku."));
        require(previous || state == PathState::Missing,
                QStringLiteral("Nazwa jest już zajęta. Wybierz inną nazwę pliku projektu."));
        require(!previous || state == PathState::File,
                QStringLiteral("Poprzednia wersja projektu zniknęła. Wybierz polecenie „Zapisz jako”."));
        require(!previous || previous->path.compare(path, Qt::CaseInsensitive) == 0,
                QStringLiteral("Zapis istniejącej wersji wymaga jej pierwotnej ścieżki."));
        const QFileInfo target(path);
        const QDir base = target.dir();
        const auto parent = base.absolutePath();
        require(pathState(parent) == PathState::Directory,
                QStringLiteral("Katalog projektu jest niedostępny. Wybierz inny katalog."));
        const auto directory = openPath(parent, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        FILE_FLAG_BACKUP_SEMANTICS);
        require(static_cast<bool>(directory), QStringLiteral("Nie można sprawdzić katalogu projektu."));
        const auto parentId = identity(directory.get(), true);
        const auto checkProtectedName = [&](const QString& candidate, bool source) {
            const auto candidateState = pathState(candidate);
            require(!previous || candidateState != PathState::Unsafe,
                    QStringLiteral("Nie można wykluczyć aliasu pliku chronionego. Użyj „Zapisz jako” i nowej nazwy."));
            if (!source && QFileInfo(candidate).fileName().compare(target.fileName(), Qt::CaseInsensitive) == 0) {
                require(candidateState == PathState::Missing || candidateState == PathState::File,
                        QStringLiteral("Nie można sprawdzić pliku chronionego."));
            }
            require(!protectedTarget(path, parentId, previous.get(), candidate),
                    QStringLiteral("Nazwa wskazuje chroniony plik lub jego alias. Wybierz inną nazwę."));
        };
        const auto sourceBase = QFileInfo(absoluteProjectPath(projectBase)).dir();
        for (const auto& source : project.sources) {
            checkProtectedName(resolvedPath(QString::fromStdWString(source.path.native()), sourceBase), true);
        }
        for (const auto& other : protectedPaths) {
            if (!other.isEmpty()) checkProtectedName(absoluteProjectPath(other), false);
        }

        // QSaveFile kończy zapis przed publikacją. Przy pierwszym zapisie
        // publikacja nie może zastąpić nazwy zajętej w trakcie pracy.
        QTemporaryDir staging(base.filePath(QStringLiteral(".montaz-XXXXXX")));
        require(staging.isValid(), QStringLiteral("Nie można utworzyć pliku roboczego w katalogu projektu."));
        const auto output = staging.filePath(QStringLiteral("projekt.montaz"));
        QSaveFile file(output);
        file.setDirectWriteFallback(false);
        require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(),
                QStringLiteral("Nie zapisano danych projektu. Sprawdź uprawnienia i wolne miejsce."));

        require(file.commit(), QStringLiteral("Nie można zatwierdzić zapisu projektu. Sprawdź dostęp do katalogu."));
        const auto saved = openPath(output, FILE_READ_ATTRIBUTES, shareAll);
        require(static_cast<bool>(saved), QStringLiteral("Nie można sprawdzić tożsamości zapisanego pliku."));
        auto token = std::make_shared<FileIdentity>(identity(saved.get()));
        token->path = path;
        token->digest = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        const auto from = nativePath(output);
        const auto to = nativePath(path);
        if (previous) {
            require(pathState(path) == PathState::File,
                    QStringLiteral("Poprzednia wersja projektu zniknęła lub zmieniła typ."));
            const auto guard = openPath(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ);
            require(static_cast<bool>(guard), QStringLiteral("Nie można sprawdzić poprzedniej wersji pliku."));
            const auto current = identity(guard.get());
            QFile old(path);
            require(sameVersion(*previous, current) && old.open(QIODevice::ReadOnly),
                    QStringLiteral("Plik projektu zmienił się na dysku. Wybierz „Zapisz jako” i nową nazwę."));
            require(current.info.nNumberOfLinks == 1,
                    QStringLiteral("Plik projektu ma alias. Wybierz „Zapisz jako” i nową nazwę."));
            QCryptographicHash hash(QCryptographicHash::Sha256);
            require(hash.addData(&old) && hash.result() == previous->digest,
                    QStringLiteral("Zawartość pliku zmieniła się na dysku. Wybierz inną nazwę."));
        }
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (previous ? MOVEFILE_REPLACE_EXISTING : 0);
        require(MoveFileExW(from.c_str(), to.c_str(), flags),
                QStringLiteral("Nie można zatwierdzić pliku projektu. Sprawdź nazwę i dostęp do katalogu."));
        // Uchwyt nadal wskazuje zapisany plik pod jego nową nazwą.
        GetFileInformationByHandle(saved.get(), &token->info);
        GetFileInformationByHandleEx(saved.get(), FileIdInfo, &token->id, sizeof(token->id));
        return {.identity = std::move(token)};
    } catch (const InvalidProject& failure) {
        return {.error = failure.reason};
    } catch (const std::exception& failure) {
        return {.error = invalidData(failure)};
    }
}

QString ProjectJson::removeData(const QString& file, const FileIdentity& previous,
                                const std::vector<QString>& protectedPaths)
{
    try {
        const auto path = absoluteProjectPath(file);
        require(previous.path.compare(path, Qt::CaseInsensitive) == 0,
                QStringLiteral("Kopia ma inną ścieżkę niż wybrany plik."));
        if (pathState(path) == PathState::Missing) {
            return {};
        }
        require(pathState(path) == PathState::File, QStringLiteral("Kopia nie jest zwykłym plikiem."));
        const auto parent = openPath(QFileInfo(path).absolutePath(), FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_FLAG_BACKUP_SEMANTICS);
        require(static_cast<bool>(parent), QStringLiteral("Nie można sprawdzić katalogu odzyskiwania."));
        const auto parentId = identity(parent.get(), true);
        for (const auto& other : protectedPaths) {
            if (other.isEmpty()) {
                continue;
            }
            const auto candidate = absoluteProjectPath(other);
            require(pathState(candidate) != PathState::Unsafe
                        && !protectedTarget(path, parentId, &previous, candidate),
                    QStringLiteral("Kopia wskazuje chroniony plik lub jego alias."));
        }
        const auto fileHandle = openPath(path, GENERIC_READ | DELETE, FILE_SHARE_READ);
        require(static_cast<bool>(fileHandle), QStringLiteral("Nie można otworzyć kopii do usunięcia."));
        const auto current = identity(fileHandle.get());
        require(sameVersion(previous, current) && current.info.nNumberOfLinks == 1,
                QStringLiteral("Wybrana kopia zmieniła się na dysku albo ma alias."));
        QCryptographicHash hash(QCryptographicHash::Sha256);
        char buffer[32768];
        DWORD length = 0;
        do {
            require(ReadFile(fileHandle.get(), buffer, sizeof(buffer), &length, nullptr),
                    QStringLiteral("Nie można sprawdzić zawartości kopii."));
            hash.addData(QByteArrayView(buffer, length));
        } while (length != 0);
        require(hash.result() == previous.digest, QStringLiteral("Zawartość kopii zmieniła się na dysku."));
        FILE_DISPOSITION_INFO disposition{TRUE};
        require(SetFileInformationByHandle(fileHandle.get(), FileDispositionInfo, &disposition, sizeof(disposition)),
                QStringLiteral("Nie udało się usunąć kopii. Sprawdź dostęp do katalogu."));
        return {};
    } catch (const InvalidProject& failure) {
        return failure.reason;
    } catch (const std::exception& failure) {
        return invalidData(failure);
    }
}

} // namespace montaz::storage
