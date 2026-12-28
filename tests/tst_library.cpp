#include "app/EditorController.h"

#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QSet>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QUuid>
#include <functional>

using montaz::app::EditorController;
using montaz::app::SourceModel;

class LibraryTest : public QObject {
    Q_OBJECT
    QString output_;

    static QString fixture(const char *name) {
        return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromUtf8(name));
    }
    static QVariant value(SourceModel *model, int row, int role) {
        return model->data(model->index(row, 0), role);
    }
    QString brokenFile() const { return QDir(output_).filePath(QStringLiteral("uszkodzony.mp4")); }
    static bool waitForImport(EditorController *controller) {
        QElapsedTimer timer;
        timer.start();
        while (controller->importing() && timer.elapsed() < 30000)
            QTest::qWait(10);
        return !controller->importing();
    }
    static void checkRows(EditorController *controller, const QString &broken) {
        auto *model = controller->sourceModel();
        QCOMPARE(model->rowCount(), 4);
        const QStringList names{QStringLiteral("A.mp4"), QFileInfo(broken).fileName(),
                                QStringLiteral("B.mp4"), QStringLiteral("music.wav")};
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(value(model, i, SourceModel::NameRole).toString(), names.at(i));
            QCOMPARE(value(model, i, SourceModel::StatusRole).toInt(),
                     int(i == 1 ? SourceModel::Failed : SourceModel::Ready));
        }
        QVERIFY(!value(model, 1, SourceModel::ErrorRole).toString().trimmed().isEmpty());
        const auto detail = value(model, 1, SourceModel::ErrorRole).toString();
        QVERIFY(detail.contains(QFileInfo(broken).fileName()));
        QVERIFY(detail.contains(QStringLiteral("Otwarcie")));
        QSet<QString> ids;
        for (int row : {0, 2, 3}) {
            const auto id = value(model, row, SourceModel::SourceIdRole).toString();
            QVERIFY(!QUuid(id).isNull());
            QVERIFY(!ids.contains(id));
            ids.insert(id);
            QVERIFY(value(model, row, SourceModel::ErrorRole).toString().isEmpty());
            QVERIFY(value(model, row, SourceModel::HasAudioRole).toBool());
            const auto duration = value(model, row, SourceModel::DurationUsRole).toLongLong();
            const qint64 expected = row == 3 ? 20000000 : 5000000;
            QVERIFY(qAbs(duration - expected) < 150000);
            QCOMPARE(value(model, row, SourceModel::HasVideoRole).toBool(), row != 3);
            QCOMPARE(value(model, row, SourceModel::WidthRole).toInt(), row == 3 ? 0 : 640);
            QCOMPARE(value(model, row, SourceModel::HeightRole).toInt(), row == 3 ? 0 : 360);
        }
        QCOMPARE(controller->project().sources.size(), size_t(3));
        for (int i = 0; i < 3; ++i) {
            const int row = i == 0 ? 0 : i + 1;
            QCOMPARE(QString::fromStdString(controller->project().sources.at(size_t(i)).id),
                     value(model, row, SourceModel::SourceIdRole).toString());
        }
    }
private slots:
    void initTestCase() {
        output_ = QDir(QString::fromUtf8(LIBRARY_OUTPUT_PATH)).filePath(
            QUuid::createUuid().toString(QUuid::WithoutBraces));
        QVERIFY(QDir().mkpath(output_));
        qInfo().noquote() << "Wyniki biblioteki:" << output_;
        for (const char *name : {"A.mp4", "B.mp4", "music.wav"})
            QVERIFY2(QFileInfo::exists(fixture(name)), name);
        QFile broken(brokenFile());
        QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QCOMPARE(broken.write("niepoprawny materiał\n"), qint64(sizeof("niepoprawny materiał\n") - 1));
    }
    void controllerOrderAndDuplicates() {
        EditorController controller;
        QSignalSpy progress(&controller, &EditorController::importProgressChanged);
        QSignalSpy project(&controller, &EditorController::projectChanged);
        QSignalSpy inserted(controller.sourceModel(), &QAbstractItemModel::rowsInserted);
        const auto a = QUrl::fromLocalFile(fixture("A.mp4"));
        const QList<QUrl> urls{a, QUrl::fromLocalFile(brokenFile()),
                               QUrl::fromLocalFile(fixture("B.mp4")),
                               QUrl::fromLocalFile(fixture("music.wav"))};
        QElapsedTimer call;
        call.start();
        controller.importUrls(urls);
        QVERIFY2(call.elapsed() < 1000, "Import blokuje wątek interfejsu");
        QVERIFY2(controller.importing(), "Zlecenie powinno być asynchroniczne");
        controller.importUrls({a});
        QVERIFY(waitForImport(&controller));
        checkRows(&controller, brokenFile());
        QVERIFY(!progress.isEmpty());
        QVERIFY(!project.isEmpty());
        QVERIFY(!inserted.isEmpty());
        const auto firstId = value(controller.sourceModel(), 0, SourceModel::SourceIdRole).toString();
        QString variant = QDir::toNativeSeparators(fixture("A.mp4"));
        variant = variant.toUpper();
        controller.importUrls({QUrl::fromLocalFile(variant), a});
        QVERIFY(waitForImport(&controller));
        checkRows(&controller, brokenFile());
        QCOMPARE(value(controller.sourceModel(), 0, SourceModel::SourceIdRole).toString(), firstId);
        const QString unicode = QDir(output_).filePath(QString::fromUtf8("żółty klip.mp4"));
        QVERIFY(QFile::copy(fixture("A.mp4"), unicode));
        controller.importUrls({QUrl::fromLocalFile(unicode), QUrl::fromLocalFile(unicode)});
        QVERIFY(waitForImport(&controller));
        QCOMPARE(controller.sourceModel()->rowCount(), 5);
        QCOMPARE(controller.project().sources.size(), size_t(4));
        QCOMPARE(value(controller.sourceModel(), 4, SourceModel::NameRole).toString(), QFileInfo(unicode).fileName());
        QVERIFY(!QUuid(value(controller.sourceModel(), 4, SourceModel::SourceIdRole).toString()).isNull());
    }
    void closeDuringImport() {
        QElapsedTimer timer;
        timer.start();
        {
            EditorController controller;
            controller.importUrls({QUrl::fromLocalFile(fixture("A.mp4")),
                                   QUrl::fromLocalFile(fixture("B.mp4"))});
            QVERIFY(controller.importing());
        }
        QVERIFY2(timer.elapsed() < 10000, "Zamknięcie kontrolera trwa zbyt długo");
    }
    void realWindowDrop() {
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        auto *controller = window->findChild<EditorController *>();
        QVERIFY2(controller, "Okno powinno zawierać rzeczywisty EditorController");
        QSignalSpy progress(controller, &EditorController::importProgressChanged);
        QSignalSpy project(controller, &EditorController::projectChanged);
        QSignalSpy inserted(controller->sourceModel(), &QAbstractItemModel::rowsInserted);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(brokenFile()),
                      QUrl::fromLocalFile(fixture("B.mp4")), QUrl::fromLocalFile(fixture("music.wav"))});
        auto *area = window->findChild<QQuickItem *>(QStringLiteral("libraryDropArea"));
        QVERIFY2(area && area->isVisible() && area->width() > 0 && area->height() > 0,
                 "Brak widocznego obszaru upuszczania biblioteki");
        const QPoint pos = area->mapToScene(QPointF(area->width() / 2, area->height() / 2)).toPoint();
        QVERIFY(QRect(QPoint(0, 0), window->size()).contains(pos));
        QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &enter);
        QVERIFY2(enter.isAccepted(), "Obszar biblioteki nie przyjął przeciągania plików");
        QDropEvent drop(QPointF(pos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &drop);
        QVERIFY(drop.isAccepted());
        QVERIFY(waitForImport(controller));
        checkRows(controller, brokenFile());
        QVERIFY(!progress.isEmpty());
        QCOMPARE(project.size(), 3);
        QCOMPARE(inserted.size(), 4);
        const auto firstId = value(controller->sourceModel(), 0, SourceModel::SourceIdRole).toString();
        QMimeData repeated;
        repeated.setUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
        QDragEnterEvent repeatEnter(pos, Qt::CopyAction, &repeated, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &repeatEnter);
        QVERIFY(repeatEnter.isAccepted());
        QDropEvent repeatDrop(QPointF(pos), Qt::CopyAction, &repeated, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &repeatDrop);
        QVERIFY(repeatDrop.isAccepted());
        QVERIFY(waitForImport(controller));
        checkRows(controller, brokenFile());
        QCOMPARE(value(controller->sourceModel(), 0, SourceModel::SourceIdRole).toString(), firstId);
        QCOMPARE(project.size(), 3);
        auto *list = window->findChild<QQuickItem *>(QStringLiteral("sourceList"));
        QVERIFY2(list && list->isVisible(), "Lista biblioteki nie jest widoczna po imporcie");
        QTRY_COMPARE_WITH_TIMEOUT(list->property("count").toInt(), 4, 5000);
        const auto visibleText = [&](const QString &needle) {
            std::function<bool(QQuickItem *)> search = [&](QQuickItem *item) {
                if (!item || !item->isVisible()) return false;
                const QRectF bounds(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height()));
                if (bounds.intersects(QRectF(QPointF(0, 0), QSizeF(window->size())))
                    && item->property("text").toString().contains(needle, Qt::CaseInsensitive)) return true;
                for (auto *child : item->childItems()) if (search(child)) return true;
                return false;
            };
            return search(list);
        };
        for (const auto &name : {QStringLiteral("A.mp4"), QFileInfo(brokenFile()).fileName(),
                                 QStringLiteral("B.mp4"), QStringLiteral("music.wav")})
            QTRY_VERIFY_WITH_TIMEOUT(visibleText(name), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(visibleText(QStringLiteral("Nie udało się otworzyć pliku. Sprawdź go lub wybierz inną kopię.")), 5000);
        QTest::qWait(250);
        if (qEnvironmentVariableIsSet("MONTAZ_LIBRARY_SCREENSHOT")) {
            const QString path = QDir(output_).filePath(QStringLiteral("okno.png"));
            const QImage image = window->grabWindow();
            QVERIFY(!image.isNull());
            QVERIFY(image.save(path));
            qInfo().noquote() << "Zrzut własnego okna:" << path;
        }
        window->close();
    }
    void importButtonDialog() {
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1100, 700);
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        auto *button = window->findChild<QQuickItem *>(QStringLiteral("importButton"));
        QVERIFY2(button, "Nie znaleziono widocznego przycisku Importuj");
        QVERIFY(button->isVisible() && button->isEnabled());
        auto *dialog = window->findChild<QObject *>(QStringLiteral("importDialog"));
        QVERIFY2(dialog, "Nie znaleziono dialogu importu");
        QVERIFY(!dialog->property("visible").toBool());
        const QPoint point = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(), 5000);
        // Qt Quick Dialogs FileDialog.OpenFiles == 1.
        QCOMPARE(dialog->property("fileMode").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(dialog, "reject"));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(), 5000);
        window->close();
    }

    void closeRealWindowDuringImport() {
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        auto *controller = window->findChild<EditorController *>();
        QVERIFY(controller);
        controller->importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4"))});
        QVERIFY(controller->importing());
        QElapsedTimer timer; timer.start();
        QVERIFY(window->close());
        QVERIFY2(timer.elapsed() < 10000, "Zamknięcie okna podczas importu trwa zbyt długo");
        QVERIFY(!window->isVisible());
        QVERIFY(!controller->importing());
    }
};

int main(int argc, char **argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QGuiApplication app(argc, argv);
    LibraryTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_library.moc"
