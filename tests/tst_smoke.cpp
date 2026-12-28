#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTest>
#include <QUrl>

class SmokeTest : public QObject {
    Q_OBJECT
private slots:
    void loadsMainWindow() {
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        QCOMPARE(window->title(), QString::fromUtf8("Montaż Filmów"));
        QVERIFY(window->isVisible());
        QVERIFY(window->minimumWidth() >= 1100);
        QVERIFY(window->minimumHeight() >= 700);
    }
};
QTEST_MAIN(SmokeTest)
#include "tst_smoke.moc"
