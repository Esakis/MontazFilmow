#include "core/Evaluate.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "render/Geometry.h"

#include <QDir>
#include <QImage>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <stdexcept>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using namespace montaz;

namespace {
std::filesystem::path pathOf(const QString &path)
{
    return std::filesystem::path(path.toStdWString());
}

media::AvFrame rgbPattern()
{
    auto frame = media::makeFrame();
    frame->format = AV_PIX_FMT_RGB24;
    frame->width = 80;
    frame->height = 40;
    frame->sample_aspect_ratio = {1, 1};
    if (av_frame_get_buffer(frame.get(), 64) < 0) throw std::runtime_error("AVFrame buffer");
    // Źródło: czerwony, zielony / niebieski, żółty. Padding ma wartość inną niż obraz.
    for (int y = 0; y < frame->height; ++y) {
        std::fill_n(frame->data[0] + y * frame->linesize[0], frame->linesize[0], 0x7d);
        for (int x = 0; x < frame->width; ++x) {
            auto *p = frame->data[0] + y * frame->linesize[0] + 3 * x;
            const bool right = x >= 40, bottom = y >= 20;
            p[0] = bottom == right ? 255 : 0;
            p[1] = right ? 255 : 0;
            p[2] = bottom && !right ? 255 : 0;
        }
    }
    return frame;
}

media::AvFrame grayYuv(int value, AVColorRange range)
{
    auto frame = media::makeFrame();
    frame->format = AV_PIX_FMT_YUV444P;
    frame->width = 16;
    frame->height = 16;
    frame->sample_aspect_ratio = {1, 1};
    frame->color_range = range;
    frame->colorspace = AVCOL_SPC_BT709;
    if (av_frame_get_buffer(frame.get(), 32) < 0) throw std::runtime_error("AVFrame buffer");
    for (int plane = 0; plane < 3; ++plane)
        for (int y = 0; y < 16; ++y)
            std::fill_n(frame->data[plane] + y * frame->linesize[plane], 16,
                        static_cast<unsigned char>(plane == 0 ? value : 128));
    return frame;
}

bool validBuffer(const render::CpuFrame &frame, int width, int height)
{
    return frame.width == width && frame.height == height && frame.stride >= width * 4
        && frame.pixels.size() >= static_cast<std::size_t>(frame.stride) * height;
}

std::array<int, 4> pixel(const render::CpuFrame &frame, int x, int y)
{
    const auto offset = static_cast<std::size_t>(y) * frame.stride + x * 4;
    return {frame.pixels.at(offset + 2), frame.pixels.at(offset + 1),
            frame.pixels.at(offset), frame.pixels.at(offset + 3)};
}

void nearPixel(const render::CpuFrame &frame, int x, int y,
               std::array<int, 4> expected, int tolerance = 3)
{
    const auto actual = pixel(frame, x, y);
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const auto message = QStringLiteral("Piksel (%1,%2), kanał %3: otrzymano %4, oczekiwano %5 ± %6")
            .arg(x).arg(y).arg(i).arg(actual[i]).arg(expected[i]).arg(tolerance);
        QVERIFY2(std::abs(actual[i] - expected[i]) <= (i == 3 ? 0 : tolerance), qPrintable(message));
    }
}

bool savePng(const render::CpuFrame &frame, const QString &path)
{
    // Kopia do formatu Qt jawnie mapuje BGRA, niezależnie od endianowości.
    QImage image(frame.width, frame.height, QImage::Format_RGBA8888);
    if (image.isNull()) return false;
    for (int y = 0; y < frame.height; ++y) {
        auto *row = image.scanLine(y);
        for (int x = 0; x < frame.width; ++x) {
            const auto p = pixel(frame, x, y);
            for (int c = 0; c < 4; ++c) row[4 * x + c] = static_cast<unsigned char>(p[c]);
        }
    }
    return image.save(path, "PNG");
}

bool runFfmpeg(const QStringList &arguments)
{
    QProcess process;
    process.start(QStringLiteral(FFMPEG_PATH), arguments);
    if (!process.waitForStarted(10000) || !process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished(5000);
        QTest::qFail("FFmpeg nie wystartował lub przekroczył czas", __FILE__, __LINE__);
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const auto message = QStringLiteral("FFmpeg: ") + QString::fromUtf8(process.readAllStandardError());
        QTest::qFail(qPrintable(message), __FILE__, __LINE__);
        return false;
    }
    return true;
}

core::Project projectFor(const core::Source &source)
{
    core::Project project;
    project.profile.width = 160;
    project.profile.height = 90;
    project.sources.push_back(source);
    core::Clip clip;
    clip.sourceId = source.id;
    clip.streamIndex = core::defaultStreamIndex(source, core::TrackKind::Video).value_or(-1);
    clip.startUs = 0;
    clip.outUs = 1000000;
    project.clips.push_back(clip);
    // Drugi klip definiuje lukę na [1 s, 2 s).
    clip.id = core::newId();
    clip.startUs = 2000000;
    project.clips.push_back(clip);
    return project;
}
}

class FrameTest : public QObject {
    Q_OBJECT
    QString outputDir;

private slots:
    void initTestCase()
    {
        outputDir = QStringLiteral(FRAME_OUTPUT_PATH) + QLatin1Char('/')
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(outputDir));
        qInfo().noquote() << "Katalog PNG:" << QDir::toNativeSeparators(outputDir);
    }

    void decodedFixturesAndGap()
    {
        for (const auto &name : {QStringLiteral("A"), QStringLiteral("B")}) {
            const auto path = pathOf(QStringLiteral(FIXTURES_PATH) + QLatin1Char('/') + name + ".mp4");
            const auto probe = media::probe(path);
            QVERIFY2(bool(probe), probe.error.c_str());
            const auto project = projectFor(probe.source);
            const auto plan = core::evaluate(project, 0);
            QVERIFY(plan && plan->video);
            QCOMPARE(plan->video->clip.sourceUs, core::TimeUs(0));
            media::VideoReader reader;
            const auto opened = reader.open(path, plan->video->clip.stream.index);
            QVERIFY2(bool(opened), opened.error.c_str());
            const auto read = reader.seek(plan->video->clip.sourceUs);
            QVERIFY2(read.status == media::VideoReadStatus::Frame, read.error.c_str());
            QVERIFY(read.frame && read.frame->image);
            const auto result = render::renderCpuFrame(*plan, *read.frame);
            QVERIFY(validBuffer(result, 160, 90));
            const auto centre = pixel(result, 80, 45);
            if (name == "A") {
                QVERIFY(centre[0] > 220); QVERIFY(centre[1] < 35); QVERIFY(centre[2] < 35);
            } else {
                QVERIFY(centre[2] > 220); QVERIFY(centre[0] < 35); QVERIFY(centre[1] < 35);
            }
            QCOMPARE(centre[3], 255);
            QVERIFY(savePng(result, outputDir + "/" + name + ".png"));
            const auto gap = core::evaluate(project, 1500000);
            QVERIFY(gap && !gap->video);
            const auto black = render::renderCpuFrame(*gap);
            QVERIFY(validBuffer(black, 160, 90));
            for (int y = 0; y < black.height; ++y)
                for (int x = 0; x < black.width; ++x)
                    QCOMPARE(pixel(black, x, y), (std::array<int, 4>{0, 0, 0, 255}));
            if (name == "A") QVERIFY(savePng(black, outputDir + "/gap.png"));
            QVERIFY_EXCEPTION_THROWN(static_cast<void>(render::renderCpuFrame(*plan)), std::exception);
        }
    }

    void rotationStrideAndOwnership()
    {
        render::CpuFrame result;
        {
            auto input = rgbPattern();
            QVERIFY(input->linesize[0] > input->width * 3);
            result = render::renderCpuFrame(*input, 100, 100, 90);
        }
        QVERIFY(validBuffer(result, 100, 100));
        // 80×40 po obrocie ma proporcje 1:2: obszar x=[25,75), y=[0,100).
        nearPixel(result, 10, 50, {0, 0, 0, 255}, 0);
        nearPixel(result, 90, 50, {0, 0, 0, 255}, 0);
        nearPixel(result, 30, 10, {0, 0, 255, 255});
        nearPixel(result, 70, 10, {255, 0, 0, 255});
        nearPixel(result, 70, 90, {0, 255, 0, 255});
        nearPixel(result, 30, 90, {255, 255, 0, 255});
        QVERIFY(savePng(result, outputDir + "/rotation-90.png"));
        auto input = rgbPattern();
        const auto inverse = render::renderCpuFrame(*input, 100, 100, 270);
        QVERIFY(validBuffer(inverse, 100, 100));
        nearPixel(inverse, 30, 10, {0, 255, 0, 255});
        nearPixel(inverse, 70, 10, {255, 255, 0, 255});
        nearPixel(inverse, 70, 90, {0, 0, 255, 255});
        nearPixel(inverse, 30, 90, {255, 0, 0, 255});
    }

    void sampleAspectRatio()
    {
        auto input = rgbPattern();
        input->sample_aspect_ratio = {2, 1};
        const auto result = render::renderCpuFrame(*input, 160, 160, 0);
        QVERIFY(validBuffer(result, 160, 160));
        // 80×40 z SAR 2:1 ma DAR 4:1: obraz 160×40, pasy po 60 pikseli.
        nearPixel(result, 20, 59, {0, 0, 0, 255}, 0);
        nearPixel(result, 20, 65, {255, 0, 0, 255});
        nearPixel(result, 140, 65, {0, 255, 0, 255});
        nearPixel(result, 20, 95, {0, 0, 255, 255});
        nearPixel(result, 140, 95, {255, 255, 0, 255});
        nearPixel(result, 20, 100, {0, 0, 0, 255}, 0);
        const auto geometry = render::containGeometry(80, 40, 2, 1, 0, 160, 160);
        QCOMPARE(geometry.x, 0); QCOMPARE(geometry.y, 60);
        QCOMPARE(geometry.width, 160); QCOMPARE(geometry.height, 40);
    }

    void decodedRotationMetadata()
    {
        auto input = rgbPattern();
        const auto pattern = render::renderCpuFrame(*input, 80, 40, 0);
        QVERIFY(validBuffer(pattern, 80, 40));
        const QString png = outputDir + "/metadata-source.png";
        const QString base = outputDir + "/metadata-base.mp4";
        const QString rotated = outputDir + "/metadata-rotated.mp4";
        QVERIFY(savePng(pattern, png));
        QVERIFY(runFfmpeg({"-v", "error", "-nostdin", "-n", "-loop", "1", "-framerate", "1",
                           "-i", png, "-t", "1", "-c:v", "libx264", "-pix_fmt", "yuv420p", base}));
        QVERIFY(runFfmpeg({"-v", "error", "-nostdin", "-n", "-display_rotation", "90",
                           "-i", base, "-c", "copy", rotated}));
        const auto probed = media::probe(pathOf(rotated));
        QVERIFY2(bool(probed), probed.error.c_str());
        QCOMPARE(probed.source.rotationDegrees, 270);
        auto project = projectFor(probed.source);
        // Materiał ma tylko sekundę, więc test korzysta wyłącznie z pierwszego klipu.
        project.clips.resize(1);
        project.profile.width = 100;
        project.profile.height = 100;
        const auto plan = core::evaluate(project, 0);
        QVERIFY(plan && plan->video);
        QCOMPARE(plan->video->geometry.rotationDegrees, 270);
        media::VideoReader reader;
        const auto opened = reader.open(pathOf(rotated), plan->video->clip.stream.index);
        QVERIFY2(bool(opened), opened.error.c_str());
        const auto decoded = reader.next();
        QVERIFY2(decoded.status == media::VideoReadStatus::Frame, decoded.error.c_str());
        QVERIFY(decoded.frame && decoded.frame->image);
        QCOMPARE(decoded.frame->rotationDegrees, 270);
        const auto result = render::renderCpuFrame(*plan, *decoded.frame);
        QVERIFY(validBuffer(result, 100, 100));
        nearPixel(result, 10, 50, {0, 0, 0, 255}, 0);
        nearPixel(result, 30, 10, {0, 255, 0, 255}, 30);
        nearPixel(result, 70, 10, {255, 255, 0, 255}, 30);
        nearPixel(result, 70, 90, {0, 0, 255, 255}, 30);
        nearPixel(result, 30, 90, {255, 0, 0, 255}, 30);
        QVERIFY(savePng(result, outputDir + "/metadata-render.png"));
    }

    void yuvRanges()
    {
        // Ta sama para Y=16/235 oznacza czerń/biel tylko w zakresie ograniczonym.
        for (const auto range : {AVCOL_RANGE_MPEG, AVCOL_RANGE_JPEG, AVCOL_RANGE_MPEG}) {
            for (const int value : {16, 235}) {
                auto input = grayYuv(value, range);
                const auto result = render::renderCpuFrame(*input, 16, 16);
                QVERIFY(validBuffer(result, 16, 16));
                const int expected = range == AVCOL_RANGE_MPEG ? (value == 16 ? 0 : 255) : value;
                nearPixel(result, 8, 8, {expected, expected, expected, 255}, 3);
            }
        }
    }

    void bt709FromPlanMetadata()
    {
        auto input = grayYuv(100, AVCOL_RANGE_MPEG);
        for (int plane = 1; plane < 3; ++plane)
            for (int y = 0; y < 16; ++y)
                std::fill_n(input->data[plane] + y * input->linesize[plane], 16,
                            static_cast<unsigned char>(plane == 1 ? 90 : 200));
        input->colorspace = AVCOL_SPC_BT709;
        const auto explicit709 = render::renderCpuFrame(*input, 16, 16);
        QVERIFY(validBuffer(explicit709, 16, 16));
        nearPixel(explicit709, 8, 8, {227, 68, 18, 255}, 3);

        const auto source = media::probe(pathOf(QStringLiteral(FIXTURES_PATH) + "/A.mp4"));
        QVERIFY2(bool(source), source.error.c_str());
        auto project = projectFor(source.source);
        project.profile.width = 16;
        project.profile.height = 16;
        auto plan = core::evaluate(project, 0);
        QVERIFY(plan && plan->video);
        plan->video->clip.stream.color.matrix = AVCOL_SPC_BT709;
        input->colorspace = AVCOL_SPC_UNSPECIFIED;
        const auto fromMetadata = render::renderCpuFrame(*plan, input.get());
        QVERIFY(validBuffer(fromMetadata, 16, 16));
        nearPixel(fromMetadata, 8, 8, {227, 68, 18, 255}, 3);
        QCOMPARE(pixel(fromMetadata, 8, 8), pixel(explicit709, 8, 8));
    }

    void negativeInputStride()
    {
        auto input = rgbPattern();
        input->data[0] += (input->height - 1) * input->linesize[0];
        input->linesize[0] = -input->linesize[0];
        const auto result = render::renderCpuFrame(*input, 80, 40, 0);
        QVERIFY(validBuffer(result, 80, 40));
        nearPixel(result, 10, 5, {0, 0, 255, 255});
        nearPixel(result, 70, 5, {255, 255, 0, 255});
        nearPixel(result, 10, 35, {255, 0, 0, 255});
        nearPixel(result, 70, 35, {0, 255, 0, 255});
    }

    void invalidDimensions()
    {
        auto input = rgbPattern();
        for (const auto size : {std::array<int, 2>{0, 10}, {10, 0}, {-1, 10}, {10, -1}}) {
            QVERIFY_EXCEPTION_THROWN(static_cast<void>(render::renderCpuFrame(*input, size[0], size[1])), std::invalid_argument);
            QVERIFY_EXCEPTION_THROWN(static_cast<void>(render::containGeometry(80, 40, 1, 1, 0, size[0], size[1])), std::invalid_argument);
        }
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(render::containGeometry(0, 40, 1, 1, 0, 100, 100)), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(render::containGeometry(80, -1, 1, 1, 0, 100, 100)), std::invalid_argument);
    }
};

QTEST_GUILESS_MAIN(FrameTest)
#include "tst_frame.moc"
