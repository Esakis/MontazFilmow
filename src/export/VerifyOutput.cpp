#include "export/VerifyOutput.h"
#include "media/HdrColor.h"

#include "audio/AudioMixer.h"
#include "media/ProbeInput.h"

#include <algorithm>
#include <cerrno>
#include <limits>

extern "C" {
#include <libavutil/avstring.h>
#include <libavutil/macros.h>
#include <libavutil/mathematics.h>
}

namespace montaz::exporting {
namespace {

constexpr int sampleRate = audio::AudioMixer::sampleRate;
constexpr int channels = audio::AudioMixer::channelCount;
constexpr AVRational samplePeriod{1, sampleRate};
constexpr std::int64_t audioWindow = 2048;

void checkAv(int status, const char* operation)
{
    if (status < 0) {
        throw std::runtime_error(media::avError(operation, status));
    }
}

void checkCancellation(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano weryfikację pliku wynikowego.");
    }
}

class EndpointReader {
public:
    enum class Window { Start, End, Whole };

    EndpointReader(AVFormatContext& input, const core::Profile& profile,
                   const RenderResult& expected, AVRational framePeriod,
                   const AVStream& video, const AVStream* audio, std::stop_token stop)
        : input_(input), profile_(profile), expected_(expected), framePeriod_(framePeriod),
          video_(video), audio_(audio), stop_(stop)
    {}

    void read(Window window, std::int64_t fileSize)
    {
        // Nowe dekodery po seek. Pierwsze ramki AAC służą też do rozgrzania
        // dekodera po skoku, a lista edycji nadal wyznacza ostatnią próbkę.
        auto image = openDecoder(video_);
        auto sound = audio_ ? openDecoder(*audio_) : media::AvDecoder{};
        const auto videoFrame = [this](const AVFrame& frame) { checkVideo(frame); };
        const auto audioFrame = [this](const AVFrame& frame) { checkAudio(frame); };
        auto packet = media::makePacket();
        const auto imagesNeeded = std::min<std::int64_t>(2, expected_.videoFrames);
        const auto samplesNeeded = std::min(audioWindow, expected_.audioSamples);

        for (;;) {
            checkCancellation(stop_);
            const int status = av_read_frame(&input_, packet.get());
            if (status == AVERROR_EOF) {
                break;
            }
            checkAv(status, "Odczyt pakietu MP4 podczas weryfikacji");
            if (packet->size <= 0 || packet->pos < 0 || packet->pos > fileSize - packet->size
                || (packet->flags & AV_PKT_FLAG_CORRUPT)) {
                throw std::runtime_error("Wynikowy MP4 zawiera niepełny lub uszkodzony pakiet.");
            }
            if (packet->stream_index == video_.index) {
                checkLastPacket(*packet);
                decode(*image, packet.get(), videoFrame, "Dekodowanie klatki wideo MP4");
            } else if (sound) {
                decode(*sound, packet.get(), audioFrame, "Dekodowanie próbek AAC w MP4");
            }
            av_packet_unref(packet.get());
            if (window == Window::Start && firstImage_ == 0 && nextImage_ >= imagesNeeded
                && (!sound || (firstSample_ == 0 && nextSample_ >= samplesNeeded))) {
                return;
            }
        }
        checkAv(input_.pb->error, "Odczyt danych MP4 do końca");
        decode(*image, nullptr, videoFrame, "Opróżnianie dekodera wideo MP4");
        if (sound) {
            decode(*sound, nullptr, audioFrame, "Opróżnianie dekodera AAC w MP4");
        }

        if (window != Window::End) {
            if (firstImage_ != 0 || nextImage_ < imagesNeeded) {
                throw std::runtime_error("Brakuje oczekiwanych pierwszych klatek wideo.");
            }
            if (sound && (firstSample_ != 0 || nextSample_ < samplesNeeded)) {
                throw std::runtime_error("Brakuje oczekiwanych pierwszych próbek AAC.");
            }
        }
        if (window != Window::Start) {
            if (firstImage_ < 0 || firstImage_ > expected_.videoFrames - imagesNeeded
                || nextImage_ != expected_.videoFrames || !lastVideoPacket_) {
                throw std::runtime_error("Brakuje oczekiwanych końcowych klatek wideo.");
            }
            if (sound && (firstSample_ < 0 || firstSample_ > expected_.audioSamples - samplesNeeded
                || nextSample_ != expected_.audioSamples)) {
                throw std::runtime_error("Brakuje oczekiwanych końcowych próbek AAC.");
            }
        }
    }

    void rewindForTail(std::int64_t timestamp)
    {
        checkCancellation(stop_);
        checkAv(av_seek_frame(&input_, video_.index, timestamp, AVSEEK_FLAG_BACKWARD),
                "Przejście do klatki kluczowej przed końcem MP4");
        firstImage_ = nextImage_ = firstSample_ = nextSample_ = -1;
        lastVideoPacket_ = false;
    }

private:
    static media::AvDecoder openDecoder(const AVStream& stream)
    {
        auto decoder = media::openSoftwareDecoder(*stream.codecpar, stream.time_base);
        decoder->err_recognition = AV_EF_BITSTREAM | AV_EF_BUFFER | AV_EF_EXPLODE;
        return decoder;
    }

    template <class Check>
    void decode(AVCodecContext& codec, const AVPacket* packet, const Check& check,
                const char* operation)
    {
        checkCancellation(stop_);
        checkAv(avcodec_send_packet(&codec, packet), operation);
        for (;;) {
            checkCancellation(stop_);
            const int status = avcodec_receive_frame(&codec, frame_.get());
            if (status == AVERROR_EOF || (packet && status == AVERROR(EAGAIN))) {
                return;
            }
            checkAv(status, operation);
            if ((frame_->flags & AV_FRAME_FLAG_CORRUPT) || frame_->decode_error_flags != 0) {
                throw std::runtime_error(std::string(operation) + " — uszkodzone dane.");
            }
            check(*frame_);
            av_frame_unref(frame_.get());
        }
    }

    void checkLastPacket(const AVPacket& packet)
    {
        if (packet.pts == AV_NOPTS_VALUE) {
            throw std::runtime_error("Pakiet wideo nie ma czasu prezentacji.");
        }
        if (av_compare_ts(packet.pts, video_.time_base, expected_.videoFrames - 1, framePeriod_) == 0) {
            if (lastVideoPacket_ || packet.pts < 0 || packet.pts >= video_.duration
                || packet.duration != video_.duration - packet.pts) {
                throw std::runtime_error("Długość ostatniej klatki wideo nie zgadza się z końcem projektu.");
            }
            lastVideoPacket_ = true;
        }
    }

    void checkVideo(const AVFrame& frame)
    {
        const auto pts = frame.best_effort_timestamp;
        const auto index = av_rescale_q(pts, video_.time_base, framePeriod_);
        const bool hdr = expected_.hdrTransfer != core::HdrTransfer::None;
        const auto format = hdr ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
        if (frame.width != profile_.width || frame.height != profile_.height || frame.format != format) {
            throw std::runtime_error("Odczytana klatka ma niezgodne wymiary lub format pikseli.");
        }
        if (hdr && (frame.color_primaries != AVCOL_PRI_BT2020
            || frame.color_trc != media::avHdrTransfer(expected_.hdrTransfer)
            || frame.colorspace != AVCOL_SPC_BT2020_NCL || frame.color_range != AVCOL_RANGE_MPEG)) {
            throw std::runtime_error("Odczytana klatka HEVC HDR ma niezgodne barwy, transfer lub zakres.");
        }
        if (expected_.videoCodec == VideoCodec::Av1
            && (frame.color_primaries != AVCOL_PRI_BT709 || frame.color_trc != AVCOL_TRC_BT709
                || frame.colorspace != AVCOL_SPC_BT709 || frame.color_range != AVCOL_RANGE_MPEG)) {
            throw std::runtime_error("Odczytana klatka AV1 musi mieć kolor SDR Rec.709 w zakresie ograniczonym.");
        }
        if (pts < 0 || index < 0 || index >= expected_.videoFrames
            || av_compare_ts(pts, video_.time_base, index, framePeriod_) != 0
            || (nextImage_ >= 0 && index != nextImage_)) {
            throw std::runtime_error("Odczytane klatki wideo nie zachowują siatki czasu projektu.");
        }
        if (firstImage_ < 0) {
            firstImage_ = index;
        }
        nextImage_ = index + 1;
    }

    void checkAudio(const AVFrame& frame)
    {
        const auto pts = frame.pts != AV_NOPTS_VALUE ? frame.pts : frame.best_effort_timestamp;
        const auto first = av_rescale_q(pts, audio_->time_base, samplePeriod);
        if (frame.sample_rate != sampleRate || frame.ch_layout.nb_channels != channels
            || frame.nb_samples <= 0 || pts < 0 || first < 0
            || av_compare_ts(pts, audio_->time_base, first, samplePeriod) != 0
            || first >= expected_.audioSamples
            || (nextSample_ >= 0 && first != nextSample_)) {
            throw std::runtime_error("Odczytane próbki AAC nie zachowują ciągłości lub długości osi projektu.");
        }
        // Po pominięciu primingu liczymy próbki zwrócone przez dekoder.
        // Skrócona ramka może mieć discard_padding albo krótszy czas
        // prezentacji w MP4. Metadane nigdy nie uzupełniają brakujących próbek.
        auto count = std::min<std::int64_t>(frame.nb_samples, expected_.audioSamples - first);
        if (frame.duration > 0) {
            const auto duration = av_rescale_q(frame.duration, audio_->time_base, samplePeriod);
            if (duration <= 0) {
                throw std::runtime_error("Ramka AAC ma nieprawidłowy czas prezentacji.");
            }
            count = std::min(count, duration);
        }
        if (firstSample_ < 0) {
            firstSample_ = first;
        }
        nextSample_ = first + count;
    }

    AVFormatContext& input_;
    const core::Profile& profile_;
    const RenderResult& expected_;
    AVRational framePeriod_;
    const AVStream& video_;
    const AVStream* audio_;
    std::stop_token stop_;
    media::AvFrame frame_ = media::makeFrame();
    std::int64_t firstImage_ = -1;
    std::int64_t nextImage_ = -1;
    std::int64_t firstSample_ = -1;
    std::int64_t nextSample_ = -1;
    bool lastVideoPacket_ = false;
};

} // namespace

bool verifyOutput(const std::filesystem::path& path, const core::Profile& profile,
                  const RenderResult& expected, std::stop_token stop)
{
    checkCancellation(stop);
    const core::Rate fps(profile.fpsNum, profile.fpsDen);
    constexpr int maxRatio = std::numeric_limits<int>::max();
    const bool hasAudio = expected.audioSamples != 0;
    const bool hdr = expected.hdrTransfer != core::HdrTransfer::None;
    if (hdr && (expected.videoCodec != VideoCodec::Hevc
                || media::avHdrTransfer(expected.hdrTransfer) == AVCOL_TRC_UNSPECIFIED)) {
        throw std::invalid_argument("Weryfikacja HEVC HDR wymaga oczekiwanego transferu PQ lub HLG.");
    }
    if (fps.numerator() > maxRatio || fps.denominator() > maxRatio
        || expected.videoFrames <= 0
        || expected.videoFrames != core::frameIndexAtOrAfter(expected.endTime, fps)
        || (hasAudio && expected.audioSamples
            != core::frameIndexAtOrAfter(expected.endTime, core::Rate(sampleRate, 1)))) {
        throw std::invalid_argument("Oczekiwany czas, liczba klatek lub liczba próbek eksportu są niespójne.");
    }
    const AVRational framePeriod{static_cast<int>(fps.denominator()), static_cast<int>(fps.numerator())};

    const auto utf8 = path.u8string();
    const AVIOInterruptCB interrupt{
        [](void* opaque) -> int { return static_cast<std::stop_token*>(opaque)->stop_requested(); },
        &stop
    };
    const auto input = media::detail::openProbedInput(
        std::string(utf8.begin(), utf8.end()), interrupt);
    if (!av_match_name("mov", input->iformat->name) || input->nb_streams != (hasAudio ? 2u : 1u)) {
        throw std::runtime_error("Liczba strumieni w wynikowym MP4 nie zgadza się z planem eksportu.");
    }
    const auto& video = *input->streams[0];
    const auto* audio = hasAudio ? input->streams[1] : nullptr;
    const auto& codec = *video.codecpar;
    AVCodecID expectedCodec;
    switch (expected.videoCodec) {
    case VideoCodec::H264: expectedCodec = AV_CODEC_ID_H264; break;
    case VideoCodec::Hevc: expectedCodec = AV_CODEC_ID_HEVC; break;
    case VideoCodec::Av1: expectedCodec = AV_CODEC_ID_AV1; break;
    default: throw std::invalid_argument("Nieobsługiwany kodek oczekiwanego obrazu MP4.");
    }
    if (codec.codec_type != AVMEDIA_TYPE_VIDEO || codec.codec_id != expectedCodec
        || (video.disposition & AV_DISPOSITION_ATTACHED_PIC)
        || (audio && (audio->codecpar->codec_type != AVMEDIA_TYPE_AUDIO
                      || audio->codecpar->codec_id != AV_CODEC_ID_AAC))) {
        throw std::runtime_error("Kodeki obrazu lub dźwięku w MP4 nie zgadzają się z planem eksportu.");
    }
    if (expected.videoCodec == VideoCodec::Hevc) {
        // hvcC ma 23 bajty nagłówka, po których następują tablice parametrów.
        if (codec.codec_tag != MKTAG('h', 'v', 'c', '1') || !codec.extradata
            || codec.extradata_size <= 23 || codec.extradata[0] != 1) {
            throw std::runtime_error("Wynikowy HEVC wymaga wpisu hvc1 i globalnej konfiguracji hvcC w MP4.");
        }
        if (hdr && (codec.profile != AV_PROFILE_HEVC_MAIN_10 || codec.format != AV_PIX_FMT_YUV420P10LE
            || (codec.extradata[1] & 0x1f) != AV_PROFILE_HEVC_MAIN_10 || (codec.extradata[16] & 3) != 1
            || (codec.extradata[17] & 7) != 2 || (codec.extradata[18] & 7) != 2
            || codec.color_primaries != AVCOL_PRI_BT2020
            || codec.color_trc != media::avHdrTransfer(expected.hdrTransfer)
            || codec.color_space != AVCOL_SPC_BT2020_NCL || codec.color_range != AVCOL_RANGE_MPEG)) {
            throw std::runtime_error("Wynikowy HEVC HDR wymaga Main10, YUV 4:2:0, BT.2020 NCL, zakresu "
                                     "ograniczonego i zgodnego transferu PQ albo HLG.");
        }
    } else if (expected.videoCodec == VideoCodec::Av1) {
        const auto* config = codec.extradata;
        if (codec.codec_tag != MKTAG('a', 'v', '0', '1') || !config
            || codec.extradata_size < 4 || config[0] != 0x81) {
            throw std::runtime_error("Wynikowy AV1 wymaga wpisu av01 i konfiguracji av1C w MP4.");
        }
        // Profil w trzech starszych bitach drugiego bajtu. Maska trzeciego
        // obejmuje głębię, monochromatyczność i obie osie podpróbkowania.
        if ((config[1] >> 5) != AV_PROFILE_AV1_MAIN || (config[2] & 0x7c) != 0x0c) {
            throw std::runtime_error("Konfiguracja av1C musi opisywać profil Main, 8 bitów i chromę 4:2:0.");
        }
    }
    if (!hdr && expected.videoCodec != VideoCodec::H264
        && (codec.color_primaries != AVCOL_PRI_BT709 || codec.color_trc != AVCOL_TRC_BT709
            || codec.color_space != AVCOL_SPC_BT709 || codec.color_range != AVCOL_RANGE_MPEG)) {
        throw std::runtime_error(std::string("Wynikowy ") + videoCodecName(expected.videoCodec)
            + " musi mieć kolor SDR Rec.709 w zakresie ograniczonym.");
    }
    if (codec.width != profile.width || codec.height != profile.height) {
        throw std::runtime_error("Wymiary obrazu MP4 nie zgadzają się z profilem projektu.");
    }
    if (audio && (audio->codecpar->sample_rate != sampleRate || audio->codecpar->ch_layout.nb_channels != channels)) {
        throw std::runtime_error("Dźwięk w MP4 musi mieć 48 kHz i dwa kanały.");
    }
    if (video.start_time != 0 || video.time_base.num <= 0 || video.time_base.den <= 0
        || video.nb_frames != expected.videoFrames || video.duration <= 0
        || core::addTimestampSpan({}, 0, video.duration, video.time_base.num, video.time_base.den)
            != expected.endTime) {
        throw std::runtime_error("Czas obrazu lub liczba klatek w MP4 nie zgadzają się z projektem.");
    }
    if (audio && (audio->start_time != 0 || audio->time_base.num <= 0 || audio->time_base.den <= 0
        || audio->duration <= 0
        || av_compare_ts(audio->duration, audio->time_base, expected.audioSamples, samplePeriod) != 0)) {
        throw std::runtime_error("Czas dźwięku w MP4 nie zgadza się z liczbą próbek projektu.");
    }

    const auto fileSize = avio_size(input->pb);
    if (fileSize < 0) {
        checkAv(static_cast<int>(fileSize), "Odczyt rozmiaru MP4 podczas weryfikacji (avio_size)");
    }
    if (fileSize == 0) {
        throw std::runtime_error("Wynikowy plik MP4 jest pusty.");
    }
    EndpointReader reader(*input, profile, expected, framePeriod, video, audio, stop);
    if (hdr || expected.videoCodec == VideoCodec::Av1) {
        reader.read(EndpointReader::Window::Whole, fileSize);
        return true;
    }

    // Indeks MP4 może być w kolejności dekodowania. Zostaw zapas na klatki B,
    // także gdy okres klatki jest większy niż ćwierćsekundowe okno AAC.
    const auto reorder = std::max(0, video.codecpar->video_delay);
    const auto tailFrame = std::max<std::int64_t>(0, expected.videoFrames - 2 - reorder);
    const auto tailStart = std::min(av_rescale_q(tailFrame, framePeriod, video.time_base),
        video.duration - std::max<std::int64_t>(1, av_rescale_q(1, {1, 4}, video.time_base)));
    if (tailStart <= 0) {
        reader.read(EndpointReader::Window::Whole, fileSize);
    } else {
        reader.read(EndpointReader::Window::Start, fileSize);
        reader.rewindForTail(tailStart);
        reader.read(EndpointReader::Window::End, fileSize);
    }
    return true;
}

} // namespace montaz::exporting
