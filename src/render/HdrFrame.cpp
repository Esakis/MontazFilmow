#include "render/HdrFrame.h"

#include "render/Geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace montaz::render {
namespace {

void checkAv(int status, const char* operation)
{
    if (status < 0) {
        throw std::runtime_error(media::avError(operation, status));
    }
}

media::AvFrame allocateFrame(AVPixelFormat format, int width, int height)
{
    auto frame = media::makeFrame();
    frame->format = format;
    frame->width = width;
    frame->height = height;
    checkAv(av_frame_get_buffer(frame.get(), 64), "Przydzielanie pamięci na klatkę HDR");
    return frame;
}

AVColorPrimaries primaries(const AVFrame& input, const core::VideoColor& fallback)
{
    return input.color_primaries != AVCOL_PRI_UNSPECIFIED ? input.color_primaries
        : static_cast<AVColorPrimaries>(fallback.primaries.value_or(AVCOL_PRI_UNSPECIFIED));
}

AVColorSpace matrix(const AVFrame& input, const core::VideoColor& fallback)
{
    return input.colorspace != AVCOL_SPC_UNSPECIFIED ? input.colorspace
        : static_cast<AVColorSpace>(fallback.matrix.value_or(AVCOL_SPC_UNSPECIFIED));
}

AVColorRange range(const AVFrame& input, const core::VideoColor& fallback)
{
    return input.color_range != AVCOL_RANGE_UNSPECIFIED ? input.color_range
        : static_cast<AVColorRange>(fallback.range.value_or(AVCOL_RANGE_UNSPECIFIED));
}

double pqEotf(double code)
{
    // SMPTE ST 2084. Wynik w cd/m².
    constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 32;
    constexpr double c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
    const double n = std::pow(code, 1 / m2);
    return 10000 * std::pow(std::max(n - c1, 0.0) / (c2 - c3 * n), 1 / m1);
}

double hlgInverseOetf(double code)
{
    // ARIB STD-B67. Wynik to względne światło sceny przed BT.2100 OOTF.
    constexpr double a = 0.17883277, b = 0.28466892, c = 0.55991073;
    return code <= 0.5 ? code * code / 3 : (std::exp((code - c) / a) + b) / 12;
}

template<std::size_t Size, double (*Function)(double)>
struct TransferTable
{
    TransferTable()
    {
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = Function(double(i) / (values.size() - 1));
        }
    }

    std::array<double, Size> values;
};

double rec709Shoulder(double t)
{
    return 1.099 * std::pow(std::lerp(0.018, 1.0, t), 0.45) - 0.099;
}

std::uint8_t rec709Byte(double linear)
{
    static const TransferTable<16385, rec709Shoulder> table;
    linear = std::clamp(linear, 0.0, 1.0);
    if (linear < 0.018) {
        return static_cast<std::uint8_t>(std::lround(255 * 4.5 * linear));
    }
    const double index = (linear - 0.018) / (1 - 0.018) * (table.values.size() - 1);
    const auto i = std::min(static_cast<std::size_t>(index), table.values.size() - 2);
    const double code = std::lerp(table.values[i], table.values[i + 1], index - i);
    return static_cast<std::uint8_t>(std::lround(255 * code));
}

void mapPixel(const std::uint8_t* src, std::uint8_t* dst, const std::array<double, 65536>& lut, bool hlg)
{
    const double r = lut[AV_RL16(src)];
    const double g = lut[AV_RL16(src + 2)];
    const double b = lut[AV_RL16(src + 4)];
    const double luma = 0.2627 * r + 0.6780 * g + 0.0593 * b;
    // Referencyjny ekran HLG 1000 cd/m², gamma systemowa 1.2.
    const double nits = hlg ? 1000 * std::pow(luma, 1.2) : luma;
    constexpr double diffuseWhite = 203.0;
    const double x = nits / diffuseWhite;
    // Liniowy odcinek cieni i półtonów, gładkie ramię od 101.5 cd/m².
    const double mapped = x <= 0.5 ? x : 1 - 0.25 / x;
    const double gain = luma > 0 ? mapped / luma : 0;
    // Macierz D65 BT.2020 -> BT.709 w świetle liniowym.
    const double red = gain * (1.660491 * r - 0.587641 * g - 0.072850 * b);
    const double green = gain * (-0.124550 * r + 1.132900 * g - 0.008349 * b);
    const double blue = gain * (-0.018151 * r - 0.100579 * g + 1.118730 * b);
    const double low = std::min({red, green, blue});
    const double high = std::max({red, green, blue});
    // Zmniejsz nasycenie w kierunku neutralnego o tej samej jasności.
    double saturation = low < 0 ? mapped / (mapped - low) : 1;
    if (high > 1) {
        saturation = std::min(saturation, (1 - mapped) / (high - mapped));
    }
    dst[0] = rec709Byte(mapped + saturation * (blue - mapped));
    dst[1] = rec709Byte(mapped + saturation * (green - mapped));
    dst[2] = rec709Byte(mapped + saturation * (red - mapped));
    dst[3] = static_cast<std::uint8_t>((AV_RL16(src + 6) + 128) / 257);
}

struct SwsDeleter {
    void operator()(SwsContext* context) const noexcept { sws_free_context(&context); }
};

struct Component {
    const std::uint8_t* data;
    int stride;
    int width;
    int height;
    AVComponentDescriptor format;
    bool bigEndian;

    [[nodiscard]] int at(int x, int y) const
    {
        const auto* pixel = data + std::ptrdiff_t(y) * stride + std::ptrdiff_t(x) * format.step;
        const unsigned word = bigEndian ? AV_RB16(pixel + format.offset) : AV_RL16(pixel + format.offset);
        return (word >> format.shift) & ((1u << format.depth) - 1);
    }

    [[nodiscard]] double sample(double x, double y) const
    {
        x = std::clamp(x, 0.0, double(width - 1));
        y = std::clamp(y, 0.0, double(height - 1));
        const int left = static_cast<int>(x);
        const int top = static_cast<int>(y);
        const int right = std::min(left + 1, width - 1);
        const int bottom = std::min(top + 1, height - 1);
        const double upper = std::lerp(double(at(left, top)), double(at(right, top)), x - left);
        const double lower = std::lerp(double(at(left, bottom)), double(at(right, bottom)), x - left);
        return std::lerp(upper, lower, y - top);
    }
};

void checkStop(std::stop_token stop)
{
    if (stop.stop_requested()) {
        throw std::runtime_error("Anulowano przygotowanie klatki HEVC HDR.");
    }
}

void fillComponent(AVFrame& output, const AVFrame* input, const AVPixFmtDescriptor* descriptor,
                   const FrameGeometry& geometry, bool fullRange, int index, std::stop_token stop)
{
    const bool chroma = index != 0;
    const int step = chroma ? 2 : 1;
    const int black = chroma ? 512 : 64;
    const int width = output.width / step;
    const int height = output.height / step;
    if (!input) {
        for (int y = 0; y < height; ++y) {
            checkStop(stop);
            auto* row = output.data[index] + std::ptrdiff_t(y) * output.linesize[index];
            for (int x = 0; x < width; ++x) {
                AV_WL16(row + 2 * x, black);
            }
        }
        return;
    }
    const int sx = chroma ? 1 << descriptor->log2_chroma_w : 1;
    const int sy = chroma ? 1 << descriptor->log2_chroma_h : 1;
    const auto format = descriptor->comp[index];
    const Component source{input->data[format.plane], input->linesize[format.plane],
        (input->width - 1) / sx + 1, (input->height - 1) / sy + 1, format,
        (descriptor->flags & AV_PIX_FMT_FLAG_BE) != 0};
    int chromaX = 0;
    int chromaY = 128;
    if (chroma && input->chroma_location != AVCHROMA_LOC_UNSPECIFIED) {
        checkAv(av_chroma_location_enum_to_pos(&chromaX, &chromaY, input->chroma_location),
                "Odczyt położenia próbek chromy HEVC HDR");
    }
    const double offsetX = sx > 1 ? chromaX / 256.0 : 0;
    const double offsetY = sy > 1 ? chromaY / 256.0 : 0;
    const double centerX = geometry.x + geometry.width / 2.0;
    const double centerY = geometry.y + geometry.height / 2.0;
    const double halfWidth = geometry.scaledWidth / 2;
    const double halfHeight = geometry.scaledHeight / 2;
    const double scaleX = input->width / geometry.scaledWidth;
    const double scaleY = input->height / geometry.scaledHeight;
    const double inputScale = 1 << (format.depth - 8);
    const double zero = chroma ? 128 * inputScale : fullRange ? 0 : 16 * inputScale;
    const double factor = fullRange ? (chroma ? 896.0 : 876.0) / ((1u << format.depth) - 1)
                                    : 4 / inputScale;
    for (int y = 0; y < height; ++y) {
        checkStop(stop);
        auto* row = output.data[index] + std::ptrdiff_t(y) * output.linesize[index];
        // W 4:2:0 próbka LEFT jest poziomo na pierwszej kolumnie pary i pionowo w jej środku.
        const double dy = y * step + (chroma ? 1.0 : 0.5) - centerY;
        for (int x = 0; x < width; ++x) {
            const double dx = x * step + 0.5 - centerX;
            const double u = geometry.cosine * dx + geometry.sine * dy + halfWidth;
            const double v = -geometry.sine * dx + geometry.cosine * dy + halfHeight;
            long value = black;
            if (u >= 0 && u < geometry.scaledWidth && v >= 0 && v < geometry.scaledHeight) {
                const double sample = source.sample((u * scaleX - 0.5 - offsetX) / sx,
                                                    (v * scaleY - 0.5 - offsetY) / sy);
                value = std::lround(black + (sample - zero) * factor);
            }
            AV_WL16(row + 2 * x, static_cast<std::uint16_t>(std::clamp(value, 0L, 1023L)));
        }
    }
}

} // namespace

media::AvFrame mapHdrToRec709(const AVFrame& input, const core::VideoColor& fallback,
                             int width, int height, core::HdrTransfer transfer)
{
    const auto gamut = primaries(input, fallback);
    const auto coefficients = matrix(input, fallback);
    const auto format = static_cast<AVPixelFormat>(input.format);
    const auto* descriptor = av_pix_fmt_desc_get(format);
    if (!descriptor || (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
        throw std::invalid_argument("Mapowanie HDR do Rec.709 wymaga klatki z dekodera CPU.");
    }
    if (media::avHdrTransfer(transfer) == AVCOL_TRC_UNSPECIFIED) {
        throw std::invalid_argument("Mapowanie HDR do Rec.709 wymaga transferu PQ lub HLG.");
    }
    const bool rgb = (descriptor->flags & AV_PIX_FMT_FLAG_RGB) != 0;
    if ((gamut != AVCOL_PRI_BT2020 && gamut != AVCOL_PRI_UNSPECIFIED)
        || (!rgb && coefficients != AVCOL_SPC_BT2020_NCL && coefficients != AVCOL_SPC_UNSPECIFIED)) {
        throw std::runtime_error("Mapowanie PQ/HLG do Rec.709 wymaga barw BT.2020 i macierzy BT.2020 NCL dla YUV. "
                                 "Sprawdź metadane źródła.");
    }
    auto rgb16 = allocateFrame(AV_PIX_FMT_RGBA64LE, width, height);
    auto output = allocateFrame(AV_PIX_FMT_BGRA, width, height);
    // Konwersja kodów YUV -> R'G'B' bez zmiany transferu przez swscale.
    std::unique_ptr<SwsContext, SwsDeleter> scaler(sws_getContext(input.width, input.height, format,
        width, height, AV_PIX_FMT_RGBA64LE, SWS_BILINEAR | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT,
        nullptr, nullptr, nullptr));
    if (!scaler) {
        throw std::runtime_error("Nie można przygotować 16-bitowej konwersji źródła HDR.");
    }
    const auto* bt2020 = sws_getCoefficients(SWS_CS_BT2020);
    const bool fullRange = rgb || range(input, fallback) == AVCOL_RANGE_JPEG;
    checkAv(sws_setColorspaceDetails(scaler.get(), bt2020, fullRange, bt2020, 1, 0, 1 << 16, 1 << 16),
            "Ustawianie macierzy i zakresu HDR dla konwersji SDR");
    const int lines = sws_scale(scaler.get(), input.data, input.linesize, 0, input.height,
                                rgb16->data, rgb16->linesize);
    checkAv(lines, "Konwersja HDR do 16-bitowego RGB");
    if (lines != height) {
        throw std::runtime_error("Konwersja HDR zwróciła niepełną klatkę.");
    }
    static const TransferTable<65536, pqEotf> pqTable;
    static const TransferTable<65536, hlgInverseOetf> hlgTable;
    const bool hlg = transfer == core::HdrTransfer::Hlg;
    const auto& lut = hlg ? hlgTable.values : pqTable.values;
    for (int y = 0; y < height; ++y) {
        const auto* src = rgb16->data[0] + std::ptrdiff_t(y) * rgb16->linesize[0];
        auto* dst = output->data[0] + std::ptrdiff_t(y) * output->linesize[0];
        for (int x = 0; x < width; ++x, src += 8, dst += 4) {
            mapPixel(src, dst, lut, hlg);
        }
    }
    output->color_primaries = AVCOL_PRI_BT709;
    output->color_trc = AVCOL_TRC_BT709;
    output->colorspace = AVCOL_SPC_RGB;
    output->color_range = AVCOL_RANGE_JPEG;
    output->alpha_mode = input.alpha_mode;
    return output;
}

media::AvFrame renderHdrFrame(const AVFrame* input, const core::Stream& stream,
    const core::Profile& profile, int rotationDegrees, core::HdrTransfer transfer, std::stop_token stop)
{
    checkStop(stop);
    if (profile.width <= 0 || profile.height <= 0 || profile.width % 2 || profile.height % 2
        || media::avHdrTransfer(transfer) == AVCOL_TRC_UNSPECIFIED) {
        throw std::invalid_argument("HEVC HDR wymaga dodatnich parzystych wymiarów i transferu PQ lub HLG.");
    }
    auto output = allocateFrame(AV_PIX_FMT_YUV420P10LE, profile.width, profile.height);
    output->color_primaries = AVCOL_PRI_BT2020;
    output->color_trc = media::avHdrTransfer(transfer);
    output->colorspace = AVCOL_SPC_BT2020_NCL;
    output->color_range = AVCOL_RANGE_MPEG;
    output->chroma_location = AVCHROMA_LOC_LEFT;
    output->sample_aspect_ratio = {1, 1};
    const AVPixFmtDescriptor* format = nullptr;
    FrameGeometry geometry{};
    bool fullRange = false;
    if (input) {
        if ((input->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) || input->decode_error_flags) {
            throw std::runtime_error("Odczytano uszkodzoną klatkę HDR. Sprawdź nagranie źródłowe.");
        }
        if (media::hdrTransfer(*input, stream.color) != transfer || primaries(*input, stream.color) != AVCOL_PRI_BT2020
            || matrix(*input, stream.color) != AVCOL_SPC_BT2020_NCL) {
            throw std::runtime_error("Kolor klatki nie zgadza się z jednolitym BT.2020 NCL PQ lub HLG. "
                                     "Użyj nagrań o jednolitym kolorze lub wybierz kodek SDR.");
        }
        if (av_frame_get_side_data(input, AV_FRAME_DATA_DYNAMIC_HDR_PLUS)
            || av_frame_get_side_data(input, AV_FRAME_DATA_DOVI_RPU_BUFFER)
            || av_frame_get_side_data(input, AV_FRAME_DATA_DOVI_METADATA)
            || av_frame_get_side_data(input, AV_FRAME_DATA_DYNAMIC_HDR_VIVID)
            || av_frame_get_side_data(input, AV_FRAME_DATA_DYNAMIC_HDR_SMPTE_2094_APP5)) {
            throw std::runtime_error("HEVC HDR nie obsługuje dynamicznych metadanych HDR. "
                                     "Użyj zwykłego źródła PQ lub HLG albo wybierz kodek SDR.");
        }
        format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(input->format));
        if (!format || format->nb_components != 3 || !(format->flags & AV_PIX_FMT_FLAG_PLANAR)
            || (format->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM))
            || std::any_of(format->comp, format->comp + 3, [](const auto& component) {
                return component.depth < 10 || component.depth + component.shift > 16;
            }) || (input->flags & AV_FRAME_FLAG_INTERLACED)
            || input->crop_left || input->crop_top || input->crop_right || input->crop_bottom) {
            throw std::runtime_error("HEVC HDR wymaga progresywnych klatek YUV co najmniej 10-bitowych "
                                     "bez dodatkowego kadrowania w metadanych. Sprawdź format źródła.");
        }
        const auto colorRange = range(*input, stream.color);
        fullRange = colorRange == AVCOL_RANGE_JPEG;
        int linesizes[4]{};
        checkAv(av_image_check_size(input->width, input->height, 0, nullptr),
                "Sprawdzanie wymiarów klatki HDR");
        checkAv(av_image_fill_linesizes(linesizes, static_cast<AVPixelFormat>(input->format), input->width),
                "Sprawdzanie wierszy klatki HDR");
        for (int plane = 0; plane < 4; ++plane) {
            if (linesizes[plane] && (!input->data[plane]
                || std::abs(std::int64_t(input->linesize[plane])) < linesizes[plane])) {
                throw std::runtime_error("Klatka HDR zawiera niepełne dane pikseli. Sprawdź nagranie źródłowe.");
            }
        }
        const auto sar = input->sample_aspect_ratio.num > 0 && input->sample_aspect_ratio.den > 0
            ? input->sample_aspect_ratio : AVRational{stream.sarNum, stream.sarDen};
        const bool validSar = sar.num > 0 && sar.den > 0;
        geometry = frameGeometry(input->width, input->height, validSar ? sar.num : 1, validSar ? sar.den : 1,
                                 rotationDegrees, profile.width, profile.height, profile.fit);
        if (input->format == AV_PIX_FMT_YUV420P10LE && !fullRange
            && (input->chroma_location == AVCHROMA_LOC_LEFT || input->chroma_location == AVCHROMA_LOC_UNSPECIFIED)
            && geometry.rotationDegrees == 0 && geometry.x == 0 && geometry.y == 0
            && input->width == output->width && input->height == output->height
            && geometry.scaledWidth == output->width && geometry.scaledHeight == output->height) {
            // Zachowaj wszystkie kody pikseli i rejestrację chromy bez resamplingu.
            checkAv(av_frame_copy(output.get(), input), "Kopiowanie pikseli klatki HDR");
            return output;
        }
    }
    for (int component = 0; component < 3; ++component) {
        fillComponent(*output, input, format, geometry, fullRange, component, stop);
    }
    return output;
}

} // namespace montaz::render
