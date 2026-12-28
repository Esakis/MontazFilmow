#include "app/ClipModel.h"
#include "app/EditorController.h"
#include "core/Remove.h"
#include "core/Split.h"
#include <QDir>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <map>
#include <tuple>
using namespace montaz;
using namespace montaz::core;
using app::EditorController;
namespace {
QString sourceId(EditorController &c, int n) {
  auto *m = c.sourceModel();
  return m->data(m->index(n, 0), app::SourceModel::SourceIdRole).toString();
}
std::vector<Clip> video(const Project &p) {
  std::vector<Clip> out;
  for (auto c : p.clips)
    if (c.track == TrackKind::Video)
      out.push_back(c);
  std::sort(out.begin(), out.end(),
            [](auto &a, auto &b) { return a.startUs < b.startUs; });
  return out;
}
Project canonical(Project p) {
  std::sort(p.clips.begin(), p.clips.end(), [](const Clip &a, const Clip &b) {
    return std::tie(a.track, a.startUs, a.inUs, a.outUs, a.streamIndex) <
           std::tie(b.track, b.startUs, b.inUs, b.outUs, b.streamIndex);
  });
  std::map<Id, Id> clipIds, linkIds;
  for (size_t i = 0; i < p.clips.size(); ++i)
    clipIds[p.clips[i].id] = "clip-" + std::to_string(i);
  for (auto &c : p.clips) {
    c.id = clipIds.at(c.id);
    if (c.linkId) {
      auto [it, inserted] =
          linkIds.emplace(*c.linkId, "link-" + std::to_string(linkIds.size()));
      c.linkId = it->second;
    }
  }
  std::sort(p.cues.begin(), p.cues.end(), [](const Cue &a, const Cue &b) {
    return std::tie(a.startUs, a.endUs, a.text) <
           std::tie(b.startUs, b.endUs, b.text);
  });
  for (size_t i = 0; i < p.cues.size(); ++i) {
    auto &c = p.cues[i];
    c.id = "cue-" + std::to_string(i);
    if (c.anchor) {
      auto it = clipIds.find(c.anchor->clipId);
      if (it != clipIds.end())
        c.anchor->clipId = it->second;
    }
  }
  return p;
}
QQuickItem *named(QQuickItem *root, const QString &name) {
  if (root->objectName() == name)
    return root;
  for (auto *child : root->childItems())
    if (auto *x = named(child, name))
      return x;
  return nullptr;
}
bool click(QQuickWindow *w, QQuickItem *item) {
  if (!item || !item->isVisible() || !item->isEnabled())
    return false;
  const auto p =
      item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
          .toPoint();
  if (!QRect(QPoint(), w->size()).contains(p))
    return false;
  QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, p);
  return true;
}
} // namespace
class RippleTrimTest : public QObject {
  Q_OBJECT
private slots:
  void equivalence_data();
  void equivalence();
  void invalidRequests();
  void windowWorkflow_data();
  void windowWorkflow();
};
void RippleTrimTest::equivalence_data() {
  QTest::addColumn<bool>("trimStart");
  QTest::addColumn<int>("rateDen");
  QTest::addColumn<bool>("vfr");
  QTest::newRow("Q-cfr") << true << 1 << false;
  QTest::newRow("W-cfr") << false << 1 << false;
  QTest::newRow("Q-half") << true << 2 << false;
  QTest::newRow("W-half") << false << 2 << false;
  QTest::newRow("Q-vfr") << true << 1 << true;
  QTest::newRow("W-vfr") << false << 1 << true;
}
void RippleTrimTest::equivalence() {
  QFETCH(bool, trimStart);
  QFETCH(int, rateDen);
  QFETCH(bool, vfr);
  EditorController c;
  const QDir f(QString::fromUtf8(FIXTURES_PATH));
  QStringList names =
      vfr ? QStringList{"A.mp4", "t17-numbered-vfr.mp4", "B.mp4", "music.wav"}
          : QStringList{"A.mp4", "B.mp4", "music.wav"};
  QList<QUrl> urls;
  for (const auto &n : names)
    urls << QUrl::fromLocalFile(f.filePath(n));
  c.importUrls(urls);
  QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
  QCOMPARE(c.sourceModel()->rowCount(), int(names.size()));
  for (int i = 0; i < (vfr ? 3 : 2); ++i)
    QVERIFY(c.appendSource(sourceId(c, i)));
  QVERIFY(c.addAudioSource(sourceId(c, names.size() - 1),
                           int(app::ClipModel::Music), 0));
  auto selected = video(c.project())[vfr ? 1 : 0].id;
  if (rateDen != 1)
    QVERIFY(c.setClipRate(QString::fromStdString(selected), 1, rateDen));
  QVERIFY(c.addCue("wolny", "5.5", "6.5"));
  if (!vfr) {
    QVERIFY(c.addCue("kotwica", "0.5", "3"));
    const auto cue = c.project().cues.back().id;
    QVERIFY(c.pinCue(QString::fromStdString(cue),
                     QString::fromStdString(selected)));
  }
  QVERIFY(c.selectClip(QString::fromStdString(selected)));
  c.showFilm();
  const qint64 requested = vfr ? 5066666 : 2020000;
  QVERIFY(c.requestPreview(requested));
  QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() &&
                               c.frameRevision() == c.documentRevision() &&
                               c.frameGeneration() == c.requestGeneration(),
                           30000);
  const qint64 frameIndex = c.projectFrameIndex();
  QVERIFY(frameIndex > 0);
  const auto cut = frameStartUs(
      frameIndex, Rate(c.project().profile.fpsNum, c.project().profile.fpsDen));
  const auto before = c.project();
  const auto bId = video(before).back().id;
  const auto musicIt =
      std::find_if(before.clips.begin(), before.clips.end(),
                   [](const Clip &x) { return x.track == TrackKind::Music; });
  QVERIFY(musicIt != before.clips.end());
  const auto musicId = musicIt->id;
  const auto split = splitClip(before, selected, cut);
  QVERIFY2(split.project.has_value(), split.error.c_str());
  const auto reference = removeClip(
      *split.project, trimStart ? selected : split.rightVideoClipId, true);
  QVERIFY2(reference.project.has_value(), reference.error.c_str());
  const auto revision = c.documentRevision();
  QVERIFY(c.rippleTrimToPlayhead(trimStart));
  QCOMPARE(c.documentRevision(), revision + 1);
  const auto result = c.project();
  QVERIFY(std::any_of(result.clips.begin(), result.clips.end(),
                      [&](const Clip &x) { return x.id == bId; }));
  QVERIFY(std::any_of(result.clips.begin(), result.clips.end(),
                      [&](const Clip &x) { return x.id == musicId; }));
  QVERIFY2(canonical(result) == canonical(*reference.project),
           "Wynik rozni sie od S + usun z domknieciem");
  for (const auto &v : video(result))
    if (v.linkId) {
      int pairs = 0;
      for (const auto &a : result.clips)
        if (a.track == TrackKind::Original && a.linkId == v.linkId) {
          ++pairs;
          QCOMPARE(a.startUs, v.startUs);
          QCOMPARE(clipEndUs(a), clipEndUs(v));
        }
      QCOMPARE(pairs, 1);
    }
  QVERIFY(c.undo());
  QVERIFY(c.project() == before);
  QVERIFY(c.redo());
  QVERIFY(c.project() == result);
  qInfo() << "trimStart" << trimStart << "rateDen" << rateDen << "vfr" << vfr
          << "frame" << frameIndex << "cutUs" << cut << "duration"
          << projectEndUs(result);
}
void RippleTrimTest::invalidRequests() {
  EditorController c;
  const QDir f(QString::fromUtf8(FIXTURES_PATH));
  c.importUrls({QUrl::fromLocalFile(f.filePath("A.mp4")),
                QUrl::fromLocalFile(f.filePath("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!c.importing(), 30000);
  QVERIFY(c.appendSource(sourceId(c, 0)));
  QVERIFY(c.appendSource(sourceId(c, 1)));
  c.showFilm();
  const auto id = video(c.project())[0].id;
  QVERIFY(c.selectClip(QString::fromStdString(id)));
  for (qint64 pos : {qint64(0), qint64(5000000)}) {
    QVERIFY(c.requestPreview(pos));
    QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() &&
                                 c.frameGeneration() == c.requestGeneration(),
                             30000);
    const auto before = c.project();
    const auto rev = c.documentRevision();
    QVERIFY(!c.rippleTrimToPlayhead(true));
    QVERIFY(!c.rippleTrimToPlayhead(false));
    QCOMPARE(c.documentRevision(), rev);
    QVERIFY(c.project() == before);
  }
  QVERIFY(c.requestPreview(2020000));
  QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() &&
                               c.frameGeneration() == c.requestGeneration(),
                           30000);
  const auto before = c.project();
  const auto rev = c.documentRevision();
  QVERIFY(c.requestPreview(3030000));
  if (c.previewLoading() || c.frameGeneration() != c.requestGeneration()) {
    QVERIFY(!c.rippleTrimToPlayhead(true));
    QVERIFY(!c.rippleTrimToPlayhead(false));
    QVERIFY(c.project() == before);
    QCOMPARE(c.documentRevision(), rev);
  } else
    QFAIL("Nie uchwycono oczekujacego seek");
  QTRY_VERIFY_WITH_TIMEOUT(!c.previewLoading() &&
                               c.frameGeneration() == c.requestGeneration(),
                           30000);
  QVERIFY(c.openSource(sourceId(c, 0)));
  QTRY_COMPARE_WITH_TIMEOUT(c.previewMode(), EditorController::Source, 5000);
  const auto s = c.project();
  const auto r = c.documentRevision();
  QVERIFY(!c.rippleTrimToPlayhead(true));
  QVERIFY(!c.rippleTrimToPlayhead(false));
  QCOMPARE(c.documentRevision(), r);
  QVERIFY(c.project() == s);
}
void RippleTrimTest::windowWorkflow_data() {
  QTest::addColumn<bool>("trimStart");
  QTest::newRow("Q") << true;
  QTest::newRow("W") << false;
}
void RippleTrimTest::windowWorkflow() {
  QFETCH(bool, trimStart);
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *w = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(w);
  w->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(w, 5000));
  auto *c = w->findChild<EditorController *>();
  QVERIFY(c);
  const QDir f(QString::fromUtf8(FIXTURES_PATH));
  c->importUrls({QUrl::fromLocalFile(f.filePath("A.mp4")),
                 QUrl::fromLocalFile(f.filePath("B.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!c->importing(), 30000);
  QVERIFY(c->appendSource(sourceId(*c, 0)));
  QVERIFY(c->appendSource(sourceId(*c, 1)));
  auto id = video(c->project())[0].id;
  QVERIFY(c->selectClip(QString::fromStdString(id)));
  c->showFilm();
  QVERIFY(c->requestPreview(2020000));
  QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() &&
                               c->frameRevision() == c->documentRevision() &&
                               c->frameGeneration() == c->requestGeneration(),
                           30000);
  auto *focus = named(w->contentItem(), QStringLiteral("stepForwardButton"));
  QVERIFY(focus);
  focus->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
  QQmlComponent comp(&engine);
  comp.setData("import QtQuick\nTextInput { width: 140; height: 30; z: 10000 }",
               QUrl());
  auto *input = qobject_cast<QQuickItem *>(comp.create());
  QVERIFY2(input, qPrintable(comp.errorString()));
  input->setParent(w->contentItem());
  input->setParentItem(w->contentItem());
  input->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), 5000);
  const auto before = c->project();
  const auto rev = c->documentRevision();
  QTest::keyClick(w, trimStart ? Qt::Key_Q : Qt::Key_W);
  QCOMPARE(input->property("text").toString(),
           trimStart ? QStringLiteral("q") : QStringLiteral("w"));
  QCOMPARE(c->documentRevision(), rev);
  QVERIFY(c->project() == before);
  delete input;
  focus->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
  const QString out =
      QDir(QString::fromUtf8(RIPPLE_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  QVERIFY(QDir().mkpath(out));
  QTest::qWait(200);
  QVERIFY(w->grabWindow().save(QDir(out).filePath("before.png")));
  auto *menuButton =
      named(w->contentItem(), QStringLiteral("removeMenuButton"));
  QVERIFY(click(w, menuButton));
  QQuickItem *startAction = nullptr;
  QQuickItem *endAction = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT(
      (startAction =
           named(w->contentItem(), QStringLiteral("rippleTrimStartAction"))) &&
          (endAction =
               named(w->contentItem(), QStringLiteral("rippleTrimEndAction"))),
      5000);
  QVERIFY(startAction->isVisible());
  QVERIFY(endAction->isVisible());
  QVERIFY(startAction->isEnabled());
  QVERIFY(endAction->isEnabled());
  QCOMPARE(startAction->property("text").toString(),
           QStringLiteral("Usu\u0144 przed kursorem"));
  QCOMPARE(endAction->property("text").toString(),
           QStringLiteral("Usu\u0144 od kursora"));
  QVERIFY(w->grabWindow().save(QDir(out).filePath("menu.png")));
  QTest::keyClick(w, Qt::Key_Escape);
  QTRY_VERIFY_WITH_TIMEOUT(!w->property("timelineEditMenuOpen").toBool(), 5000);
  if (!w->isActive()) w->requestActivate();
  QVERIFY(QTest::qWaitForWindowActive(w, 5000));
  focus->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(focus->hasActiveFocus(), 5000);
  const auto diagnostic = [&](const char *when) {
    const auto *active = w->activeFocusItem();
    qInfo() << "R29 ripple key" << when << "start" << trimStart
            << "windowActive" << w->isActive() << "applicationState" << QGuiApplication::applicationState()
            << "focus class" << (active ? active->metaObject()->className() : "<none>")
            << "focus name" << (active ? active->objectName() : QStringLiteral("<none>"))
            << "rippleTrimShortcutsEnabled" << w->property("rippleTrimShortcutsEnabled")
            << "timelineEditMenuOpen" << w->property("timelineEditMenuOpen")
            << "shortcutOverlayOpen" << w->property("shortcutOverlayOpen")
            << "editingText" << w->property("editingText") << "revision" << c->documentRevision();
  };
  diagnostic("before");
  QTest::keyClick(w, trimStart ? Qt::Key_Q : Qt::Key_W);
  diagnostic("after");
  QTRY_COMPARE_WITH_TIMEOUT(c->documentRevision(), rev + 1, 10000);
  const auto after = c->project();
  QVERIFY(after != before);
  QTest::qWait(200);
  QVERIFY(w->grabWindow().save(QDir(out).filePath("after.png")));
  qInfo().noquote() << "Zrzuty R01:" << out;
  QVERIFY(c->undo());
  QVERIFY(c->project() == before);
  QVERIFY(c->redo());
  QVERIFY(c->project() == after);
  w->close();
}
QTEST_MAIN(RippleTrimTest)
#include "tst_ripple_trim.moc"
