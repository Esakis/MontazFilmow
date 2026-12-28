#include "core/Append.h"
#include "export/ExportPlanner.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "render/Geometry.h"
#include "core/Evaluate.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}
#include "storage/ProjectJson.h"
#include "app/EditorController.h"
#include <QDir>
#include <QImage>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <cmath>
using namespace montaz;
class ProfilesTest : public QObject {
    Q_OBJECT
private slots:
    void profilePersistenceAndPreview();
    void rotatedExports();
    void coverSharpness_data();
    void coverSharpness();
    void windowWorkflow();
};
void ProfilesTest::profilePersistenceAndPreview()
{
    const auto path=std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4").toStdWString());
    const auto source=media::probe(path); QVERIFY2(bool(source),source.error.c_str());
    core::Project p; p.sources={source.source}; const auto added=core::appendSource(p,source.source.id);
    QVERIFY2(added.project,added.error.c_str()); p=*added.project;
    QVERIFY(exporting::ExportPlanner::plan(p,exporting::CaptionMode::Omit).video.canCopy());
    app::EditorController editor; QString error; QVERIFY2(editor.apply(p,&error),qPrintable(error));
    QVERIFY(editor.requestPreview(1200000)); QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision()==editor.documentRevision() && editor.frameGeneration()==editor.requestGeneration(),30000);
    const auto before=editor.previewImage(); const auto revision=editor.documentRevision(); const auto timeBefore=editor.frameTimeUs();
    p.profile.width=360; p.profile.height=640; p.profile.fpsNum=30000; p.profile.fpsDen=1001; p.profile.automaticFormat=false;
    QVERIFY(!exporting::ExportPlanner::plan(p,exporting::CaptionMode::Omit).video.canCopy());
    const auto json=storage::ProjectJson::encode(p,QStringLiteral("profiles.montaz"),&error); QVERIFY2(error.isEmpty(),qPrintable(error));
    const auto loaded=storage::ProjectJson::decode(json,QStringLiteral("profiles.montaz")); QVERIFY2(loaded.project,qPrintable(loaded.error)); QVERIFY(loaded.project->profile==p.profile);
    QVERIFY(editor.setProjectProfile(360,640,30000,1001,false));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision()==editor.documentRevision() && editor.frameGeneration()==editor.requestGeneration(),30000);
    QVERIFY(editor.documentRevision()>revision); QVERIFY(editor.previewImage()!=before); QVERIFY(!editor.playing()); QVERIFY(std::abs(editor.frameTimeUs()-timeBefore)<=34000);
    const auto updated=editor.project(); QCOMPARE(updated.profile,p.profile); QVERIFY(editor.undo()); QVERIFY(editor.project().profile!=updated.profile); QVERIFY(editor.redo()); QVERIFY(editor.project()==updated);
    const QString dir=QDir(QString::fromUtf8(PROFILES_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir)); const QString output=QDir(dir).filePath("profiles.montaz");
    const auto saved=storage::ProjectJson::save(updated,output); QVERIFY2(saved,qPrintable(saved.error)); const auto reopened=storage::ProjectJson::load(output); QVERIFY2(reopened.project,qPrintable(reopened.error)); QVERIFY(*reopened.project==updated);
    qInfo().noquote()<<"Profile auto refresh and persistence:"<<output<<"time"<<timeBefore<<editor.frameTimeUs();
}
void ProfilesTest::rotatedExports()
{
    const auto input=std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("t52-rotated-hevc.mov").toStdWString());
    const auto source=media::probe(input); QVERIFY2(bool(source),source.error.c_str()); QCOMPARE(source.source.rotationDegrees,270);
    core::Project p; p.sources={source.source}; const auto added=core::appendSource(p,source.source.id); QVERIFY2(added.project,added.error.c_str()); p=*added.project;
    p.profile.width=1080; p.profile.height=1920; p.profile.fpsNum=30; p.profile.fpsDen=1; p.profile.automaticFormat=false;
    const QString dir=QDir(QString::fromUtf8(PROFILES_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    for (const auto fit : {core::Fit::Contain,core::Fit::Cover}) {
        p.profile.fit=fit; QVERIFY(!exporting::ExportPlanner::plan(p,exporting::CaptionMode::Omit).video.canCopy());
        const auto output=std::filesystem::path(QDir(dir).filePath(fit==core::Fit::Contain?"contain.mp4":"cover.mp4").toStdWString());
        exporting::RenderSettings settings; settings.mode=exporting::RenderMode::Automatic; settings.captions=exporting::CaptionMode::Omit; settings.encoder.preference=exporting::EncoderPreference::Cpu;
        const auto result=exporting::RenderJob(p,settings).run(output,[&](const auto& file,const auto& r){return exporting::verifyOutput(file,p.profile,r);});
        QVERIFY(!result.plan.video.canCopy()); QVERIFY(result.videoEncoderCalls>0); QCOMPARE(result.videoFrames,std::int64_t(30));
        media::VideoReader reader; QVERIFY(bool(reader.open(output))); const auto frame=reader.seekByIndex(15); QVERIFY(frame.frame);
        const auto pixels=render::renderCpuFrame(*frame.frame,1080,1920); QImage image(pixels.pixels.data(),1080,1920,pixels.stride,QImage::Format_ARGB32);
        int minX=1080,maxX=-1,minY=1920,maxY=-1,redX=0,redY=0,redCount=0;
        for(int y=0;y<1920;++y) for(int x=0;x<1080;++x) { const auto c=image.pixelColor(x,y); if(c.red()>170 && c.green()>170 && c.blue()>170) {minX=std::min(minX,x); maxX=std::max(maxX,x); minY=std::min(minY,y); maxY=std::max(maxY,y);} if(c.red()>140 && c.red()>c.green()+60 && c.red()>c.blue()+60){redX+=x;redY+=y;++redCount;} }
        QVERIFY(maxX>minX && maxY>minY); QVERIFY(std::abs((maxX-minX)-(maxY-minY))<=8);
        const auto top=image.pixelColor(540,30), bottom=image.pixelColor(540,1889);
        if(fit==core::Fit::Contain) { QVERIFY(top.red()<12 && bottom.red()<12); QVERIFY(redCount>50); QVERIFY(redX/redCount<540); QVERIFY(redY/redCount>960); }
        else { QVERIFY(top.red()>20 && bottom.red()>20); }
        QVERIFY(image.save(QDir(dir).filePath(fit==core::Fit::Contain?"contain.png":"cover.png")));
        qInfo()<<"Profile output"<<QString::fromStdWString(output.wstring())<<"circle"<<minX<<maxX<<minY<<maxY<<"marker"<<redCount;
    }
}
void ProfilesTest::coverSharpness_data() {
    QTest::addColumn<bool>("rotated"); QTest::newRow("direct")<<false; QTest::newRow("rotated-90")<<true;
}
void ProfilesTest::coverSharpness() {
    using namespace core; QFETCH(bool,rotated); const int sw=rotated?360:640,sh=rotated?640:360;
    AVFrame* raw=av_frame_alloc(); QVERIFY(raw); std::unique_ptr<AVFrame,void(*)(AVFrame*)> frame(raw,[](AVFrame* f){av_frame_free(&f);});
    frame->format=AV_PIX_FMT_BGRA; frame->width=sw; frame->height=sh; frame->sample_aspect_ratio={1,1}; QCOMPARE(av_frame_get_buffer(frame.get(),32),0);
    for(int y=0;y<sh;++y)for(int x=0;x<sw;++x) {auto* pixel=frame->data[0]+y*frame->linesize[0]+4*x;const auto value=std::uint8_t((rotated?y:x)%2?255:0);pixel[0]=pixel[1]=pixel[2]=value;pixel[3]=255;}
    Project p; Source source; source.durationUs=1000000; source.width=sw; source.height=sh; source.fpsNum=30; source.rotationDegrees=rotated?90:0; Stream stream; stream.index=0;stream.kind=StreamKind::Video;stream.width=sw;stream.height=sh;stream.rotationDegrees=rotated?90:0;stream.fpsNum=30;stream.durationUs=source.durationUs; source.streams.push_back(stream);p.sources.push_back(source);
    const auto added=appendSource(p,source.id); QVERIFY2(added.project,added.error.c_str()); p=*added.project; p.profile.width=180;p.profile.height=360;p.profile.fit=Fit::Cover;
    const auto compare=[&](const render::CpuFrame& result,bool bright){int errors=0;for(int y=0;y<360;++y)for(int x=0;x<180;++x){const auto* pixel=result.pixels.data()+y*result.stride+4*x;const bool white=(rotated?359-(x+230):x+230)%2;const int expected=white?255:(bright?51:0);for(int c=0;c<3;++c)if(std::abs(int(pixel[c])-expected)>(bright?1:0)){++errors;break;}}return errors;};
    ProjectEvaluator eval(p); const auto plan=eval.evaluateFrame(0); QVERIFY(plan && plan->video);const auto result=render::renderCpuFrame(*plan,frame.get(),false); QCOMPARE(result.width,180);QCOMPARE(result.height,360);
    const int errors=compare(result,false); qInfo()<<"Cover exact center crop x=230..409, rotated"<<rotated<<"mismatched pixels"<<errors; QCOMPARE(errors,0);
    auto containProject=p; containProject.profile.width=640;containProject.profile.height=360;containProject.profile.fit=Fit::Contain; ProjectEvaluator containEval(containProject);const auto containPlan=containEval.evaluateFrame(0); QVERIFY(containPlan);const auto full=render::renderCpuFrame(*containPlan,frame.get(),false);
    int containErrors=0; for(int y=0;y<360;++y)for(int x=0;x<640;++x){const auto* pixel=full.pixels.data()+y*full.stride+4*x;const int expected=(rotated?359-x:x)%2?255:0;if(pixel[0]!=expected || pixel[1]!=expected || pixel[2]!=expected)++containErrors;} qInfo()<<"Contain 1:1 rotated"<<rotated<<"errors"<<containErrors; QCOMPARE(containErrors,0);
    for(auto& clip:p.clips) if(clip.id==added.videoClipId) clip.effects.brightness=.2;
    ProjectEvaluator brightEval(p); const auto brightPlan=brightEval.evaluateFrame(0); QVERIFY(brightPlan); const auto bright=render::renderCpuFrame(*brightPlan,frame.get(),false); const int brightErrors=compare(bright,true); qInfo()<<"Cover crop plus T51 brightness errors"<<brightErrors; QCOMPARE(brightErrors,0);
    const auto extreme=render::coverGeometry(640,360,1000,1,0,180,360); QVERIFY(extreme.width>=180 && extreme.height>=360); QVERIFY(std::isfinite(extreme.scaledWidth) && std::isfinite(extreme.scaledHeight));
}
void ProfilesTest::windowWorkflow() {
    const QString dir=QDir(QString::fromUtf8(PROFILES_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml"))); QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();
    auto* c=w->findChild<app::EditorController*>(); QVERIFY(c); const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");c->importUrls({QUrl::fromLocalFile(source)});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),1);
    const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(c->appendSource(id)); QVERIFY(c->requestPreview(1000000));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000); const auto time=c->frameTimeUs();
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* root,const QString& name)->QQuickItem* {if(!root)return nullptr;if(root->objectName()==name && root->isVisible())return root;for(auto* child:root->childItems())if(auto* x=find(child,name))return x;return nullptr;};
    auto named=[&](const char* n){return find(w->contentItem(),QString::fromLatin1(n));}; auto click=[&](QQuickItem* x){QVERIFY(x);QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,x->mapToScene(QPointF(x->width()/2,x->height()/2)).toPoint());};
    auto choose=[&](QQuickItem* x,int index){QVERIFY(x); x->forceActiveFocus();QTest::keyClick(w,Qt::Key_Space);QTest::keyClick(w,Qt::Key_Home);for(int i=0;i<index;++i)QTest::keyClick(w,Qt::Key_Down);QTest::keyClick(w,Qt::Key_Return);};
    auto apply=[&](int size,int fps,int fit){auto* button=named("projectSettingsButton");QVERIFY(button);click(button);QTRY_VERIFY_WITH_TIMEOUT(named("projectProfilePresetSelector"),5000);choose(named("projectProfilePresetSelector"),size);choose(named("projectProfileFpsSelector"),fps);choose(named("projectProfileFitSelector"),fit); if(size==2 && fps==4 && fit==1) QVERIFY(w->grabWindow().save(QDir(dir).filePath("ustawienia-portrait-cover.png")));click(named("applyProjectProfileButton"));QTRY_VERIFY_WITH_TIMEOUT(!named("projectProfilePresetSelector"),5000);};
    const int sizes[][2]={{1920,1080},{1080,1920},{3840,2160},{2160,3840}}; for(int i=0;i<4;++i){apply(i+1,0,0);QCOMPARE(c->profileWidth(),sizes[i][0]);QCOMPARE(c->profileHeight(),sizes[i][1]);}
    const int rates[][2]={{24000,1001},{24,1},{25,1},{30000,1001},{30,1},{50,1},{60000,1001},{60,1}}; for(int i=0;i<8;++i){apply(0,i+1,i==6?1:0);QCOMPARE(int(c->profileFpsNum()),rates[i][0]);QCOMPARE(int(c->profileFpsDen()),rates[i][1]);if(i==6)QVERIFY(c->profileCover());}
    apply(2,4,1);QCOMPARE(c->profileWidth(),1080);QCOMPARE(c->profileHeight(),1920);QVERIFY(c->profileCover());QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(!c->playing()); QVERIFY(std::abs(c->frameTimeUs()-time)<=42000);QVERIFY(w->grabWindow().save(QDir(dir).filePath("portrait-cover.png")));
    apply(5,0,0); QCOMPARE(c->profileWidth(),640);QCOMPARE(c->profileHeight(),360);QCOMPARE(int(c->profileFpsNum()),30);QCOMPARE(int(c->profileFpsDen()),1);QVERIFY(!c->profileCover());
    QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(w->grabWindow().save(QDir(dir).filePath("first-file.png")));qInfo().noquote()<<"All profile presets, FPS and fitting:"<<dir;w->close();
}
QTEST_MAIN(ProfilesTest)
#include "tst_profiles.moc"
