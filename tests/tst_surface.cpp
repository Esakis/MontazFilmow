#include "gpu/VideoPass.h"
#include "gpu/VideoSurface.h"
#include "preview/PreviewItem.h"
#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <dxgi1_2.h>
#include <QUuid>
#include <QtTest>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
extern "C" {
#include <libavutil/pixfmt.h>
#include <libavutil/frame.h>
}
using namespace montaz;
using Microsoft::WRL::ComPtr;

namespace {
struct RtxDevice { ComPtr<ID3D11Device> device; std::uint64_t luid = 0; QString name; };
RtxDevice openRtx()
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
        if (desc.VendorId != 0x10de || !name.contains("RTX", Qt::CaseInsensitive)
            || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        RtxDevice result;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &result.device, nullptr, nullptr))) return {};
        result.luid = (std::uint64_t(std::uint32_t(desc.AdapterLuid.HighPart)) << 32) | desc.AdapterLuid.LowPart;
        result.name = name;
        return result;
    }
    return {};
}
}

class SurfaceTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(); }
    void conversion();
    void readbackResizeAndDevice();
    void windowPlayback();
    void unsupportedSurface();
};

void SurfaceTest::readbackResizeAndDevice()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1 dla testu RTX");
    auto first = openRtx();
    auto second = openRtx();
    QVERIFY(first.device && second.device);
    QCOMPARE(first.luid, second.luid);
    QVERIFY(first.device.Get() != second.device.Get());
    gpu::VideoSurfaceReadback readback;
    const auto run = [&](ID3D11Device *device, ID3D11Device *active, int width, int height, int seed) {
        std::vector<std::uint8_t> pixels(std::size_t(width) * height * 4);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto i = std::size_t(y * width + x) * 4;
                pixels[i] = std::uint8_t((x + seed) % 256);
                pixels[i + 1] = std::uint8_t((y + 3 * seed) % 256);
                pixels[i + 2] = std::uint8_t((x + y + 7 * seed) % 256);
                pixels[i + 3] = 255;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(width); desc.Height = UINT(height); desc.MipLevels = 1; desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = pixels.data(); data.SysMemPitch = UINT(width * 4);
        ComPtr<ID3D11Texture2D> texture;
        QVERIFY(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
        gpu::VideoSurface surface;
        surface.texture = std::shared_ptr<ID3D11Texture2D>(texture.Detach(), [](ID3D11Texture2D *p) { p->Release(); });
        surface.size = QSize(width, height);
        const auto image = readback.read(surface, active);
        QCOMPARE(image.size(), surface.size);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto i = std::size_t(y * width + x) * 4;
                const auto c = image.pixelColor(x, y);
                QVERIFY(c.blue() == pixels[i] && c.green() == pixels[i + 1] && c.red() == pixels[i + 2]);
            }
        qInfo() << "R23 staging" << width << height << "seed" << seed << "activeDeviceMatches" << (device == active);
    };
    run(first.device.Get(), first.device.Get(), 320, 180, 90);
    run(first.device.Get(), first.device.Get(), 320, 180, 40);
    run(first.device.Get(), first.device.Get(), 640, 360, 20);
    run(first.device.Get(), first.device.Get(), 320, 180, 5);
    run(second.device.Get(), first.device.Get(), 320, 180, 1);
    run(first.device.Get(), first.device.Get(), 640, 360, 0);
    if (QTest::currentTestFailed()) return;
    readback.reset();
    run(first.device.Get(), first.device.Get(), 320, 180, 99);
}

void SurfaceTest::conversion()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1, aby sprawdzić rzeczywiste urządzenie D3D11");
    auto rtx = openRtx();
    QVERIFY2(rtx.device, "DXGI nie znalazlo RTX lub D3D11CreateDevice zawiodlo");
    qInfo() << "RTX DXGI" << rtx.name << "LUID" << Qt::hex << rtx.luid << Qt::dec;
    auto device = rtx.device;
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context); QVERIFY(context);
    constexpr int w = 64, h = 64;
    gpu::VideoPass pass(device.Get());
    int testReadbacks = 0;
    for (auto matrix : {AVCOL_SPC_BT709, AVCOL_SPC_SMPTE170M}) {
        for (auto range : {AVCOL_RANGE_MPEG, AVCOL_RANGE_JPEG}) {
            for (const auto& yuv : {std::array<int,3>{81,90,240}, {145,54,34}, {41,240,110}, {128,128,128}}) {
                std::vector<unsigned char> data(w*h*3/2, static_cast<unsigned char>(yuv[0]));
                for (int i = w*h; i < int(data.size()); i += 2) { data[i] = yuv[1]; data[i+1] = yuv[2]; }
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width=w; desc.Height=h; desc.MipLevels=1; desc.ArraySize=1; desc.Format=DXGI_FORMAT_NV12;
                desc.SampleDesc.Count=1; desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA init{}; init.pSysMem=data.data(); init.SysMemPitch=w;
                ComPtr<ID3D11Texture2D> input;
                QVERIFY(SUCCEEDED(device->CreateTexture2D(&desc, &init, &input)));
                gpu::D3D11Surface surface{}; surface.texture=input.Get();
                AVFrame* frame = av_frame_alloc(); QVERIFY(frame);
                frame->width=w; frame->height=h;
                surface.frame=std::shared_ptr<const AVFrame>(frame, [](const AVFrame* f) {
                    AVFrame* owned=const_cast<AVFrame*>(f); av_frame_free(&owned);
                });
                QString error;
                auto output=pass.convert(surface, QSize(w,h), render::containGeometry(w,h,1,1,0,w,h), matrix, range, error);
                QVERIFY2(output.texture != nullptr, qPrintable(error));
                D3D11_TEXTURE2D_DESC outDesc{}; output.texture->GetDesc(&outDesc);
                QCOMPARE(outDesc.Format, DXGI_FORMAT_B8G8R8A8_UNORM);
                outDesc.Usage=D3D11_USAGE_STAGING; outDesc.BindFlags=0; outDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ; outDesc.MiscFlags=0;
                ComPtr<ID3D11Texture2D> staging;
                QVERIFY(SUCCEEDED(device->CreateTexture2D(&outDesc, nullptr, &staging)));
                context->CopyResource(staging.Get(), output.texture.get());
                D3D11_MAPPED_SUBRESOURCE mapped{};
                QVERIFY(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
                const auto* pixel=static_cast<const unsigned char*>(mapped.pData) + (h/2)*mapped.RowPitch + (w/2)*4;
                const double yy=range==AVCOL_RANGE_MPEG ? (yuv[0]-16)*255.0/219 : yuv[0];
                const double cb=(yuv[1]-128)*(range==AVCOL_RANGE_MPEG ? 255.0/224 : 1.0);
                const double cr=(yuv[2]-128)*(range==AVCOL_RANGE_MPEG ? 255.0/224 : 1.0);
                const double kr=matrix==AVCOL_SPC_BT709 ? 0.2126 : 0.299;
                const double kb=matrix==AVCOL_SPC_BT709 ? 0.0722 : 0.114;
                const auto clip=[](double v) { return std::clamp(int(std::lround(v)),0,255); };
                const int expected[] = {clip(yy+2*(1-kb)*cb), clip(yy-2*kb*(1-kb)/(1-kr-kb)*cb-2*kr*(1-kr)/(1-kr-kb)*cr), clip(yy+2*(1-kr)*cr)};
                const int actual[] = {pixel[0], pixel[1], pixel[2]};
                const int alpha = pixel[3];
                context->Unmap(staging.Get(),0); ++testReadbacks;
                QCOMPARE(alpha, 255);
                for (int c=0;c<3;++c) QVERIFY2(std::abs(actual[c]-expected[c]) <= 3,
                    qPrintable(QString("matrix=%1 range=%2 channel=%3 got=%4 expected=%5").arg(int(matrix)).arg(int(range)).arg(c).arg(actual[c]).arg(expected[c])));
            }
        }
    }
    qInfo() << "Niezależne odczyty testu GPU do RAM:" << testReadbacks;
    QCOMPARE(testReadbacks,16);
}

void SurfaceTest::windowPlayback()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1 dla odbioru GPU");
    const QString dir=QDir(QString::fromUtf8(SURFACE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path=QDir(dir).filePath("red.mp4");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=red:size=320x180:rate=30:duration=30,drawbox=x=0:y=0:w=iw:h=ih:color=blue:t=fill:enable='between(mod(t,6),2,4)'","-an","-c:v","libx264","-pix_fmt","yuv420p","-color_primaries","bt709","-color_trc","bt709","-colorspace","bt709",path});
    QVERIFY(ffmpeg.waitForStarted(30000)); QVERIFY(ffmpeg.waitForFinished(180000));
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode()==0, ffmpeg.readAllStandardError().constData());
    int testWindowReadbacks = 0;
    for (int cycle=0;cycle<3;++cycle) {
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(),1);
        auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
        window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,10000));
        auto* controller=window->findChild<app::EditorController*>();
        auto* preview=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem"));
        QVERIFY(controller); QVERIFY(preview);
        controller->importUrls({QUrl::fromLocalFile(path)});
        QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(),30000);
        QCOMPARE(controller->sourceModel()->rowCount(),1);
        const auto id=controller->sourceModel()->data(controller->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();
        QVERIFY(controller->appendSource(id));
        QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().device.decoder != gpu::Support::Unchecked,60000);
        QVERIFY2(preview->gpuDiagnostics().hardwareEligible, qPrintable(preview->gpuDiagnostics().reason));
        const auto info = preview->gpuDiagnostics().device;
        const auto rtx = openRtx(); QVERIFY(rtx.device);
        QCOMPARE(window->rendererInterface()->graphicsApi(), QSGRendererInterface::Direct3D11);
        QVERIFY(info.renderer.adapter.has_value()); QVERIFY(info.decoderAdapter.has_value());
        QCOMPARE(info.renderer.adapter->luid, quint64(rtx.luid));
        QCOMPARE(info.decoderAdapter->luid, quint64(rtx.luid));
        qInfo() << "Qt D3D11 RTX" << rtx.name << "LUID" << Qt::hex << rtx.luid << Qt::dec;
        QVERIFY(controller->play());
        QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces >= 5,30000);
        QCOMPARE(preview->surfaceCounters().fullReadbacks, std::uint64_t(0));
        auto checkImage=[&](const QString& name, int expected = 0) {
            const QImage shot=window->grabWindow();
            if (shot.isNull()) return false;
            ++testWindowReadbacks;
            if (!shot.save(QDir(dir).filePath(name))) return false;
            const QPointF p=preview->mapToScene(QPointF(preview->width()/2,preview->height()/2));
            const qreal sx=double(shot.width())/window->width(), sy=double(shot.height())/window->height();
            const QPoint px(qRound(p.x()*sx),qRound(p.y()*sy));
            if (!shot.rect().contains(px)) return false;
            const QColor c=shot.pixelColor(px);
            qInfo() << name << c << "presented" << preview->surfaceCounters().presentedSurfaces;
            if (c.alpha() != 255) return false;
            const bool red = c.red()>170 && c.green()<70 && c.blue()<70;
            const bool blue = c.blue()>170 && c.green()<70 && c.red()<70;
            return expected == 1 ? red : expected == 2 ? blue : red || blue;
        };
        QVERIFY(checkImage(QString("cycle%1-red.png").arg(cycle), 1));
        const auto redCount = preview->surfaceCounters().presentedSurfaces;
        QElapsedTimer clock; clock.start();
        for (int sample = 0; sample < 8; ++sample) {
            QTest::qWait(250);
            qInfo() << "Pomiar bez zrzutow ms" << clock.elapsed() << "pozycja" << controller->frameTimeUs()
                    << "czas prezentacji" << preview->frameTimeUs() << "powierzchnie" << preview->surfaceCounters().presentedSurfaces
                    << "readback" << preview->surfaceCounters().fullReadbacks << "GPU" << preview->gpuDiagnostics().reason;
        }
        QTRY_VERIFY_WITH_TIMEOUT(preview->frameTimeUs() >= 2300000,15000);
        QVERIFY(checkImage(QString("cycle%1-blue.png").arg(cycle), 2));
        QVERIFY(preview->surfaceCounters().presentedSurfaces > redCount);
        qInfo() << "Widoczne rozne klatki czerwony/niebieski; zrzuty Qt sa odczytami testu, pelne odczyty dekodera" << preview->surfaceCounters().fullReadbacks;
        window->resize(1300,800); QTest::qWait(500);
        QVERIFY(checkImage(QString("cycle%1-resized.png").arg(cycle)));
        window->showMinimized(); QTest::qWait(500); window->showNormal();
        QVERIFY(QTest::qWaitForWindowExposed(window,10000));
        const auto before=preview->surfaceCounters().presentedSurfaces;
        QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces > before,15000);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading()
                                 && controller->frameGeneration() == controller->requestGeneration(), 30000);
        QSignalSpy restoredSwap(window, &QQuickWindow::frameSwapped);
        window->update();
        QTRY_VERIFY_WITH_TIMEOUT(!restoredSwap.isEmpty(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading()
                                 && controller->frameGeneration() == controller->requestGeneration(), 30000);
        qInfo() << "Restore settled" << "playing" << controller->playing()
                << "position" << controller->frameTimeUs()
                << "surfaces before" << before << "after" << preview->surfaceCounters().presentedSurfaces
                << "readbacks" << preview->surfaceCounters().fullReadbacks;
        QVERIFY(checkImage(QString("cycle%1-restored.png").arg(cycle)));
        QCOMPARE(preview->surfaceCounters().fullReadbacks, std::uint64_t(0));
        controller->pause();
        QVERIFY(controller->openSource(id));
        controller->showSource();
        QCOMPARE(controller->previewMode(), app::EditorController::Source);
        QVERIFY(controller->requestSourceFrame(0));
        QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), app::EditorController::Source, 5000);
        const auto filmCount = preview->surfaceCounters().presentedSurfaces;
        QVERIFY(controller->play());
        QTRY_VERIFY_WITH_TIMEOUT(preview->surfaceCounters().presentedSurfaces >= filmCount + 5 && controller->previewMode() == app::EditorController::Source,30000);
        QCOMPARE(controller->previewMode(), app::EditorController::Source);
        QVERIFY(checkImage(QString("cycle%1-source.png").arg(cycle)));
        QCOMPARE(controller->previewMode(), app::EditorController::Source);
        QCOMPARE(preview->surfaceCounters().fullReadbacks, std::uint64_t(0));
        qInfo() << "Zrodlo: wyswietlone powierzchnie" << preview->surfaceCounters().presentedSurfaces - filmCount << "pelne readbacki" << preview->surfaceCounters().fullReadbacks;
        preview->setForceCpu(true);
        const auto cpuStartTime = preview->frameTimeUs();
        QTRY_VERIFY_WITH_TIMEOUT(preview->frameTimeUs() > cpuStartTime + 200000,15000);
        const auto cpuStartCount = preview->surfaceCounters().presentedSurfaces;
        const auto cpuStartReadbacks = preview->surfaceCounters().fullReadbacks;
        const auto cpuImage = preview->image();
        QVERIFY(!cpuImage.isNull());
        QCOMPARE(preview->surfaceCounters().presentedSurfaces, cpuStartCount);
        QCOMPARE(preview->surfaceCounters().fullReadbacks, cpuStartReadbacks);
        QTest::qWait(250);
        QCOMPARE(preview->surfaceCounters().presentedSurfaces, cpuStartCount);
        QCOMPARE(preview->surfaceCounters().fullReadbacks, cpuStartReadbacks);
        QVERIFY(checkImage(QString("cycle%1-cpu.png").arg(cycle)));
        controller->pause();
    }
    qInfo() << "Odczyty obrazu okna przez test (grabWindow):" << testWindowReadbacks;
}

void SurfaceTest::unsupportedSurface()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1 dla odbioru GPU");
    const QString dir=QDir(QString::fromUtf8(SURFACE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    const QString path=QDir(dir).filePath("hevc10.mp4");
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=red:size=320x180:rate=30:duration=5","-an","-c:v","libx265","-threads","2","-pix_fmt","yuv420p10le",path});
    QVERIFY(ffmpeg.waitForStarted(30000)); QVERIFY(ffmpeg.waitForFinished(180000));
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode()==0, ffmpeg.readAllStandardError().constData());
    auto rtx = openRtx(); QVERIFY2(rtx.device, "Brak RTX DXGI");
    gpu::D3D11Reader reader;
    auto opened = reader.open(std::filesystem::path(path.toStdWString()), {}, gpu::D3D11Options{rtx.luid, rtx.device.Get()});
    QVERIFY2(bool(opened), opened.error.c_str());
    QVERIFY2(reader.backend() == gpu::DecodeBackend::D3D11VA, reader.fallbackReason().c_str());
    QVERIFY(reader.adapterLuid() == std::optional<std::uint64_t>(rtx.luid));
    media::VideoReadResult decoded;
    for (int i = 0; i < 1000; ++i) {
        decoded = reader.seek(1000000, gpu::D3D11Output::Surface);
        if (decoded.status != media::VideoReadStatus::NoData) break;
    }
    QVERIFY2(decoded.status == media::VideoReadStatus::Frame && decoded.frame, decoded.error.c_str());
    auto surface = gpu::d3d11Surface(*decoded.frame); QVERIFY(surface.has_value());
    D3D11_TEXTURE2D_DESC desc{}; surface->texture->GetDesc(&desc);
    QCOMPARE(desc.Format, DXGI_FORMAT_P010);
    QCOMPARE(reader.readbackCount(), std::uint64_t(0));
    gpu::VideoPass pass(rtx.device.Get()); QString error;
    auto unsupported = pass.convert(*surface, QSize(320,180), render::containGeometry(320,180,1,1,0,320,180), AVCOL_SPC_BT709, AVCOL_RANGE_MPEG, error);
    QVERIFY2(!unsupported.texture, "VideoPass nie powinien akceptowac P010");
    QVERIFY2(!error.isEmpty(), "Brak przyczyny odmowy P010");
    qInfo() << "Rzeczywista powierzchnia P010 RTX LUID" << Qt::hex << rtx.luid << Qt::dec << "VideoPass:" << error << "readback czytnika" << reader.readbackCount();
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1);
    auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,10000));
    QCOMPARE(window->rendererInterface()->graphicsApi(), QSGRendererInterface::Direct3D11);
    auto* controller=window->findChild<app::EditorController*>();
    auto* preview=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem"));
    QVERIFY(controller); QVERIFY(preview);
    controller->importUrls({QUrl::fromLocalFile(path)});
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(),30000);
    QCOMPARE(controller->sourceModel()->rowCount(),1);
    const auto id=controller->sourceModel()->data(controller->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();
    QVERIFY(controller->appendSource(id));
    QVERIFY(controller->requestPreview(1000000));
    QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().device.decoder != gpu::Support::Unchecked,60000);
    const auto windowInfo = preview->gpuDiagnostics().device;
    QVERIFY(windowInfo.renderer.adapter.has_value());
    QCOMPARE(windowInfo.renderer.adapter->luid, quint64(rtx.luid));
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(preview->gpuDiagnostics().reason.contains(QStringLiteral("NV12")),30000);
    qInfo() << "Powrot CPU po odrzuceniu powierzchni:" << preview->gpuDiagnostics().reason;
    QTRY_VERIFY_WITH_TIMEOUT(!preview->image().isNull(),30000);
    const auto first=controller->frameTimeUs();
    QTRY_VERIFY_WITH_TIMEOUT(controller->frameTimeUs()>first,15000);
    QCOMPARE(preview->surfaceCounters().presentedSurfaces,std::uint64_t(0));
    const auto shot=window->grabWindow(); QVERIFY(!shot.isNull());
    qInfo() << "Odczyty obrazu okna przez test (grabWindow): 1; readback czytnika P010:" << reader.readbackCount();
    QVERIFY(shot.save(QDir(dir).filePath("hevc10-cpu.png")));
    const auto p=preview->mapToScene(QPointF(preview->width()/2,preview->height()/2));
    const QPoint px(qRound(p.x()*shot.width()/window->width()),qRound(p.y()*shot.height()/window->height()));
    QVERIFY(shot.rect().contains(px));
    const QColor c=shot.pixelColor(px);
    QCOMPARE(c.alpha(), 255);
    QVERIFY(c.red()>170 && c.green()<70 && c.blue()<70);
    controller->pause();
}

QTEST_MAIN(SurfaceTest)
#include "tst_surface.moc"
