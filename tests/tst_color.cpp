#include "core/Append.h"
#include "core/Cue.h"
#include "core/Evaluate.h"
#include "core/Validate.h"
#include "export/ExportPlanner.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QUuid>
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/ColorOps.h"
#include "render/CpuFrame.h"
#include "storage/ProjectJson.h"
#include "app/EditorController.h"

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <algorithm>
#include <cmath>
#include <limits>

using namespace montaz;

class ColorTest : public QObject {
    Q_OBJECT
private slots:
    void formulaAndBounds();
    void validation();
    void mediaPersistenceAndPreview();
    void decodedExportAndBars();
    void windowWorkflow();
};

void ColorTest::formulaAndBounds()
{
    const render::Rgb inputs[] = {{0,0,0},{1,1,1},{1,0,0},{0,1,0},{0,0,1},{.12,.63,.94}};
    for (const auto input : inputs) for (double gray : {0., .35, 1.})
        for (double contrast : {0., .7, 1., 2.}) for (double brightness : {-1., -.2, 0., .3, 1.}) {
            core::VideoEffects e; e.grayscaleIntensity=gray; e.contrast=contrast; e.brightness=brightness;
            const double y=.2126*input.red+.7152*input.green+.0722*input.blue;
            const auto expected=[&](double c) { return std::clamp(((1-gray)*c+gray*y-.5)*contrast+.5+brightness,0.,1.); };
            const auto actual=render::applyColorEffects(input,e);
            QVERIFY(std::abs(actual.red-expected(input.red))<1e-12);
            QVERIFY(std::abs(actual.green-expected(input.green))<1e-12);
            QVERIFY(std::abs(actual.blue-expected(input.blue))<1e-12);
            e.bypass=true; const auto bypass=render::applyColorEffects(input,e);
            QCOMPARE(bypass.red,input.red); QCOMPARE(bypass.green,input.green); QCOMPARE(bypass.blue,input.blue);
        }
    core::VideoEffects legacy; legacy.grayscale=true;
    const auto result=render::applyColorEffects({1,0,0},legacy);
    QVERIFY(std::abs(result.red-.2126)<1e-12); QVERIFY(std::abs(result.green-.2126)<1e-12); QVERIFY(std::abs(result.blue-.2126)<1e-12);
    QVERIFY(legacy.hasActiveEffects()); legacy.bypass=true; QVERIFY(!legacy.hasActiveEffects());
    legacy=core::VideoEffects{}; QVERIFY(!legacy.hasActiveEffects());
}

void ColorTest::validation()
{
    core::VideoEffects e; QVERIFY(e.isValid());
    for (double value : {-0.001,1.001,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity()}) {
        e=core::VideoEffects{}; e.grayscaleIntensity=value; QVERIFY(!e.isValid());
    }
    for (double value : {-0.001,2.001,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity()}) {
        e=core::VideoEffects{}; e.contrast=value; QVERIFY(!e.isValid());
    }
    for (double value : {-1.001,1.001,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity()}) {
        e=core::VideoEffects{}; e.brightness=value; QVERIFY(!e.isValid());
    }
}

void ColorTest::mediaPersistenceAndPreview()
{
    using namespace core;
    const QString a=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");
    const QString b=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("B.mp4");
    const auto sa=media::probe(std::filesystem::path(a.toStdWString())); QVERIFY2(bool(sa),sa.error.c_str());
    const auto sb=media::probe(std::filesystem::path(b.toStdWString())); QVERIFY2(bool(sb),sb.error.c_str());
    Project p; p.sources={sa.source,sb.source};
    auto first=appendSource(p,sa.source.id); QVERIFY2(first.project,first.error.c_str()); p=*first.project;
    const auto baseline=exporting::ExportPlanner::plan(p,exporting::CaptionMode::Omit);
    QVERIFY(baseline.video.canCopy());
    auto second=appendSource(p,sb.source.id); QVERIFY2(second.project,second.error.c_str()); p=*second.project;
    auto video=std::find_if(p.clips.begin(),p.clips.end(),[&](const Clip& c){return c.id==first.videoClipId;}); QVERIFY(video!=p.clips.end());
    video->effects.grayscaleIntensity=1.;
    QVERIFY(!exporting::ExportPlanner::plan(*first.project,exporting::CaptionMode::Omit).cancelled);
    auto single=*first.project; for(auto& c:single.clips) if(c.id==first.videoClipId) c.effects.grayscaleIntensity=1.;
    QVERIFY(!exporting::ExportPlanner::plan(single,exporting::CaptionMode::Omit).video.canCopy());
    for(auto& c:single.clips) if(c.id==first.videoClipId) c.effects.bypass=true;
    QVERIFY(exporting::ExportPlanner::plan(single,exporting::CaptionMode::Omit).video.canCopy());
    for(auto& c:single.clips) if(c.id==first.videoClipId) c.effects=VideoEffects{};
    QVERIFY(exporting::ExportPlanner::plan(single,exporting::CaptionMode::Omit).video.canCopy());
    auto invalid=p; for(auto& c:invalid.clips) if(c.id==first.videoClipId) c.effects.contrast=2.1;
    QVERIFY(!validateProject(invalid));
    QString error; const auto json=storage::ProjectJson::encode(p,QStringLiteral("color.montaz"),&error); QVERIFY2(error.isEmpty(),qPrintable(error));
    const auto roundtrip=storage::ProjectJson::decode(json,QStringLiteral("color.montaz")); QVERIFY2(roundtrip.project,qPrintable(roundtrip.error)); QVERIFY(roundtrip.project->clips==p.clips);
    auto doc=QJsonDocument::fromJson(json); auto root=doc.object(); auto clips=root.value("clips").toArray();
    bool changed=false; for(int i=0;i<clips.size();++i) {auto c=clips[i].toObject(); if(c.value("id").toString()==QString::fromStdString(first.videoClipId)) {auto e=c.value("effects").toObject(); e.insert("grayscale",true); e.remove("grayscaleIntensity"); e.remove("contrast"); e.remove("brightness"); e.remove("bypass"); c.insert("effects",e); clips[i]=c; changed=true;}}
    QVERIFY(changed); root.insert("clips",clips); const auto old=storage::ProjectJson::decode(QJsonDocument(root).toJson(),QStringLiteral("color.montaz")); QVERIFY2(old.project,qPrintable(old.error));
    const auto oldClip=std::find_if(old.project->clips.begin(),old.project->clips.end(),[&](const Clip& c){return c.id==first.videoClipId;}); QVERIFY(oldClip!=old.project->clips.end()); QCOMPARE(oldClip->effects.effectiveGrayscaleIntensity(),1.);
    CaptionStyle style; style.color=0xffff0000; style.outlineRelative=0; style.sizeRelative=.12;
    auto cue=addCue(p,0,"COLOR",1000000,style); QVERIFY2(cue.project,cue.error.c_str()); p=*cue.project;
    ProjectEvaluator eval(p); app::EditorController editor; QVERIFY2(editor.apply(p,&error),qPrintable(error));
    auto reset=p; for(auto& c:reset.clips) if(c.id==first.videoClipId) c.effects=VideoEffects{};
    QVERIFY2(editor.apply(reset,&error),qPrintable(error)); QVERIFY(editor.undo()); QVERIFY(editor.project()==p);
    QVERIFY(editor.redo()); QVERIFY(editor.project()==reset); QVERIFY(editor.undo()); QVERIFY(editor.project()==p);
    media::VideoReader reader; QVERIFY(bool(reader.open(std::filesystem::path(a.toStdWString())))); const auto frame=reader.seekByIndex(0); QVERIFY(frame.frame);
    const auto plan=eval.evaluateFrame(0); QVERIFY(plan && plan->video); const auto plain=render::renderCpuFrame(*plan,*frame.frame,false); const auto caption=render::renderCpuFrame(*plan,*frame.frame,true);
    int red=0; for(std::size_t i=0;i+3<plain.pixels.size();i+=4) {const int blue=plain.pixels[i],green=plain.pixels[i+1],r=plain.pixels[i+2]; QVERIFY(std::abs(blue-green)<=1); QVERIFY(std::abs(r-green)<=1); if(caption.pixels[i+2]>180 && caption.pixels[i+2]>caption.pixels[i+1]+80 && caption.pixels[i+2]>caption.pixels[i]+80) ++red; } QVERIFY(red>10);
    QVERIFY(editor.requestPreview(0)); QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision()==editor.documentRevision() && editor.frameGeneration()==editor.requestGeneration(),30000);
    QImage expected(caption.pixels.data(),caption.width,caption.height,caption.stride,QImage::Format_ARGB32); QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32),expected);
    const auto bclip=std::find_if(p.clips.begin(),p.clips.end(),[&](const Clip& c){return c.id==second.videoClipId;}); QVERIFY(bclip!=p.clips.end());
    const auto bp=eval.evaluate(bclip->startUs); QVERIFY(bp && bp->video); QCOMPARE(bp->video->clip.clipId,second.videoClipId);
    media::VideoReader br; QVERIFY(bool(br.open(std::filesystem::path(b.toStdWString())))); const auto bf=br.seekByIndex(0); QVERIFY(bf.frame); const auto image=render::renderCpuFrame(*bp,*bf.frame,false);
    int colored=0; for(std::size_t i=0;i+3<image.pixels.size();i+=4) if(std::max({image.pixels[i],image.pixels[i+1],image.pixels[i+2]})-std::min({image.pixels[i],image.pixels[i+1],image.pixels[i+2]})>10) ++colored; QVERIFY(colored>100);
}

void ColorTest::decodedExportAndBars() {
    using namespace core; using namespace exporting;
    const QString dir=QDir(QString::fromUtf8(COLOR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    const auto path=[](const char* n){return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(n)).toStdWString());};
    const auto a=media::probe(path("A.mp4")),b=media::probe(path("B.mp4")); QVERIFY(a && b); Project p; p.sources={a.source,b.source};
    const auto first=appendSource(p,a.source.id); QVERIFY2(first.project,first.error.c_str()); const auto second=appendSource(*first.project,b.source.id); QVERIFY2(second.project,second.error.c_str()); p=*second.project; p.profile.width=640; p.profile.height=480;
    for(auto& clip:p.clips) if(clip.id==first.videoClipId) {clip.effects.grayscaleIntensity=1.; clip.effects.brightness=.15;}
    CaptionStyle style; style.color=0xffff0000; style.outlineRelative=0; style.sizeRelative=.12; const auto added=addCue(p,0,"COLOR",2000000,style); QVERIFY2(added.project,added.error.c_str()); p=*added.project;
    media::VideoReader input; QVERIFY(bool(input.open(path("A.mp4")))); const auto sourceFrame=input.seekByIndex(15); QVERIFY(sourceFrame.frame); ProjectEvaluator evaluator(p); const auto plan=evaluator.evaluateFrame(15); QVERIFY(plan && plan->video);
    const auto cpu=render::renderCpuFrame(*plan,*sourceFrame.frame,false); for(int y:{0,10,479}) for(int x:{0,320,639}) {const auto i=std::size_t(y*cpu.stride+x*4); QCOMPARE(cpu.pixels[i],std::uint8_t(0)); QCOMPARE(cpu.pixels[i+1],std::uint8_t(0)); QCOMPARE(cpu.pixels[i+2],std::uint8_t(0));}
    const auto i=std::size_t(240*cpu.stride+320*4); QVERIFY(std::abs(int(cpu.pixels[i])-int(cpu.pixels[i+1]))<=1); QVERIFY(std::abs(int(cpu.pixels[i+2])-int(cpu.pixels[i+1]))<=1); QVERIFY(cpu.pixels[i]>30);
    const QString output=QDir(dir).filePath("effects.mp4"); RenderSettings settings; settings.mode=RenderMode::Automatic; settings.captions=CaptionMode::BurnIn; settings.encoder.preference=EncoderPreference::Cpu;
    const auto result=RenderJob(p,settings).run(std::filesystem::path(output.toStdWString()),[&](const auto& file,const auto& r){return verifyOutput(file,p.profile,r);}); QVERIFY(!result.plan.video.canCopy()); QVERIFY(result.videoEncoderCalls>0); QCOMPARE(result.videoFrames,std::int64_t(300));
    media::VideoReader decoded; QVERIFY(bool(decoded.open(std::filesystem::path(output.toStdWString())))); const auto af=decoded.seekByIndex(15),bf=decoded.seekByIndex(165); QVERIFY(af.frame && bf.frame);
    const auto ar=render::renderCpuFrame(*af.frame,640,480),br=render::renderCpuFrame(*bf.frame,640,480); QImage ai(ar.pixels.data(),640,480,ar.stride,QImage::Format_ARGB32),bi(br.pixels.data(),640,480,br.stride,QImage::Format_ARGB32);
    const QColor ac=ai.pixelColor(320,200),bc=bi.pixelColor(320,200),bar=ai.pixelColor(320,10); QVERIFY(std::abs(ac.red()-ac.green())<=4 && std::abs(ac.blue()-ac.green())<=4); QVERIFY(bc.blue()>bc.red()+80 && bc.blue()>bc.green()+80); QVERIFY(bar.red()<8 && bar.green()<8 && bar.blue()<8);
    int red=0; for(int y=0;y<ai.height();++y)for(int x=0;x<ai.width();++x) {const auto c=ai.pixelColor(x,y); if(c.red()>120 && c.red()>c.green()+60 && c.red()>c.blue()+60)++red;} QVERIFY(red>20);
    qInfo()<<"Decoded A gray"<<ac<<"B blue"<<bc<<"black bar"<<bar<<"caption red pixels"<<red<<"frames"<<result.videoFrames; qInfo().noquote()<<"Color export:"<<output;
}
void ColorTest::windowWorkflow() {
    using namespace core; const QString dir=QDir(QString::fromUtf8(COLOR_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();
    auto* c=w->findChild<app::EditorController*>();QVERIFY(c); const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"); c->importUrls({QUrl::fromLocalFile(source)});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),1);
    const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();QVERIFY(c->appendSource(id)); Id video; for(const auto& clip:c->project().clips)if(clip.track==TrackKind::Video)video=clip.id; QVERIFY(!video.empty()); const auto original=c->project();
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* root,const QString& name)->QQuickItem*{if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const char* name){return find(w->contentItem(),QString::fromLatin1(name));}; auto trigger=[&](QQuickItem* item){QVERIFY(item);item->forceActiveFocus();QTest::qWait(100);QTest::keyClick(w,Qt::Key_Return);};
    auto clip=[&]()->const Clip*{for(const auto& x:c->project().clips)if(x.id==video)return &x;return nullptr;}; auto ready=[&](){return !c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration();};
    QVERIFY(c->selectClip(QString::fromStdString(video))); QTRY_VERIFY_WITH_TIMEOUT(named("videoColorEffectsButton"),5000); trigger(named("videoColorEffectsButton")); QTRY_VERIFY_WITH_TIMEOUT(named("grayscaleIntensityField"),5000);
    QVERIFY(c->requestPreview(1000000)); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QVERIFY(!c->playing()); const auto initial=c->previewImage(); const auto beforeTime=c->frameTimeUs(); const auto oldRevision=c->documentRevision();
    auto* field=named("grayscaleIntensityField"); field->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); QTest::keyClick(w,Qt::Key_1); QTest::keyClick(w,Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(clip() && clip()->effects.grayscaleIntensity==1.,5000); QTRY_VERIFY_WITH_TIMEOUT(ready() && c->documentRevision()>oldRevision,30000); QCOMPARE(c->frameTimeUs(),beforeTime); QVERIFY(!c->playing());
    const auto gray=c->previewImage(); const auto pixel=gray.pixelColor(gray.width()/2,gray.height()/2); QVERIFY(std::abs(pixel.red()-pixel.green())<=1 && std::abs(pixel.blue()-pixel.green())<=1); QVERIFY(gray!=initial); QVERIFY(w->grabWindow().save(QDir(dir).filePath("gray.png")));
    auto enter=[&](const char* name,const char* text){auto* target=named(name); if(!target)return false; target->forceActiveFocus(); QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier); for(const char* x=text;*x;++x) {const auto key=*x==','?Qt::Key_Comma:Qt::Key(Qt::Key_0+(*x-'0')); QTest::keyClick(w,key);} QTest::keyClick(w,Qt::Key_Return); return true;};
    QVERIFY(enter("contrastField","1,5")); QTRY_VERIFY_WITH_TIMEOUT(clip()->effects.contrast==1.5,5000); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QCOMPARE(c->frameTimeUs(),beforeTime);
    QVERIFY(enter("brightnessField","0,1")); QTRY_VERIFY_WITH_TIMEOUT(std::abs(clip()->effects.brightness-.1)<1e-9,5000); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QCOMPARE(c->frameTimeUs(),beforeTime);
    const auto changed=c->project(); QVERIFY(c->previewImage()!=gray); QVERIFY(!exporting::ExportPlanner::plan(changed,exporting::CaptionMode::Omit).video.canCopy());
    QVERIFY(enter("contrastField","3")); QTRY_VERIFY_WITH_TIMEOUT(!c->effectsEditError().isEmpty(),5000); QVERIFY(c->project()==changed); qInfo()<<"Invalid contrast message:"<<c->effectsEditError();
    trigger(named("bypassVideoEffectsButton")); QTRY_VERIFY_WITH_TIMEOUT(clip()->effects.bypass,5000); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QCOMPARE(c->frameTimeUs(),beforeTime); QVERIFY(c->previewImage()==initial); QVERIFY(exporting::ExportPlanner::plan(c->project(),exporting::CaptionMode::Omit).video.canCopy());
    QVERIFY(c->undo()); QVERIFY(c->project()==changed); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QVERIFY(c->redo()); QTRY_VERIFY_WITH_TIMEOUT(clip()->effects.bypass,5000); QVERIFY(c->undo());
    trigger(named("resetVideoEffectsButton")); QTRY_VERIFY_WITH_TIMEOUT(clip()->effects==VideoEffects{},5000); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QCOMPARE(c->frameTimeUs(),beforeTime); QVERIFY(c->previewImage()==initial); QVERIFY(exporting::ExportPlanner::plan(c->project(),exporting::CaptionMode::Omit).video.canCopy());
    QVERIFY(c->undo()); QVERIFY(c->project()==changed); QVERIFY(c->redo()); QTRY_VERIFY_WITH_TIMEOUT(ready(),30000); QVERIFY(w->grabWindow().save(QDir(dir).filePath("reset.png"))); qInfo().noquote()<<"Color pause, gray, bypass, reset, undo/redo:"<<dir; w->close();
}
QTEST_MAIN(ColorTest)
#include "tst_color.moc"
