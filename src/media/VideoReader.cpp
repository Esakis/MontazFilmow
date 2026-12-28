#include "media/VideoReader.h"

#include "diagnostics/GpuExportTrace.h"
#include "core/Evaluate.h"
#include "core/FrameRange.h"
#include "core/Time.h"
#include "core/Trim.h"
#include "media/AvcPacket.h"
#include "media/HdrColor.h"
#include "media/ProbeInput.h"
#include "media/SeekIndex.h"
#include "media/StillImage.h"

#include <QColorSpace>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

#include <d3d11.h>

extern "C" {
#include <libavutil/avstring.h>
#include <libavutil/buffer.h>
#include <libavutil/cpu.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/macros.h>
#include <libavutil/mathematics.h>
}

namespace montaz::media {
namespace {

using Trace = diagnostics::GpuExportTrace;

struct SeekCancelled {};
struct SeekNoData {};
struct UncertainPreroll {};
enum class SeekMode { DecodePreroll, ExactPts, ExactDts };
constexpr unsigned maxPacketsBeforeExactKey = 512;

struct PacketTag {
    detail::KeyPacket packet;
    bool key;
};

// Próba dotyczy jednego skoku do już zindeksowanej klatki. Ominięcia są
// rozliczane w kolejności prezentacji, niezależnie od kolejności pakietów.
class PausedPreroll {
public:
    bool prepare(const AVFormatContext& input, const AVCodecContext& decoder,
                 const detail::SeekIndex& index, const detail::SeekPoint& key, std::size_t target,
                 int streamIndex)
    {
        const auto start = key.presentationIndex;
        constexpr std::size_t maxPreroll = 256;
        const auto& codec = *input.streams[streamIndex]->codecpar;
        const auto* device = decoder.hw_device_ctx
            ? reinterpret_cast<const AVHWDeviceContext*>(decoder.hw_device_ctx->data) : nullptr;
        if (target - start < 2 || target - start > maxPreroll || !device
            || device->type != AV_HWDEVICE_TYPE_D3D11VA || decoder.skip_frame != AVDISCARD_DEFAULT
            || codec.codec_id != AV_CODEC_ID_H264 || codec.field_order != AV_FIELD_PROGRESSIVE
            || codec.codec_tag != MKTAG('a', 'v', 'c', '1') || !codec.extradata || codec.extradata_size <= 0
            || !av_match_name("mov", input.iformat->name)
            || !config_.read({codec.extradata, static_cast<std::size_t>(codec.extradata_size)})) {
            return false;
        }

        start_ = start;
        frames_.reserve(target - start + 1);
        bool hasBPreroll = false;
        for (auto i = start; i <= target; ++i) {
            if (!index.hasExactProgressivePacket(i)) {
                return false;
            }
            const auto pts = *index.pts(i);
            if (i == start ? pts != key.packet.pts : pts <= frames_.back().pts) {
                return false;
            }
            const bool bPreroll = i < target && index.isBPicture(i);
            hasBPreroll = hasBPreroll || bPreroll;
            frames_.push_back({pts, index.packetPosition(i), bPreroll});
        }
        // Równe PTS i niespójny porządek pozostają w pełnym odczycie.
        const auto previousPts = start == 0 ? std::nullopt : index.pts(start - 1);
        return hasBPreroll && (start == 0 || (previousPts && *previousPts < frames_.front().pts))
            && (target + 1 == index.size() || index.pts(target + 1) > frames_.back().pts);
    }

    struct Submission {
        std::size_t offset;
        bool discard;
    };

    std::optional<Submission> inspect(const AVPacket& packet) const
    {
        if (packet.pos <= lastPosition_ || packet.pts == AV_NOPTS_VALUE || !packet.data || packet.size <= 0
            || packet.side_data_elems != 0 || (packet.flags & (AV_PKT_FLAG_CORRUPT | AV_PKT_FLAG_DISCARD))) {
            throw UncertainPreroll{};
        }
        const auto picture = config_.inspectPacket({packet.data, static_cast<std::size_t>(packet.size)});
        if (!picture || picture->idr != bool(packet.flags & AV_PKT_FLAG_KEY)
            || (picture->idr && !picture->referenceIdr)) {
            throw UncertainPreroll{};
        }
        if (packet.pts > frames_.back().pts && frames_.front().submitted) {
            // Przyszłe referencje i obrazy potrzebne do opróżniania kolejki dekodera.
            return {};
        }
        const auto found = std::ranges::lower_bound(frames_, packet.pts, {}, &IndexedPacket::pts);
        if (found == frames_.end() || found->pts != packet.pts || found->position != packet.pos
            || found->submitted || picture->idr != (found == frames_.begin())
            || (!frames_.front().submitted && found != frames_.begin())) {
            throw UncertainPreroll{};
        }
        const bool discard = picture->singleNonReferenceB && found->bPreroll;
        return Submission{static_cast<std::size_t>(found - frames_.begin()), discard};
    }

    void submitted(const AVPacket& packet, const std::optional<Submission>& submission) noexcept
    {
        lastPosition_ = packet.pos;
        if (submission) {
            auto& frame = frames_[submission->offset];
            frame.submitted = true;
            frame.discarded = submission->discard;
        }
    }

    [[nodiscard]] bool discarded(std::size_t index) const noexcept
    {
        return frames_[index - start_].discarded;
    }

private:
    struct IndexedPacket {
        std::int64_t pts;
        std::int64_t position;
        bool bPreroll;
        bool submitted = false;
        bool discarded = false;
    };

    detail::AvcConfig config_;
    std::size_t start_ = 0;
    std::int64_t lastPosition_ = -1;
    std::vector<IndexedPacket> frames_;
};

VideoReadResult cancelled()
{
    return {VideoReadStatus::Cancelled, std::nullopt, {}};
}

void submitPausedDecode(const AVFrame& frame) noexcept
{
    const auto* frames = frame.hw_frames_ctx
        ? reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data) : nullptr;
    if (!frames || !frames->device_ctx || frames->device_ctx->type != AV_HWDEVICE_TYPE_D3D11VA) {
        return;
    }
    const auto* device = static_cast<const AVD3D11VADeviceContext*>(frames->device_ctx->hwctx);
    if (device && device->device_context) {
        device->lock(device->lock_ctx);
        device->device_context->Flush();
        device->unlock(device->lock_ctx);
    }
}

} // namespace

std::size_t detail::frameStorageBytes(const AVFrame& image) noexcept
{
    std::size_t bytes = 0;
    const auto account = [&bytes](const AVBufferRef* buffer) {
        if (buffer) {
            const auto remaining = std::numeric_limits<std::size_t>::max() - bytes;
            bytes += std::min(buffer->size, remaining);
        }
    };
    for (const auto* buffer : image.buf) {
        account(buffer);
    }
    for (int i = 0; i < image.nb_extended_buf; ++i) {
        account(image.extended_buf[i]);
    }
    return bytes;
}

bool detail::frameFitsBudget(const AVFrame& image, std::size_t remainingBytes) noexcept
{
    return frameStorageBytes(image) <= remainingBytes;
}

struct VideoReader::State {
    enum class Phase { Reading, FlushPending, Draining, Finished, Failed };

    // Callback FFmpeg korzysta ze stanu także podczas zamykania wejścia.
    std::stop_token shutdown;
    std::stop_token openingRequest;
    AvInput input;
    DecoderFactory decoderFactory;
    AvDecoder decoder;
    AvPacket packet;
    std::filesystem::path path;
    int streamIndex = -1;
    AVRational timeBase{0, 1};
    core::TimeUs ptsOriginUs = 0;
    std::int64_t rawStartPts = 0;
    core::TimeUs presentationOriginUs = 0;
    int rotationDegrees = 0;
    std::uint64_t nextIndex = 0;
    Phase phase = Phase::Reading;
    bool packetPending = false;
    bool jumped = false;
    bool parallelPreview = false;
    bool shareDelete = false;
    bool previewPositionVerified = false;
    std::optional<VideoFrame> still;
    std::optional<VideoFrame> lookahead;
    std::optional<VideoFrame> lastTimelineFrame;
    std::optional<detail::KeyPacket> lastKeyPacket;
    std::optional<detail::KeyPacket> requiredKeyPacket;
    unsigned skippedVideoPackets = 0;
    std::int64_t lastPacketPosition = -1;
    std::string error;

    VideoReadResult read(std::stop_token request = {}, PausedPreroll* preroll = nullptr);
    [[nodiscard]] std::unique_ptr<State> reopen(std::stop_token request, bool forIndex = false) const;

    VideoReadResult fail(std::string message)
    {
        av_packet_unref(packet.get());
        packetPending = false;
        lookahead.reset();
        lastTimelineFrame.reset();
        previewPositionVerified = false;
        error = std::move(message);
        phase = Phase::Failed;
        return {VideoReadStatus::Error, std::nullopt, error};
    }

    void resetDecode(Phase newPhase)
    {
        av_packet_unref(packet.get());
        avcodec_flush_buffers(decoder.get());
        packetPending = false;
        nextIndex = 0;
        lookahead.reset();
        lastTimelineFrame.reset();
        previewPositionVerified = false;
        lastKeyPacket.reset();
        requiredKeyPacket.reset();
        skippedVideoPackets = 0;
        lastPacketPosition = -1;
        error.clear();
        phase = newPhase;
    }

    void seekTo(const detail::KeyPacket& key, SeekMode mode)
    {
        // av_seek_frame odrzuca kolejki demuksera i przyjmuje czas w jednostkach strumienia.
        jumped = true;
        const auto timestamp = mode == SeekMode::ExactPts ? key.pts : key.timestamp;
        const int result = av_seek_frame(input.get(), streamIndex, timestamp, AVSEEK_FLAG_BACKWARD);
        if (result < 0) {
            throw std::runtime_error(avError("Przewijanie obrazu (av_seek_frame)", result));
        }
        resetDecode(Phase::Reading);
        if (mode != SeekMode::DecodePreroll) {
            requiredKeyPacket = key;
        }
    }

    [[nodiscard]] std::int64_t presentationTime(std::int64_t pts) const
    {
        const auto deltaPts = detail::relativeTime(pts, rawStartPts);
        if (deltaPts == AV_NOPTS_VALUE) {
            throw std::overflow_error("Różnica znaczników czasu klatki przekracza zakres przeliczenia.");
        }
        const auto timeUs = av_rescale_q_rnd(deltaPts, timeBase,
                                            AVRational{1, AV_TIME_BASE}, AV_ROUND_DOWN);
        if (timeUs == AV_NOPTS_VALUE) {
            throw std::overflow_error("Czas prezentacji klatki przekracza zakres mikrosekund.");
        }
        return detail::relativeTime(timeUs, presentationOriginUs);
    }

    [[nodiscard]] std::optional<core::SourceFrameEnd> endAfter(
        std::optional<std::int64_t> lastPts, std::optional<std::int64_t> duration,
        std::optional<std::int64_t> lastUs) const
    {
        if (!lastPts) {
            return {};
        }
        const auto& stream = *input->streams[streamIndex];
        constexpr auto maxPts = std::numeric_limits<std::int64_t>::max();
        std::optional<std::int64_t> endPts;
        if (duration && *duration > 0 && *lastPts <= maxPts - *duration) {
            endPts = *lastPts + *duration;
        } else if (input->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE
                   && stream.start_time != AV_NOPTS_VALUE && stream.duration > 0
                   && stream.start_time <= maxPts - stream.duration) {
            endPts = stream.start_time + stream.duration;
        }
        if (endPts && *endPts > *lastPts) {
            try {
                const auto time = presentationTime(*endPts);
                if (time != AV_NOPTS_VALUE && time >= lastUs) {
                    return core::SourceFrameEnd{*endPts, time};
                }
            } catch (const std::overflow_error&) {
                // EOF może nie mieć reprezentowalnej granicy czasowej.
            }
        }
        return {};
    }

    void tagPacket()
    {
        const auto flags = packet->flags;
        const auto timestamp = packet->dts != AV_NOPTS_VALUE ? packet->dts : packet->pts;
        const bool key = timestamp != AV_NOPTS_VALUE && (flags & AV_PKT_FLAG_KEY)
            && !(flags & (AV_PKT_FLAG_CORRUPT | AV_PKT_FLAG_DISCARD));
        if (packet->pos < 0 && !key) {
            return;
        }
        const PacketTag tag{{timestamp, packet->pos, packet->pts}, key};
        auto* ref = av_buffer_alloc(sizeof(tag));
        if (!ref) {
            throw std::runtime_error(avError("Zapis pozycji pakietu obrazu (av_buffer_alloc)",
                                             AVERROR(ENOMEM)));
        }
        std::memcpy(ref->data, &tag, sizeof(tag));
        av_buffer_unref(&packet->opaque_ref);
        packet->opaque_ref = ref;
    }

    VideoFrame present(AvFrame frame)
    {
        auto* stream = input->streams[streamIndex];
        const auto sar = av_guess_sample_aspect_ratio(input.get(), stream, frame.get());
        if (sar.num > 0 && sar.den > 0) {
            frame->sample_aspect_ratio = sar;
        }
        if (frame->colorspace == AVCOL_SPC_UNSPECIFIED) {
            frame->colorspace = stream->codecpar->color_space;
        }
        if (frame->color_range == AVCOL_RANGE_UNSPECIFIED) {
            frame->color_range = stream->codecpar->color_range;
        }
        const auto transfer = frame->color_trc == AVCOL_TRC_UNSPECIFIED
            ? stream->codecpar->color_trc : frame->color_trc;
        if (hdrTransfer(transfer) != core::HdrTransfer::None) {
            frame->color_trc = transfer;
            if (frame->color_primaries == AVCOL_PRI_UNSPECIFIED) {
                frame->color_primaries = stream->codecpar->color_primaries;
            }
            if (frame->chroma_location == AVCHROMA_LOC_UNSPECIFIED) {
                frame->chroma_location = stream->codecpar->chroma_location;
            }
        }

        VideoFrame output;
        output.streamIndex = streamIndex;
        output.presentationIndex = nextIndex;
        output.timeBase = timeBase;
        output.ptsOriginUs = ptsOriginUs;
        output.rotationDegrees = rotationDegrees;
        if (frame->pts != AV_NOPTS_VALUE) {
            output.pts = frame->pts;
        }
        output.presentationPts = output.pts;
        if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
            output.presentationPts = frame->best_effort_timestamp;
        }
        if (output.presentationPts) {
            output.presentationUs = presentationTime(*output.presentationPts);
        }
        if (frame->duration > 0) {
            output.duration = frame->duration;
        }
        output.keyFrame = (frame->flags & AV_FRAME_FLAG_KEY) != 0;
        lastKeyPacket.reset();
        lastPacketPosition = -1;
        if (frame->opaque_ref && frame->opaque_ref->size == sizeof(PacketTag)) {
            PacketTag tag{};
            std::memcpy(&tag, frame->opaque_ref->data, sizeof(tag));
            lastPacketPosition = tag.packet.position;
            if (tag.key && output.keyFrame && !(frame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
                && !frame->decode_error_flags) {
                lastKeyPacket = tag.packet;
            }
            av_buffer_unref(&frame->opaque_ref);
        }
        output.image = std::shared_ptr<const AVFrame>(std::move(frame));
        ++nextIndex;
        return output;
    }
};

struct VideoReader::SeekState {
    detail::SeekIndex index;
    std::unique_ptr<State> scan;
    bool usingPrimary = false;
    bool primaryPreview = false;
    std::optional<VideoFrame> previousIndexed;
    std::optional<VideoFrame> latestIndexed;
    // Po wznowieniu skanu nadal czytamy ten sam prefiks w kolejności prezentacji.
    VideoReadStatus advance(State& source, std::stop_token request, bool usePrimary,
                            VideoFrame* decoded, bool verify);
};

void VideoReader::usePrimaryPreviewIndex() noexcept
{
    if (seek_) {
        seek_->primaryPreview = true;
    }
}

VideoReader::VideoReader() = default;
VideoReader::VideoReader(bool sequentialTimeline) : sequentialTimeline_(sequentialTimeline) {}
VideoReader::~VideoReader() = default;

VideoOpenResult VideoReader::open(const std::filesystem::path& path, std::optional<int> streamIndex)
{
    return openInterruptibly(path, streamIndex, {});
}

VideoOpenResult VideoReader::openInterruptibly(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
    bool parallelPreview)
{
    return openInterruptibly(path, streamIndex, shutdown, request, parallelPreview, false);
}

VideoOpenResult VideoReader::openInterruptibly(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
    bool parallelPreview, bool shareDelete)
{
    return openImpl(path, streamIndex, shutdown, request, parallelPreview, shareDelete, {});
}

VideoOpenResult VideoReader::openWithDecoder(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
    DecoderFactory factory, bool shareDelete)
{
    return openImpl(path, streamIndex, shutdown, request, false, shareDelete, std::move(factory));
}

VideoOpenResult VideoReader::openImpl(const std::filesystem::path& path,
    std::optional<int> streamIndex, std::stop_token shutdown, std::stop_token request,
    bool parallelPreview, bool shareDelete, DecoderFactory factory)
{
    close();
    try {
        if (isStillImagePath(path)) {
            if (factory || streamIndex.value_or(0) != 0) {
                return {"Zdjęcie wymaga programowego czytnika strumienia obrazu nr 0."};
            }
            if (shutdown.stop_requested()) {
                return {"Anulowano odczyt zdjęcia."};
            }
            auto decoded = readStillImage(path, request.stop_possible() ? request : shutdown);
            const QColorSpace srgb(QColorSpace::SRgb);
            if (decoded.colorSpace().isValid() && decoded.colorSpace() != srgb) {
                decoded.convertToColorSpace(srgb);
            }
            decoded.convertTo(QImage::Format_ARGB32_Premultiplied);
            if (decoded.isNull() || shutdown.stop_requested() || request.stop_requested()) {
                return {"Nie można przygotować obrazu zdjęcia."};
            }
            auto image = makeFrame();
            image->format = AV_PIX_FMT_BGRA;
            image->width = decoded.width();
            image->height = decoded.height();
            image->sample_aspect_ratio = {1, 1};
            image->colorspace = AVCOL_SPC_RGB;
            image->color_range = AVCOL_RANGE_JPEG;
            image->color_primaries = AVCOL_PRI_BT709;
            image->color_trc = AVCOL_TRC_IEC61966_2_1;
            image->alpha_mode = AVALPHA_MODE_PREMULTIPLIED;
            if (av_frame_get_buffer(image.get(), 64) < 0) {
                return {"Brak pamięci na klatkę zdjęcia."};
            }
            for (int y = 0; y < image->height; ++y) {
                std::memcpy(image->data[0] + y * image->linesize[0], decoded.constScanLine(y),
                            static_cast<std::size_t>(image->width) * 4);
            }
            auto state = std::make_unique<State>();
            state->shutdown = shutdown;
            state->still = VideoFrame{
                .image = std::shared_ptr<const AVFrame>(std::move(image)), .streamIndex = 0,
                .timeBase = {1, 1'000'000}, .pts = 0, .presentationPts = 0,
                .duration = core::defaultStillDurationUs, .keyFrame = true, .presentationUs = 0
            };
            state_ = std::move(state);
            return {};
        }
        const auto encoded = path.u8string();
        const std::string utf8Path(encoded.begin(), encoded.end());
        auto state = std::make_unique<State>();
        state->shutdown = shutdown;
        state->openingRequest = request;
        state->parallelPreview = parallelPreview;
        state->shareDelete = shareDelete;
        AVIOInterruptCB interrupt{};
        if (shutdown.stop_possible() || request.stop_possible()) {
            interrupt = {[](void* opaque) -> int {
                const auto& state = *static_cast<const State*>(opaque);
                return state.shutdown.stop_requested() || state.openingRequest.stop_requested();
            }, state.get()};
        }
        Trace::event("reader.openProbedInput", "begin");
        state->input = detail::openProbedInput(utf8Path, interrupt, shareDelete);
        Trace::event("reader.openProbedInput", "end");
        state->path = std::filesystem::u8path(state->input->url);

        core::Source source{.id = {}};
        detail::readStreams(source, *state->input);
        const auto selected = streamIndex ? streamIndex
            : core::defaultStreamIndex(source, core::TrackKind::Video);
        const auto metadata = std::find_if(source.streams.begin(), source.streams.end(),
            [selected](const core::Stream& stream) {
                return selected == stream.index && stream.kind == core::StreamKind::Video;
            });
        if (metadata == source.streams.end()) {
            if (streamIndex) {
                return {"Strumień o indeksie " + std::to_string(*streamIndex) + " w pliku „"
                        + utf8Path + "” jest niedostępny jako strumień ruchomego obrazu."};
            }
            return {"Plik „" + utf8Path + "” nie zawiera strumienia ruchomego obrazu."};
        }

        detail::readTiming(source, *state->input);
        state->streamIndex = metadata->index;
        state->ptsOriginUs = source.ptsOriginUs;
        state->rotationDegrees = metadata->rotationDegrees;
        const auto& stream = *state->input->streams[state->streamIndex];
        state->timeBase = stream.time_base;
        if (state->timeBase.num <= 0 || state->timeBase.den <= 0) {
            return {"Strumień obrazu w pliku „" + utf8Path + "” ma nieprawidłową podstawę czasu."};
        }
        state->presentationOriginUs = source.ptsOriginUs;
        if (metadata->startUs) {
            state->rawStartPts = stream.start_time;
            // Po readTiming startUs jest nieujemnym przesunięciem względem początku A/V.
            // Odjęcie jego przeciwnej wartości dodaje przesunięcie z kontrolą zakresu.
            state->presentationOriginUs = -*metadata->startUs;
        }
        // Powiązanie pozycji pakietu z klatką jest potrzebne także po zmianie kolejności przez dekoder.
        const auto pixels = std::int64_t{stream.codecpar->width} * stream.codecpar->height;
        // Równoległy odczyt skraca przebieg przez GOP. Większe obrazy ograniczają
        // liczbę wątków, bo każdy z nich dodaje bufory i opóźnienie dekodera.
        const int threads = parallelPreview
            ? std::clamp(av_cpu_count(), 1, pixels > 1920 * 1080 ? 2 : 8) : 1;
        state->decoderFactory = std::move(factory);
        state->decoder = state->decoderFactory ? state->decoderFactory(*stream.codecpar, state->timeBase)
            : detail::openSoftwareDecoderWithFlags(*stream.codecpar, state->timeBase,
                                                              AV_CODEC_FLAG_COPY_OPAQUE, threads);
        state->packet = makePacket();
        state->openingRequest = {};
        seek_ = std::make_unique<SeekState>();
        state_ = std::move(state);
        return {};
    } catch (const std::filesystem::filesystem_error&) {
        return {"Nie można odczytać ścieżki pliku jako poprawnego tekstu Unicode."};
    } catch (const std::runtime_error& error) {
        return {error.what()};
    }
}

std::unique_ptr<VideoReader::State> VideoReader::State::reopen(std::stop_token request, bool forIndex) const
{
    VideoReader reader;
    const auto opened = reader.openImpl(path, streamIndex, shutdown, request,
                                       parallelPreview, shareDelete, forIndex ? DecoderFactory{} : decoderFactory);
    if (!opened) {
        if (request.stop_requested() || shutdown.stop_requested()) {
            throw SeekCancelled{};
        }
        throw std::runtime_error(opened.error);
    }
    return std::move(reader.state_);
}

VideoReadResult VideoReader::State::read(std::stop_token request, PausedPreroll* preroll)
{
    auto& state = *this;
    if (state.phase == Phase::Finished) {
        return {VideoReadStatus::EndOfStream, std::nullopt, {}};
    }
    if (state.phase == Phase::Failed) {
        return {VideoReadStatus::Error, std::nullopt, state.error};
    }

    try {
        auto frame = makeFrame();
        bool sendBlocked = false;
        for (;;) {
            if (request.stop_requested() || shutdown.stop_requested()) {
                return cancelled();
            }
            Trace::event("reader.avcodec_receive_frame", "begin");
            const int received = avcodec_receive_frame(state.decoder.get(), frame.get());
            Trace::value("reader.avcodec_receive_frame.status", received);
            if (received == 0) {
                return {VideoReadStatus::Frame, state.present(std::move(frame)), {}};
            }
            if (received == AVERROR_EOF) {
                av_packet_unref(state.packet.get());
                state.phase = Phase::Finished;
                return {VideoReadStatus::EndOfStream, std::nullopt, {}};
            }
            if (received != AVERROR(EAGAIN)) {
                return state.fail(avError("Dekodowanie klatki (avcodec_receive_frame)", received));
            }
            if (state.phase == Phase::Draining || sendBlocked) {
                return state.fail(avError("Dekoder obrazu nie może kontynuować "
                                          "(avcodec_receive_frame)", received));
            }

            while (state.phase == Phase::Reading && !state.packetPending) {
                if (request.stop_requested() || shutdown.stop_requested()) {
                    return cancelled();
                }
                Trace::event("reader.av_read_frame", "begin");
                int read = av_read_frame(state.input.get(), state.packet.get());
                Trace::value("reader.av_read_frame.status", read);
                if (shutdown.stop_requested()) {
                    av_packet_unref(state.packet.get());
                    return cancelled();
                }
                if (read == AVERROR_EOF && state.input->pb && state.input->pb->error < 0) {
                    read = state.input->pb->error;
                }
                if (read == AVERROR(EAGAIN)) {
                    return {VideoReadStatus::NoData, std::nullopt, {}};
                }
                if (read == AVERROR_EOF) {
                    state.phase = Phase::FlushPending;
                    break;
                }
                if (read < 0) {
                    return state.fail(avError("Odczyt pakietu (av_read_frame)", read));
                }
                // Pusty pakiet wejściowy mógłby przedwcześnie opróżnić dekoder.
                const bool hasPacketData = state.packet->size > 0 || state.packet->side_data_elems > 0;
                if (state.packet->stream_index == state.streamIndex && hasPacketData) {
                    if (state.requiredKeyPacket) {
                        const auto& key = *state.requiredKeyPacket;
                        if (state.packet->pos != key.position || state.packet->pts != key.pts
                            || !(state.packet->flags & AV_PKT_FLAG_KEY)
                            || (state.packet->flags & (AV_PKT_FLAG_CORRUPT | AV_PKT_FLAG_DISCARD))) {
                            // MOV może wylądować przed kotwicą. Przejdź do jej pakietu
                            // bez dekodowania poprzedniego GOP.
                            if (++state.skippedVideoPackets > maxPacketsBeforeExactKey
                                || (state.packet->dts != AV_NOPTS_VALUE && state.packet->dts > key.timestamp
                                    && state.packet->pts != AV_NOPTS_VALUE && state.packet->pts > key.pts)) {
                                return state.fail("Po przewinięciu pominięto pakiet klatki kluczowej.");
                            }
                            av_packet_unref(state.packet.get());
                            continue;
                        }
                        state.requiredKeyPacket.reset();
                    }
                    state.tagPacket();
                    state.packetPending = true;
                } else {
                    av_packet_unref(state.packet.get());
                }
            }

            const bool flushing = state.phase == Phase::FlushPending;
            const auto submission = preroll && !flushing ? preroll->inspect(*state.packet) : std::nullopt;
            const bool discard = submission && submission->discard;
            Trace::event("reader.avcodec_send_packet", flushing ? "begin flush" : "begin");
            // FFmpeg kopiuje skip_frame dla tego pakietu przy send_packet.
            if (discard) {
                state.decoder->skip_frame = AVDISCARD_NONREF;
            }
            const int sent = avcodec_send_packet(state.decoder.get(),
                                                 flushing ? nullptr : state.packet.get());
            if (discard) {
                state.decoder->skip_frame = AVDISCARD_DEFAULT;
            }
            Trace::value("reader.avcodec_send_packet.status", sent);
            if (sent == AVERROR(EAGAIN)) {
                // Dekoder musi najpierw oddać klatkę. Pakiet lub żądanie opróżnienia
                // pozostaje w stanie czytnika także po powrocie z next().
                sendBlocked = true;
                continue;
            }
            if (sent < 0) {
                return state.fail(avError(flushing ? "Opróżnianie dekodera (avcodec_send_packet)"
                                                   : "Przekazanie pakietu (avcodec_send_packet)", sent));
            }
            if (flushing) {
                state.phase = Phase::Draining;
            } else {
                if (preroll) {
                    preroll->submitted(*state.packet, submission);
                }
                av_packet_unref(state.packet.get());
                state.packetPending = false;
            }
        }
    } catch (const std::runtime_error& error) {
        return state.fail(error.what());
    }
}

VideoReadStatus VideoReader::SeekState::advance(State& source, std::stop_token request,
                                                bool usePrimary, VideoFrame* decoded, bool verify)
{
    if (request.stop_requested() || source.shutdown.stop_requested()) {
        return VideoReadStatus::Cancelled;
    }
    if (index.complete) {
        return VideoReadStatus::EndOfStream;
    }
    if (!index.error.empty()) {
        return VideoReadStatus::Error;
    }
    try {
        if (!scan && !usingPrimary) {
            if ((primaryPreview || (usePrimary && !source.decoderFactory))
                && index.size() == 0 && source.nextIndex == 0 && !source.jumped
                && source.phase == State::Phase::Reading) {
                usingPrimary = true;
            } else {
                scan = source.reopen(request, true);
            }
        }
        auto& cursor = usingPrimary ? source : *scan;
        Trace::event("reader.index.read", usingPrimary ? "begin primary" : "begin scan");
        auto result = cursor.read(request);
        Trace::value("reader.index.read.status", static_cast<int>(result.status));
        if (result.status == VideoReadStatus::Error) {
            throw std::runtime_error(result.error);
        }
        if (result.status == VideoReadStatus::Frame) {
            const auto& image = *result.frame->image;
            if (verify && ((image.flags & AV_FRAME_FLAG_CORRUPT) || image.decode_error_flags
                || !result.frame->presentationPts || !result.frame->presentationUs
                || (index.size() != 0 && result.frame->presentationPts < index.pts(index.size() - 1)))) {
                throw std::runtime_error("Uszkodzona klatka obrazu lub nieprawidłowa kolejność PTS.");
            }
            index.append(*result.frame, cursor.lastKeyPacket, cursor.lastPacketPosition);
            if (primaryPreview && usingPrimary) {
                previousIndexed = std::move(latestIndexed);
                latestIndexed = result.frame;
            }
            if (decoded && !(image.flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
                && !image.decode_error_flags) {
                *decoded = std::move(*result.frame);
            }
        } else if (result.status == VideoReadStatus::EndOfStream) {
            if (index.size() != 0) {
                const auto last = index.entry(index.size() - 1);
                if (auto end = cursor.endAfter(index.pts(index.size() - 1), last.duration, last.presentationUs)) {
                    index.end = FrameBoundary{end->pts, last.timeBase, end->timeUs, {}};
                }
            }
            index.complete = true;
            scan.reset();
        }
        return result.status;
    } catch (const SeekCancelled&) {
        return VideoReadStatus::Cancelled;
    } catch (const std::runtime_error& failure) {
        index.error = failure.what();
        scan.reset();
        return VideoReadStatus::Error;
    }
}

VideoReadStatus VideoReader::scanIndex(std::size_t maxFrames, std::stop_token request,
                                       bool usePrimary, VideoFrame* decoded, bool verify)
{
    if (!state_) {
        return VideoReadStatus::Error;
    }
    if (state_->still) {
        return request.stop_requested() || state_->shutdown.stop_requested()
            ? VideoReadStatus::Cancelled : VideoReadStatus::EndOfStream;
    }
    for (std::size_t i = 0; i < maxFrames; ++i) {
        const auto status = seek_->advance(*state_, request, usePrimary, decoded, verify);
        if (status != VideoReadStatus::Frame) {
            return status;
        }
    }
    return VideoReadStatus::Frame;
}

const detail::SeekIndex& VideoReader::indexData() const noexcept
{
    static const detail::SeekIndex empty;
    return seek_ ? seek_->index : empty;
}

VideoReadStatus VideoReader::extendIndex(std::size_t maxFrames, std::stop_token request)
{
    return scanIndex(maxFrames, request);
}

VideoOpenResult VideoReader::verifyPresentationIndex(std::stop_token request)
{
    if (!state_ || indexData().size() != 0 || indexData().complete) {
        return {"Sprawdzanie PTS wymaga świeżo otwartego strumienia obrazu."};
    }
    for (;;) {
        const auto status = scanIndex(128, request, true, nullptr, true);
        if (status == VideoReadStatus::EndOfStream) {
            return {};
        }
        if (status != VideoReadStatus::Frame && status != VideoReadStatus::NoData) {
            return {indexData().error.empty() ? "Nie udało się sprawdzić PTS całego obrazu."
                                              : indexData().error};
        }
    }
}

std::optional<std::int64_t> VideoReader::indexedFrameCount() const noexcept
{
    const auto& index = indexData();
    if (state_ && state_->still) {
        return 1;
    }
    return index.complete ? std::optional{static_cast<std::int64_t>(index.size())} : std::nullopt;
}

std::optional<std::int64_t> VideoReader::indexedEndUs() const noexcept
{
    if (state_ && state_->still) {
        return core::defaultStillDurationUs;
    }
    const auto& end = indexData().end;
    return end ? std::optional{end->timeUs} : std::nullopt;
}

FrameIndexResult VideoReader::boundaryAfter(std::uint64_t target, std::stop_token request)
{
    FrameIndexResult result{.status = VideoReadStatus::NoData};
    if (!state_) {
        result.status = VideoReadStatus::Error;
        result.error = "Czytnik obrazu jest zamknięty.";
        return result;
    }
    if (state_->still) {
        result.status = request.stop_requested() || state_->shutdown.stop_requested()
            ? VideoReadStatus::Cancelled : VideoReadStatus::Error;
        result.error = "Zdjęcie nie obsługuje indeksowanego zakresu klatek.";
        return result;
    }
    const auto& index = indexData();
    while (!index.complete && (index.size() == 0 || target >= index.size() - 1)) {
        const auto status = scanIndex(1, request);
        if (status != VideoReadStatus::Frame && status != VideoReadStatus::EndOfStream) {
            result.status = status;
            result.error = index.error;
            return result;
        }
    }
    if (target >= index.size()) {
        result.status = VideoReadStatus::EndOfStream;
        return result;
    }
    result.status = VideoReadStatus::Frame;
    result.entry = index.entry(static_cast<std::size_t>(target));
    index.boundaryAfter(static_cast<std::size_t>(target), result);
    return result;
}

VideoReadResult VideoReader::seekInRange(const core::FrameRange& range, std::int64_t offsetUs,
                                        std::stop_token request)
{
    return seekInRangeOnTimeline(range, offsetUs, {}, request);
}

VideoReadResult VideoReader::seekInRangeOnTimeline(const core::FrameRange& range,
    std::int64_t offsetUs, core::Submicrosecond startFraction, std::stop_token request)
{
    return seekInRangeImpl(range, offsetUs, startFraction, nullptr, request);
}

VideoReadResult VideoReader::seekInRangeImpl(const core::FrameRange& range,
    std::int64_t offsetUs, core::Submicrosecond startFraction, const core::ProjectFrameSample* sample,
    std::stop_token request, const core::PreciseTimeUs* exactOffset, bool before, SeekPreroll preroll)
{
    const auto first = range.in.presentationIndex;
    const auto last = range.out.presentationIndex;
    const auto endUs = range.durationOnTimelineUs(startFraction);
    if ((!exactOffset && (offsetUs < 0 || offsetUs > endUs || (offsetUs == endUs && !sample)))
        || first > last || range.in.timeUs < 0 || !range.in.presentationPts
        || !range.out.presentationPts || range.timeBaseNum <= 0 || range.timeBaseDen <= 0) {
        return {VideoReadStatus::Error, {}, "Nieprawidłowa pozycja w zakresie obrazu."};
    }
    const auto after = boundaryAfter(last, request);
    if (after.status == VideoReadStatus::Cancelled || after.status == VideoReadStatus::NoData) {
        return {after.status, {}, after.error};
    }
    const auto& index = indexData();
    const auto matches = [&index, &range](const core::SourceFramePoint& point) {
        const auto entry = index.entry(point.presentationIndex);
        return entry.streamIndex == range.streamIndex
            && std::int64_t{entry.timeBase.num} * range.timeBaseDen
                == std::int64_t{entry.timeBase.den} * range.timeBaseNum
            && entry.pts == point.pts
            && index.pts(point.presentationIndex) == point.presentationPts
            && entry.presentationUs == point.timeUs;
    };
    if (!after.boundary || after.boundary->pts != range.end.pts
        || after.boundary->timeUs != range.end.timeUs || !matches(range.in) || !matches(range.out)) {
        return {VideoReadStatus::Error, {}, "Plik źródłowy nie zgadza się z zapisanymi granicami klipu."};
    }
    if (exactOffset && exactOffset->wholeUs < 0) {
        if (first == 0) {
            return {VideoReadStatus::BeforeFirstFrame, {}, {}};
        }
        return {VideoReadStatus::Error, {}, "Pozycja obrazu wypada przed zakresem I/O klipu."};
    }
    if (exactOffset) {
        if (before && *exactOffset == core::PreciseTimeUs{}) {
            return {VideoReadStatus::BeforeFirstFrame, {}, {}};
        }
        const auto end = core::addTimestampSpan({}, *range.in.presentationPts,
                                                range.end.pts, range.timeBaseNum, range.timeBaseDen);
        if (end < *exactOffset || (!before && *exactOffset == end)) {
            return {VideoReadStatus::Error, {}, "Pozycja obrazu wypada za zakresem I/O klipu."};
        }
    }
    return readIndexed(index.findInRange(first, last, offsetUs, startFraction, sample, exactOffset, before),
                       request, true, nullptr, preroll);
}

std::optional<core::SourceFrameEnd> VideoReader::sequentialEnd(const VideoFrame& last) const
{
    if (!state_ || state_->phase != State::Phase::Finished || last.streamIndex != state_->streamIndex) {
        return {};
    }
    return state_->endAfter(last.presentationPts, last.duration, last.presentationUs);
}

VideoReadResult VideoReader::next()
{
    if (!state_) {
        return {VideoReadStatus::Error, std::nullopt, "Czytnik obrazu jest zamknięty."};
    }
    if (state_->still) {
        return seekByIndex(state_->nextIndex++, {});
    }
    state_->previewPositionVerified = false;
    state_->lastTimelineFrame.reset();
    if (state_->lookahead) {
        return {VideoReadStatus::Frame, std::exchange(state_->lookahead, std::nullopt), {}};
    }
    return state_->read();
}

VideoReadResult VideoReader::seek(std::int64_t timeUs)
{
    return seekImpl(timeUs, {}, false);
}

VideoReadResult VideoReader::seekForPreview(std::int64_t timeUs, std::stop_token request)
{
    return seekImpl(timeUs, request, true);
}

VideoReadResult VideoReader::seekAtBoundary(core::PreciseTimeUs time, bool before,
                                            std::stop_token request)
{
    return seekImpl(time.wholeUs, request, true, nullptr, &time, before);
}

VideoReadResult VideoReader::seekThumbnail(core::PreciseTimeUs time, std::stop_token request, bool before)
{
    return seekLocal(time, request, before, false);
}

VideoReadResult VideoReader::seekForSequentialRead(core::PreciseTimeUs time, std::stop_token request)
{
    return seekLocal(time, request, false, true);
}

VideoReadResult VideoReader::seekLocal(core::PreciseTimeUs time, std::stop_token request, bool before,
                                     bool preserveNext)
{
    if (!state_) {
        return {VideoReadStatus::Error, {}, "Czytnik obrazu jest zamknięty."};
    }
    if (state_->still) {
        return seekImpl(time.wholeUs, request, true, nullptr, &time, before);
    }
    State& state = *state_;
    struct ResetRequest {
        std::stop_token& token;
        ~ResetRequest() { token = {}; }
    } reset{state.openingRequest};
    state.openingRequest = request;
    constexpr int maxFrames = 2048;
    constexpr std::int64_t maxPixels = 4096LL * 2304;
    if (std::int64_t{state.decoder->width} * state.decoder->height > maxPixels) {
        return {VideoReadStatus::Error, {}, "Obraz przekracza limit rozmiaru dekodera miniatur."};
    }
    state.decoder->max_pixels = maxPixels;
    try {
        const auto relative = core::addSignedPreciseTime(time, {state.presentationOriginUs, {}});
        auto ticks = av_rescale_q_rnd(relative.wholeUs, {1, AV_TIME_BASE}, state.timeBase, AV_ROUND_DOWN);
        if (before) {
            const auto boundary = core::scalePreciseTime(relative,
                core::Rate(state.timeBase.den, std::int64_t{state.timeBase.num} * AV_TIME_BASE));
            const auto oneTick = boundary.fraction.numerator() == 0 ? 1 : 0;
            ticks = core::subtractPreciseTime(boundary, {oneTick, {}}).wholeUs;
        }
        const auto offset = core::addSignedPreciseTime({state.rawStartPts, {}}, {ticks, {}}).wholeUs;
        if (request.stop_requested() || state.shutdown.stop_requested()) {
            return cancelled();
        }
        state.seekTo({offset, -1, offset}, SeekMode::DecodePreroll);
        std::optional<VideoFrame> previous;
        for (int count = 0; count < maxFrames; ++count) {
            auto result = state.read(request);
            if (request.stop_requested() || state.shutdown.stop_requested()) {
                return cancelled();
            }
            if (result.status == VideoReadStatus::EndOfStream && previous) {
                if (previous->duration) {
                    const auto end = core::addTimestampSpan(
                        indexedPresentationTime(*previous->presentationPts, *previous->presentationUs),
                        0, *previous->duration, previous->timeBase.num, previous->timeBase.den);
                    if (end < time || (!before && time == end)) {
                        return result;
                    }
                }
                return {VideoReadStatus::Frame, std::move(previous), {}};
            }
            if (result.status != VideoReadStatus::Frame) {
                return result;
            }
            auto& frame = *result.frame;
            if (!frame.presentationPts || !frame.presentationUs) {
                if (preserveNext) {
                    return {VideoReadStatus::Error, {}, "Brakuje czasu prezentacji klatki w okolicy początku ujęcia."};
                }
                continue;
            }
            const auto pts = indexedPresentationTime(*frame.presentationPts, *frame.presentationUs);
            if (time < pts || (before && time == pts)) {
                if (preserveNext) {
                    state.lookahead = std::move(result.frame);
                }
                return previous ? VideoReadResult{VideoReadStatus::Frame, std::move(previous), {}}
                                : VideoReadResult{VideoReadStatus::BeforeFirstFrame, {}, {}};
            }
            if (!(frame.image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
                && !frame.image->decode_error_flags) {
                if (!detail::frameFitsBudget(*frame.image, detail::previewFrameBudgetBytes / 2)) {
                    return {VideoReadStatus::Error, {}, "Klatka przekracza limit pamięci miniatur."};
                }
                previous = std::move(result.frame);
            }
        }
        return {VideoReadStatus::Error, {}, "Przekroczono limit klatek dekodowanych dla miniatury."};
    } catch (const std::exception& error) {
        return request.stop_requested() || state.shutdown.stop_requested() ? cancelled()
            : VideoReadResult{VideoReadStatus::Error, {}, error.what()};
    }
}

core::PreciseTimeUs VideoReader::indexedPresentationTime(std::int64_t pts, std::int64_t timeUs) const
{
    if (!state_) {
        throw std::logic_error("Czytnik obrazu jest zamknięty.");
    }
    return core::trimFrameTime({.startUs = 0, .timeBaseNum = state_->timeBase.num,
        .timeBaseDen = state_->timeBase.den, .startPts = state_->rawStartPts}, timeUs, pts);
}

VideoReadResult VideoReader::seekImpl(std::int64_t timeUs, std::stop_token request, bool preview,
    const core::PlannedClip* clip, const core::PreciseTimeUs* exact, bool before, SeekPreroll preroll)
{
    if (!state_) {
        return {VideoReadStatus::Error, std::nullopt, "Czytnik obrazu jest zamknięty."};
    }
    if (request.stop_requested() || state_->shutdown.stop_requested()) {
        return cancelled();
    }
    if (state_->still) {
        const auto time = exact ? *exact : core::PreciseTimeUs{timeUs, {}};
        if (time < core::PreciseTimeUs{} || (before && time == core::PreciseTimeUs{})) {
            return {VideoReadStatus::BeforeFirstFrame, {}, {}};
        }
        const core::PreciseTimeUs end{core::defaultStillDurationUs, {}};
        if (!clip && (end < time || (!before && time == end))) {
            return {VideoReadStatus::EndOfStream, {}, {}};
        }
        return {VideoReadStatus::Frame, state_->still, {}};
    }
    const auto phase = clip && clip->videoSample
        ? std::optional{detail::TimelinePhase{*clip->videoSample, clip->startFraction, state_->rawStartPts}}
        : std::nullopt;
    const auto lookup = [&] { return indexData().lookupTime(timeUs, phase ? &*phase : nullptr,
                                                          exact, state_->rawStartPts, before); };
    auto target = lookup();
    while (target.status == VideoReadStatus::NoData) {
        const auto status = scanIndex(1, request);
        if (status == VideoReadStatus::Cancelled) {
            return cancelled();
        }
        if (status == VideoReadStatus::NoData) {
            break;
        }
        target = lookup();
    }
    if (request.stop_requested() || state_->shutdown.stop_requested()) {
        return cancelled();
    }
    if (target.status == VideoReadStatus::EndOfStream) {
        state_->resetDecode(State::Phase::Finished);
    }
    if (target.status == VideoReadStatus::BeforeFirstFrame && !preview) {
        return {VideoReadStatus::Error, std::nullopt, "Żądany czas poprzedza pierwszą klatkę obrazu."};
    }
    if (!target.index) {
        return {target.status, std::nullopt, std::move(target.error)};
    }
    return readIndexed(*target.index, request, preview, nullptr, preroll);
}

VideoReadResult VideoReader::seekByIndex(std::uint64_t target, std::stop_token request,
                                         PreviousFrames* previous, SeekPreroll preroll)
{
    if (previous) {
        previous->frames.clear();
    }
    if (!state_) {
        return {VideoReadStatus::Error, std::nullopt, "Czytnik obrazu jest zamknięty."};
    }
    if (state_->still) {
        if (request.stop_requested() || state_->shutdown.stop_requested()) {
            return cancelled();
        }
        return target == 0 ? VideoReadResult{VideoReadStatus::Frame, state_->still, {}}
                           : VideoReadResult{VideoReadStatus::EndOfStream, {}, {}};
    }
    while (target >= indexData().size()) {
        const auto status = scanIndex(1, request);
        if (status != VideoReadStatus::Frame) {
            return {status, std::nullopt, status == VideoReadStatus::Error ? indexData().error : ""};
        }
    }
    return readIndexed(target, request, true, previous, preroll);
}

VideoReadResult VideoReader::readIndexed(std::uint64_t target, std::stop_token request, bool preview,
                                         PreviousFrames* previous, SeekPreroll preroll)
{
    if (request.stop_requested() || state_->shutdown.stop_requested()) {
        return cancelled();
    }
    if (preview && !previous && seek_->primaryPreview && seek_->usingPrimary) {
        for (const auto* recent : {&seek_->latestIndexed, &seek_->previousIndexed}) {
            if (*recent && (*recent)->presentationIndex == target) {
                const auto& image = *(*recent)->image;
                if ((image.flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) || image.decode_error_flags) {
                    return {VideoReadStatus::Error, {}, "Dekoder zgłosił niepełny obraz po przewinięciu."};
                }
                return {VideoReadStatus::Frame, *recent, {}};
            }
        }
    }
    if (preview && !previous && state_->lastTimelineFrame
        && state_->lastTimelineFrame->presentationIndex == target) {
        return {VideoReadStatus::Frame, state_->lastTimelineFrame, {}};
    }
    state_->lastTimelineFrame.reset();
    const auto& index = indexData();
    const auto firstWanted = previous ? target - std::min<std::uint64_t>(target, previous->maxFrames)
                                      : target;
    const auto decode = [&](const detail::SeekPoint* key, bool forward, SeekMode mode,
                            PausedPreroll* paused = nullptr) -> VideoReadResult {
        const auto readFrame = [request, paused](State& state) -> VideoFrame {
            auto result = state.read(request, paused);
            if (result.status == VideoReadStatus::Cancelled) {
                throw SeekCancelled{};
            }
            if (result.status == VideoReadStatus::Error) {
                throw std::runtime_error(result.error);
            }
            if (result.status == VideoReadStatus::NoData) {
                throw SeekNoData{};
            }
            if (result.status == VideoReadStatus::EndOfStream) {
                throw std::runtime_error("Koniec obrazu przed klatką zapisaną w indeksie przewijania.");
            }
            return std::move(*result.frame);
        };
        const auto verify = [&index, paused](const State& state, const VideoFrame& frame, std::size_t expected) {
            const auto entry = index.entry(expected);
            if (frame.presentationIndex != expected || frame.presentationPts != index.pts(expected)
                || frame.presentationUs != entry.presentationUs || frame.pts != entry.pts
                || frame.image->best_effort_timestamp
                    != entry.bestEffortTimestamp.value_or(AV_NOPTS_VALUE)
                || (state.jumped && state.lastPacketPosition != index.packetPosition(expected))) {
                throw std::runtime_error("Klatka po przewinięciu nie zgadza się z indeksem PTS.");
            }
            if (state.jumped) {
                const auto sameIdentity = [&](std::size_t other) {
                    return index.pts(other) == frame.presentationPts
                        && index.packetPosition(other) == state.lastPacketPosition;
                };
                if ((expected != 0 && sameIdentity(expected - 1))
                    || (expected + 1 < index.size() && sameIdentity(expected + 1))) {
                    throw std::runtime_error("Powtórzony PTS bez odrębnej pozycji pakietu wymaga odczytu od początku.");
                }
            }
            if ((frame.image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
                || frame.image->decode_error_flags) {
                throw std::runtime_error("Dekoder zgłosił niepełny obraz po przewinięciu.");
            }
            if (paused && (frame.keyFrame != entry.keyFrame || frame.duration != entry.duration
                || frame.image->format != AV_PIX_FMT_D3D11 || (frame.image->flags & AV_FRAME_FLAG_INTERLACED))) {
                throw UncertainPreroll{};
            }
        };

        if (key) {
            state_->seekTo(key->packet, mode);
        } else if (!forward && (state_->jumped || state_->nextIndex != 0
                                || state_->phase != State::Phase::Reading)) {
            // Przed pierwszym rozpoznanym punktem wejścia dekodujemy od początku pliku.
            state_ = state_->reopen(request);
        }
        auto& state = *state_;
        auto frame = readFrame(state);
        auto current = static_cast<std::size_t>(frame.presentationIndex);
        if (key) {
            current = key->presentationIndex;
            // Niektóre demuksery lądują przed żądanym pakietem. Identyfikujemy kotwicę
            // po metadanych pakietu i PTS klatki, również przy powtórzonym PTS.
            while (!state.lastKeyPacket || !state.lastKeyPacket->matches(key->packet)
                   || frame.presentationPts != index.pts(current)) {
                if (mode != SeekMode::DecodePreroll || frame.presentationPts > index.pts(current)) {
                    throw std::runtime_error("Po przewinięciu nie odnaleziono indeksowanej klatki kluczowej.");
                }
                frame.image.reset();
                frame = readFrame(state);
            }
            frame.presentationIndex = current;
            state.nextIndex = current + 1;
        }
        verify(state, frame, current);
        constexpr std::size_t minGpuSubmitPreroll = 16;
        if (paused && target - current >= minGpuSubmitPreroll) {
            if (request.stop_requested() || state.shutdown.stop_requested()) {
                throw SeekCancelled{};
            }
            // Wyślij polecenia zweryfikowanego IDR, aby GPU mogło pracować podczas
            // podawania dalszych pakietów, bez oczekiwania na zakończenie dekodowania.
            submitPausedDecode(*frame.image);
        }
        std::vector<VideoFrame> retained;
        std::size_t retainedBytes = 0;
        while (current < target) {
            if (previous && current >= firstWanted) {
                const auto bytes = detail::frameStorageBytes(*frame.image);
                while (!retained.empty() && bytes > previous->maxBytes - retainedBytes) {
                    retainedBytes -= detail::frameStorageBytes(*retained.front().image);
                    retained.erase(retained.begin());
                }
                if (bytes <= previous->maxBytes - retainedBytes) {
                    retainedBytes += bytes;
                    retained.push_back(std::move(frame));
                }
            }
            frame.image.reset();
            frame = readFrame(state);
            ++current;
            if (paused) {
                if (frame.presentationIndex != current) {
                    throw UncertainPreroll{};
                }
                // Potwierdzone pominięcia zmieniają licznik wyników dekodera.
                // PTS i pozycja pakietu poniżej nadal muszą wskazać tę samą klatkę.
                while (current < target && paused->discarded(current)) {
                    ++current;
                }
                frame.presentationIndex = current;
                state.nextIndex = current + 1;
            }
            verify(state, frame, current);
        }
        if (!preview && current + 1 < index.size()) {
            auto following = readFrame(state);
            verify(state, following, current + 1);
            state.lookahead = std::move(following);
        }
        if (request.stop_requested() || state.shutdown.stop_requested()) {
            throw SeekCancelled{};
        }
        if (previous) {
            previous->frames.swap(retained);
        }
        state.previewPositionVerified = preview;
        if (sequentialTimeline_ && preview && !previous) {
            state.lastTimelineFrame = frame;
        }
        return {VideoReadStatus::Frame, std::move(frame), {}};
    };

    // Odtwarzanie i kroki do przodu mogą kontynuować od zweryfikowanej pozycji.
    const std::uint64_t maxForwardSkip = sequentialTimeline_ ? 64 : 8;
    const bool positionVerified = std::exchange(state_->previewPositionVerified, false);
    const bool freshTimeline = sequentialTimeline_ && state_->nextIndex == 0
        && !state_->jumped && state_->phase == State::Phase::Reading;
    const auto* key = index.keyAtOrBefore(static_cast<std::size_t>(target));
    // Krótkie przejścia korzystają z bieżącego dekodera. Przy skoku przez GOP
    // zweryfikowana kotwica może ominąć znaczną część odtwarzania wstępnego.
    const bool closerKey = seek_->primaryPreview && key && key->presentationIndex <= firstWanted
        && key->presentationIndex > state_->nextIndex
        && key->presentationIndex - state_->nextIndex >= 8;
    const bool forward = !closerKey && preview && (positionVerified || freshTimeline) && state_->nextIndex <= firstWanted
        && target - state_->nextIndex < maxForwardSkip;
    // Dłuższy skok w pauzie może skorzystać z IDR za bieżącą pozycją.
    const bool jumpAhead = key && key->presentationIndex > state_->nextIndex
        && target - key->presentationIndex >= 8;
    const auto* pausedKey = (!forward || jumpAhead) ? key : nullptr;
    if (forward) {
        key = nullptr;
    }
    try {
        // Gdy indeks powstawał na głównym czytniku, przenieś osiągniętą pozycję
        // do skanera przed pierwszym skokiem wstecz.
        if (seek_->usingPrimary) {
            seek_->previousIndexed.reset();
            seek_->latestIndexed.reset();
            if (!index.complete && index.error.empty()) {
                auto playback = state_->reopen(request);
                seek_->scan = std::move(state_);
                state_ = std::move(playback);
            }
            seek_->usingPrimary = false;
        }
        if (preroll == SeekPreroll::SkipNonReference && pausedKey && seek_->primaryPreview && preview && !previous) {
            PausedPreroll paused;
            if (paused.prepare(*state_->input, *state_->decoder, index, *pausedKey,
                               static_cast<std::size_t>(target), state_->streamIndex)) {
                key = pausedKey;
                try {
                    return decode(key, false, SeekMode::ExactPts, &paused);
                } catch (const SeekCancelled&) {
                    state_->resetDecode(State::Phase::Finished);
                    return cancelled();
                } catch (const UncertainPreroll&) {
                } catch (const SeekNoData&) {
                } catch (const std::runtime_error&) {
                }
                if (request.stop_requested() || state_->shutdown.stop_requested()) {
                    state_->resetDecode(State::Phase::Finished);
                    return cancelled();
                }
                // Pełna próba przewijania od nowa wyczyści bufor dekodera.
            }
        }
        // W MOV/MP4 szukanie wstecz po DTS może wybrać wcześniejszy GOP.
        // Przed dekodowaniem potwierdzamy pozycję pakietu. Jeśli PTS minął kotwicę,
        // sprawdzamy także DTS bez dekodowania pakietów przed kotwicą.
        if ((state_->parallelPreview || seek_->primaryPreview) && key && key->packet.pts != AV_NOPTS_VALUE
            && av_match_name("mov", state_->input->iformat->name)) {
            for (const auto mode : {SeekMode::ExactPts, SeekMode::ExactDts}) {
                if (mode == SeekMode::ExactDts && key->packet.pts == key->packet.timestamp) {
                    break;
                }
                try {
                    return decode(key, false, mode);
                } catch (const std::runtime_error&) {
                    if (request.stop_requested() || state_->shutdown.stop_requested()) {
                        return cancelled();
                    }
                }
            }
        }
        try {
            return decode(key, forward && !key, SeekMode::DecodePreroll);
        } catch (const std::runtime_error&) {
            if (request.stop_requested() || state_->shutdown.stop_requested()) {
                return cancelled();
            }
            if (!key && !forward) {
                throw;
            }
            // Demukser może nie dojść do kotwicy lub zacząć od otwartego GOP.
            // Wątpliwy wynik sprawdzamy, dekodując w kolejności od początku.
            state_ = state_->reopen(request);
            return decode(nullptr, false, SeekMode::DecodePreroll);
        }
    } catch (const SeekCancelled&) {
        return cancelled();
    } catch (const SeekNoData&) {
        return {VideoReadStatus::NoData, std::nullopt, {}};
    } catch (const std::runtime_error& error) {
        return state_->fail(error.what());
    }
}

void VideoReader::close() noexcept
{
    seek_.reset();
    state_.reset();
}

void checkPlannedVideoSource(const core::PlannedClip& clip)
{
    if (clip.availability == core::SourceAvailability::Missing
        || clip.availability == core::SourceAvailability::Unreadable) {
        throw std::runtime_error("Brakuje dostępnego pliku używanego klipu.");
    }
}

VideoReadResult readPlannedVideoFrame(VideoReader& reader, const core::PlannedClip& clip,
                                     std::stop_token request, SeekPreroll preroll)
{
    auto result = [&] {
        if (const auto& frozen = clip.frozenFrame) {
            auto read = reader.seekByIndex(frozen->frame.presentationIndex, request, nullptr, preroll);
            if (read.status == VideoReadStatus::Cancelled) {
                return read;
            }
            if (!read.frame || !read.frame->image
                || read.frame->streamIndex != clip.stream.index
                || read.frame->presentationIndex != frozen->frame.presentationIndex
                || read.frame->pts != frozen->frame.pts
                || read.frame->presentationPts != frozen->frame.presentationPts
                || read.frame->presentationUs != frozen->frame.timeUs
                || std::int64_t{read.frame->timeBase.num} * frozen->timeBaseDen
                    != std::int64_t{read.frame->timeBase.den} * frozen->timeBaseNum
                || (read.frame->image->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD))
                || read.frame->image->decode_error_flags) {
                throw std::runtime_error("Nie można odczytać zapisanej klatki zamrożenia. Sprawdź plik źródłowy.");
            }
            reader.state_->lastTimelineFrame = *read.frame;
            return read;
        }
        if (!clip.frameRange) {
            auto frame = reader.seekImpl(clip.sourceUs, request, true, &clip,
                clip.exactSourceTime ? &*clip.exactSourceTime : nullptr, clip.beforeSourceBoundary, preroll);
            if (frame.status == VideoReadStatus::BeforeFirstFrame && clip.heldFirstFrameLimit) {
                auto first = reader.seekByIndex(0, request);
                if (first.frame) {
                    const auto& image = *first.frame;
                    if (image.presentationPts && image.presentationUs
                        && reader.indexedPresentationTime(*image.presentationPts, *image.presentationUs)
                            < *clip.heldFirstFrameLimit) {
                        return first;
                    }
                } else if (first.status != VideoReadStatus::EndOfStream) {
                    return first;
                }
            }
            return frame;
        }
        const auto fraction = clip.rate.numerator() == clip.rate.denominator()
            ? clip.startFraction : core::Submicrosecond{};
        return reader.seekInRangeImpl(*clip.frameRange, clip.frameRangeOffsetUs, fraction,
            clip.videoSample ? &*clip.videoSample : nullptr, request, clip.exactFrameRangeOffset
                ? &*clip.exactFrameRangeOffset : nullptr, clip.beforeSourceBoundary, preroll);
    }();
    if (result.status == VideoReadStatus::NoData) {
        throw std::runtime_error("Czytnik chwilowo nie zwrócił danych obrazu.");
    }
    if (result.status == VideoReadStatus::Error) {
        throw std::runtime_error(result.error);
    }
    return result;
}

} // namespace montaz::media
