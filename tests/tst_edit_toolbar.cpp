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
QQuickItem *findItem(QQuickItem *root,
                     const std::function<bool(QQuickItem *)> &test) {
  if (test(root))
    return root;
  for (auto *child : root->childItems())
    if (auto *result = findItem(child, test))
      return result;
  return nullptr;
}
QQuickItem *named(QQuickWindow *window, const QString &name) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == name && item->isVisible();
  });
}
QQuickItem *clipItem(QQuickWindow *window, const Id &id) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == QStringLiteral("timelineClip") &&
           item->property("clipId").toString() == QString::fromStdString(id) &&
           item->isVisible();
  });
}
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
void prepare(EditorController &editor) {
  const QDir fixtures(QString::fromUtf8(FIXTURES_PATH));
  editor.importUrls({QUrl::fromLocalFile(fixtures.filePath("A.mp4")),
                     QUrl::fromLocalFile(fixtures.filePath("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  for (int i = 0; i < 3; ++i)
    QVERIFY(editor.appendSource(sourceId(editor, i % 2)));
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
bool insideWindow(QQuickWindow *window, QQuickItem *item) {
  if (!item || !item->isVisible() || item->width() <= 0 || item->height() <= 0)
    return false;
  const QRectF rect(item->mapToScene(QPointF()),
                    QSizeF(item->width(), item->height()));
  return QRectF(QPointF(), QSizeF(window->size())).contains(rect);
}
void click(QQuickWindow *window, QQuickItem *item) {
  QVERIFY(item);
  QVERIFY(item->isVisible());
  QVERIFY(item->isEnabled());
  QVERIFY(insideWindow(window, item));
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(item));
}
QString outputDirectory() {
  return QDir(QString::fromUtf8(EDIT_OUTPUT_PATH))
      .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
}
} // namespace

class EditToolbarTest : public QObject {
  Q_OBJECT
private slots:
  void toolbar();
  void clipContext();
  void emptyContext();
};

void EditToolbarTest::toolbar() {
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
  const auto initial = videos(editor->project());
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  seek(*editor, 2000000);
  const QStringList names{"splitButton",
                          "timelineTrimBeforeButton",
                          "timelineTrimAfterButton",
                          "timelineDuplicateButton",
                          "timelineDeleteButton",
                          "timelineClearGroupButton",
                          "removeMenuButton"};
  QList<QQuickItem *> buttons;
  for (const auto &name : names) {
    auto *button = named(window, name);
    QVERIFY2(button, qPrintable(name));
    QVERIFY2(insideWindow(window, button), qPrintable(name));
    QVERIFY2(!button->property("text").toString().contains('?'),
             qPrintable(name));
    if (name != QStringLiteral("removeMenuButton")) {
      QVERIFY2(!button->property("shortcutHelp").toString().isEmpty(),
               qPrintable(name));
      QVERIFY2(!button->property("shortcutHelp").toString().contains('?'),
               qPrintable(name));
    }
    buttons.push_back(button);
  }
  for (qsizetype i = 1; i < buttons.size(); ++i) {
    const QRectF previous(
        buttons[i - 1]->mapToScene(QPointF()),
        QSizeF(buttons[i - 1]->width(), buttons[i - 1]->height()));
    const QRectF current(buttons[i]->mapToScene(QPointF()),
                         QSizeF(buttons[i]->width(), buttons[i]->height()));
    QVERIFY(!previous.intersects(current));
  }
  QVERIFY(buttons[0]->property("shortcutHelp").toString().contains("S"));
  QVERIFY(buttons[1]->property("shortcutHelp").toString().contains("Q"));
  QVERIFY(buttons[2]->property("shortcutHelp").toString().contains("W"));
  QVERIFY(buttons[3]->property("shortcutHelp").toString().contains("Ctrl+D"));
  QVERIFY(buttons[4]->property("shortcutHelp").toString().contains("Delete"));
  const auto before = editor->project();
  const QString out = outputDirectory();
  QVERIFY(QDir().mkpath(out));
  QTest::qWait(150);
  QVERIFY(window->grabWindow().save(QDir(out).filePath("toolbar.png")));
  click(window, buttons[0]);
  QTRY_COMPARE_WITH_TIMEOUT(videos(editor->project()).size(), size_t(4), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  seek(*editor, 2000000);
  click(window, buttons[1]);
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  seek(*editor, 2000000);
  click(window, buttons[2]);
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != before, 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  click(window, buttons[3]);
  QTRY_COMPARE_WITH_TIMEOUT(videos(editor->project()).size(), size_t(4), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  click(window, buttons[4]);
  QTRY_COMPARE_WITH_TIMEOUT(videos(editor->project()).size(), size_t(2), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  QVERIFY(editor->selectClip(QString::fromStdString(initial[0].id)));
  QVERIFY(editor->toggleClipSelection(QString::fromStdString(initial[2].id)));
  QVERIFY(buttons[5]->isEnabled());
  click(window, buttons[5]);
  QVERIFY(editor->selectedClipIds().isEmpty());
  qInfo().noquote() << "Zrzuty paska R04:" << out;
  window->close();
}

void EditToolbarTest::clipContext() {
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
  const auto list = videos(editor->project());
  QVERIFY(editor->selectClip(QString::fromStdString(list[0].id)));
  QVERIFY(editor->toggleClipSelection(QString::fromStdString(list[2].id)));
  const auto selected = editor->selectedClipIds();
  const auto before = editor->project();
  auto *first = clipItem(window, list[0].id);
  QVERIFY(first);
  QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, center(first));
  QQuickItem *groupRemove = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (groupRemove = named(window, QStringLiteral("contextRemoveClipAction"))),
      5000);
  QCOMPARE(editor->selectedClipIds(), selected);
  QVERIFY(groupRemove->isEnabled());
  auto *copy = named(window, QStringLiteral("contextCopyClipAction"));
  auto *unlink = named(window, QStringLiteral("unlinkClipAction"));
  QVERIFY(copy && unlink);
  QVERIFY(!copy->isEnabled());
  QVERIFY(!unlink->isEnabled());
  auto labelFor = [](QQuickItem *action) {
    return findItem(action, [&](QQuickItem *item) {
      return item != action && item->property("text").toString() ==
                                   action->property("text").toString();
    });
  };
  auto *disabledLabel = labelFor(copy);
  auto *enabledLabel = labelFor(groupRemove);
  QVERIFY(disabledLabel && enabledLabel);
  const auto disabledColor = disabledLabel->property("color").value<QColor>();
  const auto enabledColor = enabledLabel->property("color").value<QColor>();
  QVERIFY(disabledColor.isValid() && enabledColor.isValid());
  QVERIFY(qGray(disabledColor.rgb()) < qGray(enabledColor.rgb()));
  const QString out = outputDirectory();
  QVERIFY(QDir().mkpath(out));
  QVERIFY(window->grabWindow().save(QDir(out).filePath("group-context.png")));
  click(window, groupRemove);
  QTRY_COMPARE_WITH_TIMEOUT(videos(editor->project()).size(), size_t(1), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  auto *second = clipItem(window, list[1].id);
  QVERIFY(second);
  QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, center(second));
  QTRY_VERIFY_WITH_TIMEOUT(
      (unlink = named(window, QStringLiteral("unlinkClipAction"))), 5000);
  QVERIFY(unlink->isEnabled());
  QVERIFY(
      editor->selectedClipIds().contains(QString::fromStdString(list[1].id)));
  QCOMPARE(editor->selectedClipIds().size(), 2);
  QVERIFY(window->grabWindow().save(QDir(out).filePath("clip-context.png")));
  click(window, unlink);
  QTRY_VERIFY_WITH_TIMEOUT(
      !byId(editor->project(), list[1].id)->linkId.has_value(), 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  qInfo().noquote() << "Zrzuty menu klipu R04:" << out;
  window->close();
}

void EditToolbarTest::emptyContext() {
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
  const auto list = videos(editor->project());
  QVERIFY(editor->selectClip(QString::fromStdString(list[0].id)));
  QVERIFY(editor->copySelectedClip());
  seek(*editor, 1000000);
  const auto before = editor->project();
  auto *lane = named(window, QStringLiteral("videoLane"));
  QVERIFY(lane);
  const auto point =
      lane->mapToScene(QPointF(16 * 52, lane->height() / 2)).toPoint();
  QVERIFY(QRect(QPoint(), window->size()).contains(point));
  QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, point);
  QQuickItem *paste = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (paste = named(window, QStringLiteral("pasteClipAtAction"))), 5000);
  QVERIFY(paste->isEnabled());
  const QString out = outputDirectory();
  QVERIFY(QDir().mkpath(out));
  QVERIFY(window->grabWindow().save(QDir(out).filePath("empty-context.png")));
  click(window, paste);
  const auto result = videos(editor->project());
  QCOMPARE(result.size(), size_t(4));
  QCOMPARE(result.back().startUs, qint64(16000000));
  QCOMPARE(result.back().sourceId, list[0].sourceId);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == before);
  qInfo().noquote() << "Zrzut menu pustej osi R04:" << out;
  window->close();
}
QTEST_MAIN(EditToolbarTest)
#include "tst_edit_toolbar.moc"
