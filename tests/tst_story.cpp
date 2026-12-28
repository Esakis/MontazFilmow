#include "app/DocumentController.h"
#include "app/EditorController.h"
#include "core/AudioEdits.h"
#include "core/Evaluate.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "StoryVerification.h"
#include <QDir>
#include <QSignalSpy>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <filesystem>

using namespace montaz;

class StoryTest : public QObject {
    Q_OBJECT
private slots:
    void film();
};

void StoryTest::film() {
    using namespace core;
    using namespace exporting;
    const QString dir=QDir(QString::fromUtf8(STORY_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    qInfo().noquote() << "T53 pliki:" << dir;
    const auto fixture=[](const char* name) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)); };
    app::EditorController editor;
    app::DocumentController document;
    document.setEditor(&editor);
    editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4")), QUrl::fromLocalFile(fixture("music.wav"))});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),30000);
    QCOMPARE(editor.sourceModel()->rowCount(),3);
    const auto sourceId=[&](int row) { return editor.sourceModel()->data(editor.sourceModel()->index(row,0),app::SourceModel::SourceIdRole).toString(); };
    const QString a=sourceId(0), b=sourceId(1), music=sourceId(2);
    QVERIFY(editor.setProjectProfile(640,360,30,1,false));
    QVERIFY(editor.openSource(a));
    QVERIFY(editor.requestSourceFrame(30));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex()==30 && editor.canMarkSourceFrame(),30000);
    QVERIFY(editor.markSourceIn());
    QVERIFY(editor.requestSourceFrame(89));
    QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.sourceFrameIndex()==89 && editor.canMarkSourceFrame(),30000);
    QVERIFY(editor.markSourceOut());
    QTRY_VERIFY_WITH_TIMEOUT(editor.sourceRange().value(QStringLiteral("valid")).toBool(),30000);
    QVERIFY2(editor.appendSourceRange(),qPrintable(editor.appendError()));
    QVERIFY2(editor.appendSource(b),qPrintable(editor.appendError()));
    QString bClip;
    for (const auto& c:editor.project().clips) if(c.track==TrackKind::Video && c.sourceId==b.toStdString()) bClip=QString::fromStdString(c.id);
    QVERIFY(!bClip.isEmpty());
    QVERIFY2(editor.setClipRate(bClip,1,2),qPrintable(editor.rateEditError()));
    QVERIFY2(editor.setClipColorEffects(bClip,1.,1.,0.),qPrintable(editor.effectsEditError()));
    QCOMPARE(editor.timelineDurationUs(),qint64(12000000));
    QVERIFY(editor.addAudioSource(music,app::ClipModel::Music,0));
    Id musicClip;
    for(const auto& c:editor.project().clips) if(c.track==TrackKind::Music) musicClip=c.id;
    QVERIFY(!musicClip.empty());
    QVERIFY(editor.beginTrim(QString::fromStdString(musicClip),app::EditorController::TrimEnd));
    QVERIFY(editor.dragTrim(12000000)); QVERIFY(editor.commitTrim()); QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(),5000);
    QVERIFY2(editor.setClipAudioParameters(QString::fromStdString(musicClip),-12.,0,1000000),qPrintable(editor.audioEditError()));
    QVERIFY(editor.addAudioSource(a,app::ClipModel::Voice,4000000));
    Id voiceClip;
    for(const auto& c:editor.project().clips) if(c.track==TrackKind::Voice) voiceClip=c.id;
    QVERIFY(!voiceClip.empty());
    QVERIFY(editor.beginTrim(QString::fromStdString(voiceClip),app::EditorController::TrimEnd));
    QVERIFY(editor.dragTrim(5000000)); QVERIFY(editor.commitTrim()); QTRY_VERIFY_WITH_TIMEOUT(!editor.trimActive(),5000);
    QVERIFY2(editor.setClipAudioParameters(QString::fromStdString(voiceClip),-6.,0,0),qPrintable(editor.audioEditError()));
    QVERIFY2(editor.addCue(QString::fromUtf8("Zażółć gęślą jaźń"),QStringLiteral("1"),QStringLiteral("3")),qPrintable(editor.cueError()));
    const Project saved=editor.project();
    QCOMPARE(projectEndUs(saved),TimeUs(12000000));
    QCOMPARE(saved.cues.size(),std::size_t(1));
    const QString projectPath=QDir(dir).filePath("story.montaz");
    document.saveFile(QUrl::fromLocalFile(projectPath));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(),30000);
    QVERIFY2(document.error().isEmpty(),qPrintable(document.error()));
    QVERIFY(!document.dirty());
    QSignalSpy closed(&document,&app::DocumentController::closeApproved);
    document.requestClose();
    QTRY_COMPARE_WITH_TIMEOUT(closed.size(),1,30000);
    document.newDocument();
    QVERIFY(editor.project()!=saved);
    document.openFile(QUrl::fromLocalFile(projectPath));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project()==saved,30000);
    QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(),30000);
    QVERIFY2(document.error().isEmpty(),qPrintable(document.error()));
    QVERIFY(!document.dirty());
    QVERIFY2(editor.setClipColorEffects(bClip,.5,1.,0.),qPrintable(editor.effectsEditError()));
    const auto changed=editor.project(); QVERIFY(changed!=saved);
    QVERIFY(editor.undo()); QVERIFY(editor.project()==saved);
    QVERIFY(editor.redo()); QVERIFY(editor.project()==changed);
    QVERIFY(editor.undo()); QVERIFY(editor.project()==saved);

    ProjectEvaluator evaluator(editor.project());
    media::VideoReader inputA,inputB;
    QVERIFY(bool(inputA.open(std::filesystem::path(fixture("A.mp4").toStdWString()))));
    QVERIFY(bool(inputB.open(std::filesystem::path(fixture("B.mp4").toStdWString()))));
    for (int n : {29,30,59,60,89,90}) {
        const auto plan=evaluator.evaluateFrame(n); QVERIFY(plan && plan->video);
        QCOMPARE(plan->captions.size(),std::size_t(n>=30 && n<90 ? 1 : 0));
        auto& reader=n<60 ? inputA : inputB;
        const auto frame=media::readPlannedVideoFrame(reader,plan->video->clip); QVERIFY(frame.frame);
        const auto cpu=render::renderCpuFrame(*plan,*frame.frame,true);
        QVERIFY(editor.requestPreview((qint64(n)*1000000+29)/30));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.frameRevision()==editor.documentRevision() && editor.frameGeneration()==editor.requestGeneration(),30000);
        QImage expected(cpu.pixels.data(),cpu.width,cpu.height,cpu.stride,QImage::Format_ARGB32);
        QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32),expected);
        const QColor c=expected.pixelColor(20,20);
        if(n<60) QVERIFY(c.red()>c.green()+80 && c.red()>c.blue()+80);
        else QVERIFY(std::abs(c.red()-c.green())<=1 && std::abs(c.blue()-c.green())<=1);
        qInfo()<<"Podgląd i CPU klatka"<<n+1<<c<<"napis"<<plan->captions.size();
    }
    for (bool burn : {true,false}) {
        RenderSettings settings; settings.mode=RenderMode::FullCpu;
        settings.encoder.preference=EncoderPreference::Cpu;
        settings.captions=burn ? CaptionMode::BurnIn : CaptionMode::SeparateSrt;
        const QString path=QDir(dir).filePath(burn ? "burn.mp4" : "sidecar.mp4");
        const auto result=RenderJob(editor.project(),settings).run(std::filesystem::path(path.toStdWString()),[&](const auto& file,const auto& r){return verifyOutput(file,saved.profile,r);});
        QCOMPARE(result.videoFrames,std::int64_t(360));
        QCOMPARE(result.audioSamples,std::int64_t(576000));
        QVERIFY(result.videoEncoderCalls>0);
        const QString verification=story::verifyFilm(path,burn);
        QVERIFY2(verification.isEmpty(),qPrintable(verification));
        media::VideoReader decoded; QVERIFY(bool(decoded.open(std::filesystem::path(path.toStdWString()))));
        for(int n : {29,30,59,60,89,90}) {
            const auto plan=evaluator.evaluateFrame(n); QVERIFY(plan && plan->video);
            auto& source=n<60 ? inputA : inputB;
            const auto src=media::readPlannedVideoFrame(source,plan->video->clip); QVERIFY(src.frame);
            const auto out=decoded.seekByIndex(n); QVERIFY(out.frame);
            const auto cpu=render::renderCpuFrame(*plan,*src.frame,burn);
            const auto actual=render::renderCpuFrame(*out.frame,640,360);
            // Średni błąd obejmuje także napis, ale toleruje stratną kompresję H.264.
            qint64 sum=0; for(std::size_t i=0;i<cpu.pixels.size();i+=4) for(int c=0;c<3;++c) sum+=std::abs(int(cpu.pixels[i+c])-int(actual.pixels[i+c]));
            const double mean=double(sum)/(640*360*3); QVERIFY2(mean<8.,qPrintable(QStringLiteral("Klatka %1, średni błąd %2").arg(n+1).arg(mean)));
            qInfo()<<"CPU/eksport"<<burn<<"klatka"<<n+1<<"średni błąd RGB"<<mean;
        }
    }
}
QTEST_MAIN(StoryTest)
#include "tst_story.moc"
