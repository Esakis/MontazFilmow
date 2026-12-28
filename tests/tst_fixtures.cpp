#include <QTest>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QCryptographicHash>
#include <cmath>

class FixturesTest : public QObject {
    Q_OBJECT
    QJsonObject probe(const QString &name) {
        QProcess p;
        p.start(QStringLiteral(FFPROBE_PATH), {"-v", "error", "-count_frames", "-show_data_hash", "sha256", "-show_streams", "-show_format", "-of", "json", QStringLiteral(FIXTURES_PATH) + "/" + name});
        if (!p.waitForStarted(10000) || !p.waitForFinished(60000)) {
            p.kill(); p.waitForFinished();
            QTest::qFail(qPrintable("ffprobe nie uruchomił się lub przekroczył czas: " + name), __FILE__, __LINE__); return {};
        }
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            QTest::qFail(qPrintable("ffprobe: " + name + ": " + QString::fromUtf8(p.readAllStandardError())), __FILE__, __LINE__); return {};
        }
        QJsonParseError error;
        auto doc = QJsonDocument::fromJson(p.readAllStandardOutput(), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject() || doc.object().value("streams").toArray().isEmpty()) {
            QTest::qFail(qPrintable("Brak danych ffprobe: " + name + ": " + error.errorString()), __FILE__, __LINE__); return {};
        }
        return doc.object();
    }
    static QJsonObject stream(const QJsonObject &obj, const QString &type) {
        for (auto v : obj.value("streams").toArray()) if (v.toObject().value("codec_type").toString() == type) return v.toObject();
        return {};
    }
    static double duration(const QJsonObject &o) { return o.value("format").toObject().value("duration").toString().toDouble(); }
private slots:
    void clips() {
        QJsonObject videos[2], audios[2];
        const QStringList names = {"A.mp4", "B.mp4"};
        for (int i = 0; i < names.size(); ++i) {
            auto o = probe(names[i]); QVERIFY2(!o.isEmpty(), qPrintable(names[i]));
            QCOMPARE(o.value("streams").toArray().size(), 2);
            auto v = stream(o, "video"), a = stream(o, "audio");
            QVERIFY2(!v.isEmpty() && !a.isEmpty(), qPrintable(names[i]));
            QCOMPARE(v.value("codec_name").toString(), QString("h264"));
            QCOMPARE(v.value("width").toInt(), 640); QCOMPARE(v.value("height").toInt(), 360);
            QCOMPARE(v.value("pix_fmt").toString(), QString("yuv420p"));
            QCOMPARE(v.value("r_frame_rate").toString(), QString("30/1"));
            QCOMPARE(v.value("nb_read_frames").toString(), QString("150"));
            QVERIFY(v.value("has_b_frames").toInt() > 0);
            QCOMPARE(a.value("codec_name").toString(), QString("aac"));
            QCOMPARE(a.value("sample_rate").toString(), QString("48000")); QCOMPARE(a.value("channels").toInt(), 2);
            QVERIFY(std::abs(duration(o) - 5.0) < 0.1);
            videos[i] = v; audios[i] = a;
        }
        for (const char *key : {"profile", "level", "pix_fmt", "r_frame_rate", "time_base", "color_range", "color_space", "color_transfer", "color_primaries", "extradata_hash"}) {
            QVERIFY2(videos[0].contains(key) && videos[1].contains(key), key);
            QCOMPARE(videos[0].value(key), videos[1].value(key));
        }
        for (const char *key : {"profile", "sample_rate", "channels", "channel_layout", "time_base", "extradata_hash"}) {
            QVERIFY2(audios[0].contains(key) && audios[1].contains(key), key);
            QCOMPARE(audios[0].value(key), audios[1].value(key));
        }
    }
    void silentAndMusic() {
        auto s = probe("silent.mp4"); QVERIFY(!s.isEmpty());
        QCOMPARE(s.value("streams").toArray().size(), 1); QVERIFY(!stream(s, "video").isEmpty()); QVERIFY(stream(s, "audio").isEmpty());
        auto w = probe("music.wav"); QVERIFY(!w.isEmpty());
        QCOMPARE(w.value("streams").toArray().size(), 1);
        auto a = stream(w, "audio"); QVERIFY(!a.isEmpty());
        QCOMPARE(a.value("sample_rate").toString(), QString("48000")); QCOMPARE(a.value("channels").toInt(), 2);
        QVERIFY(std::abs(duration(w) - 20.0) < 0.01);
    }
    void polishCopy() {
        QFile a(QStringLiteral(FIXTURES_PATH) + "/A.mp4"), b(QStringLiteral(FIXTURES_PATH) + QString::fromUtf8("/żółty klip.mp4"));
        QVERIFY(a.open(QIODevice::ReadOnly)); QVERIFY(b.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(a.readAll(), QCryptographicHash::Sha256), QCryptographicHash::hash(b.readAll(), QCryptographicHash::Sha256));
    }
};
QTEST_GUILESS_MAIN(FixturesTest)
#include "tst_fixtures.moc"
