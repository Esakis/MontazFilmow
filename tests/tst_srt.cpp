#include "storage/Srt.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "core/Append.h"
#include "core/Cue.h"
#include "core/CueAnchor.h"
#include "core/ChangeRate.h"
#include "core/Trim.h"
#include "media/FrameIndex.h"
#include <QElapsedTimer>
#include "app/EditorController.h"
#include "app/ExportController.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QFontMetricsF>
#include <windows.h>
#include <limits>
#include <QDir>
#include <QFile>
#include <QTest>
#include <QUuid>
#include <cmath>

using namespace montaz::core;
using montaz::storage::Srt;

namespace {
QString directory() {
    const auto path = QDir(QString::fromUtf8(SRT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QDir().mkpath(path) ? path : QString();
}
bool writeFile(const QString& path, const QByteArray& bytes) {
    QFile f(path); return f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(bytes) == bytes.size();
}
QByteArray readFile(const QString& path) {
    QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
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
}

class SrtTest : public QObject {
    Q_OBJECT
private slots:
    void encodingAndRoundTrip_data();
    void encodingAndRoundTrip();
    void invalidBlocks();
    void anchoredTimeline();
    void atomicImport();
    void saveProtection();
    void separateExportAndRollback();
    void windowWorkflow();
};

void SrtTest::encodingAndRoundTrip_data() {
    QTest::addColumn<bool>("bom"); QTest::addColumn<bool>("crlf");
    QTest::newRow("utf8-lf") << false << false;
    QTest::newRow("utf8-crlf") << false << true;
    QTest::newRow("bom-lf") << true << false;
    QTest::newRow("bom-crlf") << true << true;
}
void SrtTest::encodingAndRoundTrip() {
    QFETCH(bool,bom); QFETCH(bool,crlf);
    QByteArray bytes=QString::fromUtf8("1\n00:00:02,123 --> 00:00:04,567\nZażółć gęślą\njaźń\n\n2\n00:00:01,001 --> 00:00:03,002\nDrugi\n").toUtf8();
    if(crlf) bytes.replace("\n","\r\n"); if(bom) bytes.prepend("\xef\xbb\xbf");
    const auto parsed=Srt::parse(bytes); QVERIFY2(bool(parsed),qPrintable(parsed.error)); QCOMPARE(parsed.cues.size(),std::size_t(2));
    QCOMPARE(parsed.cues[0].startUs,TimeUs(2123000)); QCOMPARE(parsed.cues[0].endUs,TimeUs(4567000));
    QCOMPARE(QString::fromStdString(parsed.cues[0].text),QString::fromUtf8("Zażółć gęślą\njaźń"));
    QCOMPARE(parsed.cues[1].startUs,TimeUs(1001000)); QCOMPARE(parsed.cues[1].endUs,TimeUs(3002000));
    Project project; project.cues=parsed.cues;
    montaz::storage::SrtFormat format; format.writeBom=bom; format.lineEnding=crlf ? montaz::storage::SrtLineEnding::Crlf : montaz::storage::SrtLineEnding::Lf;
    const auto encoded=Srt::serialize(project,{},format); QCOMPARE(encoded.startsWith("\xef\xbb\xbf"),bom);
    if(crlf) {auto copy=encoded; copy.replace("\r\n",""); QVERIFY(!copy.contains('\n') && !copy.contains('\r'));} else QVERIFY(!encoded.contains('\r'));
    const auto dir=directory(); QVERIFY(!dir.isEmpty()); const auto output=QDir(dir).filePath("format.srt"); Srt::save(project,std::filesystem::path(output.toStdWString()),{}, {}, {},format); QCOMPARE(readFile(output),encoded);
    const auto result=Srt::parse(encoded);
    QVERIFY2(bool(result),qPrintable(result.error)); QCOMPARE(result.cues.size(),std::size_t(2));
    QCOMPARE(QString::fromStdString(result.cues[0].text),QStringLiteral("Drugi"));
    QCOMPARE(QString::fromStdString(result.cues[1].text),QString::fromUtf8("Zażółć gęślą\njaźń"));
    QVERIFY(std::abs(result.cues[0].startUs-1001000)<=1000); QVERIFY(std::abs(result.cues[1].endUs-4567000)<=1000);
}
void SrtTest::invalidBlocks() {
    const QByteArray first("1\n00:00:00,000 --> 00:00:01,000\nOK\n\n");
    const QList<QByteArray> bad={"2\n00:00:02,000 --> 00:00:01,000\nX\n", "2\n00:00:60,000 --> 00:01:01,000\nX\n", "2\n00:00:01.000 --> 00:00:02,000\nX\n"};
    for(const auto& block:bad) { const auto result=Srt::parse(first+block); QVERIFY(!result); QCOMPARE(result.errorBlock,qsizetype(2)); QVERIFY(!result.error.isEmpty()); }
    const auto invalid=Srt::parse(first+QByteArray("2\n00:00:01,000 --> 00:00:02,000\n")+QByteArray("\xc3\x28",2));
    QVERIFY(!invalid); QVERIFY(!invalid.error.isEmpty());
}
void SrtTest::anchoredTimeline() {
    const std::filesystem::path sourcePath(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("silent.mp4").toStdWString());
    const auto probed=montaz::media::probe(sourcePath); QVERIFY2(bool(probed),probed.error.c_str()); Project p; const auto source=probed.source; p.sources.push_back(source);
    auto appended=appendSource(p,source.id); QVERIFY2(appended.project,appended.error.c_str());
    auto cue=addCue(*appended.project,1000000,"pinned",1000000); QVERIFY2(cue.project,cue.error.c_str());
    auto pinned=pinCue(*cue.project,cue.cueId,appended.videoClipId); QVERIFY2(pinned.project,pinned.error.c_str());
    auto rate=changeRate(*pinned.project,appended.videoClipId,1,2); QVERIFY2(rate.project,rate.error.c_str());
    auto out=Srt::parse(Srt::serialize(*rate.project)); QVERIFY2(bool(out),qPrintable(out.error)); QCOMPARE(out.cues.size(),std::size_t(1)); QCOMPARE(out.cues[0].startUs,TimeUs(2000000)); QCOMPARE(out.cues[0].endUs,TimeUs(4000000));
    montaz::media::FrameIndex index(sourcePath); auto wait=[&](std::uint64_t id){QElapsedTimer timer;timer.start();while(timer.elapsed()<30000){auto r=index.takeResult();if(r && r->requestId==id)return *r;QTest::qWait(5);}throw std::runtime_error("Frame index timeout");};
    const auto first=wait(index.at(0)), last=wait(index.at(14)), boundary=wait(index.boundaryAfter(14));
    QVERIFY(first.entry && first.entry->presentationUs && last.entry && last.entry->presentationUs && boundary.boundary);
    const auto point=[](const montaz::media::FrameIndexEntry& e){return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const FrameRange range{first.entry->streamIndex,first.entry->timeBase.num,first.entry->timeBase.den,point(*first.entry),point(*last.entry),{boundary.boundary->pts,boundary.boundary->timeUs}};
    const auto hidden=trimClip(*rate.project,appended.videoClipId,{range,true,true}); QVERIFY2(hidden.project,hidden.error.c_str());
    QVERIFY(!visibleCueRange(*hidden.project,*findCue(*hidden.project,cue.cueId)));
    out=Srt::parse(Srt::serialize(*hidden.project)); QVERIFY2(bool(out),qPrintable(out.error)); QVERIFY(out.cues.empty());
}
void SrtTest::atomicImport() {
    const auto dir=directory(); QVERIFY(!dir.isEmpty()); const auto path=QDir(dir).filePath("bad.srt");
    QVERIFY(writeFile(path,"1\n00:00:00,000 --> 00:00:01,000\nOK\n\n2\n00:00:03,000 --> 00:00:02,000\nBAD\n"));
    montaz::app::EditorController editor; auto cue=addCue(editor.project(),5000000,"existing",1000000); QVERIFY(cue.project); QString error;
    QVERIFY2(editor.apply(*cue.project,&error),qPrintable(error)); const auto before=editor.project();
    QVERIFY(editor.importSrt(QUrl::fromLocalFile(path))); QTRY_VERIFY_WITH_TIMEOUT(!editor.srtBusy(),30000);
    QVERIFY(editor.project()==before); QVERIFY(editor.srtMessage().contains(QStringLiteral("2"))); QVERIFY(editor.undo()); QVERIFY(editor.project().cues.empty());
    QVERIFY(editor.redo()); QVERIFY(editor.project()==before);
    const auto good=QDir(dir).filePath("good.srt"); QVERIFY(writeFile(good,QString::fromUtf8("1\n00:00:01,001 --> 00:00:03,002\nZa\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105\nja\u017a\u0144\n").toUtf8()));
    QVERIFY(editor.importSrt(QUrl::fromLocalFile(good))); QTRY_VERIFY_WITH_TIMEOUT(!editor.srtBusy(),30000);
    QCOMPARE(editor.project().cues.size(),std::size_t(2)); const auto imported=editor.project();
    QVERIFY(editor.undo()); QVERIFY(editor.project()==before); QVERIFY(editor.redo()); QVERIFY(editor.project()==imported);
    qInfo().noquote()<<"Atomic failed and successful import with undo/redo:"<<dir;
}
void SrtTest::saveProtection() {
    const auto dir=directory(); QVERIFY(!dir.isEmpty()); const auto path=QDir(dir).filePath("existing.srt"); const QByteArray original("existing data"); QVERIFY(writeFile(path,original));
    Project p; auto cue=addCue(p,0,"test",1000000); QVERIFY(cue.project); p=*cue.project;
    montaz::exporting::OutputOptions options; options.failAfterBytes=1;
    bool failed=false; try { Srt::save(p,std::filesystem::path(path.toStdWString()),{},options); } catch(const std::exception&) { failed=true; }
    QVERIFY(failed); QCOMPARE(readFile(path),original);
    const std::filesystem::path protectedPath(path.toStdWString()); failed=false;
    try { Srt::save(p,protectedPath,std::span<const std::filesystem::path>(&protectedPath,1)); } catch(const std::exception&) { failed=true; }
    QVERIFY(failed); QCOMPARE(readFile(path),original); qInfo().noquote()<<"Save protection:"<<dir;
}
void SrtTest::separateExportAndRollback() {
    using namespace montaz; using namespace montaz::exporting;
    const auto dir=directory(); QVERIFY(!dir.isEmpty());
    const QString sourcePath=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4");
    const auto source=media::probe(std::filesystem::path(sourcePath.toStdWString())); QVERIFY2(bool(source),source.error.c_str());
    Project p; p.sources.push_back(source.source); const auto appended=appendSource(p,source.source.id); QVERIFY2(appended.project,appended.error.c_str());
    p=*appended.project; p.profile.width=640; p.profile.height=360;
    const auto cue=addCue(p,1001000,"Za\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105\nja\u017a\u0144",1999000); QVERIFY2(cue.project,cue.error.c_str()); p=*cue.project;
    RenderSettings settings; settings.mode=RenderMode::Automatic; settings.captions=CaptionMode::SeparateSrt;
    const auto verify=[&](const std::filesystem::path& file,const RenderResult& result){return verifyOutput(file,p.profile,result);};
    const QString output=QDir(dir).filePath("wynik.mp4"), sidecar=QDir(dir).filePath("wynik.srt");
    const auto result=RenderJob(p,settings).run(std::filesystem::path(output.toStdWString()),verify);
    QVERIFY(result.plan.video.canCopy()); QCOMPARE(result.videoEncoderCalls,std::uint64_t(0)); QVERIFY(result.videoCopiedPackets>0);
    const auto parsed=Srt::parse(readFile(sidecar)); QVERIFY2(bool(parsed),qPrintable(parsed.error)); QCOMPARE(parsed.cues.size(),std::size_t(1));
    QCOMPARE(parsed.cues[0].startUs,TimeUs(1001000)); QCOMPARE(parsed.cues[0].endUs,TimeUs(3000000)); QCOMPARE(QString::fromStdString(parsed.cues[0].text),QString::fromUtf8("Za\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105\nja\u017a\u0144"));
    media::VideoReader input, decoded; QVERIFY(bool(input.open(std::filesystem::path(sourcePath.toStdWString())))); QVERIFY(bool(decoded.open(std::filesystem::path(output.toStdWString()))));
    int count=0; for(;;) { const auto a=input.next(), b=decoded.next(); if(a.status==media::VideoReadStatus::EndOfStream) { QCOMPARE(b.status,media::VideoReadStatus::EndOfStream); break; }
        QVERIFY(a.frame && b.frame); const auto x=render::renderCpuFrame(*a.frame,640,360), y=render::renderCpuFrame(*b.frame,640,360); QVERIFY(x.pixels==y.pixels); ++count; }
    QCOMPARE(count,150); const auto originalVideo=readFile(output),originalSrt=readFile(sidecar); QVERIFY(!originalVideo.isEmpty() && !originalSrt.isEmpty());
    bool failed=false; try { (void)RenderJob(p,settings).run(std::filesystem::path(output.toStdWString()),verify); } catch(const std::exception&) {failed=true;}
    QVERIFY(failed); QCOMPARE(readFile(output),originalVideo); QCOMPARE(readFile(sidecar),originalSrt);
    const QString race=QDir(dir).filePath("race.mp4"), raceSrt=QDir(dir).filePath("race.srt"); const QByteArray intruder("other process data"); bool injected=false;
    failed=false; try { (void)RenderJob(p,settings).run(std::filesystem::path(race.toStdWString()),[&](const auto& file,const auto& res){
        if(!verify(file,res)) return false; injected=writeFile(race,intruder); return injected; }); } catch(const std::exception&) {failed=true;}
    QVERIFY(injected); QVERIFY(failed); QCOMPARE(readFile(race),intruder); QVERIFY(!QFile::exists(raceSrt));
    const QString deny=QDir(dir).filePath("deny.mp4"); auto denied=settings; denied.srtOutputOptions.failAfterBytes=1; failed=false;
    try { (void)RenderJob(p,denied).run(std::filesystem::path(deny.toStdWString()),verify); } catch(const std::exception&) {failed=true;}
    QVERIFY(failed); QVERIFY(!QFile::exists(deny)); QVERIFY(!QFile::exists(QDir(dir).filePath("deny.srt")));
    std::stop_source stop; stop.request_stop(); failed=false; const QString cancelled=QDir(dir).filePath("cancel.mp4");
    try { (void)RenderJob(p,settings).run(std::filesystem::path(cancelled.toStdWString()),verify,{}, {},stop.get_token()); } catch(const std::exception&) {failed=true;}
    QVERIFY(failed); QVERIFY(!QFile::exists(cancelled)); QVERIFY(!QFile::exists(QDir(dir).filePath("cancel.srt")));
    qInfo().noquote()<<"Separate SRT, 150 decoded identical frames, copy and rollback:"<<dir;
}
void SrtTest::windowWorkflow() {
    using namespace montaz; const auto dir=directory(); QVERIFY(!dir.isEmpty());
    const QString imported=QDir(dir).filePath("import.srt"),saved=QDir(dir).filePath("zapis.srt"),output=QDir(dir).filePath("film.mp4");
    QVERIFY(writeFile(imported,QString::fromUtf8("1\n00:00:01,001 --> 00:00:03,002\nZa\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105\nja\u017a\u0144\n").toUtf8()));
    QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml"))); QCOMPARE(engine.rootObjects().size(),1);
    auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w); w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate();
    auto* editor=w->findChild<app::EditorController*>(); auto* exporter=w->findChild<app::ExportController*>(QStringLiteral("exportController")); QVERIFY(editor && exporter);
    const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"); editor->importUrls({QUrl::fromLocalFile(source)});
    QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(),30000); QCOMPARE(editor->sourceModel()->rowCount(),1);
    const auto id=editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(editor->appendSource(id));
    auto button=[&](const char* n){return named(w->contentItem(),QString::fromLatin1(n));};
    const char* controls[]={"newProjectButton","openProjectButton","saveProjectButton","saveProjectAsButton","projectFileName","audioInspectorButton","undoButton","redoButton","exportEncoderSelector","exportCaptionModeSelector","exportButton"};
    QRectF previous; for(const auto* name:controls) { auto* item=button(name); QVERIFY2(item,name); const QRectF box(item->mapToScene(QPointF(0,0)),QSizeF(item->width(),item->height()));
        qInfo()<<"Toolbar"<<name<<box; QVERIFY2(box.width()>0 && box.left()>=0 && box.right()<=w->width(),name); if(!previous.isNull()) QVERIFY2(previous.right()<=box.left()+0.5,name); previous=box; }

    auto* filename=button("projectFileName"); QVERIFY(filename); const auto displayed=filename->property("text").toString(); const auto font=filename->property("font").value<QFont>(); const auto required=QFontMetricsF(font).horizontalAdvance(displayed)+filename->property("leftPadding").toReal()+filename->property("rightPadding").toReal();
    qInfo()<<"Project name text and width:"<<displayed<<filename->width()<<"needed"<<required; QVERIFY(displayed.contains(QStringLiteral("Bez nazwy"))); QVERIFY(filename->width()>=required); QVERIFY(!filename->property("truncated").toBool());
    QVERIFY(click(w,button("cueMenuButton"))); QTRY_VERIFY_WITH_TIMEOUT(button("importSrtAction"),5000); QVERIFY(click(w,button("importSrtAction")));
    auto* dialog=w->findChild<QObject*>(QStringLiteral("importSrtDialog")); QVERIFY(dialog); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);
    bool accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Wybierz napisy SRT do importu"),imported)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->srtBusy() && editor->project().cues.size()==1,30000);
    QCOMPARE(QString::fromStdString(editor->project().cues[0].text),QString::fromUtf8("Za\u017c\u00f3\u0142\u0107 g\u0119\u015bl\u0105\nja\u017a\u0144"));
    QVERIFY(editor->selectCue(QString::fromStdString(editor->project().cues[0].id))); QVERIFY(click(w,button("cueMenuButton"))); QTRY_VERIFY_WITH_TIMEOUT(button("editCueAction"),5000); QVERIFY(click(w,button("editCueAction")));
    QTRY_VERIFY_WITH_TIMEOUT(button("srtStyleNotice"),5000); QVERIFY(button("srtStyleNotice")->property("text").toString().contains(QStringLiteral("SRT"))); QVERIFY(w->grabWindow().save(QDir(dir).filePath("styl.png"))); QVERIFY(click(w,button("cancelCueButton")));

    QVERIFY(click(w,button("cueMenuButton"))); QTRY_VERIFY_WITH_TIMEOUT(button("saveSrtAction"),5000); QVERIFY(click(w,button("saveSrtAction")));
    dialog=w->findChild<QObject*>(QStringLiteral("saveSrtDialog")); QVERIFY(dialog); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);
    accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Zapisz tekst i czasy napis\u00f3w SRT"),saved)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->srtBusy() && editor->srtMessage().contains(QStringLiteral("Zapisano")),30000); QVERIFY(QFile::exists(saved)); const auto restored=Srt::parse(readFile(saved)); QVERIFY(restored); QCOMPARE(restored.cues.size(),std::size_t(1));
    QCOMPARE(restored.cues[0].startUs,TimeUs(1001000)); QCOMPARE(restored.cues[0].endUs,TimeUs(3002000));
    QVERIFY(editor->requestPreview(1500000)); QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() && editor->frameRevision()==editor->documentRevision() && editor->frameGeneration()==editor->requestGeneration(),30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("import.png")));
    auto* choice=button("exportCaptionModeSelector"); QVERIFY(choice); QVERIFY(click(w,choice)); QTest::keyClick(w,Qt::Key_Down); QTest::keyClick(w,Qt::Key_Return); QTRY_VERIFY_WITH_TIMEOUT(exporter->separateSrt(),5000);
    QVERIFY(click(w,button("exportButton"))); dialog=w->findChild<QObject*>(QStringLiteral("exportFileDialog")); QVERIFY(dialog); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);
    accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Wybierz now\u0105 nazw\u0119 filmu z osobnymi napisami SRT"),output)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy() && exporter->state()==app::ExportController::Succeeded,120000);
    QVERIFY(QFile::exists(output)); QVERIFY2(exporter->videoPlan().contains(QString::fromUtf8("kopi"),Qt::CaseInsensitive),qPrintable(exporter->videoPlan()));
    media::VideoReader originalVideo, exportedVideo; QVERIFY(bool(originalVideo.open(std::filesystem::path(source.toStdWString())))); QVERIFY(bool(exportedVideo.open(std::filesystem::path(output.toStdWString()))));
    int frames=0; for(;;) {const auto a=originalVideo.next(),b=exportedVideo.next(); if(a.status==media::VideoReadStatus::EndOfStream){QCOMPARE(b.status,media::VideoReadStatus::EndOfStream);break;} QVERIFY(a.frame && b.frame); const auto x=render::renderCpuFrame(*a.frame,640,360),y=render::renderCpuFrame(*b.frame,640,360); QVERIFY(x.pixels==y.pixels); ++frames;} QCOMPARE(frames,150); qInfo()<<"GUI export copied and decoded identical frames:"<<frames<<exporter->videoPlan();
    const auto exported=Srt::parse(readFile(QDir(dir).filePath("film.srt"))); QVERIFY(exported); QCOMPARE(exported.cues.size(),std::size_t(1)); QCOMPARE(exported.cues[0].startUs,TimeUs(1001000)); QCOMPARE(exported.cues[0].endUs,TimeUs(3002000));
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("eksport.png"))); qInfo().noquote()<<"SRT window import, save and separate export:"<<dir; w->close();
}
QTEST_MAIN(SrtTest)
#include "tst_srt.moc"
