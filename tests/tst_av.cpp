#include <QTest>
#include <QDebug>
#include <QDir>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cerrno>
#include <exception>
#include <type_traits>
#include <utility>

#include "media/AvSupport.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/version.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/version.h>
#include <libavformat/avformat.h>
#include <libavformat/version.h>
#include <libavutil/avutil.h>
#include <libavutil/version.h>
#include <libswresample/swresample.h>
#include <libswresample/version.h>
#include <libswscale/swscale.h>
#include <libswscale/version.h>
}

class AvTest : public QObject {
    Q_OBJECT
private slots:
    void versions_data() {
        QTest::addColumn<QString>("library");
        QTest::addColumn<unsigned>("headers");
        QTest::addColumn<unsigned>("runtime");
        QTest::newRow("avformat") << QStringLiteral("avformat") << unsigned(LIBAVFORMAT_VERSION_INT) << avformat_version();
        QTest::newRow("avcodec") << QStringLiteral("avcodec") << unsigned(LIBAVCODEC_VERSION_INT) << avcodec_version();
        QTest::newRow("avutil") << QStringLiteral("avutil") << unsigned(LIBAVUTIL_VERSION_INT) << avutil_version();
        QTest::newRow("avfilter") << QStringLiteral("avfilter") << unsigned(LIBAVFILTER_VERSION_INT) << avfilter_version();
        QTest::newRow("swscale") << QStringLiteral("swscale") << unsigned(LIBSWSCALE_VERSION_INT) << swscale_version();
        QTest::newRow("swresample") << QStringLiteral("swresample") << unsigned(LIBSWRESAMPLE_VERSION_INT) << swresample_version();
    }
    void versions() {
        QFETCH(QString, library);
        QFETCH(unsigned, headers);
        QFETCH(unsigned, runtime);
        const auto version = [](unsigned v) {
            return QStringLiteral("%1.%2.%3").arg(AV_VERSION_MAJOR(v)).arg(AV_VERSION_MINOR(v)).arg(AV_VERSION_MICRO(v));
        };
        qInfo().noquote() << library << "headers:" << version(headers) << "runtime:" << version(runtime);
        QCOMPARE(AV_VERSION_MAJOR(runtime), AV_VERSION_MAJOR(headers));
    }
    void requiredCodecs() {
        const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
        QVERIFY2(decoder, "Brak dekodera H.264");
        qInfo() << "H.264 decoder:" << decoder->name;
        const AVCodec *encoder = avcodec_find_encoder(AV_CODEC_ID_AAC);
        QVERIFY2(encoder, "Brak kodera AAC");
        qInfo() << "AAC encoder:" << encoder->name;
        QCOMPARE(montaz::media::findH264Decoder(), decoder);
        QCOMPARE(montaz::media::findAacEncoder(), encoder);
    }
    void reportedVersions() {
        const auto versions = montaz::media::avLibraryVersions();
        const std::array<unsigned, 6> headers{LIBAVFORMAT_VERSION_INT, LIBAVCODEC_VERSION_INT,
            LIBAVUTIL_VERSION_INT, LIBAVFILTER_VERSION_INT, LIBSWSCALE_VERSION_INT, LIBSWRESAMPLE_VERSION_INT};
        const std::array<unsigned, 6> runtime{avformat_version(), avcodec_version(), avutil_version(),
            avfilter_version(), swscale_version(), swresample_version()};
        const std::array<std::string_view, 6> names{"avformat", "avcodec", "avutil", "avfilter", "swscale", "swresample"};
        for (size_t i = 0; i < names.size(); ++i) {
            const auto it = std::find_if(versions.begin(), versions.end(), [&](const auto &v) { return v.name == names[i]; });
            QVERIFY2(it != versions.end(), names[i].data());
            QCOMPARE(it->headerVersion, headers[i]);
            QCOMPARE(it->runtimeVersion, runtime[i]);
            QVERIFY(it->majorMatches());
        }
    }
    void missingMediaReportsPathAndError() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QByteArray path = QDir(directory.path()).filePath(QStringLiteral("missing-t04.mp4")).toUtf8();
        char error[AV_ERROR_MAX_STRING_SIZE]{};
        QCOMPARE(av_strerror(AVERROR(ENOENT), error, sizeof(error)), 0);
        try {
            auto input = montaz::media::openInput(path.toStdString());
            QFAIL("Otwarcie nieistniejącego pliku powinno zgłosić błąd");
        } catch (const std::exception &exception) {
            const QByteArray message(exception.what());
            qInfo().noquote() << QString::fromUtf8(message);
            QVERIFY2(message.contains("missing-t04.mp4"), message.constData());
            QVERIFY2(message.contains(error), message.constData());
        }
    }
    void errorDescriptionAndOwnership() {
        const auto message = montaz::media::avError("test-operation", AVERROR(ENOENT));
        char error[AV_ERROR_MAX_STRING_SIZE]{};
        QCOMPARE(av_strerror(AVERROR(ENOENT), error, sizeof(error)), 0);
        QVERIFY(message.find("test-operation") != std::string::npos);
        QVERIFY(message.find(error) != std::string::npos);
        static_assert(!std::is_copy_constructible_v<montaz::media::AvFrame>);
        static_assert(!std::is_copy_constructible_v<montaz::media::AvPacket>);
        static_assert(!std::is_copy_constructible_v<montaz::media::AvInput>);
        static_assert(!std::is_copy_constructible_v<montaz::media::AvDecoder>);
        auto frame = montaz::media::makeFrame();
        auto packet = montaz::media::makePacket();
        QVERIFY(frame);
        QVERIFY(packet);
        auto movedFrame = std::move(frame);
        auto movedPacket = std::move(packet);
        QVERIFY(!frame);
        QVERIFY(!packet);
        QVERIFY(movedFrame);
        QVERIFY(movedPacket);
    }
};

QTEST_APPLESS_MAIN(AvTest)
#include "tst_av.moc"
