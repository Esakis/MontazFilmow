#include "app/ClipModel.h"
#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "core/ClipClipboard.h"
#include "storage/ProjectJson.h"
#include <QDir>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <set>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
std::vector<Clip> clips(const Project &project, TrackKind track) {
  std::vector<Clip> result;
  for (const auto &clip : project.clips)
    if (clip.track == track)
      result.push_back(clip);
  std::sort(result.begin(), result.end(),
            [](const Clip &a, const Clip &b) { return a.startUs < b.startUs; });
  return result;
}
const Clip *findClip(const Project &project, const Id &id) {
  const auto it = std::find_if(project.clips.begin(), project.clips.end(),
                               [&](const Clip &clip) { return clip.id == id; });
  return it == project.clips.end() ? nullptr : &*it;
}
QQuickItem *named(QQuickItem *root, const QString &name) {
  if (root->objectName() == name)
    return root;
  for (auto *child : root->childItems())
    if (auto *item = named(child, name))
      return item;
  return nullptr;
}
void prepare(EditorController &editor) {
  const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
  editor.importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),
                     QUrl::fromLocalFile(fixtures.filePath("B.mp4")),
                     QUrl::fromLocalFile(fixtures.filePath("music.wav"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 1)));
  editor.showFilm();
}
void seek(EditorController &editor, qint64 timeUs) {
  QVERIFY(editor.requestPreview(timeUs));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.previewLoading() &&
          editor.frameRevision() == editor.documentRevision() &&
          editor.frameGeneration() == editor.requestGeneration(),
      30000);
}
} // namespace

class ClipboardTest : public QObject {
  Q_OBJECT
private slots:
  void invalidSnapshot();
  void sizeLimitAtomic();
  void preciseInsertion();
  void insertionSnapshot();
  void gapAndDuplicate();
  void standaloneCollision();
  void gapOverlap();
  void documentIsolation();
  void windowWorkflow();
};

void ClipboardTest::sizeLimitAtomic() {
  EditorController editor;
  prepare(editor);
  auto project = editor.project();
  auto first = std::find_if(project.clips.begin(), project.clips.end(),
                            [](const Clip &clip) { return clip.track == TrackKind::Video; });
  QVERIFY(first != project.clips.end());
  const auto selectedId = first->id;
  std::vector<TransformKeyframe> points;
  points.reserve(100000);
  for (int i = 0; i < 100000; ++i) {
    TransformKeyframe point;
    point.offsetUs = qint64(i) * 40;
    point.transform = {0.123456789012345, 0.234567890123456, 1.12345678901234, 2.3456789012345};
    points.push_back(point);
  }
  first->transformKeyframes = TransformKeyframes(std::move(points));
  const Clip prototype = *first;
  auto withAnotherVideo = [&](const Project &input, int sequence) {
    auto candidate = input;
    auto extra = prototype;
    extra.id = newId(); extra.linkId.reset(); extra.startUs = qint64(10000000) + qint64(sequence) * 5000000;
    candidate.clips.push_back(std::move(extra));
    return candidate;
  };
  bool nearLimit = false;
  for (int i = 0; i < 12; ++i) {
    const auto baseError = storage::ProjectJson::checkSize(project);
    QVERIFY2(baseError.isEmpty(), qPrintable(baseError));
    auto candidate = withAnotherVideo(project, i);
    const auto candidateError = storage::ProjectJson::checkSize(candidate);
    if (!candidateError.isEmpty()) {
      QVERIFY2(candidateError.contains(QStringLiteral("32 MiB")), qPrintable(candidateError));
      nearLimit = true;
      break;
    }
    project = std::move(candidate);
  }
  QVERIFY2(nearLimit, "Nie osiągnięto granicy 32 MiB przy kolejnej animacji");
  QVERIFY(editor.replaceDocument(project));
  const auto selected = QString::fromStdString(selectedId);
  QVERIFY(editor.selectClip(selected));
  QVERIFY(editor.setClipColorEffects(selected, .2, 1.0, 0.0));
  QVERIFY(editor.canUndo());
  QVERIFY(editor.copySelectedClip());
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  const bool undoBefore = editor.canUndo(), redoBefore = editor.canRedo();
  QVERIFY(storage::ProjectJson::checkSize(before).isEmpty());
  QVERIFY(!editor.duplicateSelectedClip());
  QVERIFY2(editor.clipClipboardError().contains(QStringLiteral("32 MiB")), qPrintable(editor.clipClipboardError()));
  QVERIFY(editor.project() == before); QCOMPARE(editor.documentRevision(), revision);
  QCOMPARE(editor.canUndo(), undoBefore); QCOMPARE(editor.canRedo(), redoBefore);
  QVERIFY(!editor.pasteClipAt(0));
  QVERIFY2(editor.clipClipboardError().contains(QStringLiteral("32 MiB")), qPrintable(editor.clipClipboardError()));
  QVERIFY(editor.project() == before); QCOMPARE(editor.documentRevision(), revision);
  QCOMPARE(editor.canUndo(), undoBefore); QCOMPARE(editor.canRedo(), redoBefore);
  QVERIFY(editor.undo()); QVERIFY(editor.project() != before);
  QVERIFY(editor.redo()); QVERIFY(editor.project() == before);
  qInfo() << "R30 size limit atomic: 100000 keyframes, base clips" << before.clips.size()
          << "revision unchanged" << revision;
}
void ClipboardTest::invalidSnapshot() {
  EditorController editor;
  prepare(editor);
  const auto original = editor.project();
  const auto clip = clips(original, TrackKind::Video).front();
  auto snapshot = snapshotClip(original, clip.id);
  QVERIFY(!snapshot.clips.empty());
  Cue cue;
  cue.text = "invalid anchor";
  cue.startUs = 0;
  cue.endUs = 1000000;
  snapshot.cues.push_back(cue);
  const auto missing =
      insertClipSnapshot(original, snapshot, PreciseTimeUs{0, {}});
  QVERIFY(!missing.project);
  QVERIFY(!missing.error.empty());
  QVERIFY(editor.project() == original);
  snapshot.cues.back().anchor = CueAnchor{newId(), {}, {}};
  const auto foreign =
      insertClipSnapshot(original, snapshot, PreciseTimeUs{0, {}});
  QVERIFY(!foreign.project);
  QVERIFY(!foreign.error.empty());
  QVERIFY(editor.project() == original);
}

void ClipboardTest::preciseInsertion() {
  EditorController editor;
  prepare(editor);
  auto project = editor.project();
  const auto original = clips(project, TrackKind::Video);
  const auto bId = original[1].id;
  for (auto &clip : project.clips)
    if (clip.id == bId ||
        (original[1].linkId && clip.linkId == original[1].linkId))
      clip.startUs += 3000000;
  const auto snapshot = snapshotClip(project, original[0].id);
  const PreciseTimeUs destination{6000000, Submicrosecond(1, 3)};
  const auto result = insertClipSnapshot(project, snapshot, destination);
  QVERIFY2(result.project.has_value(), result.error.c_str());
  const auto *inserted = findClip(*result.project, result.selectedClipId);
  QVERIFY(inserted);
  QCOMPARE(inserted->startUs, destination.wholeUs);
  QVERIFY(inserted->startFraction == destination.fraction);
  const auto *shifted = findClip(*result.project, bId);
  QVERIFY(shifted);
  QCOMPARE(shifted->startUs, qint64(11000000));
  QVERIFY(shifted->startFraction == destination.fraction);
  QVERIFY(clipEndTime(*inserted) ==
          (PreciseTimeUs{shifted->startUs, shifted->startFraction}));
}

void ClipboardTest::insertionSnapshot() {
  EditorController editor;
  prepare(editor);
  const auto initialVideos = clips(editor.project(), TrackKind::Video);
  QCOMPARE(initialVideos.size(), size_t(2));
  const Id aId = initialVideos[0].id;
  const Id bId = initialVideos[1].id;
  const QString a = QString::fromStdString(aId);
  QVERIFY(editor.setClipRate(a, 1, 2));
  QVERIFY(editor.setClipColorEffects(a, .5, 1.1, .05));
  QVERIFY(editor.addCue("pinned", "1", "3"));
  const auto cueId = editor.project().cues.back().id;
  QVERIFY(editor.pinCue(QString::fromStdString(cueId), a));
  QVERIFY(editor.selectClip(a));
  const auto snapshot = *findClip(editor.project(), aId);
  QVERIFY(editor.copySelectedClip());
  QVERIFY(editor.setClipColorEffects(a, .8, 1., 0.));
  seek(editor, 2000000);
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(editor.pasteClip());
  QCOMPARE(editor.documentRevision(), revision + 1);
  const auto after = editor.project();
  const auto result = clips(after, TrackKind::Video);
  QCOMPARE(result.size(), size_t(3));
  const Clip &inserted = result[0];
  QVERIFY(inserted.id != aId && inserted.id != bId);
  QCOMPARE(QString::fromStdString(inserted.id), editor.selectedClipId());
  QCOMPARE(inserted.startUs, qint64(0));
  QCOMPARE(result[1].id, aId);
  QCOMPARE(result[1].startUs, clipEndUs(inserted));
  QCOMPARE(result[2].id, bId);
  QCOMPARE(result[2].startUs, clipEndUs(result[1]));
  QCOMPARE(inserted.sourceId, snapshot.sourceId);
  QCOMPARE(inserted.inUs, snapshot.inUs);
  QCOMPARE(inserted.outUs, snapshot.outUs);
  QCOMPARE(inserted.rateNum, snapshot.rateNum);
  QCOMPARE(inserted.rateDen, snapshot.rateDen);
  QVERIFY(inserted.effects == snapshot.effects);
  QVERIFY(inserted.linkId.has_value());
  QVERIFY(inserted.linkId != snapshot.linkId);
  const auto audio = clips(after, TrackKind::Original);
  const auto pair =
      std::find_if(audio.begin(), audio.end(),
                   [&](const Clip &x) { return x.linkId == inserted.linkId; });
  QVERIFY(pair != audio.end());
  QVERIFY(pair->id != inserted.id);
  QCOMPARE(pair->startUs, inserted.startUs);
  QCOMPARE(clipEndUs(*pair), clipEndUs(inserted));
  QCOMPARE(after.cues.size(), size_t(2));
  const auto copiedCue =
      std::find_if(after.cues.begin(), after.cues.end(), [&](const Cue &cue) {
        return cue.id != cueId && cue.anchor &&
               cue.anchor->clipId == inserted.id;
      });
  QVERIFY(copiedCue != after.cues.end());
  QCOMPARE(copiedCue->text, std::string("pinned"));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == after);
}

void ClipboardTest::gapAndDuplicate() {
  EditorController editor;
  prepare(editor);
  auto project = editor.project();
  const auto original = clips(project, TrackKind::Video);
  const auto aId = original[0].id;
  const auto bId = original[1].id;
  for (auto &clip : project.clips)
    if (clip.id == bId ||
        (original[1].linkId && clip.linkId == original[1].linkId))
      clip.startUs += 8000000;
  QVERIFY(editor.apply(project));
  QVERIFY(editor.selectClip(QString::fromStdString(aId)));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 7000000);
  QVERIFY(editor.pasteClip());
  const auto pasted = editor.project();
  auto result = clips(pasted, TrackKind::Video);
  QCOMPARE(result.size(), size_t(3));
  QCOMPARE(result[1].startUs, qint64(7000000));
  QCOMPARE(findClip(pasted, bId)->startUs, qint64(13000000));
  QVERIFY(editor.selectClip(QString::fromStdString(bId)));
  const auto beforeDuplicate = editor.project();
  QVERIFY(editor.duplicateSelectedClip());
  auto duplicate = editor.project();
  result = clips(duplicate, TrackKind::Video);
  QCOMPARE(result.size(), size_t(4));
  QCOMPARE(result.back().startUs, clipEndUs(*findClip(duplicate, bId)));
  QCOMPARE(result.back().sourceId, findClip(duplicate, bId)->sourceId);
  QCOMPARE(editor.selectedClipId(), QString::fromStdString(result.back().id));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == beforeDuplicate);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == duplicate);
  seek(editor, 20000000);
  QVERIFY(editor.pasteClip());
  const auto *pastedAgain =
      findClip(editor.project(), editor.selectedClipId().toStdString());
  QVERIFY(pastedAgain);
  QCOMPARE(pastedAgain->sourceId, original[0].sourceId);
}

void ClipboardTest::gapOverlap() {
  EditorController editor;
  prepare(editor);
  auto project = editor.project();
  const auto original = clips(project, TrackKind::Video);
  const auto bId = original[1].id;
  for (auto &clip : project.clips)
    if (clip.id == bId ||
        (original[1].linkId && clip.linkId == original[1].linkId))
      clip.startUs += 3000000;
  QVERIFY(editor.apply(project));
  QVERIFY(editor.selectClip(QString::fromStdString(original[0].id)));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 6000000);
  const auto before = editor.project();
  QVERIFY(editor.pasteClip());
  const auto after = editor.project();
  const auto videos = clips(after, TrackKind::Video);
  QCOMPARE(videos.size(), size_t(3));
  QCOMPARE(videos[1].startUs, qint64(6000000));
  QCOMPARE(findClip(after, bId)->startUs, clipEndUs(videos[1]));
  QCOMPARE(findClip(after, bId)->startUs, qint64(11000000));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == after);
}

void ClipboardTest::standaloneCollision() {
  EditorController editor;
  prepare(editor);
  QVERIFY(editor.addAudioSource(sourceId(editor, 2), int(app::ClipModel::Music),
                                0));
  const auto music = clips(editor.project(), TrackKind::Music);
  QCOMPARE(music.size(), size_t(1));
  QVERIFY(editor.selectClip(QString::fromStdString(music[0].id)));
  QVERIFY(editor.copySelectedClip());
  seek(editor, 1000000);
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.pasteClip());
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == before);
  QVERIFY(!editor.clipClipboardError().isEmpty());
  QVERIFY(editor.clipClipboardError().contains(
      QStringLiteral("d\u017awi\u0119kow")));
  for (int i = 0; i < 5; ++i)
    QVERIFY(editor.appendSource(sourceId(editor, 0)));
  seek(editor, 21000000);
  const auto beforeSuccess = editor.project();
  QVERIFY(editor.pasteClip());
  const auto afterSuccess = editor.project();
  const auto result = clips(afterSuccess, TrackKind::Music);
  QCOMPARE(result.size(), size_t(2));
  QCOMPARE(result[1].startUs, qint64(21000000));
  QVERIFY(result[1].id != music[0].id);
  QCOMPARE(editor.selectedClipId(), QString::fromStdString(result[1].id));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == beforeSuccess);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == afterSuccess);
}

void ClipboardTest::documentIsolation() {
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  prepare(editor);
  const auto saved = editor.project();
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto file = QUrl::fromLocalFile(directory.filePath("project.montaz"));
  document.saveAs();
  document.saveFile(file);
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QVERIFY(editor.selectClip(
      QString::fromStdString(clips(saved, TrackKind::Video)[0].id)));
  QVERIFY(editor.copySelectedClip());
  document.openFile(file);
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == saved,
                           30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  editor.showFilm();
  seek(editor, 1000000);
  const auto reopened = editor.project();
  QVERIFY(!editor.pasteClip());
  QVERIFY(editor.project() == reopened);
  QVERIFY(editor.selectClip(
      QString::fromStdString(clips(saved, TrackKind::Video)[0].id)));
  QVERIFY(editor.copySelectedClip());
  document.newDocument();
  if (!editor.project().clips.empty())
    document.resolveUnsaved(app::DocumentController::Discard);
  QVERIFY(editor.project().clips.empty());
  QVERIFY(!editor.pasteClip());
}

void ClipboardTest::windowWorkflow() {
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  prepare(*editor);
  const auto video = clips(editor->project(), TrackKind::Video);
  QVERIFY(editor->selectClip(QString::fromStdString(video[0].id)));
  seek(*editor, 2000000);
  auto *focus =
      named(window->contentItem(), QStringLiteral("stepForwardButton"));
  QVERIFY(focus);
  QQmlComponent component(&engine);
  component.setData(
      "import QtQuick\nTextInput { width: 140; height: 30; z: 10000 }", QUrl());
  auto *input = qobject_cast<QQuickItem *>(component.create());
  QVERIFY2(input, qPrintable(component.errorString()));
  input->setParent(window->contentItem());
  input->setParentItem(window->contentItem());
  input->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), 5000);
  const auto beforeText = editor->project();
  QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
  QVERIFY(editor->project() == beforeText);
  delete input;
  focus->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
  const auto before = editor->project();
  QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
  const QString out =
      QDir(QString::fromUtf8(CLIPBOARD_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(out));
  auto *button =
      named(window->contentItem(), QStringLiteral("removeMenuButton"));
  QVERIFY(button);
  QVERIFY(button->isEnabled());
  QTest::mouseClick(
      window, Qt::LeftButton, Qt::NoModifier,
      button->mapToScene(QPointF(button->width() / 2, button->height() / 2))
          .toPoint());
  QQuickItem *copy = nullptr;
  QQuickItem *paste = nullptr;
  QQuickItem *duplicate = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (copy = named(window->contentItem(), QStringLiteral("copyClipAction"))) &&
          (paste = named(window->contentItem(),
                         QStringLiteral("pasteClipAction"))) &&
          (duplicate = named(window->contentItem(),
                             QStringLiteral("duplicateClipAction"))),
      5000);
  QVERIFY(copy->isVisible() && paste->isVisible() && duplicate->isVisible());
  QVERIFY(copy->isEnabled() && paste->isEnabled() && duplicate->isEnabled());
  QCOMPARE(copy->property("text").toString(), QStringLiteral("Kopiuj klip"));
  QCOMPARE(paste->property("text").toString(), QStringLiteral("Wklej klip"));
  QCOMPARE(duplicate->property("text").toString(),
           QStringLiteral("Duplikuj klip"));
  QVERIFY(window->grabWindow().save(QDir(out).filePath("menu.png")));
  QTest::keyClick(window, Qt::Key_Escape);
  focus->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
  QTRY_COMPARE_WITH_TIMEOUT(clips(editor->project(), TrackKind::Video).size(),
                            size_t(3), 10000);
  QVERIFY(editor->project() != before);
  QTest::qWait(200);
  QVERIFY(window->grabWindow().save(QDir(out).filePath("wklejono.png")));
  qInfo().noquote() << "Zrzut R02:" << out;
  const auto pasted = editor->project();
  QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
  QTRY_COMPARE_WITH_TIMEOUT(clips(editor->project(), TrackKind::Video).size(),
                            size_t(4), 10000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == pasted);
  window->close();
}
QTEST_MAIN(ClipboardTest)
#include "tst_clipboard.moc"
