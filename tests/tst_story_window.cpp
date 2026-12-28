#include "app/EditorController.h"
#include "app/DocumentController.h"
#include "app/ExportController.h"
#include "core/Evaluate.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "storage/Srt.h"
#include "StoryVerification.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QInputMethodEvent>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <windows.h>
#include <limits>
#include <algorithm>
#include <functional>
using namespace montaz;
namespace {
QQuickItem* named(QQuickItem* root,const QString& name) {
    if(root->objectName()==name && root->isVisible()) return root;
    for(auto* child:root->childItems()) if(auto* found=named(child,name)) return found;
    return nullptr;
}
bool click(QQuickWindow* w,QQuickItem* item) {
    if(!item || !item->isVisible() || !item->isEnabled()) return false;
    QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint()); return true;
}
bool acceptNative(const QString& title,const QString& target) {
    struct Search { DWORD pid; QString title; HWND window=nullptr; } search{GetCurrentProcessId(),title};
    EnumWindows([](HWND h,LPARAM p)->BOOL { auto& s=*reinterpret_cast<Search*>(p); DWORD pid=0; GetWindowThreadProcessId(h,&pid); if(pid!=s.pid) return TRUE;
        wchar_t cls[64]{},name[256]{}; GetClassNameW(h,cls,64); GetWindowTextW(h,name,256);
        if(IsWindowVisible(h) && QString::fromWCharArray(cls)==QStringLiteral("#32770")) {
            static bool reported=false; if(!reported) {qInfo()<<"Dialog procesu:"<<QString::fromWCharArray(name); reported=true;}
            if(QString::fromWCharArray(name)==s.title) {s.window=h; return FALSE;}
        } return TRUE; },reinterpret_cast<LPARAM>(&search));
    if(!search.window) return false;
    struct Edits { HWND item=nullptr; LONG bottom=std::numeric_limits<LONG>::min(); } edits;
    EnumChildWindows(search.window,[](HWND h,LPARAM p)->BOOL {auto& s=*reinterpret_cast<Edits*>(p); wchar_t cls[64]{}; RECT r{}; GetClassNameW(h,cls,64);
        if(IsWindowVisible(h) && IsWindowEnabled(h) && QString::fromWCharArray(cls)==QStringLiteral("Edit") && GetWindowRect(h,&r) && r.bottom>s.bottom){s.item=h;s.bottom=r.bottom;} return TRUE;},reinterpret_cast<LPARAM>(&edits));
    if(!edits.item) return false; const auto path=QDir::toNativeSeparators(target).toStdWString(); DWORD_PTR accepted=0;
    if(!SendMessageTimeoutW(edits.item,WM_SETTEXT,0,reinterpret_cast<LPARAM>(path.c_str()),SMTO_ABORTIFHUNG,2000,&accepted) || !accepted) return false;
    const HWND ok=GetDlgItem(search.window,IDOK); return ok && PostMessageW(ok,BM_CLICK,0,0);
}
QPoint center(QQuickItem* i){return i->mapToScene(QPointF(i->width()/2,i->height()/2)).toPoint();}
QQuickItem* findBy(QQuickItem* root,const std::function<bool(QQuickItem*)>& predicate){if(!root)return nullptr;if(predicate(root))return root;for(auto* child:root->childItems())if(auto* found=findBy(child,predicate))return found;return nullptr;}
void drag(QQuickWindow* w,QPoint from,QPoint to){QTest::mousePress(w,Qt::LeftButton,Qt::NoModifier,from);for(int i=1;i<=8;++i)QTest::mouseMove(w,from+(to-from)*i/8,30);QTest::mouseRelease(w,Qt::LeftButton,Qt::NoModifier,to);}
bool runProcess(const QString& program,const QStringList& arguments,const QString& log){QProcess p;p.start(program,arguments);if(!p.waitForStarted(30000))return false;if(!p.waitForFinished(300000)){p.kill();p.waitForFinished();return false;}QFile f(log);if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly))return false;f.write("program: "+program.toUtf8()+"\narguments: "+arguments.join(' ').toUtf8()+"\nexit: "+QByteArray::number(p.exitCode())+"\nstdout:\n"+p.readAllStandardOutput()+"\nstderr:\n"+p.readAllStandardError());return p.exitStatus()==QProcess::NormalExit && p.exitCode()==0;}
}
class StoryWindowTest : public QObject {
    Q_OBJECT
private slots:
    void windowStory();
};
void StoryWindowTest::windowStory() {
    using namespace core;
    const QString dir=QDir(QString::fromUtf8(STORY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));QVERIFY(QDir().mkpath(dir));qInfo().noquote()<<"STORY WINDOW EVIDENCE:"<<dir;
    const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
    QQmlApplicationEngine firstEngine;firstEngine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(firstEngine.rootObjects().size(),1);
    QQuickWindow* w=qobject_cast<QQuickWindow*>(firstEngine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();QVERIFY(QTest::qWaitForWindowActive(w,5000));
    auto* c=w->findChild<app::EditorController*>();auto* document=w->findChild<app::DocumentController*>(QStringLiteral("documentController"));auto* exporter=w->findChild<app::ExportController*>(QStringLiteral("exportController"));QVERIFY(c && document && exporter);
    auto item=[&](const char* n){return named(w->contentItem(),QString::fromLatin1(n));};
    auto screen=[&](const char* n){const bool ok=w->grabWindow().save(QDir(dir).filePath(QString::fromLatin1(n)));qInfo()<<"Window screenshot"<<n<<ok;return ok;};
    auto sourceId=[&](int row){auto* m=c->sourceModel();return m->data(m->index(row,0),app::SourceModel::SourceIdRole).toString();};
    auto row=[&](const QString& id){return findBy(w->contentItem(),[&](QQuickItem* x){return x->isVisible() && x->objectName()==QStringLiteral("sourceRow") && x->property("sourceId").toString()==id;});};
    auto tile=[&](const Id& id){return findBy(w->contentItem(),[&](QQuickItem* x){return x->isVisible() && x->objectName()==QStringLiteral("timelineClip") && x->property("clipId").toString()==QString::fromStdString(id);});};
    auto clip=[&](TrackKind track)->const Clip*{for(const auto& x:c->project().clips)if(x.track==track)return &x;return nullptr;};
    auto field=[&](const char* name,const char* value){auto* f=item(name);if(!f)return false;f->forceActiveFocus();QTest::keyClick(w,Qt::Key_A,Qt::ControlModifier);for(const char* x=value;*x;++x){int key=*x=='-'?Qt::Key_Minus:*x==','?Qt::Key_Comma:Qt::Key_0+(*x-'0');QTest::keyClick(w,Qt::Key(key));}return true;};
    for(int n=0;n<3;++n){const char* file=n==0?"A.mp4":n==1?"B.mp4":"music.wav";QVERIFY(click(w,item("importButton")));auto* dialog=w->findChild<QObject*>(QStringLiteral("importDialog"));QVERIFY(dialog);QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);bool accepted=false;const QString target=fixtures.filePath(QString::fromLatin1(file));QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Wybierz multimedia do importu"),target)),10000);QTRY_VERIFY_WITH_TIMEOUT(!c->importing() && c->sourceModel()->rowCount()==n+1,30000);}
    QVERIFY(click(w,item("projectSettingsButton"))); QTRY_VERIFY_WITH_TIMEOUT(item("projectProfilePresetSelector"),5000); auto* format=item("projectProfilePresetSelector"); QVERIFY(click(w,format)); QTest::keyClick(w,Qt::Key_End); QTest::keyClick(w,Qt::Key_Return); QVERIFY(click(w,item("applyProjectProfileButton"))); QTRY_COMPARE_WITH_TIMEOUT(c->profileWidth(),640,5000);
    QCOMPARE(c->profileHeight(),360);QCOMPARE(int(c->profileFpsNum()),30);QCOMPARE(int(c->profileFpsDen()),1);QVERIFY(screen("01-import.png"));
    QTRY_VERIFY_WITH_TIMEOUT(row(sourceId(0)),5000);QTest::mouseDClick(w,Qt::LeftButton,Qt::NoModifier,center(row(sourceId(0))));QTRY_COMPARE_WITH_TIMEOUT(c->previewMode(),app::EditorController::Source,5000);QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==0,30000);
    auto* next=item("stepForwardButton");QVERIFY(next);for(int n=1;n<=89;++n){QVERIFY(click(w,next));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->sourceFrameIndex()==n,30000);if(n==30){QVERIFY(click(w,item("markSourceIn")));QTRY_COMPARE_WITH_TIMEOUT(c->sourceRange().value("inIndex").toLongLong(),qint64(30),5000);QVERIFY(screen("02-source-in-31.png"));}}
    QVERIFY(click(w,item("markSourceOut")));QTRY_COMPARE_WITH_TIMEOUT(c->sourceRange().value("outIndex").toLongLong(),qint64(89),5000);QCOMPARE(c->sourceRange().value("frameCount").toInt(),60);QTRY_VERIFY_WITH_TIMEOUT(c->sourceRange().value("valid").toBool() && item("appendSourceRange") && item("appendSourceRange")->isEnabled(),30000);QVERIFY(screen("03-source-out-90.png"));QVERIFY(click(w,item("appendSourceRange")));QTRY_VERIFY_WITH_TIMEOUT(c->project().clips.size()==2,10000);
    QTRY_VERIFY_WITH_TIMEOUT(row(sourceId(1)),5000);QVERIFY(click(w,row(sourceId(1))));QTRY_VERIFY_WITH_TIMEOUT(item("appendButton") && item("appendButton")->isEnabled(),5000);QVERIFY(click(w,item("appendButton")));QTRY_VERIFY_WITH_TIMEOUT(c->project().clips.size()==4,10000);
    Id bVideo;for(const auto& x:c->project().clips)if(x.track==TrackKind::Video && x.startUs==2000000)bVideo=x.id;QVERIFY(!bVideo.empty());QTRY_VERIFY_WITH_TIMEOUT(tile(bVideo),5000);QVERIFY(click(w,tile(bVideo)));
    QTRY_VERIFY_WITH_TIMEOUT(item("videoRateField"),5000);QVERIFY(field("videoRateField","0,5"));QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(c->selectedVideoClip().value("rateDen").toInt()==2,5000);
    auto* filters=item("videoColorEffectsButton");QVERIFY(filters);filters->forceActiveFocus();QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(item("grayscaleIntensityField"),5000);QVERIFY(field("grayscaleIntensityField","1"));QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(c->selectedVideoClip().value("grayscaleIntensity").toDouble()==1.,5000);QCOMPARE(projectEndUs(c->project()),TimeUs(12000000));QVERIFY(screen("04-b-half-gray.png"));
    auto seek=[&](double seconds){auto* ruler=item("timelineRuler");auto* timeline=item("timeline");if(!ruler || !timeline)return false;const double px=timeline->property("pixelsPerSecond").toDouble(),start=timeline->property("viewStartUs").toDouble()/1e6;QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,ruler->mapToScene(QPointF((seconds-start)*px,6)).toPoint());return true;};
    QVERIFY(seek(0));QTRY_COMPARE_WITH_TIMEOUT(c->projectFrameIndex(),qint64(0),30000);QTRY_VERIFY_WITH_TIMEOUT(row(sourceId(2)),5000);QVERIFY(click(w,row(sourceId(2))));QTRY_VERIFY_WITH_TIMEOUT(item("addMusicButton"),5000);QVERIFY(click(w,item("addMusicButton")));QTRY_VERIFY_WITH_TIMEOUT(clip(TrackKind::Music),10000);const Id music=clip(TrackKind::Music)->id;
    QTRY_VERIFY_WITH_TIMEOUT(tile(music),5000);QVERIFY(click(w,tile(music))); QVERIFY(seek(12));QTRY_VERIFY_WITH_TIMEOUT(c->projectFrameIndex()==360 && c->cursorTimeUs()==12000000,30000);QTest::keyClick(w,Qt::Key_S);QTRY_VERIFY_WITH_TIMEOUT(std::count_if(c->project().clips.begin(),c->project().clips.end(),[](const Clip& x){return x.track==TrackKind::Music;})==2,5000);
    Id tail;for(const auto& x:c->project().clips)if(x.track==TrackKind::Music){qInfo()<<"Music after split"<<x.startUs<<x.inUs<<x.outUs;if(x.startUs>0)tail=x.id;}QVERIFY(!tail.empty());QTRY_VERIFY_WITH_TIMEOUT(tile(tail),5000);QVERIFY(click(w,tile(tail)));QTest::keyClick(w,Qt::Key_Delete);QTRY_VERIFY_WITH_TIMEOUT(std::count_if(c->project().clips.begin(),c->project().clips.end(),[](const Clip& x){return x.track==TrackKind::Music;})==1,5000); QCOMPARE(clip(TrackKind::Music)->outUs-clip(TrackKind::Music)->inUs,TimeUs(12000000));
    QTRY_VERIFY_WITH_TIMEOUT(tile(music),5000);QVERIFY(click(w,tile(music)));QVERIFY(click(w,item("audioInspectorButton")));QTRY_VERIFY_WITH_TIMEOUT(item("audioGainField"),5000);QVERIFY(field("audioGainField","-12"));QVERIFY(field("audioFadeInField","0"));QVERIFY(field("audioFadeOutField","1"));QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(c->selectedAudioClip().value("gainDb").toDouble()==-12.,5000);QCOMPARE(c->selectedAudioClip().value("fadeOutUs").toLongLong(),qint64(1000000));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(screen("05-music-minus12-fade1.png"));
    QVERIFY(seek(4));QTRY_COMPARE_WITH_TIMEOUT(c->projectFrameIndex(),qint64(120),30000);QVERIFY(click(w,row(sourceId(0))));QTRY_VERIFY_WITH_TIMEOUT(item("addVoiceButton"),5000);QVERIFY(click(w,item("addVoiceButton")));QTRY_VERIFY_WITH_TIMEOUT(clip(TrackKind::Voice),10000);const Id voice=clip(TrackKind::Voice)->id;
    QTRY_VERIFY_WITH_TIMEOUT(tile(voice),5000);QVERIFY(click(w,tile(voice))); QVERIFY(seek(5));QTRY_VERIFY_WITH_TIMEOUT(c->projectFrameIndex()==150 && c->cursorTimeUs()==5000000,30000);QTest::keyClick(w,Qt::Key_S);QTRY_VERIFY_WITH_TIMEOUT(std::count_if(c->project().clips.begin(),c->project().clips.end(),[](const Clip& x){return x.track==TrackKind::Voice;})==2,5000);Id vtail;for(const auto& x:c->project().clips)if(x.track==TrackKind::Voice && x.startUs==5000000)vtail=x.id;QVERIFY(!vtail.empty());QTRY_VERIFY_WITH_TIMEOUT(tile(vtail),5000);QVERIFY(click(w,tile(vtail)));QTest::keyClick(w,Qt::Key_Delete);QTRY_VERIFY_WITH_TIMEOUT(std::count_if(c->project().clips.begin(),c->project().clips.end(),[](const Clip& x){return x.track==TrackKind::Voice;})==1,5000);
    QTRY_VERIFY_WITH_TIMEOUT(tile(voice),5000);QVERIFY(click(w,tile(voice)));QTRY_VERIFY_WITH_TIMEOUT(item("audioGainField"),5000);QVERIFY(field("audioGainField","-6"));QVERIFY(field("audioFadeInField","0"));QVERIFY(field("audioFadeOutField","0"));QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(c->selectedAudioClip().value("gainDb").toDouble()==-6.,5000);QCOMPARE(clip(TrackKind::Voice)->startUs,TimeUs(4000000));QCOMPARE(clip(TrackKind::Voice)->outUs-clip(TrackKind::Voice)->inUs,TimeUs(1000000));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(screen("06-voice-minus6.png"));
    QVERIFY(seek(1));QTRY_COMPARE_WITH_TIMEOUT(c->projectFrameIndex(),qint64(30),30000);QVERIFY(click(w,item("addCueButton")));QTRY_VERIFY_WITH_TIMEOUT(item("cueTextEditor"),5000);auto* cueText=item("cueTextEditor");cueText->forceActiveFocus();QInputMethodEvent text;text.setCommitString(QStringLiteral("Za\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105 ja\u017a\u0144"));QCoreApplication::sendEvent(w->focusObject(),&text);QVERIFY(field("cueStartField","1"));QVERIFY(field("cueEndField","3"));QVERIFY(screen("07-cue-editor.png"));QVERIFY(click(w,item("applyCueButton")));QTRY_COMPARE_WITH_TIMEOUT(c->project().cues.size(),std::size_t(1),5000);
    const auto& cue=c->project().cues.front();QCOMPARE(cue.startUs,TimeUs(1000000));QCOMPARE(cue.endUs,TimeUs(3000000));QCOMPARE(QString::fromStdString(cue.text),QStringLiteral("Za\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105 ja\u017a\u0144"));QCOMPARE(projectEndUs(c->project()),TimeUs(12000000));qInfo()<<"Cue style"<<QString::fromStdString(cue.style.fontFamily)<<cue.style.sizeRelative<<cue.style.positionX<<cue.style.positionY<<Qt::hex<<cue.style.color;
    const Id cueId=cue.id; const Project control=c->project();QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(screen("08-before-save.png"));
    QVERIFY(click(w,item("audioInspectorButton"))); auto* cueTile=named(w->contentItem(),QStringLiteral("cue_")+QString::fromStdString(cueId));QVERIFY(cueTile);QVERIFY(click(w,cueTile));QTRY_VERIFY_WITH_TIMEOUT(item("captionInspector"),5000);QVERIFY(screen("08b-cue-style.png"));const QString saved=QDir(dir).filePath("historia.montaz");QVERIFY(click(w,item("saveProjectButton")));auto* saveDialog=w->findChild<QObject*>(QStringLiteral("projectSaveDialog"));QVERIFY(saveDialog);QTRY_VERIFY_WITH_TIMEOUT(saveDialog->property("visible").toBool(),5000);bool accepted=false;QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Zapisz projekt jako"),saved)),10000);QTRY_VERIFY_WITH_TIMEOUT(!document->busy() && QFile::exists(saved) && !document->dirty(),30000);
    w->close();QTRY_VERIFY_WITH_TIMEOUT(!w->isVisible(),5000);QQmlApplicationEngine secondEngine;secondEngine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(secondEngine.rootObjects().size(),1);w=qobject_cast<QQuickWindow*>(secondEngine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();c=w->findChild<app::EditorController*>();document=w->findChild<app::DocumentController*>(QStringLiteral("documentController"));exporter=w->findChild<app::ExportController*>(QStringLiteral("exportController"));QVERIFY(c && document && exporter);
    QVERIFY(click(w,item("openProjectButton")));auto* openDialog=w->findChild<QObject*>(QStringLiteral("projectOpenDialog"));QVERIFY(openDialog);QTRY_VERIFY_WITH_TIMEOUT(openDialog->property("visible").toBool(),5000);accepted=false;QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Otw\u00f3rz projekt"),saved)),10000);QTRY_VERIFY_WITH_TIMEOUT(!document->busy() && c->project()==control,30000);QTRY_VERIFY_WITH_TIMEOUT(!c->checkingSources(),30000);QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && !c->previewImage().isNull() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);QVERIFY(screen("09-reopened.png"));
    auto confirmFrame=[&](int n,int active,const char* image){QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->projectFrameIndex()==n && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);const auto plan=ProjectEvaluator(c->project()).evaluateFrame(n);QVERIFY(plan);QCOMPARE(plan->captions.size(),std::size_t(active));QVERIFY(screen(image));qInfo()<<"UI caption boundary frame"<<n+1<<"active"<<active;};
    QVERIFY(seek(1));confirmFrame(30,1,"09a-caption-31.png");QVERIFY(click(w,item("stepBackwardButton")));confirmFrame(29,0,"09b-caption-30.png");
    QVERIFY(seek(3));confirmFrame(90,0,"09c-caption-91.png");QVERIFY(click(w,item("stepBackwardButton")));confirmFrame(89,1,"09d-caption-90.png");
    QVERIFY(seek(2));QTRY_COMPARE_WITH_TIMEOUT(c->projectFrameIndex(),qint64(60),30000);const QColor bcolor=c->previewImage().pixelColor(c->previewImage().width()/2,c->previewImage().height()/3);QVERIFY(std::abs(bcolor.red()-bcolor.green())<=1 && std::abs(bcolor.green()-bcolor.blue())<=1);QVERIFY(screen("10-frame-61.png"));QVERIFY(click(w,item("stepBackwardButton")));QTRY_COMPARE_WITH_TIMEOUT(c->projectFrameIndex(),qint64(59),30000);const QColor acolor=c->previewImage().pixelColor(c->previewImage().width()/2,c->previewImage().height()/3);QVERIFY(acolor.red()>acolor.blue()+80);QVERIFY(screen("11-frame-60.png"));
    QTRY_VERIFY_WITH_TIMEOUT(tile(bVideo),5000);QVERIFY(click(w,tile(bVideo)));QTRY_VERIFY_WITH_TIMEOUT(item("videoRateField"),5000);QVERIFY(field("videoRateField","1"));QTest::keyClick(w,Qt::Key_Return);QTRY_VERIFY_WITH_TIMEOUT(c->project()!=control,5000);QVERIFY(click(w,item("undoButton")));QTRY_VERIFY_WITH_TIMEOUT(c->project()==control,5000);QVERIFY(click(w,item("redoButton")));QTRY_VERIFY_WITH_TIMEOUT(c->project()!=control,5000);QVERIFY(click(w,item("undoButton")));QTRY_VERIFY_WITH_TIMEOUT(c->project()==control,5000);QVERIFY(screen("12-history-restored.png"));
    for(int mode=0;mode<2;++mode){auto* selector=item("exportCaptionModeSelector");QVERIFY(selector);QVERIFY(click(w,selector));QTest::keyClick(w,Qt::Key_Home);if(mode)QTest::keyClick(w,Qt::Key_Down);QTest::keyClick(w,Qt::Key_Return);QTRY_COMPARE_WITH_TIMEOUT(int(exporter->captionMode()),mode,5000);const QString target=QDir(dir).filePath(mode?"osobny.mp4":"wtopiony.mp4");QVERIFY(click(w,item("exportButton")));auto* dialog=w->findChild<QObject*>(QStringLiteral("exportFileDialog"));QVERIFY(dialog);QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);accepted=false;const QString title=mode?QString::fromUtf8("Wybierz now\u0105 nazw\u0119 filmu z osobnymi napisami SRT"):QString::fromUtf8("Wybierz now\u0105 nazw\u0119 filmu");QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(title,target)),10000);QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy() && exporter->state()==app::ExportController::Succeeded && exporter->destination()==QUrl::fromLocalFile(target),300000);QVERIFY(screen(mode?"14-export-srt.png":"13-export-burn.png"));const QString failure=story::verifyFilm(target,mode==0);QVERIFY2(failure.isEmpty(),qPrintable(failure));const QString ff=QString::fromUtf8(FFMPEG_PATH),probe=QString::fromUtf8(FFPROBE_PATH);QVERIFY(runProcess(probe,{"-v","error","-count_frames","-show_entries","stream=codec_name,width,height,avg_frame_rate,nb_read_frames,sample_rate,channels,start_time,duration","-of","json",target},QDir(dir).filePath(mode?"ffprobe-srt.txt":"ffprobe-burn.txt")));QVERIFY(runProcess(ff,{"-v","error","-xerror","-i",target,"-map","0:v:0","-map","0:a:0","-f","null","-"},QDir(dir).filePath(mode?"ffmpeg-srt.txt":"ffmpeg-burn.txt")));qInfo().noquote()<<"Verified UI export:"<<target;}
    qInfo().noquote()<<"Completed UI story:"<<dir;w->close();
}
QTEST_MAIN(StoryWindowTest)
#include "tst_story_window.moc"
