#include "cache/CacheStore.h"
#include "preview/Peaks.h"
#include "preview/Thumbnails.h"
#include "preview/TimelineMedia.h"
#include "core/Append.h"
#include "core/Evaluate.h"
#include "media/Probe.h"
#include "app/EditorController.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QUuid>
#include <QtTest>
#include <QProcess>
#include <windows.h>

using montaz::cache::CacheStore;

namespace {
QString root() {
    const QString path = QStringLiteral(CACHE_OUTPUT_PATH) + QLatin1Char('/')
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QDir().mkpath(path) ? path : QString();
}
std::filesystem::path native(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(path.toStdString());
#endif
}
bool putFile(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && file.write(data) == data.size();
}
QSet<QString> files(const QString &directory) {
    QSet<QString> result;
    QDirIterator it(directory, QDir::Files | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) result.insert(it.next());
    return result;
}
QByteArray key(const QString &source, const QByteArray &kind = "peaks",
               quint32 version = 1, const QByteArray &parameters = "p") {
    return CacheStore::makeKey(native(source), kind, version, parameters);
}
}

class CacheTest : public QObject {
    Q_OBJECT
private slots:
    void keys();
    void evictionAndReopen();
    void corruptAndForeign();
    void limitsAndDiskFull();
    void independentInstancesAndReplacements();
    void junctionAndHardlinks();
    void failedEvictionPreservesLru();
    void decodedCacheHits();
    void windowWorkflow();
};

void CacheTest::keys() {
    const QString dir = root(); QVERIFY(!dir.isEmpty());
    const QString a = dir + "/a", b = dir + "/b";
    QVERIFY(putFile(a, "abcd")); QVERIFY(putFile(b, "wxyz"));
    QFile fb(b); QVERIFY(fb.open(QIODevice::ReadWrite));
    const auto time = QFileInfo(a).lastModified();
    QVERIFY(fb.setFileTime(time, QFileDevice::FileModificationTime)); fb.close();
    QCOMPARE(QFileInfo(a).size(), QFileInfo(b).size());
    QCOMPARE(QFileInfo(a).lastModified(), QFileInfo(b).lastModified());
    const auto original = key(a); QVERIFY(!original.isEmpty());
    QCOMPARE(key(a), original);
    QVERIFY(key(b) != original);
    QVERIFY(key(a, "thumbnail") != original);
    QVERIFY(key(a, "peaks", 2) != original);
    QVERIFY(key(a, "peaks", 1, "q") != original);
    QFile fa(a); QVERIFY(fa.open(QIODevice::ReadWrite));
    QVERIFY(fa.setFileTime(time.addSecs(10), QFileDevice::FileModificationTime)); fa.close();
    QVERIFY(key(a) != original);
    QVERIFY(fa.open(QIODevice::ReadWrite));
    QVERIFY(fa.resize(5));
    QVERIFY(fa.setFileTime(time, QFileDevice::FileModificationTime)); fa.close();
    QVERIFY(key(a) != original);
}

void CacheTest::evictionAndReopen() {
    const QString dir = root(); QVERIFY(!dir.isEmpty());
    const QString source = dir + "/source"; QVERIFY(putFile(source, "source"));
    const QString cache = dir + "/cache"; QVERIFY(QDir().mkpath(cache));
    const QString foreign = cache + "/foreign.txt"; QVERIFY(putFile(foreign, "foreign"));
    const auto a = key(source, "a"), b = key(source, "b"), c = key(source, "c"), d = key(source, "d");
    const QByteArray data(1'200'000, 'A');
    CacheStore::Options options; options.directory = cache; options.limitBytes = 5'000'000;
    {
        CacheStore store(options);
        const auto beforeA = files(cache);
        QVERIFY(store.write(a, data));
        QString aPayload;
        for (const auto &path : files(cache) - beforeA) if (QFileInfo(path).size() >= data.size()) {
            QVERIFY2(aPayload.isEmpty(), "ambiguous active payload files"); aPayload = path;
        }
        QVERIFY(!aPayload.isEmpty());
        QVERIFY(store.write(b, data));
        const auto beforeC = files(cache);
        QVERIFY(store.write(c, data));
        const auto cFiles = files(cache) - beforeC;
        QString cPayload;
        for (const auto &path : cFiles) if (QFileInfo(path).size() >= data.size()) {
            QVERIFY2(cPayload.isEmpty(), "ambiguous payload files"); cPayload = path;
        }
        QVERIFY2(!cPayload.isEmpty(), "could not identify c payload");
        auto active = store.read(a); QVERIFY(active); QCOMPARE(active->data, data);
        // Refresh b after c; a remains leased. d fills the budget.
        { auto hit = store.read(b); QVERIFY(hit); }
        QVERIFY(store.write(d, data));
        const auto e = key(source, "e"); QVERIFY(store.write(e, data));
        QVERIFY(store.read(b)); QVERIFY(store.read(a)); QVERIFY(!store.read(c));
        QVERIFY2(!QFileInfo::exists(cPayload), "evicted closed payload still exists");
        { auto hit = store.read(e); QVERIFY(hit); }
        QCOMPARE(active->data, data);
        QVERIFY2(QFileInfo::exists(aPayload), "leased payload was removed");
        QVERIFY(QFileInfo::exists(source)); QVERIFY(QFileInfo::exists(foreign));
    }
    // Touch d, close and reopen, then force eviction. The old b must go first.
    {
        CacheStore store(options);
        { auto hit = store.read(d); QVERIFY(hit); }
    }
    {
        CacheStore store(options);
        const auto f = key(source, "f"); QVERIFY(store.write(f, data));
        QVERIFY(store.read(d)); QVERIFY(!store.read(b));
        QVERIFY(QFileInfo::exists(source));
        QFile foreignFile(foreign); QVERIFY(foreignFile.open(QIODevice::ReadOnly)); QCOMPARE(foreignFile.readAll(), QByteArray("foreign"));
    }
}

void CacheTest::corruptAndForeign() {
    const QString dir = root(); QVERIFY(!dir.isEmpty());
    const QString source = dir + "/source"; QVERIFY(putFile(source, "source"));
    const QString cache = dir + "/cache"; QVERIFY(QDir().mkpath(cache));
    CacheStore::Options options; options.directory = cache;
    const auto k = key(source);
    QSet<QString> before, after;
    {
        CacheStore store(options); before = files(cache);
        QVERIFY(store.write(k, QByteArray(10000, 'x'))); after = files(cache);
    }
    const auto created = after - before;
    // The test only corrupts a file that this very write created, never registry files.
    QString payload;
    for (const auto &path : created) if (QFileInfo(path).size() >= 10000) {
        QVERIFY2(payload.isEmpty(), "ambiguous payload files"); payload = path;
    }
    QVERIFY2(!payload.isEmpty(), "could not identify the newly created payload");
    QFile file(payload); QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write("bad", 3), qint64(3)); file.close();
    CacheStore store(options); QVERIFY(!store.read(k));
    QFile sourceFile(source); QVERIFY(sourceFile.open(QIODevice::ReadOnly)); QCOMPARE(sourceFile.readAll(), QByteArray("source"));
}

void CacheTest::limitsAndDiskFull() {
    const QString dir = root(); QVERIFY(!dir.isEmpty());
    const QString source = dir + "/source"; QVERIFY(putFile(source, "source"));
    const auto k = key(source);
    CacheStore::Options disabled; CacheStore off(disabled);
    QVERIFY(!off.write(k, "x")); QVERIFY(!off.read(k));
    CacheStore::Options options; options.directory = dir + "/cache";
    bool full = true; options.simulateDiskFull = [&full] { return full; };
    CacheStore store(options);
    QVERIFY(!store.write(k, "x")); QVERIFY(store.writeDisabled());
    full = false; QVERIFY(!store.write(k, "x")); QVERIFY(!store.read(k));
    CacheStore::Options limited; limited.directory = dir + "/limited"; limited.limitBytes = 5'000'000;
    CacheStore bounded(limited);
    QVERIFY(!bounded.write(k, QByteArray(CacheStore::maxEntryBytes + 1, 'z')));
    bounded.setLimitBytes(0); QVERIFY(!bounded.write(k, "x"));
    QVERIFY(!bounded.read(k));
}

void CacheTest::independentInstancesAndReplacements() {
    const QString dir=root(); QVERIFY(!dir.isEmpty()); const QString source=dir+"/source"; const QByteArray sourceData("synthetic source protected"); QVERIFY(putFile(source,sourceData));
    const QString cache=dir+"/cache"; QVERIFY(QDir().mkpath(cache)); CacheStore::Options options;options.directory=cache;options.limitBytes=5000000;
    const auto a=key(source,"a"),b=key(source,"b"),c=key(source,"c"),d=key(source,"d"),e=key(source,"e");const QByteArray payload(1200000,'x');
    CacheStore first(options);QVERIFY(first.write(a,payload));QVERIFY(first.write(b,payload));QVERIFY(first.write(c,payload)); auto active=first.read(a);QVERIFY(active);
    CacheStore second(options);QVERIFY(second.write(d,payload));QVERIFY(second.write(e,payload)); QCOMPARE(active->data,payload);QVERIFY(first.read(a));
    const QString activePath=cache+"/"+QString::fromLatin1(a)+".mfc"; QVERIFY(QFileInfo::exists(activePath)); QVERIFY(!second.read(b));
    active.reset(); const auto replaceKey=key(source,"replace");const QByteArray replacement("foreign replacement in registered name");
    QVERIFY(second.write(replaceKey,"own payload")); const QString replaced=cache+"/"+QString::fromLatin1(replaceKey)+".mfc"; QVERIFY(QFile::remove(replaced));QVERIFY(putFile(replaced,replacement));
    QVERIFY(!second.read(replaceKey));second.setLimitBytes(0);QFile f(replaced);QVERIFY(f.open(QIODevice::ReadOnly));QCOMPARE(f.readAll(),replacement);QFile original(source);QVERIFY(original.open(QIODevice::ReadOnly));QCOMPARE(original.readAll(),sourceData);
    qInfo().noquote()<<"Separate cache instances, live lease and foreign replacement protected:"<<dir;
}
void CacheTest::junctionAndHardlinks() {
    const QString dir=root(); QVERIFY(!dir.isEmpty());const QString outside=dir+"/outside",cache=dir+"/cache";QVERIFY(QDir().mkpath(outside));QVERIFY(QDir().mkpath(cache));
    const QString source=outside+"/source.bin",sentinel=outside+"/sentinel.txt";const QByteArray bytes("synthetic source that must survive");QVERIFY(putFile(source,bytes));QVERIFY(putFile(sentinel,"outside sentinel"));
    const auto k=key(source,"hardlink");const QString forged=cache+"/"+QString::fromLatin1(k)+".mfc";
    QVERIFY2(CreateHardLinkW(QDir::toNativeSeparators(forged).toStdWString().c_str(),QDir::toNativeSeparators(source).toStdWString().c_str(),nullptr),"CreateHardLinkW failed");
    {CacheStore::Options options;options.directory=cache;options.limitBytes=5000000;CacheStore store(options);QVERIFY(!store.read(k));QVERIFY(!store.write(k,"overwrite"));store.setLimitBytes(0);}
    QFile alias(forged);QVERIFY(alias.open(QIODevice::ReadOnly));QCOMPARE(alias.readAll(),bytes);alias.close();QFile original(source);QVERIFY(original.open(QIODevice::ReadOnly));QCOMPARE(original.readAll(),bytes);original.close();
    const QString junction=cache+"/junction"; QProcess mklink;mklink.start(QStringLiteral("cmd.exe"),{QStringLiteral("/c"),QStringLiteral("mklink"),QStringLiteral("/J"),QDir::toNativeSeparators(junction),QDir::toNativeSeparators(outside)});QVERIFY(mklink.waitForFinished(30000));QCOMPARE(mklink.exitStatus(),QProcess::NormalExit);QVERIFY2(mklink.exitCode()==0,mklink.readAllStandardError().constData());
    CacheStore::Options bad;bad.directory=junction;CacheStore linked(bad);QVERIFY(!linked.write(key(source,"junction"),"not allowed"));QVERIFY(!linked.read(key(source,"junction")));
    QFile guard(sentinel);QVERIFY(guard.open(QIODevice::ReadOnly));QCOMPARE(guard.readAll(),QByteArray("outside sentinel"));QVERIFY(QFileInfo::exists(source));qInfo().noquote()<<"Hardlink and directory junction rejected; outside and source intact:"<<dir;
}
void CacheTest::failedEvictionPreservesLru() {
    const QString dir=root();QVERIFY(!dir.isEmpty());const QString source=dir+"/source";QVERIFY(putFile(source,"source"));const QString cache=dir+"/cache";
    CacheStore::Options options;options.directory=cache;options.limitBytes=5000000;CacheStore first(options),second(options);const QByteArray data(1200000,'L');
    const auto a=key(source,"lru-a"),b=key(source,"lru-b"),c=key(source,"lru-c"),d=key(source,"lru-d"),e=key(source,"lru-e"),f=key(source,"lru-f");
    QVERIFY(first.write(a,data));auto active=first.read(a);QVERIFY(active);const QString aFile=cache+"/"+QString::fromLatin1(a)+".mfc";const auto before=QFileInfo(aFile).lastRead();QVERIFY(before.isValid());
    QTest::qWait(10);QVERIFY(second.write(b,data));QTest::qWait(10);QVERIFY(second.write(c,data));QTest::qWait(10);QVERIFY(second.write(d,data));QTest::qWait(10);QVERIFY(second.write(e,data));
    const auto after=QFileInfo(aFile).lastRead();QCOMPARE(after,before);QVERIFY(QFileInfo::exists(aFile));QVERIFY(!second.read(b));QCOMPARE(active->data,data);active.reset();
    QTest::qWait(10);QVERIFY(second.write(f,data));QVERIFY(!QFileInfo::exists(aFile));QVERIFY(!second.read(a));
    qInfo().noquote()<<"Busy oldest entry preserved access time and removed first after release:"<<dir<<before.toString(Qt::ISODateWithMs)<<after.toString(Qt::ISODateWithMs);
}
void CacheTest::decodedCacheHits() {
    using namespace montaz; const QString dir=root();QVERIFY(!dir.isEmpty());const QString source=dir+"/A.mp4";QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"),source));
    const auto info=media::probe(native(source));QVERIFY2(bool(info),info.error.c_str());core::Project p;p.sources={info.source};const auto added=core::appendSource(p,info.source.id);QVERIFY2(added.project,added.error.c_str());core::ProjectEvaluator evaluator(*added.project);const auto plan=evaluator.evaluateFrame(30);QVERIFY(plan && plan->video);auto video=plan->video->clip;
    auto tracks=evaluator.audioClips();QVERIFY(!tracks[0].empty());auto audio=tracks[0].front();const std::array<std::int64_t,5> bins{0,12000,24000,36000,48000};
    CacheStore::Options options;options.directory=dir+"/cache";options.limitBytes=5000000;CacheStore store(options);bool hit=false;
    const auto t1=preview::readThumbnail(video,{},&store,&hit);QVERIFY2(t1.error.isEmpty(),qPrintable(t1.error));QVERIFY(!t1.image.isNull());QVERIFY(!hit);
    const auto t2=preview::readThumbnail(video,{},&store,&hit);QVERIFY2(t2.error.isEmpty(),qPrintable(t2.error));QVERIFY(hit);QCOMPARE(t1.image,t2.image);
    const auto p1=preview::readPeaks(audio,bins,{},&store,&hit);QVERIFY2(p1.error.empty(),p1.error.c_str());QVERIFY(!hit);QCOMPARE(p1.bins.size(),std::size_t(4));
    const auto p2=preview::readPeaks(audio,bins,{},&store,&hit);QVERIFY2(p2.error.empty(),p2.error.c_str());QVERIFY(hit);QCOMPARE(p1.bins.size(),p2.bins.size());for(std::size_t i=0;i<p1.bins.size();++i){QCOMPARE(p1.bins[i].minimum,p2.bins[i].minimum);QCOMPARE(p1.bins[i].maximum,p2.bins[i].maximum);}
    const auto old=QFileInfo(source).lastModified();QFile f(source);QVERIFY(f.open(QIODevice::ReadWrite));QVERIFY(f.setFileTime(old.addSecs(10),QFileDevice::FileModificationTime));f.close();video.fileStamp.reset();audio.fileStamp.reset();
    const auto t3=preview::readThumbnail(video,{},&store,&hit);QVERIFY2(t3.error.isEmpty(),qPrintable(t3.error));QVERIFY(!hit);QCOMPARE(t1.image,t3.image);
    const auto p3=preview::readPeaks(audio,bins,{},&store,&hit);QVERIFY2(p3.error.empty(),p3.error.c_str());QVERIFY(!hit);QCOMPARE(p3.bins.size(),p1.bins.size());
    qInfo().noquote()<<"Real decoded thumbnail and peaks: miss -> hit -> source timestamp miss:"<<dir;
}
void CacheTest::windowWorkflow() {
    using namespace montaz;const QString dir=root();QVERIFY(!dir.isEmpty());const QString source=dir+"/A.mp4";QVERIFY(QFile::copy(QDir(QString::fromUtf8(FIXTURES_PATH)).filePath("A.mp4"),source));
    QQmlApplicationEngine engine;engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));QCOMPARE(engine.rootObjects().size(),1);auto* w=qobject_cast<QQuickWindow*>(engine.rootObjects().first());QVERIFY(w);w->resize(1100,700);QVERIFY(QTest::qWaitForWindowExposed(w,5000));w->requestActivate();auto* c=w->findChild<app::EditorController*>();QVERIFY(c);
    auto* media=c->timelineMedia();QVERIFY(media);CacheStore::Options options;options.directory=dir+"/cache";options.limitBytes=5000000;media->configureDiskCache(options,false);QVERIFY(media->diskCacheEnabled());
    c->importUrls({QUrl::fromLocalFile(source)});QTRY_VERIFY_WITH_TIMEOUT(!c->importing(),30000);QCOMPARE(c->sourceModel()->rowCount(),1);const auto id=c->sourceModel()->data(c->sourceModel()->index(0,0),app::SourceModel::SourceIdRole).toString();QVERIFY(c->appendSource(id));
    QTRY_VERIFY_WITH_TIMEOUT(media->requestCount()>0 && media->cacheBytes()>0 && media->pendingRequestCount()==0,30000);const auto thumbnails=media->thumbnailCacheHits(),peaks=media->peakCacheHits();media->invalidate();
    QTRY_VERIFY_WITH_TIMEOUT(media->thumbnailCacheHits()>thumbnails && media->peakCacheHits()>peaks,30000);QTRY_COMPARE_WITH_TIMEOUT(media->pendingRequestCount(),0,30000);
    std::function<QQuickItem*(QQuickItem*,const QString&)> find;find=[&](QQuickItem* x,const QString& n)->QQuickItem*{if(!x)return nullptr;if(x->objectName()==n && x->isVisible())return x;for(auto* child:x->childItems())if(auto* found=find(child,n))return found;return nullptr;};auto named=[&](const char* n){return find(w->contentItem(),QString::fromLatin1(n));};auto click=[&](QQuickItem* x){if(!x || !x->isEnabled())return false;QTest::mouseClick(w,Qt::LeftButton,Qt::NoModifier,x->mapToScene(QPointF(x->width()/2,x->height()/2)).toPoint());return true;};
    QVERIFY(w->grabWindow().save(QDir(dir).filePath("cache-hits.png")));QVERIFY(click(named("cacheSettingsButton")));QTRY_VERIFY_WITH_TIMEOUT(named("diskCacheLimitSpinBox"),5000);auto* spin=named("diskCacheLimitSpinBox");QCOMPARE(spin->property("value").toInt(),5);QVERIFY(w->grabWindow().save(QDir(dir).filePath("settings-5mb.png")));
    spin->forceActiveFocus();QTest::keyClick(w,Qt::Key_Up);QCOMPARE(spin->property("value").toInt(),6);QVERIFY(click(named("applyCacheSettingsButton")));QTRY_COMPARE_WITH_TIMEOUT(media->diskCacheLimitBytes(),qint64(6000000),5000);
    CacheStore::Options full;full.directory=dir+"/full";full.limitBytes=5000000;full.simulateDiskFull=[](){return true;};media->configureDiskCache(full,false);QTRY_VERIFY_WITH_TIMEOUT(media->diskCacheWriteDisabled(),30000);
    core::Id video;for(const auto& clip:c->project().clips)if(clip.track==core::TrackKind::Video)video=clip.id;QVERIFY(!video.empty());QVERIFY(c->setClipColorEffects(QString::fromStdString(video),1.,1.,0.));QVERIFY(c->requestPreview(1000000));QTRY_VERIFY_WITH_TIMEOUT(!c->previewLoading() && c->frameRevision()==c->documentRevision() && c->frameGeneration()==c->requestGeneration(),30000);
    QVERIFY(click(named("cacheSettingsButton")));QTRY_VERIFY_WITH_TIMEOUT(named("diskCacheStatus"),5000);QVERIFY(w->grabWindow().save(QDir(dir).filePath("disk-full-editing.png")));qInfo().noquote()<<"Timeline cache hits thumbnail"<<media->thumbnailCacheHits()<<"peaks"<<media->peakCacheHits()<<"disk full and editing:"<<dir;w->close();
}
QTEST_MAIN(CacheTest)
#include "tst_cache.moc"
