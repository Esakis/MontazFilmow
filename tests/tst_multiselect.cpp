#include "app/ClipModel.h"
#include "app/EditorController.h"
#include "core/Project.h"
#include <QDir>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <functional>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
std::vector<Clip> videos(const Project &project) {
  std::vector<Clip> result;
  for (const auto &clip : project.clips)
    if (clip.track == TrackKind::Video)
      result.push_back(clip);
  std::sort(result.begin(), result.end(),
            [](const Clip &a, const Clip &b) { return a.startUs < b.startUs; });
  return result;
}
const Clip *byId(const Project &project, const Id &id) {
  const auto it = std::find_if(project.clips.begin(), project.clips.end(),
                               [&](const Clip &clip) { return clip.id == id; });
  return it == project.clips.end() ? nullptr : &*it;
}
const Clip *linked(const Project &project, const Clip &video) {
  const auto it = std::find_if(
      project.clips.begin(), project.clips.end(), [&](const Clip &clip) {
        return clip.track == TrackKind::Original && video.linkId &&
               clip.linkId == video.linkId;
      });
  return it == project.clips.end() ? nullptr : &*it;
}
void prepare(EditorController &editor, bool gaps) {
  const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
  editor.importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),
                     QUrl::fromLocalFile(fixtures.filePath("B.mp4")),
                     QUrl::fromLocalFile(fixtures.filePath("music.wav"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  for (int i = 0; i < 4; ++i)
    QVERIFY(editor.appendSource(sourceId(editor, i % 2)));
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Music),
                                0));
  if (gaps) {
    auto project = editor.project();
    const auto list = videos(project);
    for (size_t i = 0; i < list.size(); ++i)
      for (auto &clip : project.clips)
        if (clip.id == list[i].id ||
            (list[i].linkId && clip.linkId == list[i].linkId))
          clip.startUs += qint64(i) * 2000000;
    QVERIFY(editor.apply(project));
  }
  editor.showFilm();
}
QString qs(const Id &id) { return QString::fromStdString(id); }
QQuickItem *findItem(QQuickItem *root,
                     const std::function<bool(QQuickItem *)> &test) {
  if (test(root))
    return root;
  for (auto *child : root->childItems())
    if (auto *result = findItem(child, test))
      return result;
  return nullptr;
}
QQuickItem *clipItem(QQuickWindow *window, const Id &id) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == QStringLiteral("timelineClip") &&
           item->property("clipId").toString() == qs(id) && item->isVisible();
  });
}
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
void moveMouse(QQuickWindow *window, QPoint start, QPoint end) {
  for (int step = 1; step <= 8; ++step)
    QTest::mouseMove(window, start + (end - start) * step / 8, 30);
}
} // namespace

class MultiSelectTest : public QObject {
  Q_OBJECT
private slots:
  void selection();
  void moveGroup();
  void removeCollision();
  void removeGroup_data();
  void removeGroup();
  void windowWorkflow();
  void windowDelete_data();
  void windowDelete();
};

void MultiSelectTest::selection() {
  EditorController editor;
  prepare(editor, false);
  const auto list = videos(editor.project());
  QCOMPARE(list.size(), size_t(4));
  const auto *audio = linked(editor.project(), list[1]);
  QVERIFY(audio);
  QVERIFY(editor.selectClip(qs(list[0].id)));
  QVERIFY(editor.toggleClipSelection(qs(audio->id)));
  QVERIFY(editor.selectedClipIds().contains(qs(list[0].id)));
  QVERIFY(editor.selectedClipIds().contains(qs(list[1].id)) ||
          editor.selectedClipIds().contains(qs(audio->id)));
  QVERIFY(editor.toggleClipSelection(qs(list[1].id)));
  QVERIFY(!editor.selectedClipIds().contains(qs(list[1].id)));
  QVERIFY(!editor.selectedClipIds().contains(qs(audio->id)));
  QVERIFY(editor.selectClip(qs(list[2].id)));
  QCOMPARE(editor.selectedClipIds().size(), 2);
  QVERIFY(editor.selectedClipIds().contains(qs(list[2].id)));
  QVERIFY(editor.selectedClipIds().contains(
      qs(linked(editor.project(), list[2])->id)));
}

void MultiSelectTest::moveGroup() {
  EditorController editor;
  prepare(editor, true);
  const auto list = videos(editor.project());
  auto fractional = editor.project();
  for (int i : {1, 3})
    for (auto &clip : fractional.clips)
      if (clip.id == list[i].id ||
          (list[i].linkId && clip.linkId == list[i].linkId))
        clip.startFraction = Submicrosecond(1, 3);
  QVERIFY(editor.apply(fractional));
  QVERIFY(editor.addCue("free", "1", "2"));
  QVERIFY(editor.addCue("anchored", "8", "9"));
  const auto cueId = editor.project().cues.back().id;
  QVERIFY(editor.pinCue(qs(cueId), qs(list[1].id)));
  QVERIFY(editor.selectClip(qs(list[1].id)));
  QVERIFY(editor.toggleClipSelection(qs(list[3].id)));
  const auto before = editor.project();
  QVERIFY(!editor.canSplitSelectedClip());
  QVERIFY(!editor.copySelectedClip());
  QVERIFY(!editor.duplicateSelectedClip());
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.moveSelectedClips(-9000000));
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(!editor.moveSelectedClips(3000000));
  QVERIFY(editor.project() == before);
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.moveSelectedClips(1000000));
  QCOMPARE(editor.documentRevision(), revision + 1);
  const auto after = editor.project();
  for (int i : {1, 3}) {
    const auto *old = byId(before, list[i].id);
    const auto *now = byId(after, list[i].id);
    QVERIFY(old && now);
    QCOMPARE(now->startUs, old->startUs + 1000000);
    QVERIFY(now->startFraction == old->startFraction);
    const auto *oldAudio = linked(before, *old);
    const auto *newAudio = linked(after, *now);
    QVERIFY(oldAudio && newAudio);
    QCOMPARE(newAudio->id, oldAudio->id);
    QCOMPARE(newAudio->startUs, oldAudio->startUs + 1000000);
  }
  for (int i : {0, 2})
    QVERIFY(*byId(before, list[i].id) == *byId(after, list[i].id));
  QVERIFY(after.cues == before.cues);
  for (const auto &clip : before.clips)
    if (clip.track == TrackKind::Music)
      QVERIFY(*byId(after, clip.id) == clip);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == after);
}

void MultiSelectTest::removeCollision() {
  EditorController editor;
  prepare(editor, false);
  auto project = editor.project();
  const auto list = videos(project);
  for (size_t i = 0; i < list.size(); ++i)
    for (auto &clip : project.clips)
      if (clip.id == list[i].id ||
          (list[i].linkId && clip.linkId == list[i].linkId))
        clip.startUs += qint64(i) * 8000000;
  auto obstacle = *linked(project, list[0]);
  obstacle.id = newId();
  obstacle.linkId.reset();
  obstacle.startUs = 18000000;
  project.clips.push_back(obstacle);
  QVERIFY(editor.apply(project));
  QVERIFY(editor.selectClip(qs(list[1].id)));
  QVERIFY(editor.toggleClipSelection(qs(list[3].id)));
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.removeSelectedClip(true));
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == before);
}

void MultiSelectTest::removeGroup_data() {
  QTest::addColumn<bool>("closeGap");
  QTest::newRow("delete") << false;
  QTest::newRow("ripple") << true;
}
void MultiSelectTest::removeGroup() {
  QFETCH(bool, closeGap);
  EditorController editor;
  prepare(editor, false);
  auto list = videos(editor.project());
  QVERIFY(editor.addCue("free", "11", "12"));
  QVERIFY(editor.addCue("anchored", "6", "7"));
  const auto pinned = editor.project().cues.back().id;
  QVERIFY(editor.pinCue(qs(pinned), qs(list[1].id)));
  QVERIFY(editor.selectClip(qs(list[1].id)));
  QVERIFY(editor.toggleClipSelection(qs(list[3].id)));
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(editor.removeSelectedClip(closeGap));
  QCOMPARE(editor.documentRevision(), revision + 1);
  const auto after = editor.project();
  for (int i : {1, 3}) {
    QVERIFY(!byId(after, list[i].id));
    QVERIFY(!byId(after, linked(before, list[i])->id));
  }
  QVERIFY(*byId(after, list[0].id) == *byId(before, list[0].id));
  QCOMPARE(byId(after, list[2].id)->startUs,
           qint64(closeGap ? 5000000 : 10000000));
  const auto *pair = linked(after, *byId(after, list[2].id));
  QVERIFY(pair);
  QCOMPARE(pair->startUs, byId(after, list[2].id)->startUs);
  for (const auto &clip : before.clips)
    if (clip.track == TrackKind::Music)
      QVERIFY(*byId(after, clip.id) == clip);
  QVERIFY(std::none_of(after.cues.begin(), after.cues.end(),
                       [&](const Cue &cue) { return cue.id == pinned; }));
  QCOMPARE(after.cues.size(), size_t(1));
  QCOMPARE(after.cues[0].text, std::string("free"));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == after);
}

void MultiSelectTest::windowWorkflow() {
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  prepare(*editor, true);
  QVERIFY(editor->requestPreview(1000000));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor->previewLoading() &&
          editor->frameRevision() == editor->documentRevision() &&
          editor->frameGeneration() == editor->requestGeneration(),
      30000);
  const auto list = videos(editor->project());
  auto *first = clipItem(window, list[0].id);
  auto *second = clipItem(window, list[2].id);
  QVERIFY(first && second);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(first));
  QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier,
                    center(second));
  QTRY_VERIFY_WITH_TIMEOUT(
      editor->selectedClipIds().contains(qs(list[0].id)) &&
          editor->selectedClipIds().contains(qs(list[2].id)),
      5000);
  QVERIFY(first->property("selected").toBool());
  QVERIFY(second->property("selected").toBool());
  auto *firstAudio = clipItem(window, linked(editor->project(), list[0])->id);
  auto *secondAudio = clipItem(window, linked(editor->project(), list[2])->id);
  QVERIFY(firstAudio && secondAudio);
  QVERIFY(firstAudio->property("selected").toBool());
  QVERIFY(secondAudio->property("selected").toBool());
  auto *splitButton = findItem(window->contentItem(), [](QQuickItem *item) {
    return item->objectName() == QStringLiteral("splitButton");
  });
  QVERIFY(splitButton);
  QVERIFY(!splitButton->isEnabled());
  QTest::qWait(100);
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor->previewLoading() &&
          editor->frameRevision() == editor->documentRevision() &&
          editor->frameGeneration() == editor->requestGeneration(),
      30000);
  const QString out =
      QDir(QString::fromUtf8(MULTI_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(out));
  QVERIFY(window->grabWindow().save(QDir(out).filePath("selection.png")));
  const auto before = editor->project();
  const auto revision = editor->documentRevision();
  const QPoint from = center(first);
  const QPoint to = from + QPoint(40, 0);
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
  moveMouse(window, from, to);
  QTRY_VERIFY_WITH_TIMEOUT(editor->moveActive(), 5000);
  QTest::keyClick(window, Qt::Key_Escape);
  QTRY_VERIFY_WITH_TIMEOUT(!editor->moveActive(), 5000);
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
  QVERIFY(editor->project() == before);
  QCOMPARE(editor->documentRevision(), revision);
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
  moveMouse(window, from, to);
  QTRY_VERIFY_WITH_TIMEOUT(editor->moveActive(), 5000);
  QVERIFY(editor->project() == before);
  QVERIFY(window->grabWindow().save(QDir(out).filePath("drag.png")));
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
  QTRY_VERIFY_WITH_TIMEOUT(!editor->moveActive(), 5000);
  QTRY_COMPARE_WITH_TIMEOUT(editor->documentRevision(), revision + 1, 5000);
  const auto after = editor->project();
  const auto delta = byId(after, list[0].id)->startUs - list[0].startUs;
  QVERIFY(delta > 0);
  QCOMPARE(byId(after, list[2].id)->startUs - list[2].startUs, delta);
  QVERIFY(window->grabWindow().save(QDir(out).filePath("drop.png")));
  qInfo().noquote() << "Zrzuty R03:" << out << "deltaUs" << delta;
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->redo());
  QVERIFY(editor->project() == after);
  QVERIFY(editor->selectClip(qs(list[0].id)));
  QVERIFY(editor->toggleClipSelection(qs(list[2].id)));
  auto *selected = clipItem(window, list[0].id);
  QVERIFY(selected);
  selected->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(selected->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_Escape);
  QTRY_VERIFY_WITH_TIMEOUT(editor->selectedClipIds().isEmpty(), 5000);
  window->close();
}
void MultiSelectTest::windowDelete_data() {
  QTest::addColumn<bool>("closeGap");
  QTest::newRow("Delete") << false;
  QTest::newRow("Shift-Delete") << true;
}
void MultiSelectTest::windowDelete() {
  QFETCH(bool, closeGap);
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  prepare(*editor, false);
  const auto list = videos(editor->project());
  auto *first = clipItem(window, list[0].id);
  auto *third = clipItem(window, list[2].id);
  QVERIFY(first && third);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(first));
  QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, center(third));
  QTRY_VERIFY_WITH_TIMEOUT(
      editor->selectedClipIds().contains(qs(list[0].id)) &&
          editor->selectedClipIds().contains(qs(list[2].id)),
      5000);
  const auto before = editor->project();
  const auto revision = editor->documentRevision();
  QTest::keyClick(window, Qt::Key_Delete,
                  closeGap ? Qt::ShiftModifier : Qt::NoModifier);
  QTRY_COMPARE_WITH_TIMEOUT(editor->documentRevision(), revision + 1, 5000);
  const auto after = editor->project();
  QVERIFY(!byId(after, list[0].id));
  QVERIFY(!byId(after, list[2].id));
  QCOMPARE(byId(after, list[1].id)->startUs, qint64(closeGap ? 0 : 5000000));
  QCOMPARE(byId(after, list[3].id)->startUs,
           qint64(closeGap ? 5000000 : 15000000));
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->redo());
  QVERIFY(editor->project() == after);
  window->close();
}
QTEST_MAIN(MultiSelectTest)
#include "tst_multiselect.moc"
