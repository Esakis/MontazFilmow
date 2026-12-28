#include "media/StillImage.h"

#include "media/AvSupport.h"

#include <QBuffer>
#include <QByteArrayView>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QtEndian>

#include <cstring>
#include <stdexcept>

extern "C" {
#include <libavutil/crc.h>
}

namespace montaz::media {
namespace {

QString suffix(const std::filesystem::path& path)
{
    return QString::fromStdWString(path.extension().wstring()).toLower();
}

bool validPng(const QByteArray& bytes, std::stop_token stop)
{
    if (!bytes.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1a\n"))) {
        return false;
    }
    const auto* table = av_crc_get_table(AV_CRC_32_IEEE_LE);
    const auto* data = reinterpret_cast<const uchar*>(bytes.constData());
    qsizetype offset = 8;
    while (bytes.size() - offset >= 12 && !stop.stop_requested()) {
        const auto length = qFromBigEndian<quint32>(data + offset);
        if (length > bytes.size() - offset - 12) {
            return false;
        }
        const QByteArrayView type(bytes.constData() + offset + 4, 4);
        const auto crc = av_crc(table, 0xffffffffu, data + offset + 4, length + 4) ^ 0xffffffffu;
        if (crc != qFromBigEndian<quint32>(data + offset + 8 + length)
            || type == "acTL" || type == "fcTL" || type == "fdAT") {
            return false;
        }
        offset += length + 12;
        if (type == "IEND") {
            return length == 0 && offset == bytes.size();
        }
    }
    return false;
}

// Dekoder Qt stosuje EXIF i odczytuje profil barwny. Dekoder FFmpeg wykrywa
// również uszkodzenia strumienia JPEG, które czytniki obrazów mogą tolerować.
bool validJpegPayload(const QByteArray& bytes, qint64 maxPixels)
{
    const auto* codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
    if (!codec) {
        return false;
    }
    AvDecoder decoder(avcodec_alloc_context3(codec));
    if (!decoder) {
        return false;
    }
    decoder->max_pixels = maxPixels;
    decoder->thread_count = 1;
    decoder->err_recognition = AV_EF_BITSTREAM | AV_EF_BUFFER | AV_EF_EXPLODE;
    if (avcodec_open2(decoder.get(), codec, nullptr) < 0) {
        return false;
    }
    const auto packet = makePacket();
    if (av_new_packet(packet.get(), static_cast<int>(bytes.size())) < 0) {
        return false;
    }
    std::memcpy(packet->data, bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto frame = makeFrame();
    return avcodec_send_packet(decoder.get(), packet.get()) >= 0
        && avcodec_receive_frame(decoder.get(), frame.get()) >= 0
        && !(frame->flags & AV_FRAME_FLAG_CORRUPT) && !frame->decode_error_flags;
}

} // namespace

bool isStillImagePath(const std::filesystem::path& path)
{
    const auto extension = suffix(path);
    return extension == QStringLiteral(".jpg") || extension == QStringLiteral(".jpeg")
        || extension == QStringLiteral(".png");
}

QImage readStillImage(const std::filesystem::path& path, std::stop_token stop)
{
    const auto checkStop = [&] {
        if (stop.stop_requested()) {
            throw std::runtime_error("Anulowano odczyt zdjęcia.");
        }
    };
    checkStop();
    constexpr qint64 maxFileBytes = 64 * 1024 * 1024;
    constexpr qint64 maxPixels = 16'777'216;
    constexpr int maxExtent = 8192;
    const auto fileName = QString::fromStdWString(path.wstring());
    QFile file(fileName);
    if (!QFileInfo(fileName).isFile() || !file.open(QIODevice::ReadOnly)) {
        throw std::runtime_error("Nie można otworzyć lokalnego pliku zdjęcia.");
    }
    if (file.size() > maxFileBytes) {
        throw std::runtime_error("Plik zdjęcia przekracza limit 64 MiB.");
    }
    const auto bytes = file.read(maxFileBytes + 1);
    checkStop();
    if (bytes.size() > maxFileBytes || file.error() != QFileDevice::NoError) {
        throw std::runtime_error("Nie można odczytać całego pliku zdjęcia w limicie 64 MiB.");
    }
    const bool png = suffix(path) == QStringLiteral(".png");
    const bool validContainer = png ? validPng(bytes, stop)
        : bytes.startsWith(QByteArrayLiteral("\xff\xd8")) && bytes.endsWith(QByteArrayLiteral("\xff\xd9"));
    checkStop();
    if (!validContainer) {
        throw std::runtime_error("Uszkodzony lub nieobsługiwany plik JPG albo PNG.");
    }

    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, png ? QByteArrayLiteral("png") : QByteArrayLiteral("jpeg"));
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(true);
    const auto withinLimits = [=](QSize size) {
        return !size.isEmpty() && size.width() <= maxExtent && size.height() <= maxExtent
            && qint64{size.width()} * size.height() <= maxPixels;
    };
    if (!withinLimits(reader.size())) {
        throw std::runtime_error("Nieprawidłowy rozmiar zdjęcia. Limit to 8192 piksele na bok i 16 Mi pikseli.");
    }
    // Rozmiar zakodowanego obrazu jest już sprawdzony przed pracą obu dekoderów.
    // FFmpeg może wyrównać wymiary JPEG na potrzeby bloków kodowania.
    if (!png && !validJpegPayload(bytes, maxPixels + 2 * maxExtent * 64)) {
        throw std::runtime_error("Uszkodzony strumień obrazu JPEG.");
    }
    checkStop();
    auto image = reader.read();
    checkStop();
    if (!withinLimits(image.size())) {
        throw std::runtime_error("Nie udało się zdekodować zdjęcia.");
    }
    return image;
}

} // namespace montaz::media
