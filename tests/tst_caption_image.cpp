#include "core/Cue.h"
#include "core/Append.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "storage/Srt.h"
#include <QDir>
#include <QFile>
#include <QUuid>
#include "core/Evaluate.h"
#include "render/CaptionRaster.h"
#include "render/CpuFrame.h"
#include "storage/ProjectJson.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QImage>
#include <algorithm>

using namespace montaz;

namespace {
QRect bounds(const QImage& image) {
    QRect rect;
    for (int y=0; y<image.height(); ++y)
        for (int x=0; x<image.width(); ++x)
            if (image.pixelColor(x,y).alpha()) rect |= QRect(x,y,1,1);
    return rect;
}
}

class CaptionImageTest : public QObject {
    Q_OBJECT
private slots:
    void frameBoundariesAndGap();
    void rasterStyleAndPersistence();
    void realMediaAndExports();
    void windowWorkflow();
};

void CaptionImageTest::frameBoundariesAndGap() {
    core::Project p; p.profile.width=320; p.profile.height=180;
    auto added=core::addCue(p,1000000,"Test",2000000); QVERIFY(added.project); p=*added.project;
    // Drugi napis wydłuża projekt: klatka 90 musi nadal istnieć.
    added=core::addCue(p,4000000,"koniec",1000000); QVERIFY(added.project); p=*added.project;
    core::ProjectEvaluator evaluator(p);
    for (int i=0; i<120; ++i) {
        const auto plan=evaluator.evaluateFrame(i); QVERIFY(plan);
        QCOMPARE(plan->captions.size(), std::size_t(i>=30 && i<90 ? 1 : 0));
        const auto image=render::renderCpuFrame(*plan, static_cast<const AVFrame*>(nullptr));
        QVERIFY(!image.pixels.empty());
        bool nonblack=false;
        for (std::size_t j=0; j+3<image.pixels.size(); j+=4)
            nonblack |= image.pixels[j] || image.pixels[j+1] || image.pixels[j+2];
        QCOMPARE(nonblack, i>=30 && i<90);
    }
}

void CaptionImageTest::rasterStyleAndPersistence() {
    core::Project p; p.profile.width=360; p.profile.height=640;
    core::CaptionStyle style; style.fontFamily="Montaz Missing Font 9C33";
    style.sizeRelative=0.07; style.color=0xffff2000; style.outlineColor=0xff00ff00;
    style.outlineRelative=0.006; style.positionX=0.5; style.positionY=0.5;
    auto added=core::addCue(p,1000000,"Jeden\nDwa",2000000,style); QVERIFY(added.project); p=*added.project;
    const auto overlay=render::rasterizeCaptions(QSize(360,640),p.cues);
    QVERIFY(!overlay.isNull()); QCOMPARE(overlay.size(),QSize(360,640));
    const auto rect=bounds(overlay); QVERIFY(!rect.isEmpty()); QVERIFY(rect.height()>30);
    auto fallback=p; fallback.cues[0].style.fontFamily="Segoe UI"; QCOMPARE(overlay,render::rasterizeCaptions(QSize(360,640),fallback.cues));
    auto single=p; single.cues[0].text="Jeden"; const auto oneLine=bounds(render::rasterizeCaptions(QSize(360,640),single.cues)); QVERIFY(rect.height()>oneLine.height()*1.5);
    int bands=0; bool inBand=false; for(int y=rect.top();y<=rect.bottom();++y){bool ink=false;for(int x=rect.left();x<=rect.right();++x)ink|=overlay.pixelColor(x,y).alpha()>0;if(ink && !inBand)++bands;inBand=ink;} QVERIFY(bands>=2);
    qInfo()<<"Portrait missing font fallback, two lines and colored outline:"<<rect<<"bands"<<bands;
    int red=0,green=0;
    for(int y=0;y<overlay.height();++y) for(int x=0;x<overlay.width();++x) {
        const QColor c=overlay.pixelColor(x,y);
        if(c.alpha()>200 && c.red()>200 && c.green()<100) ++red;
        if(c.alpha()>200 && c.green()>200 && c.red()<100) ++green;
    }
    QVERIFY(red>0); QVERIFY(green>0);
    auto moved=p; moved.cues[0].style.positionX=0.75;
    const auto shifted=bounds(render::rasterizeCaptions(QSize(360,640),moved.cues));
    QVERIFY(shifted.center().x()>rect.center().x()+40);
    auto smaller=p; smaller.cues[0].style.sizeRelative=0.035;
    const auto small=bounds(render::rasterizeCaptions(QSize(360,640),smaller.cues));
    QVERIFY(small.height()<rect.height());
    QString error; const auto json=storage::ProjectJson::encode(p,QStringLiteral("caption-test.montaz"),&error);
    QVERIFY2(error.isEmpty(),qPrintable(error)); const auto decoded=storage::ProjectJson::decode(json,QStringLiteral("caption-test.montaz"));
    QVERIFY2(decoded.project,qPrintable(decoded.error)); QVERIFY(decoded.project->cues==p.cues);
    app::EditorController editor; QVERIFY(editor.apply(p,&error)); QVERIFY(editor.apply(moved,&error));
    QVERIFY(editor.undo()); QVERIFY(editor.project()==p); QVERIFY(editor.redo()); QVERIFY(editor.project()==moved);
}
void CaptionImageTest::realMediaAndExports() {
    using namespace core; using namespace exporting;
    const QString dir=QDir(QString::fromUtf8(CAPTION_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const QString name=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"); const auto source=media::probe(std::filesystem::path(name.toStdWString())); QVERIFY2(bool(source),source.error.c_str());
    Project p; p.sources.push_back(source.source); const auto appended=appendSource(p,source.source.id); QVERIFY2(appended.project,appended.error.c_str()); p=*appended.project; p.profile.width=640; p.profile.height=360;
    CaptionStyle style; style.fontFamily="Segoe UI"; style.sizeRelative=.095; style.color=0xff00ffff; style.outlineColor=0xff000000; style.outlineRelative=.006; style.positionX=.5; style.positionY=.7;
    const auto cue=addCue(p,1000000,"Za\u017c\u00f3\u0142\u0107\nja\u017a\u0144",2000000,style); QVERIFY2(cue.project,cue.error.c_str()); p=*cue.project;
    ProjectEvaluator eval(p); app::EditorController editor; QString error; QVERIFY2(editor.apply(p,&error),qPrintable(error)); media::VideoReader input; QVERIFY(bool(input.open(std::filesystem::path(name.toStdWString()))));
    for(int n:{29,30,89,90}) { const auto frame=input.seekByIndex(n); QVERIFY(frame.frame); const auto plan=eval.evaluateFrame(n); QVERIFY(plan); QCOMPARE(plan->captions.size(),std::size_t(n>=30 && n<90));
        const auto cpu=render::renderCpuFrame(*plan,*frame.frame); QVERIFY(editor.requestPreview((std::int64_t(n)*1000000+29)/30));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision()==editor.documentRevision() && editor.frameGeneration()==editor.requestGeneration(),30000);
        const auto preview=editor.previewImage().convertToFormat(QImage::Format_ARGB32); QCOMPARE(preview.size(),QSize(640,360));
        QImage expected(cpu.pixels.data(),cpu.width,cpu.height,cpu.stride,QImage::Format_ARGB32); QCOMPARE(preview,expected);
        QVERIFY(preview.save(QDir(dir).filePath(QStringLiteral("preview-%1.png").arg(n)))); qInfo()<<"Exact preview/CPU pixel match, frame"<<n;
    }
    Project gaps=p; for(auto& clip:gaps.clips) clip.startUs+=1000000;
    auto gapCue=addCue(gaps,100000,"gap",800000,style); QVERIFY2(gapCue.project,gapCue.error.c_str()); gaps=*gapCue.project;
    auto afterCue=addCue(gaps,6100000,"after",800000,style); QVERIFY2(afterCue.project,afterCue.error.c_str()); gaps=*afterCue.project;
    app::EditorController gapEditor; QVERIFY2(gapEditor.apply(gaps,&error),qPrintable(error)); ProjectEvaluator gapEval(gaps);
    for(int n:{15,195}) {const auto plan=gapEval.evaluateFrame(n); QVERIFY(plan); QVERIFY(!plan->video); QCOMPARE(plan->captions.size(),std::size_t(1)); const auto cpu=render::renderCpuFrame(*plan,static_cast<const AVFrame*>(nullptr));
        QVERIFY(gapEditor.requestPreview((std::int64_t(n)*1000000+29)/30)); QTRY_VERIFY_WITH_TIMEOUT(!gapEditor.previewLoading() && gapEditor.frameRevision()==gapEditor.documentRevision() && gapEditor.frameGeneration()==gapEditor.requestGeneration(),30000);
        const auto preview=gapEditor.previewImage().convertToFormat(QImage::Format_ARGB32); QImage expected(cpu.pixels.data(),cpu.width,cpu.height,cpu.stride,QImage::Format_ARGB32); QCOMPARE(preview,expected);
        QVERIFY(std::any_of(cpu.pixels.begin(),cpu.pixels.end(),[](auto value){return value!=0 && value!=255;})); qInfo()<<"Caption on black in gap/after video, frame"<<n;
    }
    const auto verify=[&](const std::filesystem::path& file,const RenderResult& result){return verifyOutput(file,p.profile,result);};
    for(const auto mode:{CaptionMode::BurnIn,CaptionMode::SeparateSrt,CaptionMode::Omit}) {
        RenderSettings settings; settings.mode=RenderMode::Automatic; settings.captions=mode; settings.encoder.preference=EncoderPreference::Cpu;
        const QString label=mode==CaptionMode::BurnIn?"burn":mode==CaptionMode::SeparateSrt?"srt":"omit"; const QString output=QDir(dir).filePath(label+".mp4");
        const auto result=RenderJob(p,settings).run(std::filesystem::path(output.toStdWString()),verify); QCOMPARE(result.plan.video.canCopy(),mode!=CaptionMode::BurnIn);
        if(mode==CaptionMode::BurnIn) QVERIFY(result.videoEncoderCalls>0); else { QCOMPARE(result.videoEncoderCalls,std::uint64_t(0)); QVERIFY(result.videoCopiedPackets>0); }
        const QString sidecar=QDir(dir).filePath(label+".srt"); QCOMPARE(QFile::exists(sidecar),mode==CaptionMode::SeparateSrt);
        if(mode==CaptionMode::SeparateSrt) {QFile f(sidecar); QVERIFY(f.open(QIODevice::ReadOnly)); const auto parsed=storage::Srt::parse(f.readAll()); QVERIFY(parsed); QCOMPARE(parsed.cues.size(),std::size_t(1)); QCOMPARE(parsed.cues[0].startUs,TimeUs(1000000)); QCOMPARE(parsed.cues[0].endUs,TimeUs(3000000)); QCOMPARE(parsed.cues[0].text,cue.project->cues[0].text);}
        media::VideoReader outputReader,sourceReader; QVERIFY(bool(outputReader.open(std::filesystem::path(output.toStdWString())))); QVERIFY(bool(sourceReader.open(std::filesystem::path(name.toStdWString()))));
        int n=0, maxInvisibleChanges=0; qint64 maskPixels=0, matched=0; double colorError=0; for(;;) {const auto decoded=outputReader.next(), original=sourceReader.next(); if(original.status==media::VideoReadStatus::EndOfStream){QCOMPARE(decoded.status,media::VideoReadStatus::EndOfStream);break;} QVERIFY(decoded.frame && original.frame); const auto plan=eval.evaluateFrame(n); QVERIFY(plan);
            const auto base=render::renderCpuFrame(*plan,*original.frame,false), expected=render::renderCpuFrame(*plan,*original.frame,true), actual=render::renderCpuFrame(*decoded.frame,640,360);
            if(mode!=CaptionMode::BurnIn) QVERIFY(base.pixels==actual.pixels); else {
                int currentMask=0,currentMatched=0, falseMask=0; for(std::size_t i=0;i<base.pixels.size();i+=4) {int delta=0,dist=0,observed=0; for(int c=0;c<3;++c){delta+=std::abs(int(expected.pixels[i+c])-int(base.pixels[i+c])); dist+=std::abs(int(expected.pixels[i+c])-int(actual.pixels[i+c])); observed+=std::abs(int(actual.pixels[i+c])-int(base.pixels[i+c]));}
                    if(delta>90) {++currentMask; colorError+=dist; if(dist<120) ++currentMatched;} else if(observed>120) ++falseMask;}
                QVERIFY(falseMask<1000);
                if(n>=30 && n<90) {QVERIFY(currentMask>100); QVERIFY(currentMatched*100>=currentMask*85); maskPixels+=currentMask; matched+=currentMatched;}
                else { QCOMPARE(currentMask,0); maxInvisibleChanges=std::max(maxInvisibleChanges,falseMask); QCOMPARE(falseMask,0); }
            } ++n;
        } QCOMPARE(n,150); if(mode==CaptionMode::BurnIn) qInfo()<<"Burn frames 30-89; mask pixels"<<maskPixels<<"matched"<<matched<<"mean RGB error"<<(colorError/maskPixels)<<"max changed pixels outside caption"<<maxInvisibleChanges;
        qInfo().noquote()<<"Export mode"<<label<<"frames"<<n<<"copy"<<result.plan.video.canCopy()<<output;
    }
}
void CaptionImageTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(CAPTION_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml"))); QCOMPARE(engine.rootObjects().size(),1);
    auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w); w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* editor=w->findChild<app::EditorController*>(); auto* exporter=w->findChild<app::ExportController*>(QStringLiteral("exportController")); QVERIFY(editor && exporter);
    const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"); editor->importUrls({QUrl::fromLocalFile(source)}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(),30000); QCOMPARE(editor->sourceModel()->rowCount(),1);
    const auto id=editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(editor->appendSource(id));
    const auto added=core::addCue(editor->project(),1000000,"Za\u017c\u00f3\u0142\u0107\nja\u017a\u0144",2000000); QVERIFY2(added.project,added.error.c_str()); QString error; QVERIFY2(editor->apply(*added.project,&error),qPrintable(error));
    QVERIFY(editor->selectCue(QString::fromStdString(added.cueId)));
    std::function<QQuickItem*(QQuickItem*,const QString&)> find; find=[&](QQuickItem* root,const QString& name)->QQuickItem* {if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const char* n){return find(w->contentItem(),QString::fromLatin1(n));}; auto click=[&](QQuickItem* item){QVERIFY(item); QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());};
    QTRY_VERIFY_WITH_TIMEOUT(named("captionSize"),5000); const auto before=editor->project(); auto* field=named("captionSize"); field->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_9); QTest::keyClick(w,Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(editor->project()!=before,5000); const auto changed=editor->project(); QVERIFY(std::abs(changed.cues[0].style.sizeRelative-.09)<.00001);
    QVERIFY(editor->undo()); QVERIFY(editor->project()==before); QVERIFY(editor->redo()); QVERIFY(editor->project()==changed);
    QVERIFY(editor->requestPreview(1500000)); QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision()==editor->documentRevision() && editor->frameGeneration()==editor->requestGeneration(),30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("style.png")));
    auto* mode=named("exportCaptionModeSelector"); QVERIFY(mode); QCOMPARE(exporter->captionMode(),app::ExportController::BurnIn);
    click(mode); QTest::keyClick(w,Qt::Key_Down); QTest::keyClick(w,Qt::Key_Return); QTRY_COMPARE_WITH_TIMEOUT(exporter->captionMode(),app::ExportController::SeparateSrt,5000);
    auto* label=mode->property("contentItem").value<QObject*>(); QVERIFY(label); qInfo()<<"SRT mode label:"<<label->property("text")<<"truncated"<<label->property("truncated")<<"label width"<<label->property("width")<<"implicit width"<<label->property("implicitWidth")<<"selector width"<<mode->width(); QVERIFY(w->grabWindow().save(QDir(dir).filePath("mode-srt.png"))); QTRY_VERIFY_WITH_TIMEOUT(!label->property("truncated").toBool(),5000);
    auto* encoder=named("exportEncoderSelector"); QVERIFY(encoder); click(encoder); QTest::keyClick(w,Qt::Key_Down); QTest::keyClick(w,Qt::Key_Return); QTRY_COMPARE_WITH_TIMEOUT(exporter->encoderChoice(),app::ExportController::Nvidia,5000);
    auto* encoderLabel=encoder->property("contentItem").value<QObject*>(); QVERIFY(encoderLabel); QTRY_VERIFY_WITH_TIMEOUT(!encoderLabel->property("truncated").toBool(),5000); QTRY_VERIFY_WITH_TIMEOUT(!label->property("truncated").toBool(),5000);
    qInfo()<<"Concurrent labels:"<<encoderLabel->property("text")<<label->property("text"); QVERIFY(w->grabWindow().save(QDir(dir).filePath("nvidia-srt.png")));
    click(mode); QTest::keyClick(w,Qt::Key_Down); QTest::keyClick(w,Qt::Key_Return); QTRY_COMPARE_WITH_TIMEOUT(exporter->captionMode(),app::ExportController::Omit,5000); QTRY_VERIFY_WITH_TIMEOUT(!label->property("truncated").toBool(),5000);
    click(mode); QTest::keyClick(w,Qt::Key_Home); QTest::keyClick(w,Qt::Key_Return); QTRY_COMPARE_WITH_TIMEOUT(exporter->captionMode(),app::ExportController::BurnIn,5000); QTRY_VERIFY_WITH_TIMEOUT(!label->property("truncated").toBool(),5000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("modes.png"))); qInfo().noquote()<<"Caption style, undo/redo and all three export choices:"<<dir; w->close();
}
QTEST_MAIN(CaptionImageTest)
#include "tst_caption_image.moc"
