#include "core/Append.h"
#include "core/Evaluate.h"
#include "core/Split.h"
#include "export/VideoEncoder.h"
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

#include <cmath>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <vector>
#include <windows.h>

using namespace montaz;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const QString& message)
{
    if (!ok) throw std::runtime_error(message.toUtf8().constData());
}
fs::path path(const QString& value) { return fs::path(value.toStdWString()); }
QString text(const fs::path& value) { return QString::fromStdWString(value.wstring()); }
QString fixture(const char* name) { return QDir(QString::fromUtf8(FIXTURES_PATH)).filePath(QString::fromLatin1(name)); }

QString run(const QString& program, const QStringList& arguments, const QString& log)
{
    QProcess process;
    process.start(program, arguments);
    require(process.waitForStarted(30000), QStringLiteral("Nie uruchomiono: ") + program);
    if (!process.waitForFinished(300000)) {
        process.kill();
        process.waitForFinished();
        throw std::runtime_error("Przekroczono czas procesu FFmpeg");
    }
    const QByteArray output = process.readAllStandardOutput();
    const QByteArray error = process.readAllStandardError();
    QFile file(log);
    require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Nie można zapisać logu: ") + log);
    file.write("stdout:\n"); file.write(output); file.write("\nstderr:\n"); file.write(error);
    file.write("\nexit: "); file.write(QByteArray::number(process.exitCode())); file.write("\n");
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            QStringLiteral("Błąd procesu: ") + program + QStringLiteral(" ") + QString::fromUtf8(error));
    return QString::fromUtf8(output);
}

core::Source source(const QString& name)
{
    const auto result = media::probe(path(name));
    require(bool(result), QString::fromStdString(result.error));
    return result.source;
}
core::Project append(core::Project project, const core::Source& item)
{
    project.sources.push_back(item);
    const auto result = core::appendSource(project, item.id);
    require(result.ok(), QString::fromStdString(result.error));
    project = *result.project;
    project.profile.width = 640; project.profile.height = 360;
    return project;
}
core::FrameRange range(const QString& filename, int first, int last)
{
    media::VideoReader reader;
    require(bool(reader.open(path(filename))), QStringLiteral("Nie można otworzyć źródła zakresu"));
    const auto a = reader.seekByIndex(static_cast<std::uint64_t>(first));
    const auto b = reader.seekByIndex(static_cast<std::uint64_t>(last));
    const auto end = reader.boundaryAfter(static_cast<std::uint64_t>(last));
    require(a.frame && b.frame && end.boundary && a.frame->presentationUs && b.frame->presentationUs,
            QStringLiteral("Brak granic zakresu"));
    const auto point = [](const media::VideoFrame& f) {
        return core::SourceFramePoint{f.presentationIndex, f.pts, f.presentationPts, *f.presentationUs};
    };
    return {a.frame->streamIndex, a.frame->timeBase.num, a.frame->timeBase.den,
            point(*a.frame), point(*b.frame), {end.boundary->pts, end.boundary->timeUs}};
}
int number(const render::CpuFrame& frame)
{
    int result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int sum = 0;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            const auto offset = static_cast<std::size_t>((320 + dy) * frame.stride + (36 + bit * 48 + dx) * 4);
            sum += (frame.pixels[offset] + frame.pixels[offset + 1] + frame.pixels[offset + 2]) / 3;
        }
        const int mean = sum / 9;
        if (mean > 180) result |= 1 << bit;
        else require(mean < 70, QStringLiteral("Niejednoznaczny bit numeru obrazu"));
    }
    return result;
}
void colour(const render::CpuFrame& frame, int kind)
{
    const auto offset = static_cast<std::size_t>(180 * frame.stride + 320 * 4);
    const int b = frame.pixels[offset], g = frame.pixels[offset + 1], r = frame.pixels[offset + 2];
    if (kind == 0) require(r < 35 && g < 35 && b < 35, QStringLiteral("Klatka luki nie jest czarna"));
    if (kind == 1) require(r > 160 && g < 90 && b < 90, QStringLiteral("Klatka nie jest czerwona"));
    if (kind == 2) require(b > 160 && g < 90 && r < 90, QStringLiteral("Klatka nie jest niebieska"));
}

void inspect(const fs::path& filename, int count, int fpsNum, int fpsDen,
             const std::vector<int>& colours, const std::vector<int>& numbers, bool saveEvidence = false)
{
    const auto probe = media::probe(filename);
    require(bool(probe), QString::fromStdString(probe.error));
    int video = 0, audio = 0;
    for (const auto& stream : probe.source.streams) {
        if (stream.kind == core::StreamKind::Video) { ++video; require(stream.width == 640 && stream.height == 360, QStringLiteral("Zły rozmiar")); }
        if (stream.kind == core::StreamKind::Audio) ++audio;
    }
    require(video == 1 && audio == 0, QStringLiteral("Zły zestaw strumieni"));
    media::VideoReader reader;
    const auto opened = reader.open(filename);
    require(bool(opened), QString::fromStdString(opened.error));
    int index = 0;
    QByteArray evidence("index,pts,time_base_num,time_base_den,seconds,expected_seconds,number,b,g,r\n");
    for (;;) {
        const auto result = reader.next();
        if (result.status == media::VideoReadStatus::EndOfStream) break;
        require(result.status == media::VideoReadStatus::Frame && result.frame, QString::fromStdString(result.error));
        require(index < count, QStringLiteral("Nadmiar klatek po flush"));
        const auto& frame = *result.frame;
        require(frame.presentationPts.has_value(), QStringLiteral("Brak prezentacyjnego PTS"));
        const double actual = double(*frame.presentationPts) * frame.timeBase.num / frame.timeBase.den;
        const double expected = double(index) * fpsDen / fpsNum;
        require(std::abs(actual - expected) <= double(frame.timeBase.num) / frame.timeBase.den + 1e-8,
                QStringLiteral("Błędny PTS klatki %1: %2 zamiast %3").arg(index).arg(actual,0,'f',9).arg(expected,0,'f',9));
        const auto image = render::renderCpuFrame(frame, 640, 360);
        if (!colours.empty()) colour(image, colours.at(static_cast<std::size_t>(index)));
        if (!numbers.empty()) {
            const int expectedNumber = numbers.at(static_cast<std::size_t>(index));
            if (expectedNumber == 0) colour(image, 0);
            require(number(image) == expectedNumber,
                QStringLiteral("Zły numer obrazu %1: %2 zamiast %3").arg(index).arg(number(image)).arg(expectedNumber));
        }
        const auto pixel = static_cast<std::size_t>(180 * image.stride + 320 * 4);
        evidence += QByteArray::number(index) + ',' + QByteArray::number(*frame.presentationPts) + ','
            + QByteArray::number(frame.timeBase.num) + ',' + QByteArray::number(frame.timeBase.den) + ','
            + QByteArray::number(actual, 'f', 9) + ',' + QByteArray::number(expected, 'f', 9) + ','
            + (numbers.empty() ? QByteArray() : QByteArray::number(number(image))) + ','
            + QByteArray::number(image.pixels[pixel]) + ',' + QByteArray::number(image.pixels[pixel + 1]) + ','
            + QByteArray::number(image.pixels[pixel + 2]) + '\n';
        ++index;
    }
    require(index == count, QStringLiteral("Liczba odkodowanych klatek %1 zamiast %2").arg(index).arg(count));
    if (saveEvidence) {
        QFile file(text(filename) + QStringLiteral(".frames.csv"));
        require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Nie można zapisać dowodów klatek"));
        require(file.write(evidence) == evidence.size(), QStringLiteral("Niepełny zapis dowodów klatek"));
    }
}

void independent(const QString& filename, const QString& dir, const QString& label, int count, int num, int den)
{
    const auto json = run(QString::fromUtf8(FFPROBE_PATH),
        {"-v", "error", "-count_frames", "-show_streams", "-show_format", "-of", "json", filename}, dir + "/" + label + "-ffprobe.txt");
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json.toUtf8(), &error);
    require(error.error == QJsonParseError::NoError && document.isObject(), QStringLiteral("Błędny JSON ffprobe"));
    const auto object = document.object();
    const auto streams = object.value("streams").toArray();
    require(streams.size() == 1, QStringLiteral("ffprobe: zła liczba strumieni"));
    const auto s = streams.at(0).toObject();
    require(s.value("codec_name").toString() == "h264" && s.value("pix_fmt").toString() == "yuv420p"
        && s.value("width").toInt() == 640 && s.value("height").toInt() == 360
        && s.value("nb_read_frames").toString().toInt() == count,
        QStringLiteral("ffprobe: niezgodny kodek, format, rozmiar lub liczba klatek"));
    require(s.value("color_primaries").toString() == "bt709"
        && s.value("color_transfer").toString() == "bt709"
        && s.value("color_space").toString() == "bt709"
        && s.value("color_range").toString() == "tv",
        QStringLiteral("ffprobe: niepoprawne SDR Rec.709: %1/%2/%3/%4")
            .arg(s.value("color_primaries").toString(), s.value("color_transfer").toString(),
                 s.value("color_space").toString(), s.value("color_range").toString()));
    const auto rate = s.value("avg_frame_rate").toString().split('/');
    require(rate.size() == 2 && rate[0].toLongLong() * den == qint64(num) * rate[1].toLongLong(), QStringLiteral("ffprobe: niezgodny FPS"));
    const double duration = s.value("duration").toString().toDouble();
    require(std::abs(duration - double(count) * den / num) < 0.002, QStringLiteral("ffprobe: zła długość %1").arg(duration));
    run(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-xerror", "-i", filename, "-map", "0:v:0", "-f", "null", "-"}, dir + "/" + label + "-ffmpeg.txt");
}

void exportAndCheck(const core::Project& project, const QString& dir, const QString& label, int count,
                    const std::vector<int>& colours = {}, const std::vector<int>& numbers = {})
{
    const QString target = dir + "/" + label + ".mp4";
    bool verified = false;
    const auto n = exporting::exportVideoOnly(project, path(target), [&](const fs::path& partial) {
        inspect(partial, count, int(project.profile.fpsNum), int(project.profile.fpsDen), colours, numbers);
        verified = true;
        return true;
    });
    require(verified && n == count && QFileInfo::exists(target), QStringLiteral("Brak weryfikacji, commit albo zła liczba klatek"));
    inspect(path(target), count, int(project.profile.fpsNum), int(project.profile.fpsDen), colours, numbers, true);
    independent(target, dir, label, count, int(project.profile.fpsNum), int(project.profile.fpsDen));
    qInfo().noquote() << "Wynik:" << target << "klatki:" << n << "fps:" << project.profile.fpsNum << "/" << project.profile.fpsDen;
}
}

class EncodeVideoTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance();
    void reimportWholeShortClip();
    void reimportSingleAndFractional();
};

void EncodeVideoTest::acceptance() try
{
    const QString dir = QDir(QString::fromUtf8(ENCODE_VIDEO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    qInfo().noquote() << "Dowody:" << dir;
    core::Project ab;
    ab = append(ab, source(fixture("A.mp4")));
    ab = append(ab, source(fixture("B.mp4")));
    QCOMPARE(ab.profile.fpsNum, std::int64_t(30));
    std::vector<int> colours(300, 1);
    std::fill(colours.begin() + 150, colours.end(), 2);
    exportAndCheck(ab, dir, "ab-30", 300, colours);
    ab.profile.fpsNum = 30000; ab.profile.fpsDen = 1001;
    const int fractionalCount = 300;
    std::vector<int> fractional(fractionalCount);
    for (int i = 0; i < fractionalCount; ++i) fractional[static_cast<std::size_t>(i)] = i < 150 ? 1 : 2;
    exportAndCheck(ab, dir, "ab-30000-1001", fractionalCount, fractional);

    auto gap = ab;
    gap.profile.fpsNum = 30; gap.profile.fpsDen = 1;
    for (auto& clip : gap.clips) if (clip.startUs >= 5000000) clip.startUs += 1000000;
    std::vector<int> gapColours(330, 1);
    std::fill(gapColours.begin() + 150, gapColours.begin() + 180, 0);
    std::fill(gapColours.begin() + 180, gapColours.end(), 2);
    exportAndCheck(gap, dir, "gap", 330, gapColours);

    const auto numbered = source(fixture("t17-numbered-30.mp4"));
    core::Project singleFrame;
    for (const auto& limits : std::vector<std::pair<int,int>>{{30,89},{30,30},{148,149}}) {
        core::Project p; p.sources.push_back(numbered);
        const auto added = core::appendFrameRange(p, numbered.id, range(fixture("t17-numbered-30.mp4"), limits.first, limits.second));
        QVERIFY2(added.ok(), added.error.c_str()); p = *added.project;
        p.profile.width = 640; p.profile.height = 360;
        if (limits.first == 30 && limits.second == 30) singleFrame = p;
        std::vector<int> expected;
        for (int i = limits.first; i <= limits.second; ++i) expected.push_back(i + 1);
        exportAndCheck(p, dir, QStringLiteral("range-%1-%2").arg(limits.first + 1).arg(limits.second + 1), int(expected.size()), {}, expected);
    }

    // Odrębny plik z przesuniętym PTS; źródłowy wzorzec pozostaje nietknięty.
    const QString shifted = dir + "/vfr-shifted.mp4";
    run(QString::fromUtf8(FFMPEG_PATH), {"-v", "error", "-nostdin", "-n", "-copyts", "-itsoffset", "2",
        "-i", fixture("t17-numbered-vfr.mp4"), "-map", "0:v:0", "-c", "copy", "-avoid_negative_ts", "disabled", shifted},
        dir + "/vfr-generate.txt");
    media::VideoReader reference;
    const auto opened = reference.open(path(shifted));
    QVERIFY2(bool(opened), opened.error.c_str());
    const auto first = reference.next();
    QVERIFY(first.frame && first.frame->presentationPts && *first.frame->presentationPts != 0);
    const auto probeJson = run(QString::fromUtf8(FFPROBE_PATH),
        {"-v", "error", "-select_streams", "v:0", "-show_frames", "-show_streams", "-of", "json", shifted},
        dir + "/vfr-input-ffprobe.txt");
    QJsonParseError probeError;
    const auto inputDoc = QJsonDocument::fromJson(probeJson.toUtf8(), &probeError);
    QVERIFY(probeError.error == QJsonParseError::NoError && inputDoc.isObject());
    const auto probeFrames = inputDoc.object().value("frames").toArray();
    const auto probeStreams = inputDoc.object().value("streams").toArray();
    QCOMPARE(probeFrames.size(), 150);
    QCOMPARE(probeStreams.size(), 1);
    const auto tb = probeStreams[0].toObject().value("time_base").toString().split('/');
    QVERIFY(tb.size() == 2);
    const qint64 firstPts = probeFrames.first().toObject().value("pts").toVariant().toLongLong();
    const qint64 lastPts = probeFrames.last().toObject().value("pts").toVariant().toLongLong();
    const qint64 lastDuration = probeFrames.last().toObject().value("duration").toVariant().toLongLong();
    QVERIFY(lastDuration > 0 && lastPts > firstPts && tb[0].toLongLong() > 0 && tb[1].toLongLong() > 0);
    const qint64 imageEndUs = (lastPts + lastDuration - firstPts) * tb[0].toLongLong() * 1000000 / tb[1].toLongLong();
    qInfo() << "Niezalezna granica VFR z ffprobe, first/last/duration:" << firstPts << lastPts << lastDuration
            << "timeBase:" << tb << "endUs floor:" << imageEndUs;
    const auto vfrSource = source(shifted);
    qInfo() << "VFR Probe origin:" << vfrSource.ptsOriginUs << "duration:" << vfrSource.durationUs
            << "container start:" << vfrSource.containerStartUs.value_or(-1)
            << "container duration:" << vfrSource.containerDurationUs.value_or(-1);
    for (const auto& stream : vfrSource.streams)
        qInfo() << "VFR stream" << stream.index << "start:" << stream.startUs.value_or(-1)
                << "duration:" << stream.durationUs.value_or(-1) << "startPts:" << stream.startPts.value_or(-1)
                << "timeBase:" << stream.timeBaseNum << "/" << stream.timeBaseDen;
    const auto checkVfr = [&](core::Project vfr, const QString& label, bool allowTailBlack) {
    vfr.profile.width = 640; vfr.profile.height = 360; vfr.profile.fpsNum = 30; vfr.profile.fpsDen = 1;
    const auto clipId = vfr.clips.front().id;
    const auto split = core::splitClip(vfr, clipId, 1000000);
    require(split.ok() && split.project.has_value(), QString::fromStdString(split.error));
    vfr = *split.project;
    const auto added = core::appendFrameRange(vfr, vfrSource.id, range(shifted, 30, 89));
    require(added.ok(), QString::fromStdString(added.error));
    vfr = *added.project;
    const auto end = core::projectEndTime(vfr);
    core::ProjectEvaluator evaluator(vfr);
    std::vector<int> expectedVfr;
    QByteArray evidence("index,timeline_us,source_us,source_pts,source_index,number,clip_id\n");
    for (std::int64_t i = 0;; ++i) {
        const auto timeline = core::frameStartUs(i, core::Rate(30, 1));
        const auto denominator = static_cast<std::int64_t>(end.fraction.denominator());
        const auto exactEnd = end.wholeUs * denominator + end.fraction.numerator();
        if (i * 1000000 * denominator >= exactEnd * 30) break;
        const auto plan = evaluator.evaluate(timeline);
        require(plan && plan->video, QStringLiteral("Brak planu VFR"));
        const auto& clip = plan->video->clip;
        const auto frame = clip.frameRange
            ? reference.seekInRangeOnTimeline(*clip.frameRange, clip.frameRangeOffsetUs, clip.startFraction)
            : reference.seek(clip.sourceUs);
        if (frame.status != media::VideoReadStatus::Frame || !frame.frame || !frame.frame->presentationPts) {
            qInfo() << (frame.status == media::VideoReadStatus::EndOfStream && clip.sourceUs >= imageEndUs ? "Granica VFR index:" : "Pierwsza anomalia VFR index:") << i << "timeline:" << timeline
                    << "source:" << clip.sourceUs << "clip start/end:" << clip.startUs << clip.endUs
                    << "clip in/out:" << clip.inUs << clip.outUs << "offset:" << clip.frameRangeOffsetUs
                    << "rodzaj:" << (clip.frameRange ? "seekInRangeOnTimeline" : "seek")
                    << "status:" << static_cast<int>(frame.status) << "error:" << QString::fromStdString(frame.error);
            if (clip.frameRange) qInfo() << "range in/out/end PTS:"
                << clip.frameRange->in.presentationPts.value_or(-1)
                << clip.frameRange->out.presentationPts.value_or(-1) << clip.frameRange->end.pts;
        }
        if (allowTailBlack && !clip.frameRange && clip.sourceUs >= imageEndUs
            && clip.sourceUs < vfrSource.durationUs && frame.status == media::VideoReadStatus::EndOfStream) {
            expectedVfr.push_back(0);
            evidence += QByteArray::number(i) + ',' + QByteArray::number(timeline) + ','
                + QByteArray::number(clip.sourceUs) + ",,,0," + QByteArray::fromStdString(clip.clipId) + '\n';
            continue;
        }
        require(frame.status == media::VideoReadStatus::Frame && frame.frame && frame.frame->presentationPts,
                QStringLiteral("Blad odczytu VFR poza potwierdzona luka: ") + QString::fromStdString(frame.error));
        const int value = number(render::renderCpuFrame(*frame.frame, 640, 360));
        expectedVfr.push_back(value);
        evidence += QByteArray::number(i) + ',' + QByteArray::number(timeline) + ','
            + QByteArray::number(clip.sourceUs) + ',' + QByteArray::number(*frame.frame->presentationPts) + ','
            + QByteArray::number(frame.frame->presentationIndex) + ',' + QByteArray::number(value) + ','
            + QByteArray::fromStdString(clip.clipId) + '\n';
    }
    const auto blackCount = std::count(expectedVfr.begin(), expectedVfr.end(), 0);
    require(allowTailBlack ? (expectedVfr.size() == 263 && blackCount == 1 && expectedVfr[187] == 0 && expectedVfr[188] == 31)
                           : (expectedVfr.size() == 262 && blackCount == 0),
            QStringLiteral("Niepoprawna liczba, czern lub poczatek ponownego zakresu VFR"));
    qInfo() << label << "klatki:" << expectedVfr.size() << "czarne po obrazie:" << blackCount;
    QFile evidenceFile(dir + "/" + label + "-expected.csv");
    require(evidenceFile.open(QIODevice::WriteOnly | QIODevice::NewOnly), QStringLiteral("Nie mozna zapisac CSV VFR"));
    require(evidenceFile.write(evidence) == qint64(evidence.size()), QStringLiteral("Niepelny CSV VFR"));
    evidenceFile.close();
    exportAndCheck(vfr, dir, label, int(expectedVfr.size()), {}, expectedVfr);
    };
    checkVfr(append(core::Project{}, vfrSource), "vfr-split-and-range", true);
    core::Project vfrFullRange; vfrFullRange.sources.push_back(vfrSource);
    const auto fullRange = core::appendFrameRange(vfrFullRange, vfrSource.id, range(shifted, 0, 149));
    QVERIFY2(fullRange.ok(), fullRange.error.c_str());
    checkVfr(*fullRange.project, "vfr-full-range-split-and-range", false);

    const auto assertFailure = [&](const core::Project& project, const QString& name,
                                   exporting::OutputOptions options, unsigned long expectedCode) {
        bool called = false, failed = false;
        const QString target = dir + "/" + name + ".mp4";
        try {
            static_cast<void>(exporting::exportVideoOnly(project, path(target), [&](const fs::path&) { called = true; return true; }, {}, options));
        } catch (const exporting::OutputError& e) {
            failed = e.windowsCode() == expectedCode;
            qInfo() << name << "OutputError Windows:" << e.windowsCode() << e.what();
        }
        require(failed && !called && !QFileInfo::exists(target), name + QStringLiteral(": brak oczekiwanego błędu, wywołano verify lub istnieje cel"));
        require(QDir(dir).entryList({"*.partial.mp4"}, QDir::Files | QDir::Hidden).isEmpty(), name + QStringLiteral(": pozostał partial"));
    };
    exporting::OutputOptions early; early.failAfterBytes = 100;
    assertFailure(ab, "io-error", early, ERROR_DISK_FULL);
    const qint64 oneFrameBytes = QFileInfo(dir + "/range-31-31.mp4").size();
    QVERIFY(oneFrameBytes > 101);
    exporting::OutputOptions late; late.failAfterBytes = static_cast<std::uint64_t>(oneFrameBytes - 1);
    qInfo() << "Rozmiar wzorca 31-31:" << oneFrameBytes << "limit poznej awarii:" << *late.failAfterBytes;
    assertFailure(singleFrame, "io-late-error", late, ERROR_DISK_FULL);
    exporting::OutputOptions flush; flush.failFlush = true;
    assertFailure(singleFrame, "io-flush-error", flush, ERROR_WRITE_FAULT);
} catch (const std::exception& e) { QFAIL(e.what()); }

void EncodeVideoTest::reimportWholeShortClip() try
{
    const QString dir = QDir(QString::fromUtf8(ENCODE_VIDEO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    qInfo().noquote() << "Dowody ponownego importu:" << dir;
    const auto original = source(fixture("t17-numbered-30.mp4"));
    core::Project p; p.sources.push_back(original);
    const auto selected = core::appendFrameRange(p, original.id, range(fixture("t17-numbered-30.mp4"), 148, 149));
    QVERIFY2(selected.ok(), selected.error.c_str());
    p = *selected.project; p.profile.width = 640; p.profile.height = 360;
    exportAndCheck(p, dir, "range-149-150", 2, {}, {149, 150});
    const auto file = dir + "/range-149-150.mp4";
    const auto metadata = source(file);
    const auto json = run(QString::fromUtf8(FFPROBE_PATH),
        {"-v", "error", "-count_frames", "-show_streams", "-show_format", "-of", "json", file}, dir + "/reimport-ffprobe.txt");
    const auto stream = QJsonDocument::fromJson(json.toUtf8()).object().value("streams").toArray().at(0).toObject();
    auto one = append(core::Project{}, metadata);
    auto three = one;
    for (int i = 0; i < 2; ++i) {
        const auto next = core::appendSource(three, metadata.id);
        require(next.ok(), QString::fromStdString(next.error));
        three = *next.project;
    }
    exporting::ProjectVideoRenderer oneRenderer(one), threeRenderer(three);
    const auto threeEnd = core::projectEndTime(three);
    qInfo() << "Reimport durationUs:" << metadata.durationUs << "stream duration_ts:" << stream.value("duration_ts").toVariant()
            << "time_base:" << stream.value("time_base").toString() << "poczatkowy okres: 2/30 s"
            << "frameCount 1x:" << oneRenderer.frameCount() << "3x:" << threeRenderer.frameCount();
    qInfo() << "Koniec 3x us:" << threeEnd.wholeUs << "reszta:" << threeEnd.fraction.numerator() << "/" << threeEnd.fraction.denominator();
    const auto observe = [&](const core::Project& project, const QString& name, std::int64_t count) {
        const QString target = dir + "/" + name + ".mp4";
        const auto written = exporting::exportVideoOnly(project, path(target), [&](const fs::path& partial) {
            inspect(partial, static_cast<int>(count), 30, 1, {}, {}); return true;
        });
        independent(target, dir, name, static_cast<int>(written), 30, 1);
        qInfo() << name << "rzeczywisty exportVideoOnly:" << written;
        return written;
    };
    const auto oneWritten = observe(one, "whole-observed-once", oneRenderer.frameCount());
    const auto threeWritten = observe(three, "whole-observed-three", threeRenderer.frameCount());
    QCOMPARE(threeEnd.wholeUs, std::int64_t(200000));
    QCOMPARE(threeEnd.fraction.numerator(), std::uint32_t(0));
    QCOMPARE(oneRenderer.frameCount(), std::int64_t(2));
    QCOMPARE(threeRenderer.frameCount(), std::int64_t(6));
    QCOMPARE(oneWritten, std::int64_t(2));
    QCOMPARE(threeWritten, std::int64_t(6));
    exportAndCheck(one, dir, "whole-once", 2, {}, {149,150});
    exportAndCheck(three, dir, "whole-three", 6, {}, {149,150,149,150,149,150});
} catch (const std::exception& e) { QFAIL(e.what()); }

void EncodeVideoTest::reimportSingleAndFractional() try
{
    const QString dir = QDir(QString::fromUtf8(ENCODE_VIDEO_OUTPUT_PATH)).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(QDir().mkpath(dir));
    qInfo().noquote() << "Dowody jednoobrazowego i ulamkowego reimportu:" << dir;
    const auto original = source(fixture("t17-numbered-30.mp4"));
    const auto makeSelected = [&](int first, int last, int fpsNum, int fpsDen) {
        core::Project p; p.sources.push_back(original);
        const auto result = core::appendFrameRange(p, original.id, range(fixture("t17-numbered-30.mp4"), first, last));
        require(result.ok(), QString::fromStdString(result.error));
        p = *result.project; p.profile.width = 640; p.profile.height = 360;
        p.profile.fpsNum = fpsNum; p.profile.fpsDen = fpsDen;
        return p;
    };
    exportAndCheck(makeSelected(30, 30, 30, 1), dir, "single-31", 1, {}, {31});
    exportAndCheck(makeSelected(148, 149, 30000, 1001), dir, "fractional-149-150", 2, {}, {149,150});
    const auto threeTimes = [&](const QString& name, const QString& label, std::int64_t expectedEnd,
                                int expectedFrames, const std::vector<int>& numbers) {
        const auto media = source(dir + "/" + name + ".mp4");
        auto project = append(core::Project{}, media);
        for (int i = 0; i < 2; ++i) {
            const auto next = core::appendSource(project, media.id);
            require(next.ok(), QString::fromStdString(next.error));
            project = *next.project;
        }
        const auto end = core::projectEndTime(project);
        exporting::ProjectVideoRenderer renderer(project);
        qInfo() << label << "durationUs:" << media.durationUs << "koniec:" << end.wholeUs
                << "reszta:" << end.fraction.numerator() << "/" << end.fraction.denominator()
                << "frameCount:" << renderer.frameCount() << "fps:" << project.profile.fpsNum << "/" << project.profile.fpsDen;
        require(end.wholeUs == expectedEnd && end.fraction.numerator() == 0,
                QStringLiteral("Bledny dokladny koniec 3x: ") + label);
        require(renderer.frameCount() == expectedFrames, QStringLiteral("Bledna liczba klatek 3x: ") + label);
        exportAndCheck(project, dir, label, expectedFrames, {}, numbers);
    };
    threeTimes("single-31", "single-31-three", 100000, 3, {31,31,31});
    threeTimes("fractional-149-150", "fractional-three", 200200, 6, {149,150,149,150,149,150});
} catch (const std::exception& e) { QFAIL(e.what()); }

QTEST_GUILESS_MAIN(EncodeVideoTest)
#include "tst_encode_video.moc"
