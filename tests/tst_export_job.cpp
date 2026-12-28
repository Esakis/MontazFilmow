#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include "core/Append.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/FrameIndex.h"
#include "media/Probe.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ExportTestSupport.h"

using namespace montaz;
namespace {
namespace fs = std::filesystem;
QString exportCase(const core::Project& p, const QString& dir, const QString& name, int frames, int samples,
                   int firstNumber = 0, bool colours = false, bool silence = false)
{
    audio::AudioMixer mixer(p);
    need(mixer.endSample() == samples, QStringLiteral("Błędna liczba próbek na osi miksera"));
    qint64 mixed = 0;
    while (mixed < samples) {
        const auto count = static_cast<std::size_t>(std::min<qint64>(1024, samples - mixed));
        const auto block = mixer.read(mixed, count);
        need(bool(block) && block.samples.size() == count * 2, QStringLiteral("Mikser nie podał pełnego bloku"));
        mixed += static_cast<qint64>(count);
    }
    const QString target = dir + '/' + name + ".mp4";
    bool verified = false;
    bool completedProgress = false;
    exporting::RenderJob job(p);
    const auto result = job.run(path(target), [&](const fs::path& partial, const exporting::RenderResult& r) {
        need(r.videoFrames == frames && r.audioSamples == samples, QStringLiteral("Błędne liczniki weryfikatora"));
        need(r.endTime == core::projectEndTime(p), QStringLiteral("Utracono dokładny czas projektu"));
        inspect(partial, frames, samples, firstNumber, colours, silence, nullptr, int(p.profile.fpsNum), int(p.profile.fpsDen));
        need(exporting::verifyOutput(partial, p.profile, r), QStringLiteral("Weryfikacja produktu odrzuciła plik"));
        verified = true; return true;
    }, {}, {}, {}, [&](int progress) {
        need(progress >= 0 && progress <= 100, QStringLiteral("Nieprawidłowy postęp"));
        if (progress == 100) {
            need(verified && QFileInfo::exists(target), QStringLiteral("100% przed zatwierdzeniem"));
            completedProgress = true;
        } else {
            need(!QFileInfo::exists(target), QStringLiteral("Cel pojawił się przed zatwierdzeniem"));
        }
    });
    need(completedProgress, QStringLiteral("Brak postępu 100% po zatwierdzeniu"));
    need(verified && result.videoFrames == frames && result.audioSamples == samples && QFileInfo::exists(target), QStringLiteral("Niepowodzenie eksportu/commit"));
    QByteArray report;
    inspect(path(target), frames, samples, firstNumber, colours, silence, &report, int(p.profile.fpsNum), int(p.profile.fpsDen));
    report += QByteArray("mikser,ramki,") + QByteArray::number(mixed) + "\nkoniec_us," + QByteArray::number(result.endTime.wholeUs)
        + ",ulamek," + QByteArray::number(result.endTime.fraction.numerator()) + '/' + QByteArray::number(result.endTime.fraction.denominator()) + '\n';
    save(dir + '/' + name + "-odczyt.csv", report);
    independent(target, dir + '/' + name, frames, samples);
    qInfo().noquote() << "Eksport:" << target << "obrazy:" << frames << "próbki:" << samples << "koniec µs:" << result.endTime.wholeUs;
    return target;
}
}


class ExportJobTest : public QObject {
    Q_OBJECT
private slots:
    void k3() {
        try {
            const QString dir = QDir(QString::fromUtf8(EXPORT_JOB_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
            QVERIFY(QDir().mkpath(dir));
            qInfo().noquote() << "Dowody K3:" << dir;
            const QString result = exportCase(rangeProject(30, 89), dir, "io-31-90", 60, 96000, 31);
            exportCase(rangeProject(30, 30), dir, "io-31-31", 1, 1600, 31);
            exportCase(rangeProject(148, 149), dir, "io-149-150", 2, 3200, 149);
            audio::AudioReader original, output;
            QVERIFY(bool(original.open(path(fixture("t17-numbered-30.mp4")))));
            QVERIFY(bool(output.open(path(result))));
            const auto reference = original.read(48000, 96000);
            const auto actual = output.read(0, 96000);
            QVERIFY(bool(reference)); QVERIFY(bool(actual));
            QCOMPARE(reference.samples.size(), std::size_t(192000));
            QCOMPARE(actual.samples.size(), std::size_t(192000));
            QByteArray tones("start,count,channel,hz,original,export\n");
            for (int start : {12000, 36000, 60000, 84000}) {
                const double hz = 400.0 + 100.0 * (1.0 + (start + 480.0) / 48000.0);
                for (int channel = 0; channel < 2; ++channel) {
                    const double a = amplitude(reference.samples, start, 960, channel, hz);
                    const double b = amplitude(actual.samples, start, 960, channel, hz);
                    tones += QByteArray::number(start) + ",960," + QByteArray::number(channel) + ','
                        + QByteArray::number(hz, 'f', 2) + ',' + QByteArray::number(a, 'g', 9) + ','
                        + QByteArray::number(b, 'g', 9) + '\n';
                    QVERIFY2(a > 0.02 && b > a * 0.5 && b < a * 2.0, "Niezgodny ton względem oryginału");
                }
            }
            save(dir + "/io-31-90-porownanie-tonu.csv", tones);
            for (const auto rate : {std::pair<int, int>{30, 1}, {30000, 1001}}) {
                auto p = append(core::Project{}, source(fixture("A.mp4")));
                for (auto& clip : p.clips) { clip.outUs = 1000010; clip.metadataSourceEnd.reset(); }
                p.profile.fpsNum = rate.first; p.profile.fpsDen = rate.second;
                const auto end = core::projectEndTime(p);
                QCOMPARE(end.wholeUs, std::int64_t(1000010));
                QCOMPARE(end.fraction.numerator(), std::uint32_t(0));
                const int frames = rate.first == 30 ? 31 : 30;
                const auto file = exportCase(p, dir, rate.first == 30 ? "audio-end-1000010" : "audio-end-2997", frames, 48001);
                const exporting::RenderResult expected{end, frames, 48001};
                QVERIFY(exporting::verifyOutput(path(file), p.profile, expected));
                auto wrongTime = expected;
                wrongTime.endTime.wholeUs = 2000010;
                QVERIFY_EXCEPTION_THROWN(static_cast<void>(exporting::verifyOutput(path(file), p.profile, wrongTime)), std::invalid_argument);
                auto wrongSamples = expected;
                ++wrongSamples.audioSamples;
                QVERIFY_EXCEPTION_THROWN(static_cast<void>(exporting::verifyOutput(path(file), p.profile, wrongSamples)), std::invalid_argument);
                auto wrongSize = p.profile;
                ++wrongSize.width;
                QVERIFY_EXCEPTION_THROWN(static_cast<void>(exporting::verifyOutput(path(file), wrongSize, expected)), std::runtime_error);
            }
        } catch (const std::exception& e) { QFAIL(e.what()); }
    }
    void truncatedFileCannotCommit() {
        try {
            const QString dir = QDir(QString::fromUtf8(EXPORT_JOB_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
            QVERIFY(QDir().mkpath(dir));
            const auto project = rangeProject(30, 89);
            const QString good = exportCase(project, dir, "io-31-90", 60, 96000, 31);
            QFile input(good);
            QVERIFY(input.open(QIODevice::ReadOnly));
            const QByteArray goodBytes = input.readAll();
            input.close();
            QVERIFY(goodBytes.size() > 1024);
            const auto json = process(QString::fromUtf8(FFPROBE_PATH),
                {"-v", "error", "-show_streams", "-show_packets", "-of", "json", good}, dir + "/corruption-ffprobe.txt");
            QJsonParseError parseError;
            const auto doc = QJsonDocument::fromJson(json, &parseError);
            QVERIFY(parseError.error == QJsonParseError::NoError && doc.isObject());
            int video = -1, audio = -1;
            for (const auto item : doc.object().value("streams").toArray()) {
                const auto stream = item.toObject();
                if (stream.value("codec_type").toString() == "video") video = stream.value("index").toInt(-1);
                if (stream.value("codec_type").toString() == "audio") audio = stream.value("index").toInt(-1);
            }
            QVERIFY(video >= 0 && audio >= 0);
            struct Packet { qint64 pts = std::numeric_limits<qint64>::min(); qint64 pos = -1; qint64 size = 0; };
            Packet lastVideo, lastAudio;
            for (const auto item : doc.object().value("packets").toArray()) {
                const auto packet = item.toObject();
                const int stream = packet.value("stream_index").toInt(-1);
                if (stream != video && stream != audio) continue;
                bool ptsOk = false, posOk = false, sizeOk = false;
                const auto pts = packet.value("pts").toVariant().toLongLong(&ptsOk);
                const auto pos = packet.value("pos").toVariant().toLongLong(&posOk);
                const auto size = packet.value("size").toVariant().toLongLong(&sizeOk);
                QVERIFY(ptsOk && posOk && sizeOk && pos >= 0 && size > 0 && pos <= goodBytes.size() - size);
                auto& last = stream == video ? lastVideo : lastAudio;
                if (pts > last.pts) last = {pts, pos, size};
            }
            QVERIFY(lastVideo.pos >= 0 && lastAudio.pos >= 0);
            // Atom boundaries establish that neither packet overlaps the MP4 header or moov.
            qint64 mdatStart = -1, mdatEnd = -1; bool moov = false;
            for (qint64 offset = 0; offset < goodBytes.size();) {
                QVERIFY(offset <= goodBytes.size() - 8);
                const auto* b = reinterpret_cast<const unsigned char*>(goodBytes.constData() + offset);
                quint64 size = (quint64(b[0]) << 24) | (quint64(b[1]) << 16) | (quint64(b[2]) << 8) | b[3];
                qint64 header = 8;
                if (size == 1) {
                    QVERIFY(offset <= goodBytes.size() - 16); size = 0; header = 16;
                    for (int i = 8; i < 16; ++i) size = (size << 8) | b[i];
                } else if (size == 0) size = quint64(goodBytes.size() - offset);
                QVERIFY(size >= quint64(header) && size <= quint64(goodBytes.size() - offset));
                const QByteArray type(reinterpret_cast<const char*>(b + 4), 4);
                if (type == "moov") moov = true;
                if (type == "mdat" && lastVideo.pos >= offset + header && lastVideo.pos + lastVideo.size <= offset + qint64(size)
                    && lastAudio.pos >= offset + header && lastAudio.pos + lastAudio.size <= offset + qint64(size)) {
                    mdatStart = offset + header; mdatEnd = offset + qint64(size);
                }
                offset += qint64(size);
            }
            QVERIFY(moov && mdatStart >= 0 && mdatEnd > mdatStart);
            const exporting::RenderResult expected{core::projectEndTime(project), 60, 96000};
            const auto reject = [&](const QString& name, const QByteArray& bytes) {
                const QString target = dir + '/' + name + ".mp4";
                fs::path partial;
                bool verifierEntered = false, rejected = false, commitRejected = false;
                QString reason;
                {
                exporting::OutputTransaction tx(path(target));
                partial = tx.partialPath();
                tx.write(std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes.constData()), static_cast<std::size_t>(bytes.size())));
                tx.closeForVerification();
                try {
                    tx.verify([&](const fs::path& file) {
                        verifierEntered = true;
                        return exporting::verifyOutput(file, project.profile, expected);
                    });
                } catch (const std::exception& e) { rejected = true; reason = QString::fromUtf8(e.what()); }
                qInfo().noquote() << name << "powód odrzucenia:" << reason;
                QVERIFY(verifierEntered);
                QVERIFY2(rejected, "Uszkodzony plik przeszedł weryfikację");
                QVERIFY2(!reason.isEmpty() && !reason.contains("sharing", Qt::CaseInsensitive)
                    && !reason.contains("współdziel", Qt::CaseInsensitive), qPrintable(reason));
                if (name != "uciety") {
                    QVERIFY2(reason.contains("Dekodowanie") || reason.contains("Opróżnianie")
                        || reason.contains("Brakuje oczekiwanych") || reason.contains("Odczytane")
                        || reason.contains("niepełny lub uszkodzony pakiet"), qPrintable(reason));
                }
                try { tx.commit(); } catch (const exporting::OutputError& e) {
                    commitRejected = true; qInfo().noquote() << name << "odmowa commit:" << e.what();
                }
                QVERIFY2(commitRejected, "Commit zaakceptował plik bez udanej weryfikacji");
                QVERIFY(!QFileInfo::exists(target));
                tx.rollback();
                }
            QVERIFY(!QFileInfo::exists(QString::fromStdWString(partial.wstring())));
            QVERIFY(!QFileInfo::exists(target));
            QFile preserved(good);
            QVERIFY(preserved.open(QIODevice::ReadOnly));
            QCOMPARE(preserved.readAll(), goodBytes);
            };
            QByteArray truncated = goodBytes;
            truncated.truncate(truncated.size() / 2);
            reject("uciety", truncated);
            for (const auto& entry : {std::pair<QString, Packet>{QStringLiteral("ostatni-obraz"), lastVideo},
                                      {QStringLiteral("ostatni-aac"), lastAudio}}) {
                QByteArray damaged = goodBytes;
                std::fill(damaged.begin() + entry.second.pos, damaged.begin() + entry.second.pos + entry.second.size, char(0xff));
                QCOMPARE(damaged.size(), goodBytes.size());
                QVERIFY(damaged != goodBytes);
                qInfo().noquote() << entry.first << "pts" << entry.second.pts << "pos" << entry.second.pos << "size" << entry.second.size;
                reject(entry.first, damaged);
            }
            qInfo().noquote() << "Dowody uszkodzonej końcówki:" << dir;
        } catch (const std::exception& e) { QFAIL(e.what()); }
    }
};
QTEST_GUILESS_MAIN(ExportJobTest)
#include "tst_export_job.moc"
