#include "core/Cue.h"
#include "core/Evaluate.h"
#include "gpu/CompositePass.h"
#include "render/CaptionRaster.h"
#include "render/CpuFrame.h"

#include <QElapsedTimer>
#include <QDir>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QUuid>
#include "preview/PreviewItem.h"
#include <QtTest>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using namespace montaz;
using Microsoft::WRL::ComPtr;

namespace {
ComPtr<ID3D11Device> rtxDevice()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) return {};
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return {};
        if (desc.VendorId != 0x10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            || !QString::fromWCharArray(desc.Description).contains("RTX", Qt::CaseInsensitive)) continue;
        ComPtr<ID3D11Device> device;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &device, nullptr, nullptr))) return {};
        qInfo() << "RTX" << QString::fromWCharArray(desc.Description)
                << "LUID" << Qt::hex << desc.AdapterLuid.HighPart << desc.AdapterLuid.LowPart << Qt::dec;
        return device;
    }
    return {};
}
}

class GpuImageTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(); }
    void rgbAndCaptions();
    void geometryAndCache();
    void windowComposite();
};

void GpuImageTest::rgbAndCaptions()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    const auto device = rtxDevice();
    QVERIFY2(device, "Nie znaleziono urządzenia RTX D3D11");
    core::Project project;
    project.profile.width = 320; project.profile.height = 180;
    core::CaptionStyle style;
    style.fontFamily = "Segoe UI"; style.sizeRelative = .12;
    style.color = 0xffffe000; style.outlineColor = 0xff1020ff; style.outlineRelative = .008;
    auto added = core::addCue(project, 1000000, "Test litery", 2000000, style);
    QVERIFY(added.project); project = *added.project;
    added = core::addCue(project, 4000000, "koniec", 1000000, style);
    QVERIFY(added.project); project = *added.project;
    core::ProjectEvaluator evaluator(project);
    render::CpuFrame input;
    input.width = 320; input.height = 180; input.stride = input.width * 4;
    input.pixels.resize(input.stride * input.height);
    for (int y = 0; y < input.height; ++y) for (int x = 0; x < input.width; ++x) {
        auto* p = input.pixels.data() + y * input.stride + x * 4;
        p[0] = x < 160 ? 31 : 173; p[1] = y < 90 ? 81 : 211;
        p[2] = x < 160 ? 219 : 59; p[3] = 255;
    }
    AVFrame* frame = av_frame_alloc(); QVERIFY(frame);
    frame->format = AV_PIX_FMT_BGRA; frame->width = input.width; frame->height = input.height;
    frame->data[0] = input.pixels.data(); frame->linesize[0] = input.stride;
    gpu::CompositePass pass(device.Get());
    QElapsedTimer timer; timer.start();
    std::uint64_t renders = 0;
    for (int n : {29, 30, 31, 89, 90, 91, 119, 120, 149}) {
        auto plan = evaluator.evaluateFrame(n); QVERIFY(plan);
        QCOMPARE(plan->captions.size(), std::size_t((n >= 30 && n < 90) || (n >= 120 && n < 150) ? 1 : 0));
        core::PlannedVideo video{.clip={.rate=core::Rate(1,1)}};
        video.geometry = {input.width, input.height, 0};
        plan->video = video;
        for (int effect = 0; effect < 7; ++effect) {
            auto& e = plan->video->effects; e = {};
            if (effect == 1) e.brightness = .15;
            if (effect == 2) e.contrast = 1.5;
            if (effect == 3) e.grayscaleIntensity = 1.;
            if (effect == 4) { e.grayscaleIntensity = .6; e.contrast = 1.3; e.brightness = -.1; }
            if (effect == 5) { e.grayscaleIntensity = 1.; e.contrast = 2.; e.brightness = .4; e.bypass = true; }
            if (effect == 6) { e.grayscale = true; }
            const auto cpu = render::renderCpuFrame(*plan, frame);
            QString error;
            const auto surface = pass.renderRgb(*plan, input, 1, 1, error);
            QVERIFY2(surface.texture, qPrintable(error));
            ++renders;
            const QImage gpu = pass.readback(surface).convertToFormat(QImage::Format_ARGB32);
            QVERIFY(!gpu.isNull()); QCOMPARE(gpu.size(), QSize(cpu.width, cpu.height));
            int maxDifference = 0;
            for (int y = 0; y < cpu.height; ++y) for (int x = 0; x < cpu.width; ++x) {
                const auto* expected = cpu.pixels.data() + y * cpu.stride + x * 4;
                const QColor actual = gpu.pixelColor(x, y);
                maxDifference = std::max({maxDifference, std::abs(actual.blue() - int(expected[0])),
                    std::abs(actual.green() - int(expected[1])), std::abs(actual.red() - int(expected[2]))});
                QCOMPARE(actual.alpha(), 255);
            }
            QVERIFY2(maxDifference <= 2, qPrintable(QString("klatka %1 efekt %2 max RGB %3").arg(n).arg(effect).arg(maxDifference)));
        }
    }
    const auto counters = pass.counters();
    qInfo() << "klatki" << renders << "upload RGB" << counters.rgbUploads
            << "upload napisów" << counters.captionUploads << "bajty" << counters.captionUploadBytes
            << "pełne odczyty" << counters.fullReadbacks << "czas zgłoszeń ns" << counters.submissionTime.count()
            << "czas całkowity ms" << timer.elapsed();
    QCOMPARE(counters.submittedFrames, renders);
    QCOMPARE(counters.fullReadbacks, renders);
    av_frame_free(&frame);
}


void GpuImageTest::geometryAndCache()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    const auto device = rtxDevice(); QVERIFY(device);
    core::Project project; project.profile.width=320; project.profile.height=180;
    auto added=core::addCue(project,1000000,"Litery GPU",2000000); QVERIFY(added.project); project=*added.project;
    core::ProjectEvaluator evaluator(project);
    render::CpuFrame input; input.width=160; input.height=90; input.stride=640; input.pixels.resize(640*90);
    for (int y=0;y<90;++y) for (int x=0;x<160;++x) {
        auto* p=input.pixels.data()+y*input.stride+x*4;
        p[0]=x<80?30:190; p[1]=y<45?70:210; p[2]=x<80?220:50; p[3]=255;
    }
    AVFrame* frame=av_frame_alloc(); QVERIFY(frame); frame->format=AV_PIX_FMT_BGRA; frame->width=160; frame->height=90;
    frame->data[0]=input.pixels.data(); frame->linesize[0]=input.stride;
    gpu::CompositePass pass(device.Get());
    int samples=0, maximum=0;
    for (auto fit : {core::Fit::Contain,core::Fit::Cover}) for (int rotation : {0,90,180,270}) {
        auto plan=evaluator.evaluateFrame(0); QVERIFY(plan); plan->profile.fit=fit;
        core::PlannedVideo video{.clip={.rate=core::Rate(1,1)}}; video.geometry={160,90,rotation}; plan->video=video;
        const auto cpu=render::renderCpuFrame(*plan,frame); QString error;
        const auto surface=pass.renderRgb(*plan,input,1,1,error); QVERIFY2(surface.texture,qPrintable(error));
        const auto actual=pass.readback(surface); QVERIFY(!actual.isNull());
        for (int y=8;y<180;y+=16) for (int x=8;x<320;x+=16) {
            // Avoid interpolation edges: only compare pixels in locally flat CPU regions.
            const auto* ref=cpu.pixels.data()+y*cpu.stride+x*4;
            bool flat=true;
            for(int dy=-2;dy<=2;++dy) for(int dx=-2;dx<=2;++dx) {
                const auto* q=cpu.pixels.data()+(y+dy)*cpu.stride+(x+dx)*4;
                for(int c=0;c<3;++c) flat &= q[c]==ref[c];
            }
            if (!flat) continue;
            QColor c=actual.pixelColor(x,y);
            const int d=std::max({std::abs(c.blue()-int(ref[0])),std::abs(c.green()-int(ref[1])),std::abs(c.red()-int(ref[2]))});
            maximum=std::max(maximum,d); ++samples; QCOMPARE(c.alpha(),255);
        }
    }
    qInfo() << "Geometria: contain/cover i obroty 0/90/180/270, plaskie probki" << samples << "max RGB" << maximum;
    QVERIFY(samples>100); QVERIFY(maximum<=2);
    auto caption=evaluator.evaluateFrame(30); QVERIFY(caption); core::PlannedVideo v{.clip={.rate=core::Rate(1,1)}}; v.geometry={160,90,0}; caption->video=v;
    QString error; auto before=pass.counters();
    for(int i=0;i<5;++i) { auto out=pass.renderRgb(*caption,input,1,1,error); QVERIFY2(out.texture,qPrintable(error)); }
    auto repeated=pass.counters(); QCOMPARE(repeated.captionUploads-before.captionUploads,std::uint64_t(1));
    caption->captions[0].text="Zmieniony tekst";
    auto changed=pass.renderRgb(*caption,input,1,1,error); QVERIFY2(changed.texture,qPrintable(error));
    auto after=pass.counters(); QCOMPARE(after.captionUploads-repeated.captionUploads,std::uint64_t(1));
    auto same=pass.renderRgb(*caption,input,1,1,error); QVERIFY2(same.texture,qPrintable(error));
    QCOMPARE(pass.counters().captionUploads,after.captionUploads);
    QCOMPARE(pass.counters().fullReadbacks,before.fullReadbacks);
    qInfo() << "Napis: 5 tych samych klatek 1 upload, zmiana tekstu 1 upload, powtorzenie 0; bajty" << after.captionUploadBytes-before.captionUploadBytes;
    av_frame_free(&frame);
}

void GpuImageTest::windowComposite()
{
    if (qgetenv("MONTAZ_TEST_RTX") != "1") QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    const QString dir=QDir(QStringLiteral(GPU_IMAGE_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString path=QDir(dir).filePath("red.mp4"); QProcess ffmpeg;
    ffmpeg.start(QStringLiteral(FFMPEG_PATH), {"-v","error","-nostdin","-n","-f","lavfi","-i","color=c=red:size=320x180:rate=30:duration=12","-an","-c:v","libx264","-pix_fmt","yuv420p",path});
    QVERIFY(ffmpeg.waitForStarted(30000)); QVERIFY(ffmpeg.waitForFinished(180000));
    QVERIFY2(ffmpeg.exitStatus()==QProcess::NormalExit && ffmpeg.exitCode()==0,ffmpeg.readAllStandardError().constData());
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(window,10000));
    QCOMPARE(window->rendererInterface()->graphicsApi(),QSGRendererInterface::Direct3D11);
    auto* c=window->findChild<app::EditorController*>(); auto* view=window->findChild<preview::PreviewItem*>(QStringLiteral("previewItem")); QVERIFY(c && view);
    c->importUrls({QUrl::fromLocalFile(path)}); QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000); QCOMPARE(c->sourceModel()->rowCount(),1);
    const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(c->appendSource(id));
    QString clip; for(const auto& item:c->project().clips) if(item.track==core::TrackKind::Video) clip=QString::fromStdString(item.id);
    QVERIFY(!clip.isEmpty()); QVERIFY(c->setClipColorEffects(clip,1.,1.,0.)); QVERIFY(c->addCue("GPU TEST", "0", "10"));
    QVERIFY(!c->selectedCueId().isEmpty());
    QVERIFY(c->setCueStyle(c->selectedCueId(), {{QStringLiteral("sizeRelative"), .15}}));
    QVERIFY(c->requestPreview(0)); QTRY_VERIFY_WITH_TIMEOUT(view->gpuDiagnostics().device.decoder!=gpu::Support::Unchecked,60000);
    const auto info=view->gpuDiagnostics().device;
    QVERIFY(info.renderer.adapter.has_value()); QVERIFY(info.decoderAdapter.has_value());
    QCOMPARE(info.renderer.adapter->vendorId,quint32(0x10de));
    QCOMPARE(info.renderer.adapter->luid,info.decoderAdapter->luid);
    QVERIFY(c->play()); QTRY_VERIFY_WITH_TIMEOUT(view->surfaceCounters().presentedSurfaces>=5,30000);
    QCOMPARE(view->surfaceCounters().fullReadbacks,std::uint64_t(0));
    QVERIFY(view->compositeCounters().captionUploads>0);
    const auto uploads=view->compositeCounters().captionUploads;
    const auto presented=view->surfaceCounters().presentedSurfaces;
    QTRY_VERIFY_WITH_TIMEOUT(view->surfaceCounters().presentedSurfaces>=presented+5,30000);
    QCOMPARE(view->compositeCounters().captionUploads,uploads);
    const auto shot=window->grabWindow(); QVERIFY(!shot.isNull()); QVERIFY(shot.save(QDir(dir).filePath("gpu-effects-caption.png")));
    const auto top=view->mapToScene(QPointF(0,0)); const double sx=double(shot.width())/window->width(), sy=double(shot.height())/window->height();
    const QRect region(qRound(top.x()*sx),qRound(top.y()*sy),qRound(view->width()*sx),qRound(view->height()*sy));
    const auto c0=shot.pixelColor(region.center().x(),region.top()+region.height()/4);
    QVERIFY2(std::abs(c0.red()-c0.green())<5 && std::abs(c0.green()-c0.blue())<5 && c0.red()>35 && c0.red()<140,qPrintable(c0.name()));
    int white=0; for(int y=region.top(); y<=region.bottom() && y<shot.height(); ++y) for(int x=region.left(); x<=region.right() && x<shot.width(); ++x) {
        if(x<0 || y<0) continue; const auto p=shot.pixelColor(x,y); if(p.red()>220 && p.green()>220 && p.blue()>220) ++white;
    }
    QVERIFY2(white>10,qPrintable(QString("Brak widocznych bialych pikseli napisu: %1").arg(white)));
    qInfo() << "GPU Film filtr + napis" << dir << "bialych pikseli" << white << "pelne odczyty" << view->surfaceCounters().fullReadbacks << "jeden grabWindow testu";
    c->pause();
}

QTEST_MAIN(GpuImageTest)
#include "tst_gpu_image.moc"
