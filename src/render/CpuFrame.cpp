#include "render/CpuFrame.h"
#include "core/Stabilization.h"
#include "media/SourceFile.h"
#include "render/BackgroundRemoval.h"
#include "render/CaptionRaster.h"
#include "render/ColorOps.h"
#include "render/HdrFrame.h"

#include <QPainter>
#include "render/Geometry.h"

#include "core/Evaluate.h"
#include "media/VideoReader.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <numbers>
#include <stdexcept>
#include <utility>

#if defined(_MSC_VER) && defined(_M_X64) && defined(_MSVC_STL_VERSION)
#include <emmintrin.h>
#endif

extern "C" {
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace montaz::render {
namespace {

constexpr int bytesPerPixel = 4;

void checkAv(int result, const char* operation)
{
    if (result < 0) {
        throw std::runtime_error(media::avError(operation, result));
    }
}

void checkSize(int width, int height, AVPixelFormat format)
{
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("Wymiary klatki muszą być dodatnie.");
    }
    checkAv(av_image_check_size2(width, height, std::numeric_limits<std::int64_t>::max(),
                                format, 0, nullptr),
            "Sprawdzanie rozmiaru klatki (av_image_check_size2)");
}

CpuFrame blackFrame(int width, int height)
{
    checkSize(width, height, AV_PIX_FMT_BGRA);
    if (width > std::numeric_limits<int>::max() / bytesPerPixel) {
        throw std::length_error("Za szeroki wiersz klatki BGRA.");
    }
    CpuFrame result{width, height, width * bytesPerPixel, {}};
    const auto stride = static_cast<std::size_t>(result.stride);
    const auto rows = static_cast<std::size_t>(height);
    if (rows > result.pixels.max_size() / stride) {
        throw std::length_error("Za duży bufor klatki BGRA.");
    }
    try {
        result.pixels.resize(stride * rows);
    } catch (const std::bad_alloc&) {
        throw std::runtime_error("Brak pamięci na klatkę BGRA.");
    }
    for (std::size_t alpha = 3; alpha < result.pixels.size(); alpha += bytesPerPixel) {
        result.pixels[alpha] = 255;
    }
    return result;
}

AVPixelFormat normalizedFormat(AVPixelFormat format)
{
    switch (format) {
    case AV_PIX_FMT_YUVJ420P: return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P: return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P: return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P: return AV_PIX_FMT_YUV440P;
    case AV_PIX_FMT_YUVJ411P: return AV_PIX_FMT_YUV411P;
    default: return format;
    }
}

void checkPlanes(const AVFrame& frame, AVPixelFormat format)
{
    int minimum[4]{};
    checkAv(av_image_fill_linesizes(minimum, format, frame.width),
            "Sprawdzanie szerokości wierszy klatki (av_image_fill_linesizes)");
    std::ptrdiff_t strides[4]{};
    for (int plane = 0; plane < 4; ++plane) {
        const auto stride = static_cast<std::ptrdiff_t>(frame.linesize[plane]);
        if (stride == std::numeric_limits<int>::min()) {
            throw std::invalid_argument("Nieprawidłowy krok wiersza klatki źródłowej.");
        }
        strides[plane] = stride < 0 ? -stride : stride;
        if (minimum[plane] > strides[plane]) {
            throw std::invalid_argument("Za krótki wiersz klatki źródłowej.");
        }
    }
    std::size_t sizes[4]{};
    checkAv(av_image_fill_plane_sizes(sizes, format, frame.height, strides),
            "Sprawdzanie rozmiarów płaszczyzn klatki (av_image_fill_plane_sizes)");
    for (int plane = 0; plane < 4; ++plane) {
        if (sizes[plane] != 0 && !frame.data[plane]) {
            throw std::invalid_argument("Brak płaszczyzny pikseli klatki źródłowej.");
        }
        if (sizes[plane] > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            throw std::length_error("Za duża płaszczyzna klatki źródłowej.");
        }
    }
}

void resolveColor(AVFrame& input, const core::VideoColor& fallback,
                  const AVPixFmtDescriptor& format, bool jpegFormat)
{
    const bool rgb = (format.flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) != 0;
    if (input.color_range == AVCOL_RANGE_UNSPECIFIED) {
        const int range = fallback.range.value_or(AVCOL_RANGE_UNSPECIFIED);
        if (jpegFormat) {
            input.color_range = AVCOL_RANGE_JPEG;
        } else if (range == AVCOL_RANGE_MPEG || range == AVCOL_RANGE_JPEG) {
            input.color_range = static_cast<AVColorRange>(range);
        } else {
            input.color_range = rgb ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        }
    }
    if (rgb) {
        input.colorspace = AVCOL_SPC_RGB;
    } else if (input.colorspace == AVCOL_SPC_UNSPECIFIED) {
        const int matrix = fallback.matrix.value_or(AVCOL_SPC_UNSPECIFIED);
        if (matrix >= AVCOL_SPC_BT709 && matrix != AVCOL_SPC_UNSPECIFIED
            && matrix != AVCOL_SPC_RESERVED && matrix < AVCOL_SPC_NB) {
            input.colorspace = static_cast<AVColorSpace>(matrix);
        } else {
            input.colorspace = input.width >= 1280 || input.height > 576
                ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
        }
    }
}

struct SwsDeleter {
    void operator()(SwsContext* context) const noexcept { sws_free_context(&context); }
};

int samplingExtent(double extent)
{
    const double rounded = std::ceil(extent);
    if (rounded > std::numeric_limits<int>::max()) {
        throw std::length_error("Za duży wymiar obrazu po przeskalowaniu.");
    }
    return static_cast<int>(rounded);
}

struct SamplingSize {
    int width;
    int height;
};

SamplingSize backgroundSamplingSize(const AVFrame& frame)
{
    const double scale = std::min({1.0, double(maxBackgroundExtent) / frame.width,
        double(maxBackgroundExtent) / frame.height,
        std::sqrt(double(maxBackgroundPixels) / (double(frame.width) * frame.height))});
    const int width = std::max(1, static_cast<int>(frame.width * scale));
    const int height = std::max(1, static_cast<int>(frame.height * scale));
    return {width, std::min(height, maxBackgroundPixels / width)};
}

SamplingSize coverSamplingSize(const AVFrame& frame, const FrameGeometry& geometry,
                               int canvasWidth, int canvasHeight)
{
    constexpr int maxExtent = 32768;
    constexpr int maxPixels = 16 * 1024 * 1024;
    const double cosine = std::abs(geometry.cosine);
    const double sine = std::abs(geometry.sine);
    const double visibleWidth = cosine * canvasWidth + sine * canvasHeight;
    const double visibleHeight = sine * canvasWidth + cosine * canvasHeight;

    // Keep source detail along each axis even when only a narrow strip is visible.
    // Bound enlargement by the canvas projected onto the unrotated image axes.
    const auto extent = [](double fullScale, double usefulScale) {
        return samplingExtent(std::min({fullScale, usefulScale, double(maxExtent)}));
    };
    const SamplingSize preferred{
        extent(geometry.scaledWidth, std::max<double>(frame.width, visibleWidth)),
        extent(geometry.scaledHeight, std::max<double>(frame.height, visibleHeight))};
    if (preferred.width <= maxPixels / preferred.height) {
        return preferred;
    }

    // Drop optional enlargement before reducing resolution below source sampling.
    const SamplingSize native{extent(geometry.scaledWidth, frame.width),
                              extent(geometry.scaledHeight, frame.height)};
    if (native.width <= maxPixels / native.height) {
        return native;
    }

    const double reduction = std::sqrt(double(maxPixels) / (double(native.width) * native.height));
    const int width = std::max(1, static_cast<int>(native.width * reduction));
    const int height = std::max(1, static_cast<int>(native.height * reduction));
    return {width, std::min(height, maxPixels / width)};
}

media::AvFrame convertFrame(const AVFrame& frame, int width, int height,
                            const core::VideoColor& fallback)
{
    checkSize(width, height, AV_PIX_FMT_BGRA);
    if (frame.format < 0 || frame.format >= AV_PIX_FMT_NB) {
        throw std::invalid_argument("Nieznany format pikseli klatki źródłowej.");
    }
    const auto originalFormat = static_cast<AVPixelFormat>(frame.format);
    const auto format = normalizedFormat(originalFormat);
    const auto* descriptor = av_pix_fmt_desc_get(format);
    if (!descriptor || (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)
        || !sws_test_format(format, 0)) {
        throw std::invalid_argument("Libswscale nie obsługuje formatu klatki źródłowej na CPU.");
    }
    checkSize(frame.width, frame.height, format);
    checkPlanes(frame, format);

    auto input = media::makeFrame();
    checkAv(av_frame_ref(input.get(), &frame), "Pobieranie klatki źródłowej (av_frame_ref)");
    input->format = format;
    const auto hdr = media::hdrTransfer(*input, fallback);
    if (hdr != core::HdrTransfer::None) {
        if (format != originalFormat && input->color_range == AVCOL_RANGE_UNSPECIFIED) {
            input->color_range = AVCOL_RANGE_JPEG;
        }
        return mapHdrToRec709(*input, fallback, width, height, hdr);
    }
    resolveColor(*input, fallback, *descriptor, format != originalFormat);

    auto output = media::makeFrame();
    output->format = AV_PIX_FMT_BGRA;
    output->width = width;
    output->height = height;
    output->colorspace = AVCOL_SPC_RGB;
    output->color_range = AVCOL_RANGE_JPEG;
    output->color_primaries = input->color_primaries;
    output->color_trc = input->color_trc;
    output->alpha_mode = input->alpha_mode;
    checkAv(av_frame_get_buffer(output.get(), 64),
            "Przydzielanie bufora konwersji BGRA (av_frame_get_buffer)");

    std::unique_ptr<SwsContext, SwsDeleter> scaler(sws_alloc_context());
    if (!scaler) {
        checkAv(AVERROR(ENOMEM), "Tworzenie kontekstu konwersji (sws_alloc_context)");
    }
    scaler->scaler = SWS_SCALE_BILINEAR;
    checkAv(sws_scale_frame(scaler.get(), output.get(), input.get()),
            "Konwersja i skalowanie klatki do BGRA (sws_scale_frame)");
    return output;
}

std::optional<int> frameRotation(const AVFrame& frame)
{
    const auto* sideData = av_frame_get_side_data(&frame, AV_FRAME_DATA_DISPLAYMATRIX);
    std::int32_t matrix[9];
    if (!sideData || !sideData->data || sideData->size < sizeof(matrix)) {
        return std::nullopt;
    }
    std::memcpy(matrix, sideData->data, sizeof(matrix));
    const double counterclockwise = av_display_rotation_get(matrix);
    if (!std::isfinite(counterclockwise)) {
        return std::nullopt;
    }
    return static_cast<int>(std::lround(-counterclockwise));
}

struct VisibleImage {
    int left;
    int top;
    int right;
    int bottom;
};

#if defined(_MSC_VER) && defined(_M_X64) && defined(_MSVC_STL_VERSION)
// SSE2 is part of the Windows x64 baseline. The error bound below assumes the
// MSVC STL interpolation on finite inputs and separate binary64 operations.
#pragma float_control(precise, on, push)
#pragma fp_contract(off)

constexpr auto normalizedBytes = [] {
    std::array<double, 256> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = static_cast<double>(i) / 255.0;
    }
    return values;
}();

void filterOpaquePixel(std::uint8_t* pixel, const std::uint8_t* source,
                       const core::VideoEffects& effects)
{
    const auto color = applyColorEffects({normalizedBytes[source[2]], normalizedBytes[source[1]],
                                          normalizedBytes[source[0]]}, effects);
    pixel[0] = static_cast<std::uint8_t>(std::lround(color.blue * 255.0));
    pixel[1] = static_cast<std::uint8_t>(std::lround(color.green * 255.0));
    pixel[2] = static_cast<std::uint8_t>(std::lround(color.red * 255.0));
}

void compositeOpaqueFiltered(CpuFrame& output, const AVFrame& image, const FrameGeometry& geometry,
                              const VisibleImage& visible, const core::VideoEffects& effects)
{
    const auto zero = _mm_setzero_pd();
    const auto half = _mm_set1_pd(0.5);
    const auto one = _mm_set1_pd(1.0);
    const auto byteMax = _mm_set1_pd(255.0);
    const auto intensity = _mm_set1_pd(effects.effectiveGrayscaleIntensity());
    const auto contrast = _mm_set1_pd(effects.contrast);
    const auto brightness = _mm_set1_pd(effects.brightness);
    const auto redWeight = _mm_set1_pd(grayscaleWeights.red);
    const auto greenWeight = _mm_set1_pd(grayscaleWeights.green);
    const auto blueWeight = _mm_set1_pd(grayscaleWeights.blue);
    const auto signBit = _mm_set1_pd(-0.0);
    const auto tolerance = _mm_set1_pd(1e-12);
    const auto alpha = _mm_set1_epi16(255);

    const int count = visible.right - visible.left;
    const auto sourceX = static_cast<std::size_t>(visible.left - geometry.x) * bytesPerPixel;
    for (int y = visible.top; y < visible.bottom; ++y) {
        auto* pixel = output.pixels.data() + static_cast<std::size_t>(y) * output.stride
            + visible.left * bytesPerPixel;
        const auto* source = image.data[0]
            + static_cast<std::size_t>(y - geometry.y) * image.linesize[0] + sourceX;
        int x = 0;
        for (; x + 1 < count; x += 2, source += 2 * bytesPerPixel, pixel += 2 * bytesPerPixel) {
            const auto blue = _mm_set_pd(normalizedBytes[source[4]], normalizedBytes[source[0]]);
            const auto green = _mm_set_pd(normalizedBytes[source[5]], normalizedBytes[source[1]]);
            const auto red = _mm_set_pd(normalizedBytes[source[6]], normalizedBytes[source[2]]);
            const auto luminance = _mm_add_pd(
                _mm_add_pd(_mm_mul_pd(redWeight, red), _mm_mul_pd(greenWeight, green)),
                _mm_mul_pd(blueWeight, blue));
            auto nearHalf = zero;
            const auto adjust = [&](const __m128d channel) {
                // Compared with MSVC std::lerp (including its fused operation,
                // endpoints and monotonic clamp), the separate subtract/multiply/add
                // differs by at most a few binary64 ulps at unit scale. Contrast
                // <= 2 and scaling to bytes keep the error well below 1e-12.
                const auto mixed = _mm_add_pd(
                    channel, _mm_mul_pd(intensity, _mm_sub_pd(luminance, channel)));
                const auto adjusted = _mm_add_pd(
                    _mm_add_pd(_mm_mul_pd(_mm_sub_pd(mixed, half), contrast), half), brightness);
                const auto scaled = _mm_mul_pd(_mm_min_pd(_mm_max_pd(adjusted, zero), one), byteMax);
                const auto whole = _mm_cvttpd_epi32(scaled);
                // Compare against the exact threshold. Adding 0.5 to scaled
                // could round a value just below the threshold up to an integer.
                const auto threshold = _mm_add_pd(_mm_cvtepi32_pd(whole), half);
                const auto distance = _mm_sub_pd(scaled, threshold);
                nearHalf = _mm_or_pd(nearHalf, _mm_cmple_pd(
                    _mm_andnot_pd(signBit, distance), tolerance));
                const auto roundUp = _mm_castpd_si128(_mm_cmpge_pd(distance, zero));
                const auto increments = _mm_shuffle_epi32(roundUp, _MM_SHUFFLE(2, 0, 2, 0));
                return _mm_sub_epi32(whole, increments);
            };
            const auto b = adjust(blue);
            const auto g = adjust(green);
            const auto r = adjust(red);
            if (_mm_movemask_pd(nearHalf)) {
                filterOpaquePixel(pixel, source, effects);
                filterOpaquePixel(pixel + bytesPerPixel, source + bytesPerPixel, effects);
            } else {
                const auto bg = _mm_packs_epi32(_mm_unpacklo_epi32(b, g), _mm_setzero_si128());
                const auto ra = _mm_unpacklo_epi16(_mm_packs_epi32(r, _mm_setzero_si128()), alpha);
                const auto bgra = _mm_packus_epi16(_mm_unpacklo_epi32(bg, ra), _mm_setzero_si128());
                const auto packed = _mm_cvtsi128_si64(bgra);
                std::memcpy(pixel, &packed, sizeof(packed));
            }
        }
        if (x < count) {
            filterOpaquePixel(pixel, source, effects);
        }
    }
}

#pragma float_control(pop)
#endif

template<bool Filter>
void composite(CpuFrame& output, const AVFrame& image, const FrameGeometry& geometry,
               const VisibleImage& visible, const core::VideoEffects& effects)
{
    const auto filter = Filter ? ColorFilter(effects) : ColorFilter{};
    const double imageScaleX = image.width / geometry.scaledWidth;
    const double imageScaleY = image.height / geometry.scaledHeight;
    const bool premultiplied = image.alpha_mode == AVALPHA_MODE_PREMULTIPLIED;

    for (int y = visible.top; y < visible.bottom; ++y) {
        const auto rowOffset = static_cast<std::size_t>(y) * output.stride;
        auto* pixel = output.pixels.data() + rowOffset + visible.left * bytesPerPixel;
        const double dy = y + 0.5 - geometry.y - geometry.height / 2.0;
        for (int x = visible.left; x < visible.right; ++x, pixel += bytesPerPixel) {
            const double dx = x + 0.5 - geometry.x - geometry.width / 2.0;
            // Cofnięcie obrotu daje współrzędne w obrazie przeskalowanym przez swscale.
            const double u = (geometry.cosine * dx + geometry.sine * dy
                              + geometry.scaledWidth / 2.0) * imageScaleX;
            const double v = (-geometry.sine * dx + geometry.cosine * dy
                              + geometry.scaledHeight / 2.0) * imageScaleY;
            if (u < 0 || v < 0 || u >= image.width || v >= image.height) {
                continue;
            }
            const auto sourceRow = static_cast<std::size_t>(v) * image.linesize[0];
            const auto* source = image.data[0] + sourceRow
                + static_cast<std::size_t>(u) * bytesPerPixel;
            const int alpha = source[3];
            if (alpha == 0) {
                continue;
            }
            const auto blend = [alpha](int foreground, int background) {
                return static_cast<std::uint8_t>(std::min(255, foreground + (background * (255 - alpha) + 127) / 255));
            };
            if constexpr (Filter) {
                // Filtry działają na prostym RGB. Po korekcji wracamy do
                // premultiplikowanego BGRA z tą samą alfą na wejściu do kompozycji.
                const double white = premultiplied ? source[3] : 255.0;
                const auto color = filter.apply({
                    std::min(source[2] / white, 1.0),
                    std::min(source[1] / white, 1.0),
                    std::min(source[0] / white, 1.0)});
                pixel[0] = blend(static_cast<int>(std::lround(color.blue * alpha)), pixel[0]);
                pixel[1] = blend(static_cast<int>(std::lround(color.green * alpha)), pixel[1]);
                pixel[2] = blend(static_cast<int>(std::lround(color.red * alpha)), pixel[2]);
            } else {
                for (int channel = 0; channel < 3; ++channel) {
                    const int foreground = premultiplied ? source[channel]
                        : (source[channel] * alpha + 127) / 255;
                    pixel[channel] = blend(foreground, pixel[channel]);
                }
            }
        }
    }
}

// Inverse-map only visible output pixels. Interpolate premultiplied samples
// so invisible RGB values do not bleed into translucent edges.
void compositeTransformed(CpuFrame& output, const AVFrame& frame, const FrameGeometry& base,
                          const core::VideoTransform& transform, const core::Stream& stream,
                          const core::VideoEffects& effects, core::Fit fit,
                          const core::StabilizationSample& stabilization, const AVFrame* prepared)
{
    const double radians = std::remainder(transform.rotation, 360.0) * std::numbers::pi / 180.0;
    const double c = std::cos(radians);
    const double s = std::sin(radians);
    const double cosine = c * base.cosine - s * base.sine;
    const double sine = s * base.cosine + c * base.sine;
    const double width = base.scaledWidth * transform.scale;
    const double height = base.scaledHeight * transform.scale;
    const bool preservePlacement = prepared && transform.isIdentity() && stabilization.zoom <= 1;
    const double cx = preservePlacement ? base.x + base.width / 2.0 : (0.5 + transform.x) * output.width;
    const double cy = preservePlacement ? base.y + base.height / 2.0 : (0.5 + transform.y) * output.height;
    const bool cover = fit == core::Fit::Cover && !preservePlacement;
    const double cropWidth = output.width * transform.scale;
    const double cropHeight = output.height * transform.scale;
    const double halfWidth = 0.5 * (cover ? std::abs(c) * cropWidth + std::abs(s) * cropHeight
                                         : std::abs(cosine) * width + std::abs(sine) * height);
    const double halfHeight = 0.5 * (cover ? std::abs(s) * cropWidth + std::abs(c) * cropHeight
                                          : std::abs(sine) * width + std::abs(cosine) * height);
    const auto bound = [](double position, int limit) {
        return static_cast<int>(std::clamp(position, 0.0, double(limit)));
    };
    const VisibleImage visible{
        bound(std::floor(cx - halfWidth - 0.5), output.width),
        bound(std::floor(cy - halfHeight - 0.5), output.height),
        bound(std::ceil(cx + halfWidth + 0.5), output.width),
        bound(std::ceil(cy + halfHeight + 0.5), output.height)};
    if (visible.left >= visible.right || visible.top >= visible.bottom) {
        return;
    }

    media::AvFrame converted;
    if (!prepared) {
        auto geometry = base;
        geometry.scaledWidth = std::min(width * stabilization.zoom, double(frame.width));
        geometry.scaledHeight = std::min(height * stabilization.zoom, double(frame.height));
        geometry.cosine = cosine;
        geometry.sine = sine;
        const auto sampling = coverSamplingSize(frame, geometry, output.width, output.height);
        converted = convertFrame(frame, sampling.width, sampling.height, stream.color);
        prepared = converted.get();
    }
    const auto* image = prepared;
    const bool premultiplied = image->alpha_mode == AVALPHA_MODE_PREMULTIPLIED;
    const bool filtered = effects.hasActiveEffects();
    const ColorFilter filter(effects);
    const double imageScaleX = image->width / (width * stabilization.zoom);
    const double imageScaleY = image->height / (height * stabilization.zoom);
    const double sampleOffsetX = stabilization.x * image->width;
    const double sampleOffsetY = stabilization.y * image->height;
    const double zoomMarginX = (stabilization.zoom - 1) * width / 2;
    const double zoomMarginY = (stabilization.zoom - 1) * height / 2;
    for (int y = visible.top; y < visible.bottom; ++y) {
        auto* pixel = output.pixels.data() + std::size_t(y) * output.stride + visible.left * bytesPerPixel;
        const double dy = y + 0.5 - cy;
        for (int x = visible.left; x < visible.right; ++x, pixel += bytesPerPixel) {
            const double dx = x + 0.5 - cx;
            const double u = cosine * dx + sine * dy;
            const double v = -sine * dx + cosine * dy;
            double edgeDistance = std::min(width / 2 - std::abs(u), height / 2 - std::abs(v));
            if (cover) {
                edgeDistance = std::min({edgeDistance, cropWidth / 2 - std::abs(c * dx + s * dy),
                    cropHeight / 2 - std::abs(-s * dx + c * dy)});
            }
            const double coverage = std::clamp(edgeDistance + 0.5, 0.0, 1.0);
            if (coverage == 0) {
                continue;
            }
            const double sx = std::clamp((u + width / 2 + zoomMarginX) * imageScaleX - 0.5 - sampleOffsetX,
                                         0.0, double(image->width - 1));
            const double sy = std::clamp((v + height / 2 + zoomMarginY) * imageScaleY - 0.5 - sampleOffsetY,
                                         0.0, double(image->height - 1));
            const int left = static_cast<int>(sx);
            const int top = static_cast<int>(sy);
            const int right = std::min(left + 1, image->width - 1);
            const int bottom = std::min(top + 1, image->height - 1);
            const double fx = sx - left;
            const double fy = sy - top;
            const auto* row0 = image->data[0] + std::size_t(top) * image->linesize[0];
            const auto* row1 = image->data[0] + std::size_t(bottom) * image->linesize[0];
            const std::array samples{row0 + left * bytesPerPixel, row0 + right * bytesPerPixel,
                                     row1 + left * bytesPerPixel, row1 + right * bytesPerPixel};
            const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
            double alpha = 0;
            std::array<double, 3> color{};
            for (std::size_t i = 0; i < samples.size(); ++i) {
                const double opacity = samples[i][3] / 255.0;
                alpha += weights[i] * opacity;
                for (int channel = 0; channel < 3; ++channel) {
                    const double component = samples[i][channel] / 255.0;
                    color[channel] += weights[i] * (premultiplied ? std::min(component, opacity)
                                                                 : component * opacity);
                }
            }
            if (alpha <= 0) {
                continue;
            }
            if (filtered) {
                const auto rgb = filter.apply({color[2] / alpha, color[1] / alpha, color[0] / alpha});
                color = {rgb.blue * alpha, rgb.green * alpha, rgb.red * alpha};
            }
            const double backgroundWeight = 1 - alpha * coverage;
            for (int channel = 0; channel < 3; ++channel) {
                pixel[channel] = static_cast<std::uint8_t>(std::lround(
                    std::clamp(255 * color[channel] * coverage + pixel[channel] * backgroundWeight, 0.0, 255.0)));
            }
        }
    }
}

CpuFrame render(const AVFrame& frame, int width, int height, int rotationDegrees,
                const core::Stream& stream, const core::VideoEffects& effects = {},
                core::Fit fit = core::Fit::Contain, CpuFrame output = {},
                const core::VideoTransform& transform = {}, const core::StabilizationSample& stabilization = {},
                const core::BackgroundRemoval& background = {}, std::optional<core::Fit> fitOverride = {})
{
    const auto sar = frame.sample_aspect_ratio;
    const bool hasFrameSar = sar.num > 0 && sar.den > 0;
    const bool hasStreamSar = stream.sarNum > 0 && stream.sarDen > 0;
    fit = fitOverride.value_or(fit);
    // Ruch kadru korzysta z dokładnych proporcji także przy podglądzie w niższej rozdzielczości.
    const auto geometry = frameGeometry(frame.width, frame.height,
        hasFrameSar ? sar.num : (hasStreamSar ? stream.sarNum : 1),
        hasFrameSar ? sar.den : (hasStreamSar ? stream.sarDen : 1),
        rotationDegrees, width, height, fit, !fitOverride || transform.isIdentity());

    checkSize(width, height, AV_PIX_FMT_BGRA);
    if (output.pixels.empty()) {
        output = blackFrame(width, height);
    }
    media::AvFrame masked;
    if (background.active()) {
        if (!background.isValid()) {
            throw std::invalid_argument("Nieprawidłowe ustawienia usuwania tła.");
        }
        const auto size = backgroundSamplingSize(frame);
        masked = convertFrame(frame, size.width, size.height, stream.color);
        // Zachowaj COW także wtedy, gdy swscale zwróci referencję do płaszczyzny
        // wejścia, np. dla BGRA bez zmiany rozmiaru.
        checkAv(av_frame_make_writable(masked.get()), "Przygotowanie klatki do nałożenia maski");
        if (const auto* warning = applyBackgroundMask(*masked, background, geometry.cosine, geometry.sine)) {
            output.backgroundWarning = warning;
            masked.reset();
        }
    }
    const bool resampleMask = masked && (geometry.rotationDegrees % 90 != 0
        || geometry.scaledWidth != masked->width || geometry.scaledHeight != masked->height);
    if (!transform.isIdentity() || stabilization.zoom > 1 || resampleMask) {
        if (!transform.isValid()) {
            throw std::invalid_argument("Nieprawidłowa transformacja obrazu.");
        }
        compositeTransformed(output, frame, geometry, transform, stream, effects, fit, stabilization, masked.get());
        return output;
    }
    const auto sampling = fit == core::Fit::Cover
        ? coverSamplingSize(frame, geometry, width, height)
        : SamplingSize{samplingExtent(geometry.scaledWidth), samplingExtent(geometry.scaledHeight)};
    const bool hasMask = bool(masked);
    const auto image = hasMask ? std::move(masked) : convertFrame(frame, sampling.width, sampling.height, stream.color);
    const VisibleImage visible{std::max(0, geometry.x), std::max(0, geometry.y),
                               std::min(width, geometry.x + geometry.width),
                               std::min(height, geometry.y + geometry.height)};
    const auto* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format));
    const bool opaqueOneToOne = !hasMask && !(format->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_PAL))
        && geometry.rotationDegrees == 0
        && geometry.scaledWidth == image->width && geometry.scaledHeight == image->height
        && geometry.width == image->width && geometry.height == image->height;
    if (effects.hasActiveEffects()) {
#if defined(_MSC_VER) && defined(_M_X64) && defined(_MSVC_STL_VERSION)
        if (opaqueOneToOne && !effects.hasColorCorrection() && !effects.hasActiveLut() && effects.isValid()) {
            compositeOpaqueFiltered(output, *image, geometry, visible, effects);
            return output;
        }
#endif
        composite<true>(output, *image, geometry, visible, effects);
        return output;
    }
    if (opaqueOneToOne) {
        const auto rowBytes = static_cast<std::size_t>(visible.right - visible.left) * bytesPerPixel;
        const auto sourceX = static_cast<std::size_t>(visible.left - geometry.x) * bytesPerPixel;
        for (int y = visible.top; y < visible.bottom; ++y) {
            const auto offset = static_cast<std::size_t>(y) * output.stride
                + static_cast<std::size_t>(visible.left) * bytesPerPixel;
            std::memcpy(output.pixels.data() + offset,
                        image->data[0] + static_cast<std::size_t>(y - geometry.y) * image->linesize[0]
                            + sourceX, rowBytes);
        }
        return output;
    }
    composite<false>(output, *image, geometry, visible, effects);
    return output;
}

void blurTransition(CpuFrame& image, int radius)
{
    if (radius == 0) {
        return;
    }
    std::vector<std::uint8_t> scratch(std::size_t(std::max(image.width, image.height)) * bytesPerPixel);
    const auto pass = [&](bool vertical) {
        const int length = vertical ? image.height : image.width;
        const int lines = vertical ? image.width : image.height;
        const auto step = vertical ? image.stride : bytesPerPixel;
        const auto lineStep = vertical ? bytesPerPixel : image.stride;
        for (int line = 0; line < lines; ++line) {
            auto* start = image.pixels.data() + std::size_t(line) * lineStep;
            for (int i = 0; i < length; ++i) {
                std::memcpy(scratch.data() + std::size_t(i) * bytesPerPixel,
                            start + std::size_t(i) * step, bytesPerPixel);
            }
            const auto sample = [&](int position) {
                return scratch.data()
                    + std::size_t(std::clamp(position, 0, length - 1)) * bytesPerPixel;
            };
            std::array<int, 3> sums{};
            for (int i = -radius; i <= radius; ++i) {
                for (int c = 0; c < 3; ++c) {
                    sums[c] += sample(i)[c];
                }
            }
            for (int i = 0; i < length; ++i) {
                auto* pixel = start + std::size_t(i) * step;
                const auto* added = sample(i + radius + 1);
                const auto* removed = sample(i - radius);
                for (int c = 0; c < 3; ++c) {
                    pixel[c] = static_cast<std::uint8_t>(sums[c] / (radius * 2 + 1));
                    sums[c] += added[c] - removed[c];
                }
            }
        }
    };
    pass(false);
    pass(true);
}

void blendTransition(CpuFrame& from, CpuFrame& to, int kind, double progress)
{
    progress = std::clamp(progress, 0.0, 1.0);
    if (kind == 2) {
        const int shift = static_cast<int>(std::lround(from.width * progress));
        const auto moved = std::size_t(shift) * bytesPerPixel;
        for (int y = 0; y < from.height; ++y) {
            const auto offset = std::size_t(y) * from.stride;
            auto* row = from.pixels.data() + offset;
            const auto kept = std::size_t(from.stride) - moved;
            std::memmove(row, row + moved, kept);
            std::memcpy(row + kept, to.pixels.data() + offset, moved);
        }
        return;
    }
    if (kind == 3) {
        const double strength = 1.0 - std::abs(2.0 * progress - 1.0);
        const int radius = static_cast<int>(std::lround(strength * std::min(from.width, from.height) / 45));
        blurTransition(from, radius);
        blurTransition(to, radius);
    }
    const int weight = static_cast<int>(std::lround(256 * progress));
    for (std::size_t i = 0; i < from.pixels.size(); ++i) {
        from.pixels[i] = static_cast<std::uint8_t>(
            (from.pixels[i] * (256 - weight) + to.pixels[i] * weight + 128) / 256);
    }
}

} // namespace

CpuFrame renderCpuFrame(const AVFrame& frame, int width, int height,
                        std::optional<int> rotationDegrees)
{
    const int degrees = rotationDegrees ? *rotationDegrees : frameRotation(frame).value_or(0);
    return render(frame, width, height, degrees, {});
}

int videoFrameRotation(const media::VideoFrame& frame)
{
    return frame.image ? frameRotation(*frame.image).value_or(frame.rotationDegrees) : frame.rotationDegrees;
}

CpuFrame renderCpuFrame(const media::VideoFrame& frame, int width, int height)
{
    if (!frame.image) {
        throw std::invalid_argument("Brak zdekodowanego obrazu do renderowania.");
    }
    const int degrees = videoFrameRotation(frame);
    return render(*frame.image, width, height, degrees, {});
}

CpuFrame renderCpuFrame(const core::FramePlan& plan, const AVFrame* frame)
{
    return renderCpuFrame(plan, frame, true);
}

CpuFrame renderCpuFrame(const core::FramePlan& plan, const AVFrame* frame, bool drawCaptions)
{
    return compositeCpuFrame(plan, frame, drawCaptions, {});
}

namespace {

const AVFrame* imageOf(const AVFrame& frame) { return &frame; }
const AVFrame* imageOf(const media::VideoFrame& frame) { return frame.image.get(); }

core::StabilizationSample correctionFor(const core::PlannedVideo& video, const AVFrame&)
{
    if (video.stabilization.curve) {
        throw std::invalid_argument("Stabilizacja wymaga indeksu i czasu zdekodowanej klatki.");
    }
    return {};
}

core::StabilizationSample correctionFor(const core::PlannedVideo& video, const media::VideoFrame& frame)
{
    const auto& curve = video.stabilization.curve;
    if (!curve || !frame.presentationUs || frame.streamIndex != curve->streamIndex) {
        return {};
    }
    const auto* sample = curve->at(frame.presentationIndex, *frame.presentationUs);
    if (!sample || sample->zoom <= 1) {
        return {};
    }
    const auto& stamp = video.clip.fileStamp;
    if (stamp ? *stamp != curve->stamp : !media::checkSourceFile(video.clip.sourcePath, curve->stamp).stamp) {
        return {};
    }
    return *sample;
}

template<typename Frame>
CpuFrame renderPlanned(const core::PlannedVideo& video, const core::Profile& profile,
                       const Frame& frame, CpuFrame output = {})
{
    return render(*imageOf(frame), profile.width, profile.height, video.geometry.rotationDegrees,
                  video.clip.stream, video.effects, profile.fit, std::move(output), video.transform,
                  correctionFor(video, frame), video.backgroundRemoval, video.fitOverride);
}

template<typename Frame, typename LayerReader>
CpuFrame compositePlanned(const core::FramePlan& plan, const Frame* frame, bool drawCaptions,
                          const LayerReader& readLayer)
{
    const auto& profile = plan.profile;
    CpuFrame output;
    if (plan.video) {
        if (!frame || !imageOf(*frame)) {
            throw std::invalid_argument("Brak zdekodowanego obrazu wymaganego przez plan klatki.");
        }
        output = renderPlanned(*plan.video, profile, *frame);
    } else {
        output = blackFrame(profile.width, profile.height);
    }
    if (plan.transition) {
        if (!readLayer) {
            throw std::invalid_argument("Brak czytnika obrazu przejścia.");
        }
        const auto& incoming = plan.transition->incoming;
        CpuFrame target;
        if (const auto image = readLayer(incoming.clip, plan.videoLayers.size())) {
            target = renderPlanned(incoming, profile, *image);
        } else {
            target = blackFrame(profile.width, profile.height);
        }
        if (target.backgroundWarning) {
            output.backgroundWarning = target.backgroundWarning;
        }
        blendTransition(output, target, plan.transition->kind, plan.transition->progress);
    }
    for (std::size_t i = 0; i < plan.videoLayers.size(); ++i) {
        if (const auto& layer = plan.videoLayers[i]) {
            if (!readLayer) {
                throw std::invalid_argument("Brak czytnika warstw obrazu.");
            }
            if (const auto image = readLayer(layer->clip, i)) {
                output = renderPlanned(*layer, profile, *image, std::move(output));
            }
        }
    }
    if (drawCaptions && !plan.captions.empty()) {
        const auto layer = rasterizeCaptions({output.width, output.height}, plan.captions);
        if (!layer.isNull()) {
            QImage target(output.pixels.data(), output.width, output.height, output.stride, QImage::Format_RGB32);
            QPainter painter(&target);
            painter.drawImage(0, 0, layer);
        }
    }
    return output;
}

} // namespace

CpuFrame compositeCpuFrame(const core::FramePlan& plan, const AVFrame* frame, bool drawCaptions,
                           const VideoLayerReader& readLayer)
{
    return compositePlanned(plan, frame, drawCaptions, readLayer);
}

CpuFrame compositeDecodedCpuFrame(const core::FramePlan& plan, const media::VideoFrame* frame,
                                 bool drawCaptions, const DecodedVideoLayerReader& readLayer)
{
    return compositePlanned(plan, frame, drawCaptions, readLayer);
}

CpuFrame renderCpuFrame(const core::FramePlan& plan, const media::VideoFrame& frame)
{
    return renderCpuFrame(plan, frame, true);
}

CpuFrame renderCpuFrame(const core::FramePlan& plan, const media::VideoFrame& frame, bool drawCaptions)
{
    if (plan.video) {
        const int streamIndex = plan.video->clip.stream.index;
        if (streamIndex >= 0 && frame.streamIndex >= 0 && frame.streamIndex != streamIndex) {
            throw std::invalid_argument("Zdekodowana klatka pochodzi z innego strumienia niż plan.");
        }
    }
    return compositeDecodedCpuFrame(plan, &frame, drawCaptions, {});
}

} // namespace montaz::render
