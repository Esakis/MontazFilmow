#pragma once

#include "ExportTestSupport.h"

#include <QDebug>
#include <QRegularExpression>
#include <QStringDecoder>

namespace story {
namespace detail {
inline QByteArray run(const QString& program, const QStringList& arguments)
{
    QProcess process;
    process.start(program, arguments);
    need(process.waitForStarted(30000), QStringLiteral("Nie uruchomiono %1: %2").arg(program, process.errorString()));
    if (!process.waitForFinished(300000)) {
        process.kill();
        process.waitForFinished(5000);
        need(false, QStringLiteral("Przekroczono czas procesu %1").arg(program));
    }
    const auto out = process.readAllStandardOutput();
    const auto err = process.readAllStandardError();
    need(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
         QStringLiteral("Błąd %1: %2").arg(program, QString::fromUtf8(err)));
    return out;
}

inline void checkSrt(const QString& movie)
{
    const QFileInfo info(movie);
    QFile file(info.dir().filePath(info.completeBaseName() + QStringLiteral(".srt")));
    need(file.open(QIODevice::ReadOnly), QStringLiteral("Nie można otworzyć sąsiedniego SRT"));
    const auto bytes = file.readAll();
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString text = decoder.decode(bytes);
    need(!decoder.hasError(), QStringLiteral("SRT nie jest poprawnym UTF-8"));
    if (text.startsWith(QChar(0xfeff))) text.remove(0, 1);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QRegularExpression expected(QStringLiteral(
        "\\A1\\n00:00:01,000 --> 00:00:03,000\\nZażółć gęślą jaźń\\n*\\z"));
    need(expected.match(text).hasMatch(), QStringLiteral("Niepoprawna treść lub granice SRT: %1").arg(text));
    qInfo() << "T53 SRT: 1,000–3,000 s, Zażółć gęślą jaźń";
}

inline void checkProbe(const QString& movie)
{
    const auto json = run(QString::fromUtf8(FFPROBE_PATH),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-count_frames"),
         QStringLiteral("-show_streams"), QStringLiteral("-of"), QStringLiteral("json"), movie});
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(json, &error);
    need(error.error == QJsonParseError::NoError && doc.isObject(), QStringLiteral("Błędny JSON ffprobe"));
    int video = 0, audio = 0;
    for (const auto value : doc.object().value(QStringLiteral("streams")).toArray()) {
        const auto s = value.toObject();
        const auto type = s.value(QStringLiteral("codec_type")).toString();
        if (type != QStringLiteral("video") && type != QStringLiteral("audio")) continue;
        bool durationOk = false, startOk = false;
        const double duration = s.value(QStringLiteral("duration")).toString().toDouble(&durationOk);
        const double start = s.value(QStringLiteral("start_time")).toString().toDouble(&startOk);
        need(durationOk && startOk && std::abs(duration - 12.0) <= 1.0 / 30.0 + 1e-6
                 && std::abs(start) <= 1.0 / 30.0 + 1e-6,
             QStringLiteral("Niepoprawny czas strumienia %1: start=%2 czas=%3").arg(type).arg(start).arg(duration));
        if (type == QStringLiteral("video")) {
            ++video;
            need(s.value(QStringLiteral("codec_name")).toString() == QStringLiteral("h264")
                     && s.value(QStringLiteral("width")).toInt() == 640 && s.value(QStringLiteral("height")).toInt() == 360
                     && s.value(QStringLiteral("avg_frame_rate")).toString() == QStringLiteral("30/1")
                     && s.value(QStringLiteral("nb_read_frames")).toString().toInt() == 360,
                 QStringLiteral("Niezgodny strumień H.264, rozmiar, fps lub liczba klatek"));
        } else {
            ++audio;
            need(s.value(QStringLiteral("codec_name")).toString() == QStringLiteral("aac")
                     && s.value(QStringLiteral("sample_rate")).toString().toInt() == 48000
                     && s.value(QStringLiteral("channels")).toInt() == 2,
                 QStringLiteral("Niezgodny strumień AAC stereo 48 kHz"));
        }
        qInfo() << "T53 strumień" << type << "start" << start << "czas" << duration;
    }
    need(video == 1 && audio == 1, QStringLiteral("Oczekiwano dokładnie jednego strumienia obrazu i audio"));
}

inline void checkVideo(const QString& movie, bool burn)
{
    montaz::media::VideoReader reader;
    const auto opened = reader.open(path(movie));
    need(bool(opened), QString::fromStdString(opened.error));
    int count = 0, minText = std::numeric_limits<int>::max(), maxNoText = 0;
    for (;;) {
        const auto result = reader.next();
        if (result.status == montaz::media::VideoReadStatus::EndOfStream) break;
        need(result.status == montaz::media::VideoReadStatus::Frame && result.frame && result.frame->presentationPts,
             QStringLiteral("Błąd dekodowania klatki %1: %2").arg(count + 1).arg(QString::fromStdString(result.error)));
        need(count < 360, QStringLiteral("Nadmiar klatek"));
        const auto& frame = *result.frame;
        const double pts = double(*frame.presentationPts) * frame.timeBase.num / frame.timeBase.den;
        need(std::abs(pts - count / 30.0) <= double(frame.timeBase.num) / frame.timeBase.den + 1e-8,
             QStringLiteral("Błędny PTS klatki %1: %2").arg(count + 1).arg(pts));
        const auto image = montaz::render::renderCpuFrame(frame, 640, 360);
        need(image.width == 640 && image.height == 360 && image.stride >= 640 * 4
                 && image.pixels.size() >= static_cast<std::size_t>(image.stride * image.height),
             QStringLiteral("Błędny obraz po dekodowaniu"));
        const auto pixel = [&](int x, int y, int c) { return int(image.pixels[std::size_t(y * image.stride + x * 4 + c)]); };
        const int b = pixel(320, 100, 0), g = pixel(320, 100, 1), r = pixel(320, 100, 2);
        if (count < 60) need(r > 160 && g < 90 && b < 90, QStringLiteral("Klatka %1 nie jest czerwona: %2,%3,%4").arg(count + 1).arg(r).arg(g).arg(b));
        else need(std::min({r,g,b}) > 10 && std::max({r,g,b}) - std::min({r,g,b}) <= 5, QStringLiteral("Klatka %1 nie jest szara: %2,%3,%4").arg(count + 1).arg(r).arg(g).arg(b));
        // Jednolite syntetyczne tła A/B: anomalie względem tła wykrywają również obrys.
        int changed = 0;
        for (int y = 0; y < 360; ++y) for (int x = 0; x < 640; ++x) {
            const int d = std::abs(pixel(x,y,0)-b) + std::abs(pixel(x,y,1)-g) + std::abs(pixel(x,y,2)-r);
            if (d > 90) ++changed;
        }
        const bool expected = burn && count >= 30 && count < 90;
        if (expected) {
            minText = std::min(minText, changed);
            need(changed >= 40, QStringLiteral("Brak widocznego napisu na klatce %1 (piksele=%2)").arg(count + 1).arg(changed));
        } else {
            maxNoText = std::max(maxNoText, changed);
            need(changed < 40, QStringLiteral("Nieoczekiwany napis lub niejednolite tło na klatce %1 (piksele=%2)").arg(count + 1).arg(changed));
        }
        ++count;
    }
    need(count == 360, QStringLiteral("Zdekodowano %1 zamiast 360 klatek").arg(count));
    qInfo() << "T53 klatki" << count << "burn" << burn << "min pikseli napisu" << (burn ? minText : 0)
            << "max pikseli poza napisem" << maxNoText;
}

inline void checkAudio(const QString& movie)
{
    const auto raw = run(QString::fromUtf8(FFMPEG_PATH),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-xerror"), QStringLiteral("-nostdin"),
         QStringLiteral("-i"), movie, QStringLiteral("-map"), QStringLiteral("0:a:0"), QStringLiteral("-ac"), QStringLiteral("2"),
         QStringLiteral("-ar"), QStringLiteral("48000"), QStringLiteral("-c:a"), QStringLiteral("pcm_f32le"),
         QStringLiteral("-f"), QStringLiteral("f32le"), QStringLiteral("pipe:1")});
    need(raw.size() % 8 == 0, QStringLiteral("Niepełna ramka PCM"));
    const auto frames = raw.size() / 8;
    need(std::abs(qint64(frames) - qint64(576000)) <= 1600, QStringLiteral("Niepoprawna długość PCM: %1").arg(frames));
    std::vector<float> pcm(static_cast<std::size_t>(raw.size() / 4));
    std::memcpy(pcm.data(), raw.constData(), static_cast<std::size_t>(raw.size()));
    for (const float v : pcm) need(std::isfinite(v), QStringLiteral("Nieskończona lub niepoprawna próbka PCM"));
    const auto measure = [&](double seconds, int channel, double hz) {
        constexpr int length = 9600;
        const int start = int(seconds * 48000) - length / 2;
        need(start >= 0 && start + length <= frames, QStringLiteral("Okno widma poza PCM"));
        return amplitude(pcm, start, length, channel, hz);
    };
    for (int ch = 0; ch < 2; ++ch) {
        for (double t : {0.5, 3.5, 4.5}) {
            const double a = measure(t,ch,220), b = measure(t,ch,440), c = measure(t,ch,880);
            qInfo() << "T53 widmo" << t << "kanał" << ch << "220/440/880" << a << b << c;
            need(a > 0.003 && (t == 0.5 ? b > 0.01 && c < b * 0.2
                 : t == 3.5 ? c > 0.01 && b < c * 0.2 : c > 0.01 && b > 0.003),
                 QStringLiteral("Niepoprawne widmo w %1 s, kanał %2: %3/%4/%5").arg(t).arg(ch).arg(a).arg(b).arg(c));
        }
        const double musicBefore = measure(10.5,ch,220), musicEnd = measure(11.8,ch,220);
        const double originalBefore = measure(10.5,ch,880), originalEnd = measure(11.8,ch,880);
        const double voiceEnd = measure(11.8,ch,440);
        qInfo() << "T53 zanikanie kanał" << ch << "220" << musicBefore << musicEnd
                << "880" << originalBefore << originalEnd << "440 końcowe" << voiceEnd;
        need(musicBefore > 0.003 && musicEnd < musicBefore * 0.5 && originalBefore > 0.01
                 && originalEnd > originalBefore * 0.7 && originalEnd < originalBefore * 1.3
                 && voiceEnd < originalEnd * 0.2,
             QStringLiteral("Niepoprawne zanikanie muzyki lub poziom oryginału, kanał %1").arg(ch));
    }
    qInfo() << "T53 zdekodowane ramki PCM" << frames;
}
} // namespace detail

// Pusty wynik oznacza sukces. movie to pełna ścieżka do jednego z eksportów T53.
inline QString verifyFilm(const QString& movie, bool burn)
{
    try {
        detail::checkProbe(movie);
        detail::checkVideo(movie, burn);
        detail::checkAudio(movie);
        if (!burn) detail::checkSrt(movie);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}
} // namespace story
