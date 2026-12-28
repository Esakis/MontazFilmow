#include "app/EditorController.h"
#include "preview/PreviewItem.h"
#include "core/Append.h"
#include "export/VideoEncoder.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>

#include <functional>
#include <filesystem>
#include <stdexcept>

using montaz::app::EditorController;
using montaz::app::SourceModel;
using montaz::preview::PreviewItem;

namespace {
QQuickItem *findItem(QQuickItem *root, const std::function<bool(QQuickItem *)> &predicate)
{
    if (!root) return nullptr;
    if (predicate(root)) return root;
    for (auto *child : root->childItems())
        if (auto *found = findItem(child, predicate)) return found;
    return nullptr;
}

int number(const QImage &image)
{
    if (image.width() < 64 || image.height() < 36) return -1;
    int number = 0;
    for (int bit = 0; bit < 8; ++bit) {
        const int x = qRound((36 + bit * 48) * image.width() / 640.0);
        const int y = qRound(320 * image.height() / 360.0);
        int sum = 0;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
            sum += qGray(image.pixel(x + dx, y + dy));
        const int mean = sum / 9;
        if (mean > 180) number |= 1 << bit;
        else if (mean > 70) return -1;
    }
    return number;
}

bool waitImports(EditorController &controller)
{
    QElapsedTimer timer; timer.start();
    while (controller.importing() && timer.elapsed() < 30000) QTest::qWait(10);
    return !controller.importing();
}

bool reveal(QQuickItem *range, QQuickItem *item)
{
    if (!range || !item) return false;
    auto *flick = qobject_cast<QQuickItem *>(range->property("contentItem").value<QObject *>());
    if (!flick) return false;
    const qreal height = flick->property("contentHeight").toReal();
    const qreal maxY = qMax(qreal(0), height - flick->height());
    const qreal current = flick->property("contentY").toReal();
    const qreal middle = item->mapToItem(flick, QPointF(item->width()/2, item->height()/2)).y();
    if (!flick->setProperty("contentY", qBound(qreal(0), current + middle - flick->height()/2, maxY))) return false;
    QTest::qWait(100);
    const QPointF location = item->mapToItem(range, QPointF(item->width()/2, item->height()/2));
    return item->isVisible() && range->contains(location);
}

bool click(QQuickWindow *window, QQuickItem *item)
{
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    const QPoint p = item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint();
    if (!QRect(QPoint(0, 0), window->size()).contains(p)) return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, p);
    return true;
}
}

class FrameRangeUiTest : public QObject {
    Q_OBJECT
private slots:
    void windowAcceptance();
    void fullTwoFrameImportOnTimeline();
};

void FrameRangeUiTest::windowAcceptance()
{
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    const QString fixtures = QString::fromUtf8(FIXTURES_PATH);
    controller->importUrls({QUrl::fromLocalFile(QDir(fixtures).filePath(QStringLiteral("t17-numbered-30.mp4"))),
                            QUrl::fromLocalFile(QDir(fixtures).filePath(QStringLiteral("t17-numbered-60.mp4")))});
    QVERIFY(waitImports(*controller));
    auto *model = controller->sourceModel(); QCOMPARE(model->rowCount(), 2);
    const QString firstId = model->data(model->index(0, 0), SourceModel::SourceIdRole).toString();
    const QString secondId = model->data(model->index(1, 0), SourceModel::SourceIdRole).toString();
    QVERIFY(!QUuid(firstId).isNull() && !QUuid(secondId).isNull() && firstId != secondId);
    auto findNamed = [&](const char *name) { return findItem(window->contentItem(), [&](QQuickItem *item) { return item->objectName() == QLatin1String(name); }); };
    auto sourceRow = [&](const QString &id) { return findItem(window->contentItem(), [&](QQuickItem *item) {
        return item->objectName() == QLatin1String("sourceRow") && item->property("sourceId").toString() == id && item->isVisible(); }); };
    QTRY_VERIFY_WITH_TIMEOUT(sourceRow(firstId), 5000);
    auto *row = sourceRow(firstId);
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, row->mapToScene(QPointF(row->width()/2, row->height()/2)).toPoint());
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), EditorController::Source, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewSourceId(), firstId, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(findNamed("sourceRange"), 5000);
    auto *range = findNamed("sourceRange"); QVERIFY(range);
    auto *in = qobject_cast<PreviewItem *>(findNamed("sourceInThumbnail"));
    auto *out = qobject_cast<PreviewItem *>(findNamed("sourceOutThumbnail"));
    auto *summary = findNamed("sourceRangeSummary");
    auto *message = findNamed("sourceRangeMessage");
    auto *setIn = findNamed("markSourceIn"), *setOut = findNamed("markSourceOut");
    auto *goIn = findNamed("goToSourceIn"), *goOut = findNamed("goToSourceOut");
    auto *clear = findNamed("clearSourceRange"), *append = findNamed("appendSourceRange");
    QVERIFY(in && out && summary && message && setIn && setOut && goIn && goOut && clear && append);
    QTRY_COMPARE_WITH_TIMEOUT(number(in->thumbnail()), 1, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(out->thumbnail()), 150, 30000);
    QCOMPARE(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0));
    QCOMPARE(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149));
    const auto seek = [&](int frame) {
        if (!controller->requestSourceFrame(frame)) return false;
        QElapsedTimer timer; timer.start();
        while ((controller->previewLoading() || controller->sourceFrameIndex() != frame) && timer.elapsed() < 30000) QTest::qWait(5);
        return !controller->previewLoading() && controller->sourceFrameIndex() == frame && number(controller->previewImage()) == frame + 1;
    };
    auto *focus = findNamed("stepForwardButton"); QVERIFY(focus);
    QVERIFY(seek(30)); focus->forceActiveFocus(); QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_I);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(30), 5000);
    QVERIFY(seek(89)); QTest::keyClick(window, Qt::Key_O);
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(89), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(in->thumbnail()), 31, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(out->thumbnail()), 90, 30000);
    QCOMPARE(in->thumbnail(), controller->sourceInThumbnail());
    QCOMPARE(out->thumbnail(), controller->sourceOutThumbnail());
    QCOMPARE(controller->sourceRange().value(QStringLiteral("frameCount")).toInt(), 60);
    QCOMPARE(controller->sourceRange().value(QStringLiteral("durationUs")).toLongLong(), qint64(2000000));
    QVERIFY(summary->property("text").toString().contains(QStringLiteral("60")));
    QVERIFY(summary->property("text").toString().contains(QStringLiteral("2,000000")));
    auto *timecode = findNamed("previewTimecode"); QVERIFY(timecode);
    QTRY_COMPARE_WITH_TIMEOUT(timecode->property("text").toString(), QStringLiteral("00:00:02.966"), 5000);
    auto *outControls = out->parentItem()->parentItem(); QVERIFY(outControls);
    auto *outTime = findItem(outControls, [](QQuickItem *item) {
        return item->property("text").toString().endsWith(QStringLiteral(" s"));
    });
    QVERIFY(outTime);
    QTRY_COMPARE_WITH_TIMEOUT(outTime->property("text").toString(), QStringLiteral("2,966 s"), 5000);
    // Przy minimalnym rozmiarze wszystkie akcje poprawnego zakresu muszą
    // mieścić się jednocześnie, bez przewijania panelu.
    for (auto *button : {setIn, setOut, goIn, goOut, append, clear}) {
        QVERIFY(button->isVisible());
        const QPointF top = button->mapToItem(range, QPointF(1, 1));
        const QPointF bottom = button->mapToItem(range, QPointF(button->width()-1, button->height()-1));
        QVERIFY2(range->contains(top) && range->contains(bottom), "Przycisk zakresu jest obcięty w oknie 1100x700");
    }

    const QString output = QDir(QString::fromUtf8(FRAME_RANGE_UI_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    QVERIFY(reveal(range, in)); QTest::qWait(250);
    QImage shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("zakres-31-90.png"))));
    for (auto *thumb : {in, out}) {
        const auto image = thumb->thumbnail();
        const qreal scale = qMin(thumb->width()/image.width(), thumb->height()/image.height());
        int observed = 0;
        for (int bit = 0; bit < 8; ++bit) {
            const QPointF local((thumb->width()-image.width()*scale)/2 + (36+bit*48)*image.width()/640.0*scale,
                                (thumb->height()-image.height()*scale)/2 + 320*image.height()/360.0*scale);
            const QPointF scene = thumb->mapToScene(local);
            const QPoint pixel(qRound(scene.x()*shot.width()/window->width()), qRound(scene.y()*shot.height()/window->height()));
            QVERIFY(shot.rect().contains(pixel));
            const int gray = qGray(shot.pixel(pixel)); QVERIFY(gray < 70 || gray > 180);
            if (gray > 180) observed |= 1 << bit;
        }
        QCOMPARE(observed, thumb == in ? 31 : 90);
    }
    QVERIFY(reveal(range, goIn)); QVERIFY(click(window, goIn));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(30), 30000);
    QVERIFY(reveal(range, goOut)); QVERIFY(click(window, goOut));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(89), 30000);
    QVERIFY(seek(31)); QVERIFY(reveal(range, setIn)); QVERIFY(click(window, setIn));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(31), 5000);
    QVERIFY(seek(30)); QVERIFY(reveal(range, setIn)); QVERIFY(click(window, setIn));
    QVERIFY(seek(88)); QVERIFY(reveal(range, setOut)); QVERIFY(click(window, setOut));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(88), 5000);
    QVERIFY(seek(89)); QVERIFY(reveal(range, setOut)); QVERIFY(click(window, setOut));
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);

    QQmlComponent component(&engine);
    component.setData("import QtQuick\nTextInput { width: 140; height: 30; text: ''; color: 'white' }", QUrl());
    auto *input = qobject_cast<QQuickItem *>(component.create()); QVERIFY2(input, qPrintable(component.errorString()));
    input->setParent(window->contentItem()); input->setParentItem(window->contentItem()); input->setZ(1000); input->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), 5000);
    QTest::keyClick(window, Qt::Key_I);
    QTest::keyClick(window, Qt::Key_O);
    QCOMPARE(input->property("text").toString(), QStringLiteral("io"));
    QCOMPARE(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(30));
    QCOMPARE(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(89));
    delete input;

    QVERIFY(reveal(range, clear)); QVERIFY(click(window, clear));
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QCOMPARE(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0));
    QCOMPARE(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149));
    QTRY_COMPARE_WITH_TIMEOUT(number(in->thumbnail()), 1, 30000);
    QTRY_COMPARE_WITH_TIMEOUT(number(out->thumbnail()), 150, 30000);
    QVERIFY(seek(89)); QVERIFY(reveal(range, setIn)); QVERIFY(click(window, setIn));
    QVERIFY(seek(30)); QVERIFY(reveal(range, setOut)); QVERIFY(click(window, setOut));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->sourceRange().value(QStringLiteral("valid")).toBool(), 5000);
    QVERIFY(!append->isEnabled());
    QVERIFY(!message->property("text").toString().isEmpty());
    QCOMPARE(controller->project().clips.size(), std::size_t(0));
    QVERIFY(reveal(range, append)); QTest::qWait(250);
    shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("odwrocony-zakres.png"))));
    QVERIFY(seek(30)); QVERIFY(reveal(range, setIn)); QVERIFY(click(window, setIn));
    QVERIFY(seek(89)); QVERIFY(reveal(range, setOut)); QVERIFY(click(window, setOut));
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QVERIFY(reveal(range, append)); QVERIFY(click(window, append));
    QTRY_COMPARE_WITH_TIMEOUT(controller->project().clips.size(), std::size_t(2), 5000);
    const auto &video = controller->project().clips[0], &audio = controller->project().clips[1];
    QVERIFY(video.linkId && audio.linkId && video.linkId == audio.linkId);
    QVERIFY(video.frameRange && audio.frameRange && *video.frameRange == *audio.frameRange);
    QCOMPARE(video.frameRange->in.presentationIndex, std::uint64_t(30));
    QCOMPARE(video.frameRange->out.presentationIndex, std::uint64_t(89));

    auto *film = findNamed("filmTab"); QVERIFY(film); QVERIFY(click(window, film));
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), EditorController::Film, 5000);
    QVERIFY(controller->requestPreview(0));
    QTRY_COMPARE_WITH_TIMEOUT(controller->sourceFrameIndex(), qint64(30), 30000);
    QCOMPARE(number(controller->previewImage()), 31);
    QTest::qWait(250); shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("film-po-dodaniu.png"))));
    QTRY_VERIFY_WITH_TIMEOUT(sourceRow(secondId), 5000);
    row = sourceRow(secondId);
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, row->mapToScene(QPointF(row->width()/2, row->height()/2)).toPoint());
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewSourceId(), secondId, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(controller->sourceRange().value(QStringLiteral("valid")).toBool(), 30000);
    QCOMPARE(controller->sourceRange().value(QStringLiteral("inIndex")).toLongLong(), qint64(0));
    QCOMPARE(controller->sourceRange().value(QStringLiteral("outIndex")).toLongLong(), qint64(149));
    qInfo().noquote() << "Zrzuty okna T19:" << output;
    window->close();
}

void FrameRangeUiTest::fullTwoFrameImportOnTimeline() try
{
    namespace core = montaz::core;
    namespace media = montaz::media;
    const QString output = QDir(QString::fromUtf8(FRAME_RANGE_UI_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(output));
    const QString sourcePath = QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QStringLiteral("t17-numbered-30.mp4"));
    const auto sourceFs = std::filesystem::path(sourcePath.toStdWString());
    const auto metadata = media::probe(sourceFs); QVERIFY2(bool(metadata), metadata.error.c_str());
    media::VideoReader reference;
    const auto opened = reference.open(sourceFs); QVERIFY2(bool(opened), opened.error.c_str());
    const auto first = reference.seekByIndex(148), last = reference.seekByIndex(149);
    const auto end = reference.boundaryAfter(149);
    QVERIFY(first.frame && last.frame && end.boundary && first.frame->presentationUs && last.frame->presentationUs);
    const auto point = [](const media::VideoFrame &f) {
        return core::SourceFramePoint{f.presentationIndex, f.pts, f.presentationPts, *f.presentationUs};
    };
    const core::FrameRange range{first.frame->streamIndex, first.frame->timeBase.num, first.frame->timeBase.den,
        point(*first.frame), point(*last.frame), {end.boundary->pts, end.boundary->timeUs}};
    core::Project project; project.sources.push_back(metadata.source);
    const auto selected = core::appendFrameRange(project, metadata.source.id, range);
    QVERIFY2(selected.ok(), selected.error.c_str()); project = *selected.project;
    project.profile.width = 640; project.profile.height = 360; project.profile.fpsNum = 30; project.profile.fpsDen = 1;
    const QString target = QDir(output).filePath(QStringLiteral("dwie-klatki.mp4"));
    const auto encoded = montaz::exporting::exportVideoOnly(project, std::filesystem::path(target.toStdWString()),
        [&](const std::filesystem::path &partial) {
            const auto checked = media::probe(partial); if (!checked) return false;
            media::VideoReader reader; if (!reader.open(partial)) return false;
            for (int expected : {149, 150}) {
                const auto frame = reader.next();
                if (!frame.frame || frame.status != media::VideoReadStatus::Frame) return false;
                const auto cpu = montaz::render::renderCpuFrame(*frame.frame, 640, 360);
                const QImage image(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
                if (number(image) != expected) return false;
            }
            return reader.next().status == media::VideoReadStatus::EndOfStream;
        });
    QCOMPARE(encoded, std::int64_t(2));

    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()); QVERIFY(window);
    window->resize(1100, 700); QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    auto *controller = window->findChild<EditorController *>(); QVERIFY(controller);
    controller->importUrls({QUrl::fromLocalFile(target)}); QVERIFY(waitImports(*controller));
    auto *model = controller->sourceModel(); QCOMPARE(model->rowCount(), 1);
    const QString id = model->data(model->index(0, 0), SourceModel::SourceIdRole).toString();
    QVERIFY(!QUuid(id).isNull());
    for (int i = 0; i < 3; ++i) QVERIFY2(controller->appendSource(id), qPrintable(controller->appendError()));
    controller->showFilm();
    QTRY_COMPARE_WITH_TIMEOUT(controller->previewMode(), EditorController::Film, 5000);
    QCOMPARE(controller->timelineDurationUs(), qint64(200000));
    QVERIFY(controller->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->projectFrameIndex() == 0
                             && number(controller->previewImage()) == 149, 30000);
    auto *step = findItem(window->contentItem(), [](QQuickItem *item) { return item->objectName() == QLatin1String("stepForwardButton"); });
    QVERIFY(step);
    const int expected[] = {149, 150, 149, 150, 149, 150};
    for (int index = 1; index < 6; ++index) {
        QVERIFY(click(window, step));
        QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->projectFrameIndex() == index
                                 && number(controller->previewImage()) == expected[index], 30000);
        QVERIFY2(controller->previewError().isEmpty(), qPrintable(controller->previewError()));
        qInfo() << "Film klatka projektu:" << index << "numer obrazu:" << expected[index]
                << "czas:" << controller->frameTimeUs();
    }
    if (step->isEnabled()) QVERIFY(click(window, step));
    QTest::qWait(300);
    QCOMPARE(controller->projectFrameIndex(), qint64(5)); QCOMPARE(number(controller->previewImage()), 150);
    QVERIFY(!controller->playing());
    QTest::qWait(250);
    const QImage shot = window->grabWindow(); QVERIFY(!shot.isNull());
    QVERIFY(shot.save(QDir(output).filePath(QStringLiteral("szesc-klatek-koniec.png"))));
    QVERIFY(controller->requestPreview(0));
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->projectFrameIndex() == 0
                             && number(controller->previewImage()) == 149, 30000);
    QVERIFY(controller->play());
    QTRY_VERIFY_WITH_TIMEOUT(!controller->playing(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!controller->previewLoading() && controller->projectFrameIndex() == 5
                             && number(controller->previewImage()) == 150, 30000);
    qInfo().noquote() << "Dowod okna dwuklatkowego T25:" << output;
    window->close();
} catch (const std::exception &e) { QFAIL(e.what()); }

QTEST_MAIN(FrameRangeUiTest)
#include "tst_frame_range_ui.moc"
