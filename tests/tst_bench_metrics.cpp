#include "export/VerifyOutput.h"
#include "ExportTestSupport.h"

using namespace montaz::exporting;
using montaz::diagnostics::ExportVideoPath;

class BenchMetricsTest : public QObject {
    Q_OBJECT
private slots:
    void realExport() {
        try {
            const auto dir = QDir(QString::fromUtf8(BENCH_TEST_OUTPUT_PATH))
                .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
            need(QDir().mkpath(dir), QStringLiteral("Nie można utworzyć katalogu próby"));
            const auto project = append(core::Project{}, source(fixture("A.mp4")));
            for (const bool copy : {true, false}) {
                RenderSettings settings;
                settings.mode = copy ? RenderMode::Automatic : RenderMode::FullCpu;
                settings.encoder = {EncoderPreference::Cpu, true};
                const auto base = dir + (copy ? "/copy" : "/cpu");
                const auto target = base + ".mp4";
                bool verified = false;
                const auto result = RenderJob(project, settings).run(path(target),
                    [&](const fs::path& partial, const RenderResult& r) {
                        need(!QFileInfo::exists(target), QStringLiteral("Cel przed commit"));
                        verified = verifyOutput(partial, project.profile, r);
                        return verified;
                    });
                QVERIFY(verified);
                QVERIFY(result.metrics.has_value());
                const auto& m = *result.metrics;
                QVERIFY(m.totalElapsed.count() > 0);
                QVERIFY(m.successfulAttemptElapsed.count() > 0);
                QVERIFY(m.successfulAttemptElapsed <= m.totalElapsed);
                QCOMPARE(m.videoPath, copy ? ExportVideoPath::PacketCopy : ExportVideoPath::FullCpu);
                QCOMPARE(m.successfulAttempt.videoEncoderCalls, result.videoEncoderCalls);
                QCOMPARE(m.successfulAttempt.videoCopiedPackets, result.videoCopiedPackets);
                QCOMPARE(m.copyRetries, std::uint64_t(0));
                QVERIFY(m.encoderFallbackReasons.empty());
                QVERIFY(!m.ffmpegVersion.empty());
                QVERIFY(!m.qtVersion.empty());
                QCOMPARE(result.videoFrames, std::int64_t(150));
                QCOMPARE(result.audioSamples, std::int64_t(240000));
                if (copy) {
                    QVERIFY(result.plan.video.canCopy());
                    QVERIFY(result.videoEncoder.name.empty());
                    QCOMPARE(result.videoEncoderCalls, std::uint64_t(0));
                    QCOMPARE(result.videoCopiedPackets, std::uint64_t(150));
                } else {
                    QCOMPARE(QString::fromStdString(result.videoEncoder.name), QStringLiteral("libx264"));
                    QCOMPARE(result.videoEncoderCalls, std::uint64_t(150));
                    QCOMPARE(result.videoEncoder.encodedFrames, std::uint64_t(150));
                    QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
                    QVERIFY(result.videoEncoder.fallbackReason.empty());
                    QVERIFY(!result.videoEncoder.parameters.empty());
                }
                independent(target, base, 150, 240000);
            }
        } catch (const std::exception& e) { QFAIL(e.what()); }
    }
};

QTEST_GUILESS_MAIN(BenchMetricsTest)
#include "tst_bench_metrics.moc"
