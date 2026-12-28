#include "gpu/D3D11Reader.h"
#include "core/Evaluate.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/intreadwrite.h>
}
using namespace montaz;
using Microsoft::WRL::ComPtr;

namespace {
std::filesystem::path fixture()
{
    return std::filesystem::path((QStringLiteral(FIXTURES_PATH) + "/t17-numbered-vfr.mp4").toStdWString());
}
std::optional<std::uint64_t> rtxLuid()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) return {};
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return {};
        const QString name = QString::fromWCharArray(desc.Description);
        if (desc.VendorId == 0x10de && name.contains("RTX", Qt::CaseInsensitive)
            && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            return (std::uint64_t(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32)
                | desc.AdapterLuid.LowPart;
    }
    return {};
}
media::VideoReadResult seek(gpu::D3D11Reader& reader, qint64 time, gpu::D3D11Output output)
{
    for (int i = 0; i < 1000; ++i) {
        auto r = reader.seek(time, output);
        if (r.status != media::VideoReadStatus::NoData) return r;
    }
    return {media::VideoReadStatus::Error, {}, "seek: przekroczono limit ponowien NoData"};
}
bool supportedYuv(const AVFrame& f)
{
    const bool semi = f.format == AV_PIX_FMT_NV12 || f.format == AV_PIX_FMT_P010LE;
    const bool planar = f.format == AV_PIX_FMT_YUV420P || f.format == AV_PIX_FMT_YUV420P10LE;
    return (semi || planar) && f.data[0] && f.data[1] && (semi || f.data[2]);
}
int yuvSample(const AVFrame& f, int plane, int x, int y)
{
    const bool semi = f.format == AV_PIX_FMT_NV12 || f.format == AV_PIX_FMT_P010LE;
    const bool ten = f.format == AV_PIX_FMT_P010LE || f.format == AV_PIX_FMT_YUV420P10LE;
    const int sourcePlane = plane && semi ? 1 : plane;
    const int index = plane && semi ? 2 * x + plane - 1 : x;
    const auto* p = f.data[sourcePlane] + y * f.linesize[sourcePlane] + index * (ten ? 2 : 1);
    const int value = ten ? AV_RL16(p) : *p;
    return f.format == AV_PIX_FMT_P010LE ? value >> 6 : value;
}
media::VideoFrame transfer(const media::VideoFrame& source)
{
    auto frame = media::makeFrame();
    if (av_hwframe_transfer_data(frame.get(), source.image.get(), 0) < 0
        || av_frame_copy_props(frame.get(), source.image.get()) < 0) return {};
    auto result = source;
    result.image = std::shared_ptr<const AVFrame>(std::move(frame));
    return result;
}
}

class HwDecodeTest : public QObject {
    Q_OBJECT
private slots:
    void cpuVfr()
    {
        gpu::D3D11Reader reader;
        media::VideoReader reference;
        auto opened = reader.open(fixture());
        QVERIFY2(bool(opened), opened.error.c_str());
        auto refOpen = reference.open(fixture());
        QVERIFY2(bool(refOpen), refOpen.error.c_str());
        for (int i = 0; i < 120; ++i) {
            auto time = qint64((i * 73) % 145) * 33333;
            auto a = seek(reader, time, gpu::D3D11Output::Readback);
            auto b = reference.seek(time);
            QVERIFY2(a.status == media::VideoReadStatus::Frame && a.frame, a.error.c_str());
            QVERIFY2(b.status == media::VideoReadStatus::Frame && b.frame, b.error.c_str());
            QCOMPARE(a.frame->presentationUs, b.frame->presentationUs);
            QCOMPARE(a.frame->pts, b.frame->pts);
            QCOMPARE(a.frame->presentationPts, b.frame->presentationPts);
            QCOMPARE(a.frame->timeBase.num, b.frame->timeBase.num);
            QCOMPARE(a.frame->timeBase.den, b.frame->timeBase.den);
            auto x = render::renderCpuFrame(*a.frame, 320, 180);
            auto y = render::renderCpuFrame(*b.frame, 320, 180);
            QVERIFY(x.pixels == y.pixels);
            QVERIFY(reader.backend() == gpu::DecodeBackend::Cpu);
        }
        QCOMPARE(reader.readbackCount(), std::uint64_t(0));
        qInfo("CPU VFR: 120 skokow, PTS i obraz zgodne, transfery 0");
    }
    void longOpenGopSeekAndNext_data()
    {
        QTest::addColumn<bool>("openGop");
        QTest::addColumn<int>("gop");
        QTest::newRow("open-90") << true << 90;
        QTest::newRow("closed-60") << false << 60;
        QTest::newRow("closed-30") << false << 30;
    }
    void longOpenGopSeekAndNext()
    {
        if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
            QSKIP("MONTAZ_TEST_RTX=1 wlacza rzeczywisty test RTX");
        QFETCH(bool, openGop);
        QFETCH(int, gop);
        const auto luid = rtxLuid();
        QVERIFY(luid.has_value());
        const auto dir = QStringLiteral(HW_OUTPUT_PATH) + "/r23-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QDir().mkpath(dir));
        const auto file = dir + "/open-gop.mp4";
        QProcess ffmpeg;
        const auto x264 = QStringLiteral("keyint=%1:min-keyint=%1:scenecut=0:bframes=3:b-pyramid=normal:open-gop=%2")
                              .arg(gop).arg(openGop ? 1 : 0);
        ffmpeg.start(QStringLiteral(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i",
            "testsrc2=size=320x180:rate=30:duration=10", "-an", "-c:v", "libx264", "-threads", "2",
            "-x264-params", x264,
            "-pix_fmt", "yuv420p", file});
        QVERIFY(ffmpeg.waitForFinished(120000));
        QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0, ffmpeg.readAllStandardError().constData());
        auto ffprobe = QStringLiteral(FFMPEG_PATH);
        ffprobe.replace(QStringLiteral("ffmpeg.exe"), QStringLiteral("ffprobe.exe"));
        QProcess probe;
        probe.start(ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_frames", "-show_entries",
                              "frame=key_frame,pict_type", "-of", "json", file});
        QVERIFY(probe.waitForFinished(30000));
        QVERIFY2(probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0, probe.readAllStandardError().constData());
        const auto frames = QJsonDocument::fromJson(probe.readAllStandardOutput()).object().value("frames").toArray();
        QCOMPARE(frames.size(), 300);
        QSet<QString> types;
        int keyCount = 0;
        for (const auto &frame : frames) {
            const auto o = frame.toObject();
            types.insert(o.value("pict_type").toString());
            keyCount += o.value("key_frame").toInt();
        }
        QVERIFY(types.contains("I") && types.contains("P") && types.contains("B"));
        QCOMPARE(keyCount, (300 + gop - 1) / gop);
        const QList<int> targets{0, 1, 2, 3, 4, 20, 29, 30, 31, 43, 59, 60, 61, 87, 88, 89, 90, 91, 92, 93,
                                 119, 120, 121, 177, 178, 179, 180, 181, 182, 239, 240, 241, 267, 268, 269, 270, 271, 298,
                                 91, 29, 270, 1, 180, 60, 2};
        QSet<int> wanted;
        QSet<QString> targetTypes;
        for (const int n : targets) {
            wanted.insert(n); wanted.insert(n + 1);
            targetTypes.insert(frames[n].toObject().value("pict_type").toString());
        }
        QVERIFY(targetTypes.contains("I") && targetTypes.contains("P") && targetTypes.contains("B"));
        const auto path = std::filesystem::path(file.toStdWString());
        media::VideoReader reference;
        QVERIFY(bool(reference.open(path)));
        std::map<int, media::VideoFrame> linear;
        for (int n = 0; n < frames.size(); ++n) {
            const auto frame = reference.next();
            QVERIFY2(frame.status == media::VideoReadStatus::Frame && frame.frame, frame.error.c_str());
            if (wanted.contains(n)) linear.emplace(n, *frame.frame);
        }
        gpu::D3D11Options options{*luid};
        options.primaryPreviewIndex = true;
        gpu::D3D11Reader reader;
        const auto opened = reader.open(path, {}, options);
        QVERIFY2(bool(opened), opened.error.c_str());
        QVERIFY2(reader.backend() == gpu::DecodeBackend::D3D11VA, reader.fallbackReason().c_str());
        int maxDifference = 0;
        int maxAlphaDifference = 0;
        int maxYuv[3][3]{};
        bool reported = false;
        const auto compare = [&](const media::VideoFrame &actual, int index, int stage) {
            const auto &expected = linear.at(index);
            QCOMPARE(actual.presentationIndex, expected.presentationIndex);
            QCOMPARE(actual.presentationPts, expected.presentationPts);
            QCOMPARE(actual.presentationUs, expected.presentationUs);
            const auto &af = *actual.image;
            const auto &bf = *expected.image;
            QVERIFY(supportedYuv(af) && supportedYuv(bf));
            const int width = af.width - int(af.crop_left + af.crop_right);
            const int height = af.height - int(af.crop_top + af.crop_bottom);
            QCOMPARE(width, bf.width - int(bf.crop_left + bf.crop_right));
            QCOMPARE(height, bf.height - int(bf.crop_top + bf.crop_bottom));
            auto planar = media::makeFrame();
            planar->format = AV_PIX_FMT_YUV420P;
            planar->width = width;
            planar->height = height;
            QVERIFY(av_frame_get_buffer(planar.get(), 32) >= 0);
            QVERIFY(av_frame_copy_props(planar.get(), &af) >= 0);
            planar->crop_left = planar->crop_right = planar->crop_top = planar->crop_bottom = 0;
            for (int plane = 0; plane < 3; ++plane) {
                const int sub = plane ? 2 : 1;
                for (int y = 0; y < (height + sub - 1) / sub; ++y) {
                    for (int x = 0; x < (width + sub - 1) / sub; ++x) {
                        const int av = yuvSample(af, plane, x + int(af.crop_left) / sub, y + int(af.crop_top) / sub);
                        const int bv = yuvSample(bf, plane, x + int(bf.crop_left) / sub, y + int(bf.crop_top) / sub);
                        maxYuv[stage][plane] = std::max(maxYuv[stage][plane], std::abs(av - bv));
                        planar->data[plane][y * planar->linesize[plane] + x] = std::uint8_t(av);
                    }
                }
            }
            auto canonical = actual;
            canonical.image = std::shared_ptr<const AVFrame>(std::move(planar));
            const auto a = render::renderCpuFrame(canonical, 320, 180);
            const auto b = render::renderCpuFrame(expected, 320, 180);
            QCOMPARE(a.pixels.size(), b.pixels.size());
            for (std::size_t i = 0; i < a.pixels.size(); ++i) {
                const int difference = std::abs(int(a.pixels[i]) - int(b.pixels[i]));
                if (i % 4 == 3) { maxAlphaDifference = std::max(maxAlphaDifference, difference); continue; }
                maxDifference = std::max(maxDifference, difference);
                if (difference > 8 && !reported) {
                    reported = true;
                    qInfo() << "R23 first RGB mismatch stage" << stage << "frame" << index << "byte" << i << "channel" << i % 4
                            << "GPU" << int(a.pixels[i]) << "CPU" << int(b.pixels[i]);
                    QImage gpuImage(a.pixels.data(), a.width, a.height, a.stride, QImage::Format_RGB32);
                    QImage cpuImage(b.pixels.data(), b.width, b.height, b.stride, QImage::Format_RGB32);
                    QVERIFY(gpuImage.save(dir + "/mismatch-gpu.png"));
                    QVERIFY(cpuImage.save(dir + "/mismatch-cpu.png"));
                }
            }
        };
        for (const int n : targets) {
            const auto &expected = linear.at(n);
            QVERIFY(expected.presentationUs.has_value());
            const core::PlannedClip plan{
                .track = core::TrackKind::Video,
                .sourcePath = path,
                .sourceUs = *expected.presentationUs + (n ? 1 : 0),
                .startUs = 0,
                .endUs = 10000000,
                .inUs = 0,
                .outUs = 10000000,
                .rate = core::Rate(1, 1)
            };
            media::VideoReadResult result;
            for (int attempt = 0; attempt < 30000; ++attempt) {
                result = reader.readPlanned(plan, gpu::D3D11Output::Surface, {}, media::SeekPreroll::SkipNonReference);
                if (result.status != media::VideoReadStatus::NoData) break;
                QTest::qWait(2);
            }
            QVERIFY2(result.status == media::VideoReadStatus::Frame && result.frame, result.error.c_str());
            const auto readable = transfer(*result.frame);
            QVERIFY(readable.image);
            compare(readable, n, 0);
            if (QTest::currentTestFailed()) return;
            const auto following = reader.next(gpu::D3D11Output::Readback);
            QVERIFY2(following.status == media::VideoReadStatus::Frame && following.frame, following.error.c_str());
            compare(*following.frame, n + 1, 1);
            if (QTest::currentTestFailed()) return;
            const auto direct = reader.seekByIndex(std::uint64_t(n), gpu::D3D11Output::Readback);
            QVERIFY2(direct.status == media::VideoReadStatus::Frame && direct.frame, direct.error.c_str());
            compare(*direct.frame, n, 2);
            if (QTest::currentTestFailed()) return;
            qInfo() << "R23 open GOP seek" << n << frames[n].toObject().value("pict_type").toString()
                    << "next" << n + 1;
        }
        qInfo() << "R23 open GOP" << openGop << "interval" << gop << "frames" << frames.size() << "key frames" << keyCount
                << "seeks" << targets.size() << "max RGB difference" << maxDifference
                << "max alpha difference" << maxAlphaDifference << "file" << file;
        for (int stage = 0; stage < 3; ++stage) {
            qInfo() << "R23 stage" << stage << "YUV maxima" << maxYuv[stage][0] << maxYuv[stage][1] << maxYuv[stage][2];
            QCOMPARE(maxYuv[stage][0], 0);
            QCOMPARE(maxYuv[stage][1], 0);
            QCOMPARE(maxYuv[stage][2], 0);
        }
        QVERIFY(maxDifference <= 8);
    }
    void hardware_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::newRow("h264-vfr") << QStringLiteral("h264");
        QTest::newRow("hevc-sdr") << QStringLiteral("hevc");
        QTest::newRow("hevc-10bit") << QStringLiteral("hevc10");
    }
    void hardware()
    {
        if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
            QSKIP("MONTAZ_TEST_RTX=1 wlacza rzeczywisty test RTX");
        QFETCH(QString, codec);
        const auto luid = rtxLuid();
        QVERIFY2(luid.has_value(), "Nie znaleziono adaptera NVIDIA RTX w DXGI");
        auto path = fixture();
        if (codec.startsWith("hevc")) {
            const QString dir = QStringLiteral(HW_OUTPUT_PATH) + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces);
            QVERIFY(QDir().mkpath(dir));
            const QString file = dir + "/hevc.mp4";
            QProcess ffmpeg;
            ffmpeg.start(QStringLiteral(FFMPEG_PATH), {"-hide_banner", "-loglevel", "error", "-nostdin", "-n",
                "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=30:duration=5", "-an",
                "-c:v", "libx265", "-preset", "ultrafast", "-threads", "2", "-x265-params",
                "pools=1:frame-threads=1:keyint=60:min-keyint=60:scenecut=0:bframes=3:colorprim=bt709:transfer=bt709:colormatrix=bt709",
                "-pix_fmt", codec == "hevc10" ? "yuv420p10le" : "yuv420p", "-color_range", "tv", "-colorspace", "bt709",
                "-color_primaries", "bt709", "-color_trc", "bt709", file});
            QVERIFY2(ffmpeg.waitForStarted(30000), qPrintable(ffmpeg.errorString()));
            QVERIFY(ffmpeg.waitForFinished(180000));
            QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0,
                     ffmpeg.readAllStandardError().constData());
            path = std::filesystem::path(file.toStdWString());
        }
        gpu::D3D11Reader reader;
        media::VideoReader reference;
        auto opened = reader.open(path, {}, gpu::D3D11Options{*luid});
        QVERIFY2(bool(opened), opened.error.c_str());
        QVERIFY2(reader.backend() == gpu::DecodeBackend::D3D11VA, reader.fallbackReason().c_str());
        QVERIFY(reader.adapterLuid() == luid);
        auto refOpen = reference.open(path);
        QVERIFY2(bool(refOpen), refOpen.error.c_str());
        int maxDiff = 0; qint64 sumDiff = 0; qint64 samples = 0;
        int differingFrames = 0, maxY = 0, maxU = 0, maxV = 0;
        bool reported = false, rgbReported = false;
        for (int i = 0; i < 120; ++i) {
            const qint64 time = qint64((i * 73) % 145) * 33333;
            auto a = seek(reader, time, gpu::D3D11Output::Readback);
            auto b = reference.seek(time);
            QVERIFY2(a.status == media::VideoReadStatus::Frame && a.frame, a.error.c_str());
            QVERIFY2(reader.backend() == gpu::DecodeBackend::D3D11VA, reader.fallbackReason().c_str());
            QVERIFY2(b.status == media::VideoReadStatus::Frame && b.frame, b.error.c_str());
            QVERIFY(a.frame->presentationUs.has_value());
            QCOMPARE(a.frame->presentationUs, b.frame->presentationUs);
            QCOMPARE(a.frame->pts, b.frame->pts);
            QCOMPARE(a.frame->presentationPts, b.frame->presentationPts);
            QCOMPARE(a.frame->timeBase.num, b.frame->timeBase.num);
            QCOMPARE(a.frame->timeBase.den, b.frame->timeBase.den);
            QCOMPARE(a.frame->presentationIndex, b.frame->presentationIndex);
            auto x = render::renderCpuFrame(*a.frame, 320, 180);
            auto y = render::renderCpuFrame(*b.frame, 320, 180);
            bool differs = false;
            const AVFrame& af = *a.frame->image;
            const AVFrame& bf = *b.frame->image;
            if (codec.startsWith("hevc")) {
                QVERIFY2(supportedYuv(af) && supportedYuv(bf), "Nieobslugiwany format lub brak plaszczyzny YUV");
                QCOMPARE(af.width, bf.width); QCOMPARE(af.height, bf.height);
                QCOMPARE(af.crop_left, bf.crop_left); QCOMPARE(af.crop_top, bf.crop_top);
                QCOMPARE(af.crop_right, bf.crop_right); QCOMPARE(af.crop_bottom, bf.crop_bottom);
                const int width = af.width - int(af.crop_left + af.crop_right);
                const int height = af.height - int(af.crop_top + af.crop_bottom);
                QVERIFY(width > 0 && height > 0);
                for (int plane = 0; plane < 3; ++plane) {
                    const int sub = plane ? 2 : 1;
                    for (int yy = 0; yy < (height + sub - 1) / sub; ++yy)
                        for (int xx = 0; xx < (width + sub - 1) / sub; ++xx) {
                            const int sx = xx + int(af.crop_left) / sub;
                            const int sy = yy + int(af.crop_top) / sub;
                            const int av = yuvSample(af, plane, sx, sy);
                            const int bv = yuvSample(bf, plane, sx, sy);
                            const int d = std::abs(av - bv);
                            int& maximum = plane == 0 ? maxY : (plane == 1 ? maxU : maxV);
                            maximum = std::max(maximum, d);
                            differs |= d != 0;
                            if (d && !reported) {
                                reported = true;
                                qInfo("Pierwsza roznica YUV skok=%d czas=%lld PTS=%lld plaszczyzna=%d x=%d y=%d HW=%d CPU=%d", i, (long long)time, (long long)*a.frame->presentationUs, plane, sx, sy, av, bv);
                            }
                        }
                }
                if (differs) ++differingFrames;
            }
            for (int py = 4; py < 180; py += 8) for (int px = 4; px < 320; px += 8)
                for (int c = 0; c < 3; ++c) {
                    const int pos = py * x.stride + px * 4 + c;
                    const int d = std::abs(int(x.pixels[pos]) - int(y.pixels[pos]));
                    if (d && !rgbReported && codec.startsWith("hevc")) {
                        rgbReported = true;
                        qInfo("Pierwsza roznica RGB skok=%d czas=%lld PTS=%lld x=%d y=%d kanal=%d HW=%u CPU=%u", i, (long long)time, (long long)*a.frame->presentationUs, px, py, c, unsigned(x.pixels[pos]), unsigned(y.pixels[pos]));
                        qInfo("HW: %dx%d format=%d crop=%zu,%zu,%zu,%zu linesize=%d,%d,%d range=%d space=%d prim=%d trc=%d SAR=%d/%d", af.width,af.height,af.format,af.crop_left,af.crop_top,af.crop_right,af.crop_bottom,af.linesize[0],af.linesize[1],af.linesize[2],af.color_range,af.colorspace,af.color_primaries,af.color_trc,af.sample_aspect_ratio.num,af.sample_aspect_ratio.den);
                        qInfo("CPU: %dx%d format=%d crop=%zu,%zu,%zu,%zu linesize=%d,%d,%d range=%d space=%d prim=%d trc=%d SAR=%d/%d", bf.width,bf.height,bf.format,bf.crop_left,bf.crop_top,bf.crop_right,bf.crop_bottom,bf.linesize[0],bf.linesize[1],bf.linesize[2],bf.color_range,bf.colorspace,bf.color_primaries,bf.color_trc,bf.sample_aspect_ratio.num,bf.sample_aspect_ratio.den);
                        qInfo("Surowe x=%d y=%d Y HW/CPU=%d/%d UV HW=%d,%d CPU=%d,%d", px, py, yuvSample(af,0,px,py),yuvSample(bf,0,px,py),yuvSample(af,1,px/2,py/2),yuvSample(af,2,px/2,py/2),yuvSample(bf,1,px/2,py/2),yuvSample(bf,2,px/2,py/2));
                        const QString out = QStringLiteral(HW_OUTPUT_PATH) + "/diagnostic-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
                        QVERIFY(QDir().mkpath(out));
                        QImage ax(x.pixels.data(), x.width, x.height, x.stride, QImage::Format_ARGB32);
                        QImage bx(y.pixels.data(), y.width, y.height, y.stride, QImage::Format_ARGB32);
                        QVERIFY(ax.save(out + "/gpu.png")); QVERIFY(bx.save(out + "/cpu.png"));
                        qInfo("PNG: %s", qPrintable(out));
                    }
                    maxDiff = std::max(maxDiff, d); sumDiff += d; ++samples;
                }
        }
        if (codec.startsWith("hevc")) qInfo("Surowe plaszczyzny: rozne klatki=%d/120 max Y=%d U=%d V=%d", differingFrames, maxY, maxU, maxV);
        if (codec.startsWith("hevc")) {
            QCOMPARE(maxY, 0); QCOMPARE(maxU, 0); QCOMPARE(maxV, 0);
        }
        QCOMPARE(reader.readbackCount(), std::uint64_t(120));
        qInfo("%s LUID=%llx: 120 skokow PTS, probek=%lld max RGB=%d srednia=%.4f readback=%llu",
              qPrintable(codec), static_cast<unsigned long long>(*luid), static_cast<long long>(samples),
              maxDiff, double(sumDiff) / samples, static_cast<unsigned long long>(reader.readbackCount()));
        QVERIFY2(maxDiff <= 8, "Roznica probek RGB przekroczyla 8/255");

        auto held = seek(reader, 1000000, gpu::D3D11Output::Surface);
        QVERIFY2(held.status == media::VideoReadStatus::Frame && held.frame, held.error.c_str());
        auto surface = gpu::d3d11Surface(*held.frame);
        QVERIFY(surface.has_value());
        D3D11_TEXTURE2D_DESC desc{}; surface->texture->GetDesc(&desc);
        QVERIFY(surface->arraySlice < desc.ArraySize);
        const auto* texture = surface->texture; const auto slice = surface->arraySlice;
        auto before = transfer(*held.frame);
        QVERIFY(before.image);
        auto beforePixels = render::renderCpuFrame(before, 320, 180).pixels;
        for (int i = 0; i < 6; ++i) {
            auto other = seek(reader, 2000000 + i * 100000, gpu::D3D11Output::Surface);
            QVERIFY2(other.status == media::VideoReadStatus::Frame && other.frame, other.error.c_str());
            QVERIFY(gpu::d3d11Surface(*other.frame).has_value());
        }
        QCOMPARE(reader.readbackCount(), std::uint64_t(120));
        reader.close();
        auto retained = gpu::d3d11Surface(*held.frame);
        QVERIFY(retained.has_value());
        QVERIFY(retained->texture == texture); QCOMPARE(retained->arraySlice, slice);
        auto after = transfer(*held.frame); QVERIFY(after.image);
        QVERIFY(render::renderCpuFrame(after, 320, 180).pixels == beforePixels);
        qInfo("Powierzchnia zachowana po 6 odczytach i close: warstwa=%u, readback czytnika nadal 120", slice);

        {
            gpu::D3D11Reader limited;
            auto limitOpen = limited.open(path, {}, gpu::D3D11Options{*luid});
            QVERIFY2(bool(limitOpen), limitOpen.error.c_str());
            QVERIFY2(limited.backend() == gpu::DecodeBackend::D3D11VA, limited.fallbackReason().c_str());
            std::vector<media::VideoFrame> frames;
            for (int i = 0; i < 8; ++i) {
                auto r = seek(limited, 500000 + i * 200000, gpu::D3D11Output::Surface);
                QVERIFY2(r.status == media::VideoReadStatus::Frame && r.frame, r.error.c_str());
                QVERIFY(gpu::d3d11Surface(*r.frame).has_value());
                frames.push_back(std::move(*r.frame));
            }
            auto full = limited.seek(2500000, gpu::D3D11Output::Surface);
            QVERIFY(full.status == media::VideoReadStatus::NoData);
            QCOMPARE(limited.readbackCount(), std::uint64_t(0));
            frames.erase(frames.begin());
            auto resumed = seek(limited, 2500000, gpu::D3D11Output::Surface);
            QVERIFY2(resumed.status == media::VideoReadStatus::Frame && resumed.frame, resumed.error.c_str());
            QVERIFY(gpu::d3d11Surface(*resumed.frame).has_value());
            QCOMPARE(limited.readbackCount(), std::uint64_t(0));
            qInfo("Limit powierzchni: 8, dziewiata NoData, po zwolnieniu wznowienie; readback 0");
        }

        for (bool lossOnSeek : {true, false}) {
            gpu::D3D11Reader losing;
            media::VideoReader cpu;
            auto hwOpen = losing.open(path, {}, gpu::D3D11Options{*luid});
            QVERIFY2(bool(hwOpen), hwOpen.error.c_str());
            QVERIFY2(losing.backend() == gpu::DecodeBackend::D3D11VA, losing.fallbackReason().c_str());
            auto cpuOpen = cpu.open(path); QVERIFY2(bool(cpuOpen), cpuOpen.error.c_str());
            auto first = seek(losing, 1000000, gpu::D3D11Output::Surface);
            auto firstCpu = cpu.seek(1000000);
            QVERIFY2(first.status == media::VideoReadStatus::Frame && first.frame, first.error.c_str());
            QVERIFY(firstCpu.status == media::VideoReadStatus::Frame && firstCpu.frame);
            losing.simulateDeviceLoss();
            auto actual = lossOnSeek ? seek(losing, 2300000, gpu::D3D11Output::Readback)
                                     : losing.next(gpu::D3D11Output::Readback);
            auto expected = lossOnSeek ? cpu.seek(2300000) : cpu.next();
            QVERIFY2(actual.status == media::VideoReadStatus::Frame && actual.frame, actual.error.c_str());
            QVERIFY(expected.status == media::VideoReadStatus::Frame && expected.frame);
            QVERIFY(losing.backend() == gpu::DecodeBackend::Cpu);
            QVERIFY(!losing.fallbackReason().empty());
            QCOMPARE(actual.frame->presentationUs, expected.frame->presentationUs);
            QCOMPARE(actual.frame->pts, expected.frame->pts);
            QCOMPARE(actual.frame->presentationPts, expected.frame->presentationPts);
            QCOMPARE(actual.frame->timeBase.num, expected.frame->timeBase.num);
            QCOMPARE(actual.frame->timeBase.den, expected.frame->timeBase.den);
            QCOMPARE(actual.frame->presentationIndex, expected.frame->presentationIndex);
            for (int j = 0; j < 4; ++j) {
                actual = losing.next(gpu::D3D11Output::Readback); expected = cpu.next();
                QVERIFY2(actual.status == media::VideoReadStatus::Frame && actual.frame, actual.error.c_str());
                QVERIFY(expected.status == media::VideoReadStatus::Frame && expected.frame);
                QCOMPARE(actual.frame->presentationUs, expected.frame->presentationUs);
            QCOMPARE(actual.frame->pts, expected.frame->pts);
            QCOMPARE(actual.frame->presentationPts, expected.frame->presentationPts);
            QCOMPARE(actual.frame->timeBase.num, expected.frame->timeBase.num);
            QCOMPARE(actual.frame->timeBase.den, expected.frame->timeBase.den);
                QCOMPARE(actual.frame->presentationIndex, expected.frame->presentationIndex);
                QVERIFY(render::renderCpuFrame(*actual.frame, 320, 180).pixels ==
                        render::renderCpuFrame(*expected.frame, 320, 180).pixels);
            }
            QCOMPARE(losing.readbackCount(), std::uint64_t(0));
            qInfo("Utrata na %s: CPU ten sam PTS i cztery kolejne klatki", lossOnSeek ? "seek" : "next");
        }
    }
};
QTEST_APPLESS_MAIN(HwDecodeTest)
#include "tst_hw_decode.moc"
