#include "core/Append.h"
#include "core/Validate.h"
#include "app/EditorController.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlApplicationEngine>
#include <QProcess>
#include <QSet>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <functional>

using namespace montaz::core;
using montaz::app::EditorController;
using montaz::app::SourceModel;

namespace {
Source source(bool audio = true, int rotation = 0, int width = 640, int height = 360,
              qint64 fpsNum = 30, qint64 fpsDen = 1)
{
    Source s;
    s.durationUs = 5000000;
    s.width = width; s.height = height; s.rotationDegrees = rotation;
    s.fpsNum = fpsNum; s.fpsDen = fpsDen;
    Stream video;
    video.index = 0; video.kind = StreamKind::Video; video.isDefault = true;
    video.width = width; video.height = height; video.rotationDegrees = rotation;
    video.fpsNum = fpsNum; video.fpsDen = fpsDen; video.durationUs = s.durationUs;
    s.streams.push_back(video);
    if (audio) {
        Stream sound;
        sound.index = 1; sound.kind = StreamKind::Audio; sound.isDefault = true;
        sound.durationUs = 2000000;
        s.streams.push_back(sound);
    }
    return s;
}

std::vector<const Clip *> track(const Project &p, TrackKind kind)
{
    std::vector<const Clip *> result;
    for (const auto &clip : p.clips)
        if (clip.track == kind) result.push_back(&clip);
    std::sort(result.begin(), result.end(), [](const Clip *a, const Clip *b) {
        return a->startUs < b->startUs;
    });
    return result;
}

QQuickItem *findItem(QQuickItem *root, const std::function<bool(QQuickItem *)> &predicate)
{
    if (!root) return nullptr;
    if (predicate(root)) return root;
    for (auto *child : root->childItems())
        if (auto *found = findItem(child, predicate)) return found;
    return nullptr;
}

bool click(QQuickWindow *window, QQuickItem *item)
{
    if (!item || !item->isVisible() || !item->isEnabled() || item->width() <= 0 || item->height() <= 0)
        return false;
    const QPoint point = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    if (!QRect(QPoint(0, 0), window->size()).contains(point)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, point);
    return true;
}
}

class AppendTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance() {
        Project p;
        const Source a = source(), b = source(), silent = source(false);
        p.sources = {a, b, silent};
        QSet<QString> ids, links;
        for (const auto &id : {a.id, b.id, silent.id, a.id}) {
            const auto result = appendSource(p, id);
            QVERIFY2(result.ok(), result.error.c_str());
            QVERIFY(!result.videoClipId.empty());
            p = *result.project;
            QVERIFY2(validateProject(p).ok(), validateProject(p).error.c_str());
            if (id == silent.id) {
                QCOMPARE(projectEndUs(p), TimeUs(15000000));
                QCOMPARE(track(p, TrackKind::Video).size(), size_t(3));
                QCOMPARE(track(p, TrackKind::Original).size(), size_t(2));
            }
        }
        QCOMPARE(projectEndUs(p), TimeUs(20000000));
        const auto video = track(p, TrackKind::Video);
        const auto audio = track(p, TrackKind::Original);
        QCOMPARE(video.size(), size_t(4));
        QCOMPARE(audio.size(), size_t(3));
        const std::vector<Id> sources{a.id, b.id, silent.id, a.id};
        for (size_t i = 0; i < video.size(); ++i) {
            const auto &v = *video[i];
            QCOMPARE(v.sourceId, sources[i]);
            QCOMPARE(v.startUs, TimeUs(i * 5000000));
            QCOMPARE(v.inUs, TimeUs(0)); QCOMPARE(v.outUs, TimeUs(5000000));
            const QString vid = QString::fromStdString(v.id);
            QVERIFY(!QUuid(vid).isNull()); QVERIFY(!ids.contains(vid)); ids.insert(vid);
            if (i == 2) { QVERIFY(!v.linkId); continue; }
            const auto found = std::find_if(audio.begin(), audio.end(), [&](const Clip *x) {
                return x->startUs == v.startUs;
            });
            QVERIFY(found != audio.end());
            const Clip &sound = **found;
            QCOMPARE(sound.sourceId, v.sourceId); QCOMPARE(sound.inUs, v.inUs);
            QCOMPARE(sound.outUs, v.outUs); QCOMPARE(sound.streamIndex, 1);
            QVERIFY(v.linkId); QVERIFY(sound.linkId); QCOMPARE(*sound.linkId, *v.linkId);
            const QString link = QString::fromStdString(*v.linkId);
            QVERIFY(!QUuid(link).isNull()); QVERIFY(!links.contains(link)); links.insert(link);
            const QString aid = QString::fromStdString(sound.id);
            QVERIFY(!QUuid(aid).isNull()); QVERIFY(!ids.contains(aid)); ids.insert(aid);
        }
        QCOMPARE(links.size(), 3); QCOMPARE(ids.size(), 7);
        // Po pierwszych trzech elementach końcem jest dokładnie 15 s.
        QCOMPARE(clipEndUs(*video[2]), TimeUs(15000000));
    }

    void profileAndShortAudio() {
        Project p;
        const Source first = source(true, 270, 1920, 1080, 30000, 1001);
        const Source second = source(false, 0, 640, 480, 25, 1);
        p.sources = {first, second};
        const auto one = appendSource(p, first.id);
        QVERIFY2(one.ok(), one.error.c_str());
        QCOMPARE(one.project->profile.width, 1080); QCOMPARE(one.project->profile.height, 1920);
        QCOMPARE(one.project->profile.fpsNum, std::int64_t(30000));
        QCOMPARE(one.project->profile.fpsDen, std::int64_t(1001));
        const auto audio = track(*one.project, TrackKind::Original);
        QCOMPARE(audio.size(), size_t(1));
        QCOMPARE(audio[0]->outUs, TimeUs(5000000));
        QCOMPARE(first.streams[1].durationUs.value(), TimeUs(2000000));
        const auto two = appendSource(*one.project, second.id);
        QVERIFY2(two.ok(), two.error.c_str());
        QCOMPARE(two.project->profile.width, 1080); QCOMPARE(two.project->profile.height, 1920);
        QCOMPARE(two.project->profile.fpsNum, std::int64_t(30000));
        QCOMPARE(two.project->profile.fpsDen, std::int64_t(1001));
    }

    void errorsAreAtomic() {
        Project p;
        const Source a = source(), silent = source(false);
        Source audioOnly = source(); audioOnly.streams.erase(audioOnly.streams.begin());
        p.sources = {a, silent, audioOnly};
        const auto first = appendSource(p, a.id);
        QVERIFY2(first.ok(), first.error.c_str());
        p = *first.project;
        const auto originalId = p.id;
        const auto originalClips = p.clips;
        const auto originalWidth = p.profile.width;
        for (const auto &id : {newId(), audioOnly.id}) {
            const auto failed = appendSource(p, id);
            QVERIFY(!failed.ok()); QVERIFY(!failed.error.empty()); QVERIFY(failed.videoClipId.empty());
            QCOMPARE(p.id, originalId); QCOMPARE(p.profile.width, originalWidth);
            QCOMPARE(p.clips.size(), originalClips.size());
            for (size_t i = 0; i < p.clips.size(); ++i) {
                QCOMPARE(p.clips[i].id, originalClips[i].id);
                QCOMPARE(p.clips[i].sourceId, originalClips[i].sourceId);
                QCOMPARE(p.clips[i].startUs, originalClips[i].startUs);
                QCOMPARE(p.clips[i].outUs, originalClips[i].outUs);
                QVERIFY(p.clips[i].linkId == originalClips[i].linkId);
            }
        }
        // Niezależny Original na końcu Video powoduje kolizję nowej pary.
        Clip blocker;
        blocker.sourceId = a.id; blocker.streamIndex = 1; blocker.track = TrackKind::Original;
        blocker.startUs = 5000000; blocker.outUs = 5000000;
        p.clips.push_back(blocker);
        QVERIFY(validateProject(p).ok());
        const auto count = p.clips.size();
        const auto failed = appendSource(p, a.id);
        QVERIFY(!failed.ok()); QVERIFY(!failed.error.empty());
        QCOMPARE(p.clips.size(), count); QCOMPARE(p.clips.back().id, blocker.id);
        QCOMPARE(projectEndUs(p), TimeUs(10000000));
    }

    void visibleWindow();
    void unequalDurationGeometry();
};

void AppendTest::visibleWindow()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    QVERIFY(controller);
    QList<QUrl> urls;
    for (const char *name : {"A.mp4", "B.mp4", "silent.mp4"}) {
        const QString path = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromUtf8(name));
        QVERIFY2(QFileInfo::exists(path), qPrintable(path));
        urls.push_back(QUrl::fromLocalFile(path));
    }
    controller->importUrls(urls);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(), 30000);
    auto *model = controller->sourceModel();
    QCOMPARE(model->rowCount(), 3);
    QStringList sourceIds;
    for (int i = 0; i < 3; ++i) {
        const auto index = model->index(i, 0);
        QCOMPARE(model->data(index, SourceModel::StatusRole).toInt(), int(SourceModel::Ready));
        const auto id = model->data(index, SourceModel::SourceIdRole).toString();
        QVERIFY(!QUuid(id).isNull()); sourceIds.push_back(id);
    }
    auto *list = window->findChild<QQuickItem *>(QStringLiteral("sourceList"));
    QVERIFY2(list, "Nie znaleziono listy biblioteki T13");
    auto *root = window->contentItem();
    auto sourceRow = [&](const QString &id) {
        return findItem(list, [&](QQuickItem *item) {
            return item->objectName() == QStringLiteral("sourceRow")
                && item->property("sourceId").toString() == id;
        });
    };
    auto clipItem = [&](const Id &id) {
        return findItem(root, [&](QQuickItem *item) {
            return item->objectName() == QStringLiteral("timelineClip")
                && item->property("clipId").toString() == QString::fromStdString(id)
                && item->isVisible() && item->width() > 0 && item->height() > 0;
        });
    };
    const auto selectSource = [&](int row) {
        // Pozycja pochodzi wyłącznie z modelu widoku; wybór potwierdzamy przez UUID.
        const qreal maxY = qMax(qreal(0), list->property("contentHeight").toReal() - list->height());
        for (int step = 0; step <= 20; ++step) {
            list->setProperty("contentY", maxY * step / 20);
            QTest::qWait(30);
            auto *item = sourceRow(sourceIds[row]);
            if (!item) continue;
            const QPointF top = item->mapToItem(list, QPointF(0, 0));
            if (top.y() < 0 || top.y() + item->height() > list->height()) continue;
            if (click(window, item) && controller->selectedSourceId() == sourceIds[row]) return true;
        }
        return false;
    };
    const auto add = [&](int row) {
        if (!selectSource(row)) return false;
        auto *button = findItem(root, [](QQuickItem *item) {
            return item->property("text").toString() == QStringLiteral("Dodaj na koniec")
                && item->isVisible() && item->isEnabled();
        });
        return click(window, button);
    };
    for (int i = 0; i < 3; ++i) {
        QVERIFY2(add(i), "Nie udało się wybrać źródła po UUID i kliknąć Dodaj na koniec");
        QTRY_COMPARE_WITH_TIMEOUT(track(controller->project(), TrackKind::Video).size(), size_t(i + 1), 5000);
    }
    QCOMPARE(controller->timelineDurationUs(), qint64(15000000));
    auto video = track(controller->project(), TrackKind::Video);
    auto audio = track(controller->project(), TrackKind::Original);
    QCOMPARE(video.size(), size_t(3)); QCOMPARE(audio.size(), size_t(2));
    for (size_t i = 0; i < video.size(); ++i) {
        QCOMPARE(video[i]->startUs, TimeUs(i * 5000000));
        QCOMPARE(QString::fromStdString(video[i]->sourceId), sourceIds[int(i)]);
    }
    for (size_t i = 0; i < audio.size(); ++i) {
        QCOMPARE(audio[i]->startUs, video[i]->startUs);
        QVERIFY(audio[i]->linkId && video[i]->linkId);
        QCOMPARE(*audio[i]->linkId, *video[i]->linkId);
    }
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(video[0]->id), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(video[1]->id), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(video[2]->id), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(audio[0]->id), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(audio[1]->id), 5000);
    auto *v0 = clipItem(video[0]->id); auto *v1 = clipItem(video[1]->id);
    auto *v2 = clipItem(video[2]->id); auto *a0 = clipItem(audio[0]->id);
    auto *a1 = clipItem(audio[1]->id);
    QVERIFY(qAbs(v0->width() - v1->width()) < 2.0);
    QVERIFY(qAbs(v0->width() - v2->width()) < 2.0);
    QVERIFY(qAbs(v0->width() - a0->width()) < 2.0);
    const qreal x0 = v0->mapToScene(QPointF()).x();
    const qreal x1 = v1->mapToScene(QPointF()).x();
    const qreal x2 = v2->mapToScene(QPointF()).x();
    QVERIFY(qAbs((x1 - x0) - (x2 - x1)) < 2.0);
    QVERIFY(qAbs(a0->mapToScene(QPointF()).x() - x0) < 2.0);
    QVERIFY(qAbs(a1->mapToScene(QPointF()).x() - x1) < 2.0);
    QVERIFY(qAbs(a0->mapToScene(QPointF()).y() - v0->mapToScene(QPointF()).y()) > 1.0);
    const QString evidence = QDir(QString::fromUtf8(APPEND_EVIDENCE_PATH)).filePath(
        QStringLiteral("T14-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (qEnvironmentVariableIsSet("MONTAZ_APPEND_SCREENSHOT")) {
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(250);
        const QImage image = window->grabWindow();
        QVERIFY(!image.isNull()); QVERIFY(image.save(QDir(evidence).filePath(QStringLiteral("3-klipy.png"))));
    }
    const Id firstId = video[0]->id;
    QVERIFY(add(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller->timelineDurationUs(), qint64(20000000), 5000);
    video = track(controller->project(), TrackKind::Video);
    audio = track(controller->project(), TrackKind::Original);
    QCOMPARE(video.size(), size_t(4)); QCOMPARE(audio.size(), size_t(3));
    QCOMPARE(video[3]->sourceId, video[0]->sourceId);
    QVERIFY(video[3]->id != firstId);
    const Id repeatedId = video[3]->id;
    QTRY_VERIFY_WITH_TIMEOUT(clipItem(repeatedId), 5000);
    const Id secondId = video[1]->id;
    QVERIFY(firstId != secondId && secondId != repeatedId && firstId != repeatedId);
    auto *viewport = window->findChild<QQuickItem *>(QStringLiteral("timelineViewport"));
    QVERIFY(viewport);
    for (const auto &expected : {firstId, secondId, repeatedId}) {
        const auto found = std::find_if(video.begin(), video.end(), [&](const Clip *item) { return item->id == expected; });
        QVERIFY(found != video.end());
        const qreal maxScroll = qMax(qreal(0), viewport->property("contentWidth").toReal() - viewport->width());
        const qreal startPixel = qreal((*found)->startUs) * 52.0 / 1000000.0;
        QVERIFY(viewport->setProperty("contentX", qMin(startPixel, maxScroll)));
        QTRY_VERIFY_WITH_TIMEOUT(clipItem(expected), 5000);
        QTest::qWait(50);
        QVERIFY2(click(window, clipItem(expected)), "Nie udało się kliknąć klipu po UUID");
        QTRY_COMPARE_WITH_TIMEOUT(controller->selectedClipId(), QString::fromStdString(expected), 5000);
        const auto properties = controller->selectedClip();
        QCOMPARE(properties.value(QStringLiteral("clipId")).toString(), QString::fromStdString(expected));
        QCOMPARE(properties.value(QStringLiteral("sourceId")).toString(), QString::fromStdString((*found)->sourceId));
        QCOMPARE(properties.value(QStringLiteral("startUs")).toLongLong(), (*found)->startUs);
    }
    QVERIFY2(click(window, clipItem(repeatedId)), "Nie udało się kliknąć powtórzonego klipu");
    QTRY_COMPARE_WITH_TIMEOUT(controller->selectedClipId(), QString::fromStdString(repeatedId), 5000);
    QCOMPARE(controller->selectedClip().value(QStringLiteral("clipId")).toString(), QString::fromStdString(repeatedId));
    if (qEnvironmentVariableIsSet("MONTAZ_APPEND_SCREENSHOT")) {
        QTest::qWait(250);
        const QImage image = window->grabWindow();
        QVERIFY(!image.isNull()); QVERIFY(image.save(QDir(evidence).filePath(QStringLiteral("4-klipy-zaznaczenie.png"))));
        qInfo().noquote() << "Zrzuty okna:" << evidence;
    }
    window->close();
}

void AppendTest::unequalDurationGeometry()
{
    const QString outputDir = QDir(QString::fromUtf8(APPEND_EVIDENCE_PATH)).filePath(
        QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(outputDir));
    const QString original = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("A.mp4"));
    const QString shortClip = QDir(outputDir).filePath(QStringLiteral("dwie-sekundy.mp4"));
    QProcess ffmpeg;
    ffmpeg.start(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-i", original,
                 "-t", "2", "-map", "0:v:0", "-c:v", "libx264", "-an", shortClip});
    QVERIFY(ffmpeg.waitForStarted(10000));
    if (!ffmpeg.waitForFinished(60000)) {
        ffmpeg.kill(); static_cast<void>(ffmpeg.waitForFinished(5000));
        QFAIL("FFmpeg przekroczył limit czasu");
    }
    QVERIFY2(ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0,
             ffmpeg.readAllStandardError().constData());

    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window);
    window->resize(1100, 700);
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>();
    QVERIFY(controller);
    controller->importUrls({QUrl::fromLocalFile(shortClip), QUrl::fromLocalFile(original)});
    QTRY_VERIFY_WITH_TIMEOUT(!controller->importing(), 30000);
    auto *model = controller->sourceModel();
    QCOMPARE(model->rowCount(), 2);
    for (int i = 0; i < 2; ++i)
        QCOMPARE(model->data(model->index(i, 0), SourceModel::StatusRole).toInt(), int(SourceModel::Ready));
    const QString shortId = model->data(model->index(0, 0), SourceModel::SourceIdRole).toString();
    const QString longId = model->data(model->index(1, 0), SourceModel::SourceIdRole).toString();
    QVERIFY(controller->appendSource(shortId));
    QVERIFY(controller->appendSource(longId));
    const auto video = track(controller->project(), TrackKind::Video);
    QCOMPARE(video.size(), size_t(2));
    QCOMPARE(video[0]->startUs, TimeUs(0));
    QCOMPARE(clipEndUs(*video[0]), TimeUs(2000000));
    QCOMPARE(video[1]->startUs, TimeUs(2000000));
    QCOMPARE(clipEndUs(*video[1]), TimeUs(7000000));
    auto findClip = [&](const Id &id) {
        return findItem(window->contentItem(), [&](QQuickItem *item) {
            return item->isVisible() && item->objectName() == QStringLiteral("timelineClip")
                && item->property("isVideo").toBool()
                && item->property("clipId").toString() == QString::fromStdString(id);
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(findClip(video[0]->id), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(findClip(video[1]->id), 5000);
    auto *first = findClip(video[0]->id);
    auto *second = findClip(video[1]->id);
    QTRY_VERIFY_WITH_TIMEOUT(first->width() > 0 && second->width() > 0, 5000);
    QVERIFY(qAbs(first->width() * 5 - second->width() * 2) < 10);
    const qreal delta = second->mapToScene(QPointF()).x() - first->mapToScene(QPointF()).x();
    QVERIFY(qAbs(delta - first->width()) < 2);
    qInfo() << "Nierówne czasy: 2 s + 5 s; szerokości" << first->width() << second->width() << "odstęp" << delta;
    window->close();
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    AppendTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_append.moc"
