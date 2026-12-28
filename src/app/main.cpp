#include "app/EditorController.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QUrl>
#include <QVariant>

#include <cstdlib>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Montaż Filmów"));

    QCoreApplication::setApplicationVersion(QStringLiteral(MONTAZ_RELEASE_VERSION));
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/assets/MontazFilmow.ico")));

    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("confirmUnsavedOnClose"), true},
                                 {QStringLiteral("recoveryEnabled"), true},
                                 {QStringLiteral("layoutPersistenceEnabled"), true}});
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        qCritical().noquote() << QStringLiteral(
            "Nie można otworzyć okna Montaż Filmów. "
            "Uruchom aplikację z kompletnej kompilacji.");
        return EXIT_FAILURE;
    }

    const auto location = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    auto* editor = engine.rootObjects().front()->property("editorController")
        .value<montaz::app::EditorController*>();
    if (editor && !location.isEmpty()) {
        QSettings settings(QSettings::NativeFormat, QSettings::UserScope,
                           QStringLiteral("Montaż Filmów"), QStringLiteral("Edytor"));
        bool valid = false;
        const auto limit = settings.value(QStringLiteral("cache/limitBytes"),
            montaz::cache::CacheStore::defaultLimitBytes).toLongLong(&valid);
        editor->timelineMedia()->configureDiskCache({
            .directory = QDir(location).filePath(QStringLiteral("timeline-v1")),
            .limitBytes = valid && limit >= 0 && limit <= 1000'000'000'000LL
                ? limit : montaz::cache::CacheStore::defaultLimitBytes,
        }, true);
    }
    return app.exec();
}
