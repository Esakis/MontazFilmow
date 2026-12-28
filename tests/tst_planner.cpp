#include "export/ExportPlanner.h"
#include "ExportTestSupport.h"

#include <stop_token>
#include <map>
#include <algorithm>

using namespace montaz;
using namespace montaz::exporting;

class PlannerTest : public QObject {
    Q_OBJECT
    QString dir, evidenceDir;
    core::Source a, b, small, hevc, silent, music, fixtureA, fixtureB, delayed, delayedExact, nonkey;
    std::map<QString, core::Source> variants;

    QString makeVideo(const QString& name, const QString& size, const QString& codec,
                      const QString& colour, const QString& tone)
    {
        const QString file = dir + '/' + name + ".mp4";
        QStringList args{"-v", "error", "-nostdin", "-f", "lavfi", "-i",
            "color=c=" + colour + ":s=" + size + ":r=30:d=5", "-f", "lavfi", "-i",
            "sine=frequency=" + tone + ":sample_rate=48000:duration=5", "-c:v", codec,
            "-pix_fmt", "yuv420p", "-bf", "2", "-g", "60", "-vf", "setsar=1",
            "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-color_range", "tv"};
        if (codec == "libx264") args.append({"-x264-params", "colorprim=bt709:transfer=bt709:colormatrix=bt709"});
        args.append({"-video_track_timescale", "15360", "-c:a", "aac", "-ar", "48000", "-ac", "2", "-n", file});
        process(QString::fromUtf8(FFMPEG_PATH), args, evidenceDir + '/' + name + "-generation.txt");
        return file;
    }

    QJsonObject audit(const QString& file, const QString& name)
    {
        const auto bytes = process(QString::fromUtf8(FFPROBE_PATH), {"-v", "error", "-show_streams",
            "-show_packets", "-show_data_hash", "sha256", "-of", "json", file}, evidenceDir + '/' + name + "-audit.txt");
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(bytes, &error);
        need(error.error == QJsonParseError::NoError && doc.isObject(), QStringLiteral("Niepoprawny audyt ffprobe"));
        return doc.object();
    }

    core::Project base() const { return append(append(core::Project{}, a), b); }
    void report(const QString& scenario, const ExportPlan& plan)
    {
        qInfo().noquote() << scenario << "obraz:" << (plan.video.canCopy() ? "kopiuj" : "koduj")
            << QString::fromUtf8(plan.video.reason.c_str()) << "audio:"
            << (plan.audio.canCopy() ? "kopiuj" : "koduj") << QString::fromUtf8(plan.audio.reason.c_str());
        const auto csv = [](QString value) { value.replace('"', QStringLiteral("\"\"")); value.replace('\n', ' '); return '"' + value + '"'; };
        QFile table(evidenceDir + "/decyzje.csv");
        need(table.open(QIODevice::WriteOnly | QIODevice::Append), QStringLiteral("Nie mozna zapisac tabeli decyzji"));
        const auto row = csv(scenario) + ',' + (plan.video.canCopy() ? "kopiuj" : "koduj") + ','
            + csv(QString::fromUtf8(plan.video.reason.c_str())) + ',' + (plan.audio.canCopy() ? "kopiuj" : "koduj")
            + ',' + csv(QString::fromUtf8(plan.audio.reason.c_str())) + '\n';
        need(table.write(row.toUtf8()) == row.toUtf8().size(), QStringLiteral("Niepelna tabela decyzji"));
    }
private slots:
    void initTestCase() { try {
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        dir = QDir(QString::fromUtf8(PLANNER_OUTPUT_PATH)).filePath(id);
        evidenceDir = QDir(QString::fromUtf8(PLANNER_EVIDENCE_PATH)).filePath(id);
        need(QDir().mkpath(dir), QStringLiteral("Nie można utworzyć katalogu testu"));
        need(QDir().mkpath(evidenceDir), QStringLiteral("Nie można utworzyć katalogu dowodów"));
        qInfo().noquote() << "Materiały:" << dir << "audyt:" << evidenceDir;
        save(evidenceDir + "/decyzje.csv", "scenariusz,obraz,powod_obrazu,audio,powod_audio\n");
        fixtureA = source(fixture("A.mp4")); fixtureB = source(fixture("B.mp4"));
        const auto af = makeVideo("A", "640x360", "libx264", "red", "440");
        const auto bf = makeVideo("B", "640x360", "libx264", "blue", "880");
        a = source(af); b = source(bf);
        small = source(makeVideo("maly", "320x240", "libx264", "blue", "880"));
        hevc = source(makeVideo("hevc", "640x360", "libx265", "blue", "880"));
        const auto silentFile = dir + "/silent.mp4";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-i", af, "-map", "0:v:0", "-c", "copy", "-an", "-n", silentFile}, evidenceDir + "/silent-generation.txt");
        silent = source(silentFile);
        const auto musicFile = dir + "/music.wav";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-f", "lavfi", "-i", "sine=frequency=220:sample_rate=48000:duration=12", "-ac", "2", "-n", musicFile}, evidenceDir + "/music-generation.txt");
        music = source(musicFile);
        const auto variant = [&](const QString& name, const QStringList& options) {
            const auto file = dir + '/' + name + ".mp4";
            QStringList args{"-v", "error", "-nostdin"};
            if (name == "obrot") args.append({"-display_rotation", "90"});
            args.append({"-i", bf});
            args.append(options); args.append({"-n", file});
            process(QString::fromUtf8(FFMPEG_PATH), args, evidenceDir + '/' + name + "-generation.txt");
            variants.emplace(name, source(file));
            return audit(file, name);
        };
        const auto sar = variant("sar", {"-c:v", "libx264", "-vf", "setsar=4/3", "-c:a", "copy"});
        const auto tb = variant("timebase", {"-c", "copy", "-video_track_timescale", "90000"});
        const auto color = variant("kolor", {"-c:v", "libx264", "-color_primaries", "smpte170m", "-color_trc", "smpte170m", "-colorspace", "smpte170m", "-c:a", "copy"});
        const auto rotation = variant("obrot", {"-c", "copy"});
        const auto extra = variant("extradata", {"-c:v", "libx264", "-profile:v", "baseline", "-bf", "0", "-c:a", "copy"});
        const auto vfr = variant("vfr", {"-c:v", "libx264", "-vf", "select=not(eq(mod(n\\,3)\\,1))", "-fps_mode", "vfr", "-c:a", "copy"});
        const QString noKeyFile = dir + "/bez-kluczowej.mp4";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-i", fixture("A.mp4"), "-ss", "0.1",
            "-map", "0", "-c", "copy", "-copyinkf", "-avoid_negative_ts", "disabled", "-n", noKeyFile}, evidenceDir + "/bez-kluczowej-generation.txt");
        nonkey = source(noKeyFile);
        const auto noKeyAudit = audit(noKeyFile, "bez-kluczowej");
        const QString delayFile = dir + "/opoznione-audio.mp4";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-i", fixture("A.mp4"), "-itsoffset", "1",
            "-i", fixture("A.mp4"), "-map", "0:v:0", "-map", "1:a:0", "-c", "copy",
            "-avoid_negative_ts", "disabled", "-n", delayFile}, evidenceDir + "/opoznione-audio-generation.txt");
        delayed = source(delayFile);
        const auto delayAudit = audit(delayFile, "opoznione-audio");
        const QString shortAudio = dir + "/krotkie-audio.m4a", exactDelayFile = dir + "/opoznienie-bez-konca.mp4";
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-f", "lavfi", "-i",
            "sine=frequency=440:sample_rate=48000", "-af", "atrim=end_sample=114688", "-c:a", "aac",
            "-b:a", "192k", "-ac", "2", "-n", shortAudio}, evidenceDir + "/krotkie-audio-generation.txt");
        process(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-i", fixture("A.mp4"), "-itsoffset", "2.610666666667",
            "-i", shortAudio, "-map", "0:v:0", "-map", "1:a:0", "-c", "copy", "-avoid_negative_ts", "disabled",
            "-n", exactDelayFile}, evidenceDir + "/opoznienie-bez-konca-generation.txt");
        delayedExact = source(exactDelayFile);
        const auto exactDelayAudit = audit(exactDelayFile, "opoznienie-bez-konca");
        const auto firstVideo = [](const QJsonObject& obj) {
            for (const auto v : obj.value("streams").toArray()) if (v.toObject().value("codec_type").toString() == "video") return v.toObject();
            return QJsonObject{};
        };
        need(firstVideo(sar).value("sample_aspect_ratio").toString() == "4:3", QStringLiteral("Nie utworzono zmienionego SAR"));
        need(firstVideo(tb).value("time_base").toString() == "1/90000", QStringLiteral("Nie utworzono zmienionej skali czasu"));
        need(firstVideo(color).value("color_space").toString() == "smpte170m", QStringLiteral("Nie utworzono zmienionego koloru"));
        bool rotated = false;
        for (const auto side : firstVideo(rotation).value("side_data_list").toArray())
            rotated |= std::abs(side.toObject().value("rotation").toInt()) == 90;
        need(rotated, QStringLiteral("Brak rzeczywistego obrotu 90 stopni"));
        need(firstVideo(extra).value("profile").toString().contains("Baseline"), QStringLiteral("Nie utworzono zmienionej konfiguracji H.264"));
        std::vector<qint64> pts;
        const auto vfrIndex = firstVideo(vfr).value("index").toInt(-1);
        for (const auto packet : vfr.value("packets").toArray()) {
            const auto o = packet.toObject();
            if (o.value("stream_index").toInt(-1) == vfrIndex && o.contains("pts")) pts.push_back(o.value("pts").toVariant().toLongLong());
        }
        std::sort(pts.begin(), pts.end());
        pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
        need(pts.size() > 3, QStringLiteral("Brak PTS wzorca VFR"));
        const qint64 firstDelta = pts[1] - pts[0]; bool irregular = false;
        for (std::size_t i = 2; i < pts.size(); ++i) irregular |= pts[i] - pts[i-1] != firstDelta;
        need(firstDelta > 0 && irregular, QStringLiteral("Wzorzec nie ma rzeczywiscie nieregularnych PTS"));
        qInfo() << "VFR PTS: liczba" << pts.size() << "pierwszy odstep" << firstDelta << "nieregularne:" << irregular;
        const auto noKeyIndex = firstVideo(noKeyAudit).value("index").toInt(-1);
        bool sawFirst = false;
        for (const auto packet : noKeyAudit.value("packets").toArray()) {
            const auto o = packet.toObject();
            if (o.value("stream_index").toInt(-1) != noKeyIndex) continue;
            need(!o.value("flags").toString().contains('K'), QStringLiteral("Pierwszy pakiet jednak kluczowy"));
            qInfo() << "Pierwszy pakiet bez-kluczowej:" << o.value("flags").toString() << "PTS" << o.value("pts").toVariant();
            sawFirst = true; break;
        }
        need(sawFirst, QStringLiteral("Brak pakietu w wariancie bez kluczowej"));
        bool delayedVerified = false;
        for (const auto item : delayAudit.value("streams").toArray()) {
            const auto s = item.toObject();
            if (s.value("codec_type").toString() == "audio") delayedVerified = s.value("start_time").toString().toDouble() > 0.9;
        }
        need(delayedVerified && firstVideo(delayAudit).value("start_time").toString().toDouble() == 0.0,
             QStringLiteral("Brak potwierdzonego opoznienia audio wobec obrazu"));
        bool exactDelayVerified = false;
        for (const auto item : exactDelayAudit.value("streams").toArray()) {
            const auto s = item.toObject();
            if (s.value("codec_type").toString() == "audio") {
                const auto start = s.value("start_pts").toVariant().toLongLong();
                const auto duration = s.value("duration_ts").toVariant().toLongLong();
                exactDelayVerified = s.value("time_base").toString() == "1/48000" && start > 0 && start + duration == 240000;
                qInfo() << "AAC opoznione bez ciecia: start/duration/koniec" << start << duration << start + duration;
            }
        }
        need(exactDelayVerified, QStringLiteral("Opoznione AAC nie konczy sie razem z obrazem"));
        const auto generatedA = audit(af, "A");
        need(!firstVideo(generatedA).value("extradata_hash").toString().isEmpty()
             && firstVideo(generatedA).value("extradata_hash").toString() != firstVideo(extra).value("extradata_hash").toString(),
             QStringLiteral("Extradata faktycznie sie nie rozni"));
        for (const auto& pair : {std::pair<QString, QString>{af, "A"}, {bf, "B"}, {fixture("A.mp4"), "fixture-A"}, {fixture("B.mp4"), "fixture-B"}}) {
            const auto obj = pair.second == "A" ? generatedA : audit(pair.first, pair.second);
            int vi = -1, ai = -1; bool video = false, audio = false, key = false, priming = false;
            for (const auto s : obj.value("streams").toArray()) {
                const auto o = s.toObject();
                if (o.value("codec_type").toString() == "video") {
                    vi = o.value("index").toInt(-1);
                    video = o.value("codec_name").toString() == "h264" && o.value("width").toInt() == 640
                        && o.value("height").toInt() == 360 && o.value("time_base").toString() == "1/15360"
                        && o.value("sample_aspect_ratio").toString() == "1:1" && o.value("color_space").toString() == "bt709"
                        && o.value("color_transfer").toString() == "bt709" && o.value("color_primaries").toString() == "bt709"
                        && o.value("color_range").toString() == "tv"
                        && o.value("has_b_frames").toInt() > 0 && !o.value("extradata_hash").toString().isEmpty();
                } else if (o.value("codec_type").toString() == "audio") {
                    ai = o.value("index").toInt(-1);
                    audio = o.value("codec_name").toString() == "aac" && o.value("sample_rate").toString() == "48000" && o.value("channels").toInt() == 2;
                }
            }
            bool firstVideo = true, firstAudio = true; QJsonObject firstAudioPacket, lastAudioPacket;
            for (const auto p : obj.value("packets").toArray()) {
                const auto o = p.toObject(); const int index = o.value("stream_index").toInt(-1);
                if (index == vi && firstVideo) { key = o.value("flags").toString().contains('K'); firstVideo = false; }
                if (index == ai && firstAudio) {
                    firstAudioPacket = o;
                    for (const auto s : o.value("side_data_list").toArray())
                        priming |= s.toObject().value("skip_samples").toInt() > 0;
                    firstAudio = false;
                }
                if (index == ai) lastAudioPacket = o;
            }
            need(video && audio && key && priming, QStringLiteral("Wzorzec nie spełnia warunków metadanych i primingu: ") + pair.second);
            qInfo().noquote() << pair.second << "H.264 Rec.709 SAR 1:1 1/15360 B-frames; AAC ma priming";
            qInfo().noquote() << pair.second << "pierwszy AAC:" << QJsonDocument(firstAudioPacket).toJson(QJsonDocument::Compact)
                              << "ostatni AAC:" << QJsonDocument(lastAudioPacket).toJson(QJsonDocument::Compact);
        }
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void decisions_data() {
        QTest::addColumn<QString>("scenario"); QTest::addColumn<bool>("videoCopy"); QTest::addColumn<bool>("audioCopy");
        QTest::newRow("pojedynczy") << "pojedynczy" << true << true;
        QTest::newRow("A+B-priming") << "A+B-priming" << true << false;
        QTest::newRow("fixture-A") << "fixture-A" << true << true;
        QTest::newRow("fixture-A+B") << "fixture-A+B" << true << false;
        QTest::newRow("tylko-efekt-obrazu") << "tylko-efekt-obrazu" << false << true;
        QTest::newRow("tylko-zmiana-audio") << "tylko-zmiana-audio" << true << false;
        QTest::newRow("pojedynczy-wtopiony") << "pojedynczy-wtopiony" << false << true;
        QTest::newRow("pojedynczy-srt-wewnatrz") << "pojedynczy-srt-wewnatrz" << true << true;
        QTest::newRow("pojedynczy-srt-dluzej") << "pojedynczy-srt-dluzej" << false << false;
        QTest::newRow("aac-opozniony") << "aac-opozniony" << true << false;
        QTest::newRow("aac-opozniony-wspolny-koniec") << "aac-opozniony-wspolny-koniec" << true << false;
        QTest::newRow("pierwszy-bez-kluczowej") << "pierwszy-bez-kluczowej" << false << false;
        QTest::newRow("rozdzielczosc") << "rozdzielczosc" << false << false;
        QTest::newRow("hevc") << "hevc" << false << false;
        QTest::newRow("profil") << "profil" << false << false;
        QTest::newRow("przyciecie") << "przyciecie" << false << false;
        QTest::newRow("luka") << "luka" << false << false;
        QTest::newRow("zly-start") << "zly-start" << false << false;
        QTest::newRow("zla-dlugosc") << "zla-dlugosc" << false << false;
        QTest::newRow("tempo") << "tempo" << false << false;
        QTest::newRow("efekt") << "efekt" << false << false;
        QTest::newRow("muzyka-10") << "muzyka-10" << true << false;
        QTest::newRow("muzyka-12") << "muzyka-12" << false << false;
        QTest::newRow("srt-10") << "srt-10" << true << false;
        QTest::newRow("srt-12") << "srt-12" << false << false;
        QTest::newRow("wtopiony") << "wtopiony" << false << false;
        QTest::newRow("brak-audio") << "brak-audio" << true << false;
        QTest::newRow("niepewne") << "niepewne" << false << false;
        for (const char* name : {"sar", "timebase", "kolor", "obrot", "extradata", "vfr"})
            QTest::newRow(name) << QString::fromLatin1(name) << false << false;
    }
    void decisions() { try {
        QFETCH(QString, scenario); QFETCH(bool, videoCopy); QFETCH(bool, audioCopy);
        auto p = base(); CaptionMode captions = CaptionMode::BurnIn;
        if (scenario == "pojedynczy") p = append(core::Project{}, a);
        if (scenario == "fixture-A") p = append(core::Project{}, fixtureA);
        if (scenario == "fixture-A+B") p = append(append(core::Project{}, fixtureA), fixtureB);
        if (scenario == "tylko-efekt-obrazu" || scenario == "tylko-zmiana-audio" || scenario == "pojedynczy-wtopiony"
            || scenario.startsWith("pojedynczy-srt")) p = append(core::Project{}, fixtureA);
        if (scenario == "tylko-efekt-obrazu") for (auto& c : p.clips) if (c.track == core::TrackKind::Video) c.effects.grayscale = true;
        if (scenario == "tylko-zmiana-audio") for (auto& c : p.clips) if (c.track == core::TrackKind::Original) c.audio.gainDb = -3;
        if (scenario == "aac-opozniony") p = append(core::Project{}, delayed);
        if (scenario == "aac-opozniony-wspolny-koniec") p = append(core::Project{}, delayedExact);
        if (scenario == "pierwszy-bez-kluczowej") p = append(core::Project{}, nonkey);
        if (scenario == "rozdzielczosc") p = append(append(core::Project{}, a), small);
        if (scenario == "hevc") p = append(append(core::Project{}, a), hevc);
        if (variants.count(scenario)) p = append(append(core::Project{}, a), variants.at(scenario));
        if (scenario == "brak-audio") p = append(core::Project{}, silent);
        if (scenario == "profil") p.profile.width = 1280;
        if (scenario == "przyciecie") for (auto& c : p.clips) if (c.startUs == 0) { c.inUs = 1000000; c.metadataSourceEnd.reset(); }
        if (scenario == "luka") for (auto& c : p.clips) if (c.startUs >= 5000000) c.startUs += 1000000;
        if (scenario == "zly-start") for (auto& c : p.clips) if (c.startUs == 0) c.startUs = 100000;
        if (scenario == "zla-dlugosc") for (auto& c : p.clips) if (c.startUs >= 5000000) { c.outUs -= 100000; c.metadataSourceEnd.reset(); }
        if (scenario == "tempo") for (auto& c : p.clips) if (c.startUs == 0) c.rateNum = 2;
        if (scenario == "efekt") for (auto& c : p.clips) if (c.track == core::TrackKind::Video) c.effects.grayscale = true;
        if (scenario.startsWith("muzyka")) {
            p.sources.push_back(music); core::Clip c; c.sourceId = music.id; c.track = core::TrackKind::Music;
            c.streamIndex = *core::defaultStreamIndex(music, core::TrackKind::Music); c.outUs = scenario == "muzyka-10" ? 10000000 : 12000000; p.clips.push_back(c);
        }
        if (scenario.startsWith("srt") || scenario.startsWith("pojedynczy-srt") || scenario == "wtopiony" || scenario == "pojedynczy-wtopiony") {
            core::Cue c; c.startUs = 1000000; c.endUs = scenario == "srt-12" ? 12000000 : (scenario == "pojedynczy-srt-dluzej" ? 7000000 : 2000000); c.text = "Zażółć gęślą"; p.cues.push_back(c);
            if (scenario.startsWith("srt") || scenario.startsWith("pojedynczy-srt")) captions = CaptionMode::SeparateSrt;
        }
        if (scenario == "niepewne") { p.sources.front().path = path(dir + "/brak.mp4"); p.sources.front().availability = core::SourceAvailability::Unknown; }
        // CORE: także osobny SRT wydłuża projekt; krótsze strumienie wymagają wypełnienia.
        if (scenario == "srt-12") QCOMPARE(core::projectEndUs(p), core::TimeUs(12000000));
        const auto plan = ExportPlanner::plan(p, captions); report(scenario, plan);
        QVERIFY(!plan.cancelled);
        QVERIFY2(!QString::fromUtf8(plan.video.reason.c_str()).trimmed().isEmpty(), "Brak powodu decyzji obrazu");
        QVERIFY2(!QString::fromUtf8(plan.audio.reason.c_str()).trimmed().isEmpty(), "Brak powodu decyzji audio");
        QCOMPARE(plan.video.canCopy(), videoCopy);
        QCOMPARE(plan.audio.canCopy(), audioCopy);
    } catch (const std::exception& e) { QFAIL(e.what()); } }

    void cancellation() {
        std::stop_source stop; stop.request_stop();
        const auto result = ExportPlanner::plan(base(), CaptionMode::SeparateSrt, stop.get_token());
        report(QStringLiteral("anulowanie"), result);
        QVERIFY(result.cancelled); QVERIFY(!result.video.canCopy()); QVERIFY(!result.audio.canCopy());
    }
};

QTEST_GUILESS_MAIN(PlannerTest)
#include "tst_planner.moc"
