#include "storage/ProjectJson.h"
#include "core/Append.h"
#include "core/Split.h"
#include "core/Trim.h"
#include "core/Evaluate.h"
#include "export/VideoEncoder.h"
#include "media/Probe.h"
#include "media/FrameIndex.h"
#include "media/VideoReader.h"
#include "audio/AudioMixer.h"
#include "render/CpuFrame.h"
#include "app/DocumentController.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSignalSpy>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <limits>
#include <windows.h>

using montaz::core::Project;
using montaz::storage::ProjectJson;

namespace {
QString testDirectory()
{
    const QString path = QDir(QString::fromUtf8(PROJECT_IO_OUTPUT_PATH))
        .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QDir().mkpath(path) ? path : QString();
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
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

class ProjectIoTest : public QObject {
    Q_OBJECT
private slots:
    void roundTrip();
    void legacyT53Migration();
    void invalidInput();
    void identityAndProtection();
    void realMediaRoundTrip();
    void documentLifecycle();
    void windowWorkflow();
    void fullTwoFrameRoundTrip();
};

void ProjectIoTest::fullTwoFrameRoundTrip()
{
    using namespace montaz; using namespace montaz::core;
    const QString dir=testDirectory(); QVERIFY(!dir.isEmpty()); qInfo().noquote()<<"T38 dwie klatki:"<<dir;
    const auto input=std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4")).toStdWString());
    const auto metadata=media::probe(input); QVERIFY2(bool(metadata),metadata.error.c_str());
    media::VideoReader reader; QVERIFY(bool(reader.open(input)));
    const auto first=reader.seekByIndex(148),last=reader.seekByIndex(149); const auto end=reader.boundaryAfter(149);
    QVERIFY(first.frame && last.frame && end.boundary && first.frame->presentationUs && last.frame->presentationUs);
    const auto point=[](const media::VideoFrame& f){return SourceFramePoint{f.presentationIndex,f.pts,f.presentationPts,*f.presentationUs};};
    const FrameRange range{first.frame->streamIndex,first.frame->timeBase.num,first.frame->timeBase.den,point(*first.frame),point(*last.frame),{end.boundary->pts,end.boundary->timeUs}};
    Project source; source.sources={metadata.source}; const auto selection=appendFrameRange(source,metadata.source.id,range); QVERIFY2(selection.ok(),selection.error.c_str());
    source=*selection.project; source.profile.width=640; source.profile.height=360;
    const auto output=std::filesystem::path(QDir(dir).filePath(QStringLiteral("dwie.mp4")).toStdWString());
    const auto verify=[](const std::filesystem::path& partial) { media::VideoReader r; if(!r.open(partial)) return false;
        return r.next().frame && r.next().frame && r.next().status==media::VideoReadStatus::EndOfStream; };
    QCOMPARE(exporting::exportVideoOnly(source,output,verify),std::int64_t(2));
    const auto shortSource=media::probe(output); QVERIFY2(bool(shortSource),shortSource.error.c_str());
    Project project; project.sources={shortSource.source};
    for(int i=0;i<3;++i) {const auto appended=appendSource(project,shortSource.source.id); QVERIFY2(appended.ok(),appended.error.c_str()); project=*appended.project;}
    int exactEnds=0; for(const auto& clip:project.clips) if(clip.track==TrackKind::Video) {
        QVERIFY(clip.metadataSourceEnd); QVERIFY(clip.metadataSourceEnd->fraction==Submicrosecond(2,3)); ++exactEnds;
    } QCOMPARE(exactEnds,3);
    QCOMPARE(projectEndUs(project),TimeUs(200000));
    const auto path=QDir(dir).filePath(QStringLiteral("trzy.montaz")); const auto saved=ProjectJson::save(project,path); QVERIFY2(saved,qPrintable(saved.error));
    const auto loaded=ProjectJson::load(path); QVERIFY2(loaded,qPrintable(loaded.error)); QVERIFY(loaded.project && *loaded.project==project);
    QCOMPARE(projectEndUs(*loaded.project),TimeUs(200000)); ProjectEvaluator evaluator(*loaded.project); media::VideoReader decoded; QVERIFY(bool(decoded.open(output)));
    for(int n=0;n<6;++n) {const auto plan=evaluator.evaluateFrame(n); QVERIFY(plan && plan->video);
        const auto frame=media::readPlannedVideoFrame(decoded,plan->video->clip); QVERIFY2(frame.frame,frame.error.c_str());
        QCOMPARE(frame.frame->presentationIndex,std::int64_t(n%2));
        const auto cpu=render::renderCpuFrame(*frame.frame,640,360); const QImage image(cpu.pixels.data(),cpu.width,cpu.height,cpu.stride,QImage::Format_ARGB32);
        int number=0; for(int bit=0;bit<8;++bit) {int sum=0; const int x=36+bit*48,y=320;
            for(int dy=-1;dy<=1;++dy) for(int dx=-1;dx<=1;++dx) sum+=qGray(image.pixel(x+dx,y+dy));
            const int gray=sum/9; QVERIFY(gray<70 || gray>180); if(gray>180) number|=1<<bit; }
        QCOMPARE(number,149+n%2);
    }
    QVERIFY(!evaluator.evaluateFrame(6)); qInfo()<<"3x 2 klatki, 200000 us, numery 149 150 149 150 149 150";
}

void ProjectIoTest::windowWorkflow()
{
    using namespace montaz; const QString dir=testDirectory(); QVERIFY(!dir.isEmpty()); qInfo().noquote()<<"T38 okno:"<<dir;
    QQmlApplicationEngine engine; engine.setInitialProperties({{QStringLiteral("confirmUnsavedOnClose"),true}});
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
    w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,5000)); w->requestActivate(); QTest::qWait(150);
    auto* editor=w->findChild<app::EditorController*>(); auto* document=w->findChild<app::DocumentController*>(QStringLiteral("documentController")); QVERIFY(editor && document);
    const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4"));
    editor->importUrls({QUrl::fromLocalFile(source)}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(),30000); QCOMPARE(editor->sourceModel()->rowCount(),1);
    const auto id=editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(editor->appendSource(id));
    const auto original=editor->project(); QVERIFY(document->dirty());
    auto button=[&](const char* n){return named(w->contentItem(),QString::fromLatin1(n));};
    auto* saveDialog=w->findChild<QObject*>(QStringLiteral("projectSaveDialog")); auto* openDialog=w->findChild<QObject*>(QStringLiteral("projectOpenDialog")); QVERIFY(saveDialog && openDialog);
    const QString first=QDir(dir).filePath(QStringLiteral("pierwszy.montaz")), second=QDir(dir).filePath(QStringLiteral("drugi.montaz"));
    QVERIFY(click(w,button("saveProjectButton"))); QTRY_VERIFY_WITH_TIMEOUT(saveDialog->property("visible").toBool(),5000);
    bool accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Zapisz projekt jako"),first)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(first) && !document->busy() && !document->dirty(),30000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("zapisano.png"))));
    QVERIFY(click(w,button("saveProjectAsButton"))); QTRY_VERIFY_WITH_TIMEOUT(saveDialog->property("visible").toBool(),5000);
    accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Zapisz projekt jako"),second)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(second) && !document->busy(),30000);
    QVERIFY(editor->appendSource(id)); QVERIFY(document->dirty()); QTest::keyClick(w,Qt::Key_S,Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(!document->busy() && !document->dirty(),30000);
    QVERIFY(editor->appendSource(id)); const auto changed=editor->project(); QVERIFY(document->dirty());
    QVERIFY(click(w,button("newProjectButton"))); QTRY_VERIFY_WITH_TIMEOUT(button("unsavedCancelButton"),5000);
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("ostrzezenie.png"))));
    QVERIFY(click(w,button("unsavedCancelButton"))); QVERIFY(editor->project()==changed);
    QVERIFY(click(w,button("newProjectButton"))); QTRY_VERIFY_WITH_TIMEOUT(button("unsavedDiscardButton"),5000);
    QVERIFY(click(w,button("unsavedDiscardButton"))); QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.empty(),5000);
    QVERIFY(click(w,button("openProjectButton"))); QTRY_VERIFY_WITH_TIMEOUT(openDialog->property("visible").toBool(),5000);
    accepted=false; QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(QString::fromUtf8("Otwórz projekt"),first)),10000);
    QTRY_VERIFY_WITH_TIMEOUT(!document->busy() && editor->project()==original,30000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->checkingSources(),30000);
    QCOMPARE(editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::StatusRole).toInt(),int(app::SourceModel::Ready));
    QVERIFY(editor->project()==original); QVERIFY(!document->dirty());
    QVERIFY(w->grabWindow().save(QDir(dir).filePath(QStringLiteral("otworzono.png"))));
    const auto restoredId=editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor->appendSource(restoredId)); w->close(); QTRY_VERIFY_WITH_TIMEOUT(button("unsavedCancelButton"),5000);
    QVERIFY(click(w,button("unsavedCancelButton"))); QVERIFY(w->isVisible());
    w->close(); QTRY_VERIFY_WITH_TIMEOUT(button("unsavedDiscardButton"),5000); QVERIFY(click(w,button("unsavedDiscardButton")));
    QTRY_VERIFY_WITH_TIMEOUT(!w->isVisible(),5000);
}

void ProjectIoTest::documentLifecycle()
{
    using namespace montaz; const QString dir=testDirectory(); QVERIFY(!dir.isEmpty());
    app::EditorController editor; app::DocumentController document; document.setEditor(&editor);
    const auto source=QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4"));
    editor.importUrls({QUrl::fromLocalFile(source)}); QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),30000);
    QCOMPARE(editor.sourceModel()->rowCount(),1);
    const auto id=editor.sourceModel()->data(editor.sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();
    QVERIFY(editor.appendSource(id)); const auto original=editor.project(); QVERIFY(document.dirty());
    const auto path=QDir(dir).filePath(QStringLiteral("projekt.montaz")); document.saveAs(); document.saveFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000); QVERIFY2(document.error().isEmpty(),qPrintable(document.error()));
    QVERIFY(!document.dirty()); QVERIFY(QFile::exists(path));
    const auto savedBytes=readFile(path); QVERIFY(!savedBytes.isEmpty());
    app::ExportController exporter; document.setExporter(&exporter);
    QVERIFY(!exporter.start(&editor,QUrl::fromLocalFile(path),document.fileUrl())); QCOMPARE(readFile(path),savedBytes);
    const auto alias=QDir(dir).filePath(QStringLiteral("projekt-alias.mp4"));
    QVERIFY(CreateHardLinkW(QDir::toNativeSeparators(alias).toStdWString().c_str(),QDir::toNativeSeparators(path).toStdWString().c_str(),nullptr));
    const bool started=exporter.start(&editor,QUrl::fromLocalFile(alias),document.fileUrl());
    if(started) QTRY_VERIFY_WITH_TIMEOUT(!exporter.busy(),30000);
    QCOMPARE(exporter.state(),app::ExportController::Failed); QCOMPARE(readFile(path),savedBytes); QCOMPARE(readFile(alias),savedBytes);
    document.save(); QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000); QVERIFY(!document.error().isEmpty());
    QCOMPARE(readFile(path),savedBytes); QVERIFY(QFile::remove(alias)); QVERIFY(!QFile::exists(alias));
    document.saveFile(QUrl::fromLocalFile(QDir(dir).filePath(QStringLiteral("brak/podfolder/projekt.montaz"))));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000); QVERIFY(!document.error().isEmpty());
    QVERIFY(editor.project()==original); QCOMPARE(readFile(path),savedBytes); QVERIFY(!document.dirty());
    QVERIFY(editor.appendSource(id)); QVERIFY(document.dirty());
    QVERIFY(editor.undo()); QVERIFY(!document.dirty()); QVERIFY(editor.project()==original);
    QVERIFY(editor.redo()); QVERIFY(document.dirty());
    QSignalSpy warning(&document,&app::DocumentController::unsavedChangesRequested);
    document.newDocument(); QCOMPARE(warning.size(),1); document.resolveUnsaved(app::DocumentController::Cancel);
    QVERIFY(document.dirty());
    document.newDocument(); QCOMPARE(warning.size(),2); document.resolveUnsaved(app::DocumentController::Save);
    QVERIFY(document.busy()); QVERIFY(editor.appendSource(id)); const auto modified=editor.project();
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && warning.size()==3,30000); QVERIFY(document.dirty());
    QVERIFY(editor.project()==modified); document.resolveUnsaved(app::DocumentController::Cancel);
    const auto invalid=QDir(dir).filePath(QStringLiteral("bad.montaz")); QFile bad(invalid); QVERIFY(bad.open(QIODevice::WriteOnly|QIODevice::NewOnly)); QVERIFY(bad.write("{broken")>0); bad.close();
    document.openFile(QUrl::fromLocalFile(invalid)); QCOMPARE(warning.size(),4); document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000); QVERIFY(!document.error().isEmpty()); QVERIFY(editor.project()==modified);
    document.openFile(QUrl::fromLocalFile(path)); QCOMPARE(warning.size(),5); document.resolveUnsaved(app::DocumentController::Discard);
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000); QVERIFY2(document.error().isEmpty(),qPrintable(document.error()));
    QCOMPARE(editor.project().clips.size(),size_t(4)); QVERIFY(!document.dirty()); QVERIFY(!editor.canUndo());
    document.newDocument(); QVERIFY(editor.project().clips.empty()); QVERIFY(editor.project().sources.empty()); QVERIFY(!document.dirty());
    qInfo().noquote()<<"T38 dokument:"<<dir;
}

void ProjectIoTest::realMediaRoundTrip()
{
    using namespace montaz; using namespace montaz::core;
    const QString dir=testDirectory(); QVERIFY(!dir.isEmpty()); qInfo().noquote()<<"T38 dowody:"<<dir;
    const auto file=[](const char* n){return std::filesystem::path(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(n)).toStdWString());};
    const auto a=media::probe(file("A.mp4")), b=media::probe(file("B.mp4")), v=media::probe(file("t17-numbered-vfr.mp4"));
    QVERIFY2(bool(a),a.error.c_str()); QVERIFY2(bool(b),b.error.c_str()); QVERIFY2(bool(v),v.error.c_str());
    Project project; project.sources={a.source,b.source,v.source};
    auto first=appendSource(project,a.source.id); QVERIFY2(first.ok(),first.error.c_str());
    auto second=appendSource(*first.project,b.source.id); QVERIFY2(second.ok(),second.error.c_str());
    auto third=appendSource(*second.project,v.source.id); QVERIFY2(third.ok(),third.error.c_str());
    auto split=splitClip(*third.project,first.videoClipId,2020000); QVERIFY2(split.project,split.error.c_str());
    media::FrameIndex index(file("B.mp4"));
    const auto wait=[&](std::uint64_t id){QElapsedTimer t; t.start(); while(t.elapsed()<30000){auto r=index.takeResult(); if(r && r->requestId==id) return *r; QTest::qWait(5);} throw std::runtime_error("Brak odpowiedzi indeksu");};
    const auto in=wait(index.at(30)), out=wait(index.at(119)), end=wait(index.boundaryAfter(119));
    QVERIFY(in.entry && out.entry && end.boundary && in.entry->presentationUs && out.entry->presentationUs);
    const auto point=[](const media::FrameIndexEntry& e){return SourceFramePoint{e.presentationIndex,e.pts,e.bestEffortTimestamp,*e.presentationUs};};
    const FrameRange range{in.entry->streamIndex,in.entry->timeBase.num,in.entry->timeBase.den,point(*in.entry),point(*out.entry),{end.boundary->pts,end.boundary->timeUs}};
    auto trimmed=trimClip(*split.project,second.videoClipId,{range,true,true}); QVERIFY2(trimmed.project,trimmed.error.c_str());
    const auto oneEnd=wait(index.boundaryAfter(30)); QVERIFY(oneEnd.boundary);
    const FrameRange one{in.entry->streamIndex,in.entry->timeBase.num,in.entry->timeBase.den,point(*in.entry),point(*in.entry),{oneEnd.boundary->pts,oneEnd.boundary->timeUs}};
    const auto fractional=appendFrameRange(*trimmed.project,b.source.id,one); QVERIFY2(fractional.ok(),fractional.error.c_str());
    const Project before=*fractional.project;
    const auto fractionClip=std::find_if(before.clips.begin(),before.clips.end(),[&](const Clip& c){return c.id==fractional.videoClipId;});
    QVERIFY(fractionClip!=before.clips.end());
    QVERIFY(subtractPreciseTime(clipEndTime(*fractionClip),{fractionClip->startUs,fractionClip->startFraction})==(PreciseTimeUs{33333,Submicrosecond(1,3)}));
    bool anchor=false,timing=false; for(const auto& clip:before.clips) { anchor|=clip.sourceAnchor && clip.sourceAnchor->audioEndUs.has_value(); timing|=clip.trimTiming.has_value(); }
    QVERIFY(anchor); QVERIFY(timing);
    const QString path=QDir(dir).filePath(QString::fromUtf8("montaż-źródła.montaz"));
    const auto saved=ProjectJson::save(before,path); QVERIFY2(saved,qPrintable(saved.error));
    const auto json=QJsonDocument::fromJson(readFile(path)).object(); QVERIFY(!json.isEmpty());
    const auto profile=json.value(QStringLiteral("profile")).toObject();
    QVERIFY2(profile.value(QStringLiteral("fpsNum")).isDouble(),"profile.fpsNum musi być liczbą JSON");
    QVERIFY2(profile.value(QStringLiteral("fpsDen")).isDouble(),"profile.fpsDen musi być liczbą JSON");
    QCOMPARE(profile.value(QStringLiteral("fpsNum")).toInt(),before.profile.fpsNum);
    QCOMPARE(profile.value(QStringLiteral("fpsDen")).toInt(),before.profile.fpsDen);
    const auto sources=json.value(QStringLiteral("sources")).toArray(); QVERIFY(!sources.isEmpty());
    const auto sourceJson=sources[0].toObject();
    QVERIFY(sourceJson.value(QStringLiteral("fpsNum")).isDouble()); QVERIFY(sourceJson.value(QStringLiteral("fpsDen")).isDouble());
    QVERIFY(sourceJson.value(QStringLiteral("durationUs")).isString());
    const auto streams=sourceJson.value(QStringLiteral("streams")).toArray(); QVERIFY(!streams.isEmpty());
    const auto stream=streams[0].toObject(); QVERIFY(stream.value(QStringLiteral("fpsNum")).isDouble()); QVERIFY(stream.value(QStringLiteral("fpsDen")).isDouble());
    QVERIFY(stream.value(QStringLiteral("startPts")).isNull() || stream.value(QStringLiteral("startPts")).isString());
    const auto clips=json.value(QStringLiteral("clips")).toArray(); QVERIFY(!clips.isEmpty());
    const auto clip=clips[0].toObject(); QVERIFY(clip.value(QStringLiteral("rateNum")).isDouble()); QVERIFY(clip.value(QStringLiteral("rateDen")).isDouble());
    QVERIFY(clip.value(QStringLiteral("startUs")).isString()); const auto parts=clip.value(QStringLiteral("startFraction")).toArray();
    QCOMPARE(parts.size(),2); QVERIFY(parts[0].isDouble() && parts[1].isDouble());
    const auto loaded=ProjectJson::load(path); QVERIFY2(loaded,qPrintable(loaded.error)); QVERIFY(loaded.project); QVERIFY(*loaded.project==before);
    audio::AudioMixer original(before), restored(*loaded.project);
    for(const std::int64_t sample:{std::int64_t(0),std::int64_t(96000),std::int64_t(288000),std::int64_t(528000)}) {
        const auto x=original.read(sample,4096), y=restored.read(sample,4096); QVERIFY2(bool(x),x.error.c_str()); QVERIFY2(bool(y),y.error.c_str()); QCOMPARE(x.samples,y.samples);
    }
    ProjectEvaluator e1(before),e2(*loaded.project);
    int decodedFrames=0,gaps=0;
    for(const int n:{0,59,60,149,150,180,239,300,330}) {
        const auto x=e1.evaluateFrame(n),y=e2.evaluateFrame(n); QVERIFY(x && y); QCOMPARE(bool(x->video),bool(y->video));
        if(!x->video) { ++gaps; continue; }
        const auto it=std::find_if(before.sources.begin(),before.sources.end(),[&](const Source& s){return s.id==x->video->clip.sourceId;}); QVERIFY(it!=before.sources.end());
        media::VideoReader reader; QVERIFY(bool(reader.open(it->path)));
        const auto p=media::readPlannedVideoFrame(reader,x->video->clip),q=media::readPlannedVideoFrame(reader,y->video->clip);
        QVERIFY2(p.frame,p.error.c_str()); QVERIFY2(q.frame,q.error.c_str()); QCOMPARE(p.frame->presentationIndex,q.frame->presentationIndex); ++decodedFrames;
    }
    QVERIFY(decodedFrames>=7); qInfo()<<"A+B+VFR split I/O, 4 okna PCM, numery"<<decodedFrames<<"przerwy"<<gaps;
    Project large; auto source=a.source; QVERIFY(!source.streams.empty());
    source.streams[0].startPts=std::int64_t(9007199254740993LL); large.sources={source};
    QString error; const auto encoded=ProjectJson::encode(large,path,&error); QVERIFY2(!encoded.isEmpty(),qPrintable(error));
    QVERIFY(encoded.contains("9007199254740993")); const auto decoded=ProjectJson::decode(encoded,path);
    QVERIFY2(decoded,qPrintable(decoded.error)); QVERIFY(decoded.project); QVERIFY(*decoded.project==large);
}

void ProjectIoTest::roundTrip()
{
    const QString dir = testDirectory();
    QVERIFY(!dir.isEmpty());
    const QString path = QDir(dir).filePath(QString::fromUtf8("projekt zażółć.montaz"));
    Project project;
    project.profile.width = 1280;
    project.profile.height = 720;
    project.profile.fpsNum = 30000;
    project.profile.fpsDen = 1001;
    project.profile.fit = montaz::core::Fit::Cover;
    project.tracks.at(2).muted = true;
    montaz::core::Cue first;
    first.startUs = 1234567; first.endUs = 2234567;
    first.text = "Zażółć gęślą jaźń"; first.style.fontFamily = "Arial";
    montaz::core::Cue second;
    second.startUs = 3000000; second.endUs = 4000000; second.text = "Drugi napis";
    project.cues = {first, second};

    const auto saved = ProjectJson::save(project, path);
    QVERIFY2(saved, qPrintable(saved.error));
    QVERIFY(saved.identity);
    const QByteArray bytes = readFile(path);
    QVERIFY(!bytes.isEmpty());
    QJsonParseError parseError;
    const auto json = QJsonDocument::fromJson(bytes, &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    QVERIFY(json.isObject());
    QCOMPARE(json.object().value("schemaVersion").toInt(), 1);
    const auto loaded = ProjectJson::load(path);
    QVERIFY2(loaded, qPrintable(loaded.error));
    QVERIFY(loaded.project.has_value());
    QVERIFY(loaded.identity);
    QVERIFY(*loaded.project == project);
}

void ProjectIoTest::legacyT53Migration()
{
    using namespace montaz;
    const QString dir = testDirectory(); QVERIFY(!dir.isEmpty());
    const QString original = QDir(dir).filePath("t53-original.montaz");
    QVERIFY(QFile::copy(QString::fromUtf8(LEGACY_STORY_PATH), original));
    const auto originalBytes = readFile(original);
    QVERIFY(!originalBytes.isEmpty());
    const auto originalHash = QCryptographicHash::hash(originalBytes, QCryptographicHash::Sha256).toHex();
    QCOMPARE(originalHash, QByteArray("1c482358499c885aeb770ba4dfc0da4296385da9c7a109c9142f475ff6820ae0"));
    const auto loaded = ProjectJson::load(original);
    QVERIFY2(loaded, qPrintable(loaded.error)); QVERIFY(loaded.project.has_value());
    auto project = *loaded.project;
    QCOMPARE(project.schemaVersion, 1);
    QCOMPARE(project.sources.size(), std::size_t(3));
    QCOMPARE(project.clips.size(), std::size_t(6));
    QCOMPARE(project.cues.size(), std::size_t(1));
    QCOMPARE(QString::fromStdString(project.cues.front().text), QStringLiteral("Zażółć gęślą jaźń"));
    for (const auto &source : project.sources) QVERIFY(std::filesystem::exists(source.path));
    media::VideoReader reader;
    QVERIFY(bool(reader.open(project.sources.front().path)));
    const auto frame = reader.seekByIndex(30);
    QVERIFY(frame.frame && frame.frame->presentationIndex == 30);
    const QString roundTrip = QDir(dir).filePath("roundtrip.montaz");
    const auto saved = ProjectJson::save(project, roundTrip);
    QVERIFY2(saved, qPrintable(saved.error));
    const auto reopened = ProjectJson::load(roundTrip);
    QVERIFY2(reopened, qPrintable(reopened.error)); QVERIFY(reopened.project.has_value());
    QVERIFY(*reopened.project == project);
    QVERIFY(readFile(original) == originalBytes);
    const auto originalJson = QJsonDocument::fromJson(originalBytes);
    const auto savedJson = QJsonDocument::fromJson(readFile(roundTrip));
    QVERIFY(originalJson.isObject() && savedJson.isObject());
    QVERIFY2(originalJson.object() == savedJson.object(),
             "Neutralny zapis projektu T53 zmienił strukturę JSON zgodną z 0.1.0");

    const auto layer = core::appendVideoLayerClip(project, project.sources.front().id, 2, 0);
    QVERIFY2(layer.ok(), layer.error.c_str()); project = *layer.project;
    auto video = std::find_if(project.clips.begin(), project.clips.end(), [](const auto &clip) { return clip.track == core::TrackKind::Video; });
    QVERIFY(video != project.clips.end());
    video->effects.exposureEv = 0.5; video->effects.saturation = 1.2;
    video->videoTransform.x = 0.1; video->videoTransform.scale = 0.8;
    auto audio = std::find_if(project.clips.begin(), project.clips.end(), [](const auto &clip) { return clip.track == core::TrackKind::Music; });
    QVERIFY(audio != project.clips.end()); audio->audio.noiseReduction = 0.4;
    const QString extended = QDir(dir).filePath("extended.montaz");
    const auto extendedSave = ProjectJson::save(project, extended);
    QVERIFY2(extendedSave, qPrintable(extendedSave.error));
    const auto extendedLoad = ProjectJson::load(extended);
    QVERIFY2(extendedLoad, qPrintable(extendedLoad.error)); QVERIFY(extendedLoad.project.has_value());
    QVERIFY(*extendedLoad.project == project);
    QVERIFY(readFile(original) == originalBytes);

    auto future = QJsonDocument::fromJson(originalBytes).object();
    future.insert("schemaVersion", ProjectJson::schemaVersion + 1);
    const QString futurePath = QDir(dir).filePath("future.montaz");
    QFile futureFile(futurePath); QVERIFY(futureFile.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    const auto futureBytes = QJsonDocument(future).toJson();
    QCOMPARE(futureFile.write(futureBytes), qint64(futureBytes.size())); futureFile.close();
    const auto rejected = ProjectJson::load(futurePath);
    QVERIFY(!rejected); QVERIFY(!rejected.error.isEmpty());
    QCOMPARE(readFile(futurePath), futureBytes);
    QCOMPARE(QCryptographicHash::hash(readFile(original), QCryptographicHash::Sha256).toHex(), originalHash);
    qInfo().noquote() << "R30 T53 synthetic 0.1.0 migration:" << dir << "SHA256" << originalHash;
}
void ProjectIoTest::invalidInput()
{
    const QString dir = testDirectory();
    QVERIFY(!dir.isEmpty());
    const QString path = QDir(dir).filePath("project.json");
    Project project;
    QString error;
    const QByteArray valid = ProjectJson::encode(project, path, &error);
    QVERIFY2(!valid.isEmpty(), qPrintable(error));
    QVERIFY(!ProjectJson::decode(valid.left(valid.size() / 2), path));
    auto object = QJsonDocument::fromJson(valid).object();
    object.insert("schemaVersion", ProjectJson::schemaVersion + 1);
    QVERIFY(!ProjectJson::decode(QJsonDocument(object).toJson(), path));
    montaz::core::Cue cue; cue.startUs=1000000; cue.endUs=2000000; cue.text="test"; project.cues={cue};
    const auto withCue=ProjectJson::encode(project,path,&error); QVERIFY2(!withCue.isEmpty(),qPrintable(error));
    auto invalid=QJsonDocument::fromJson(withCue).object(); auto cues=invalid.value("cues").toArray(); QVERIFY(!cues.isEmpty());
    auto item=cues[0].toObject(); item.insert("startUs",QStringLiteral("12x")); cues[0]=item; invalid.insert("cues",cues);
    QVERIFY(!ProjectJson::decode(QJsonDocument(invalid).toJson(),path));
    QVERIFY(!ProjectJson::decode(QByteArray(ProjectJson::maxFileBytes + 1, ' '), path));
    QFile oversized(path);
    QVERIFY(oversized.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QVERIFY(oversized.resize(ProjectJson::maxFileBytes + 1));
    oversized.close();
    QVERIFY(!ProjectJson::load(path));
}

void ProjectIoTest::identityAndProtection()
{
    const QString dir = testDirectory();
    QVERIFY(!dir.isEmpty());
    const QString path = QDir(dir).filePath("projekt.montaz");
    Project project;
    auto saved = ProjectJson::save(project, path);
    QVERIFY2(saved, qPrintable(saved.error));
    QVERIFY(saved.identity);
    auto loaded = ProjectJson::load(path);
    QVERIFY2(loaded, qPrintable(loaded.error));
    QVERIFY(loaded.identity);
    auto again = ProjectJson::save(project, path, loaded.identity);
    QVERIFY2(again, qPrintable(again.error));
    QVERIFY(again.identity);

    QFile changed(path);
    QVERIFY(changed.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QByteArray foreign("foreign data\n");
    QCOMPARE(changed.write(foreign), qint64(foreign.size()));
    changed.close();
    QVERIFY(!ProjectJson::save(project, path, again.identity));
    QCOMPARE(readFile(path), foreign);
    QVERIFY(!ProjectJson::save(project, path));
    QCOMPARE(readFile(path), foreign);

    const QString protectedFile = QDir(dir).filePath("źródło.mp4");
    QFile source(protectedFile);
    QVERIFY(source.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(source.write(foreign), qint64(foreign.size()));
    source.close();
    QVERIFY(!ProjectJson::save(project, protectedFile, {}, {protectedFile}));
    QCOMPARE(readFile(protectedFile), foreign);
    QVERIFY(!ProjectJson::save(project, QDir(dir).filePath("missing/sub/project.json")));
}

QTEST_MAIN(ProjectIoTest)
#include "tst_project_io.moc"
