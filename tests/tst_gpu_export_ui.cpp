#include "ExportTestSupport.h"
#include "app/EditorController.h"
#include "app/ExportController.h"
#include "app/DocumentController.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <windows.h>
#include <limits>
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
        if(IsWindowVisible(h) && QString::fromWCharArray(cls)==QStringLiteral("#32770") && QString::fromWCharArray(name)==s.title) {s.window=h; return FALSE;} return TRUE; },reinterpret_cast<LPARAM>(&search));
    if(!search.window) return false;
    struct Edits { HWND item=nullptr; LONG bottom=std::numeric_limits<LONG>::min(); } edits;
    EnumChildWindows(search.window,[](HWND h,LPARAM p)->BOOL {auto& s=*reinterpret_cast<Edits*>(p); wchar_t cls[64]{}; RECT r{}; GetClassNameW(h,cls,64);
        if(IsWindowVisible(h) && IsWindowEnabled(h) && QString::fromWCharArray(cls)==QStringLiteral("Edit") && GetWindowRect(h,&r) && r.bottom>s.bottom){s.item=h;s.bottom=r.bottom;} return TRUE;},reinterpret_cast<LPARAM>(&edits));
    if(!edits.item) return false; const auto path=QDir::toNativeSeparators(target).toStdWString(); DWORD_PTR accepted=0;
    if(!SendMessageTimeoutW(edits.item,WM_SETTEXT,0,reinterpret_cast<LPARAM>(path.c_str()),SMTO_ABORTIFHUNG,2000,&accepted) || !accepted) return false;
    const HWND ok=GetDlgItem(search.window,IDOK); return ok && PostMessageW(ok,BM_CLICK,0,0);
}
}
class GpuExportUiTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(); }
    void windowExport();
};
void GpuExportUiTest::windowExport() {
    if(qEnvironmentVariableIntValue("MONTAZ_TEST_RTX")!=1) QSKIP("Ustaw MONTAZ_TEST_RTX=1");
    try {
        const QString dir=QDir(QStringLiteral(GPU_EXPORT_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces)); QVERIFY(QDir().mkpath(dir));
        QQmlApplicationEngine engine; engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(),1); auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first()); QVERIFY(w);
        w->resize(1100,700); QVERIFY(QTest::qWaitForWindowExposed(w,10000)); w->requestActivate(); QVERIFY(QTest::qWaitForWindowActive(w,10000));
        auto* editor=w->findChild<app::EditorController*>(); auto* exporter=w->findChild<app::ExportController*>(QStringLiteral("exportController")); QVERIFY(editor && exporter);
        editor->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))}); QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(),30000); QCOMPARE(editor->sourceModel()->rowCount(),1);
        const auto id=editor->sourceModel()->data(editor->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString(); QVERIFY(editor->appendSource(id));
        QString clip; for(const auto& item:editor->project().clips) if(item.track==core::TrackKind::Video) clip=QString::fromStdString(item.id);
        QVERIFY(!clip.isEmpty()); QVERIFY(editor->setClipColorEffects(clip,.6,1.1,.05)); QVERIFY(editor->addCue("T62 GPU", "1", "3"));
        auto* selector=named(w->contentItem(),QStringLiteral("exportEncoderSelector")); QVERIFY(selector); QVERIFY(click(w,selector));
        QTest::keyClick(w,Qt::Key_End); QTest::keyClick(w,Qt::Key_Return); QTRY_COMPARE_WITH_TIMEOUT(exporter->encoderChoice(),app::ExportController::NvidiaD3D11,5000);
        auto* projectName=named(w->contentItem(),QStringLiteral("projectFileName")); QVERIFY(projectName);
        QVERIFY(projectName->property("text").toString().contains(QString::fromUtf8("Bez nazwy")));
        QVERIFY2(projectName->property("contentWidth").toReal()+projectName->property("leftPadding").toReal() <= projectName->width()+1.0,
                 "Nie miesci sie pelna nazwa projektu przy wyborze D3D11/NVENC");
        QVERIFY(w->grabWindow().save(QDir(dir).filePath("wybor.png")));
        const QString target=QDir(dir).filePath("window-export.mp4"); QVERIFY(click(w,named(w->contentItem(),QStringLiteral("exportButton"))));
        auto* dialog=w->findChild<QObject*>(QStringLiteral("exportFileDialog")); QVERIFY(dialog); QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),5000);
        bool accepted=false; const QString title=QString::fromUtf8("Wybierz now\u0105 nazw\u0119 filmu");
        QTRY_VERIFY_WITH_TIMEOUT(accepted || (accepted=acceptNative(title,target)),10000);
        QTRY_VERIFY_WITH_TIMEOUT(!exporter->busy() && (exporter->state()==app::ExportController::Succeeded || exporter->state()==app::ExportController::Failed),120000);
        QVERIFY2(exporter->state()==app::ExportController::Succeeded,qPrintable(exporter->message()+QStringLiteral(" ")+exporter->details()));
        QCOMPARE(exporter->destination(),QUrl::fromLocalFile(target)); QCOMPARE(exporter->videoEncoderName(),QStringLiteral("h264_nvenc"));
        QVERIFY2(!exporter->videoGpuReport().isEmpty(),"Brak raportu GPU"); QVERIFY(exporter->encoderFallbackReason().isEmpty());
        QVERIFY(w->grabWindow().save(QDir(dir).filePath("wynik.png")));
        auto* details=named(w->contentItem(),QStringLiteral("exportDetailsButton")); QVERIFY(details); QVERIFY(click(w,details)); QTest::qWait(200);
        QVERIFY(w->grabWindow().save(QDir(dir).filePath("szczegoly.png")));
        independent(target,QDir(dir).filePath("verify"),150,240000);
        qInfo().noquote() << "GPU window evidence" << dir << "report" << exporter->videoGpuReport();
    } catch(const std::exception& e){QFAIL(e.what());}
}
QTEST_MAIN(GpuExportUiTest)
#include "tst_gpu_export_ui.moc"
