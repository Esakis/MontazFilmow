#include "render/BackgroundRemoval.h"

#include "core/Project.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>

extern "C" {
#include <libavutil/frame.h>
}

#if defined(MONTAZ_HAS_ONNXRUNTIME_C_API)
#include <Windows.h>
#include <onnxruntime_c_api.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>

#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <vector>
#endif

namespace montaz::render {
namespace {

constexpr int channels = 4;

float smoothMask(float sample, float low, float high)
{
    if (high == low) {
        return sample > low ? 1.0f : 0.0f;
    }
    const float t = std::clamp((sample - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

template<typename Mask>
void multiplyAlpha(AVFrame& image, const Mask& mask)
{
    const bool premultiplied = image.alpha_mode == AVALPHA_MODE_PREMULTIPLIED;
    for (int y = 0; y < image.height; ++y) {
        auto* pixel = image.data[0] + std::size_t(y) * image.linesize[0];
        for (int x = 0; x < image.width; ++x, pixel += channels) {
            const int alpha = pixel[3];
            if (alpha == 0) {
                continue;
            }
            const float factor = mask(pixel, x, y);
            if (factor == 1.0f) {
                continue;
            }
            pixel[3] = static_cast<std::uint8_t>(alpha * factor + 0.5f);
            if (premultiplied) {
                for (int c = 0; c < 3; ++c) {
                    pixel[c] = static_cast<std::uint8_t>(pixel[c] * factor + 0.5f);
                }
            }
        }
    }
}

void keyColor(AVFrame& image, const core::BackgroundRemoval& settings)
{
    unsigned rgb = 0;
    std::from_chars(settings.color.data() + 1, settings.color.data() + 7, rgb, 16);
    const std::array key{float(rgb & 255), float((rgb >> 8) & 255), float(rgb >> 16)};
    const bool premultiplied = image.alpha_mode == AVALPHA_MODE_PREMULTIPLIED;
    // Odległość RGB jest znormalizowana przekątną sześcianu barw.
    constexpr float maxDistance = 441.672956f; // sqrt(3) * 255
    const float low = static_cast<float>(settings.threshold) * maxDistance;
    const float high = static_cast<float>(std::min(settings.threshold + settings.softness, 1.0)) * maxDistance;
    multiplyAlpha(image, [&](const std::uint8_t* pixel, int, int) {
        const float scale = premultiplied ? 255.0f / pixel[3] : 1.0f;
        const float blue = std::min(pixel[0] * scale, 255.0f) - key[0];
        const float green = std::min(pixel[1] * scale, 255.0f) - key[1];
        const float red = std::min(pixel[2] * scale, 255.0f) - key[2];
        const float squared = blue * blue + green * green + red * red;
        if (squared <= low * low) {
            return 0.0f;
        }
        if (squared >= high * high) {
            return 1.0f;
        }
        return smoothMask(std::sqrt(squared), low, high);
    });
}

#if defined(MONTAZ_HAS_ONNXRUNTIME_C_API)

constexpr int modelExtent = 192;
constexpr std::size_t modelPixels = modelExtent * modelExtent;
constexpr std::array<std::int64_t, 4> inputShape{1, 3, modelExtent, modelExtent};
constexpr auto modelPath = "human_segmentation_pphumanseg_2023mar.onnx";
constexpr auto inferenceWarning = "Usuwanie tła osoby: model zwrócił nieprawidłową maskę. Efekt pominięto.";
constexpr auto modelWarning = "Pominięto usuwanie tła osoby. Sprawdź model ONNX w folderze segmentation.";
constexpr auto runtimeWarning = "Pominięto usuwanie tła osoby. Sprawdź onnxruntime.dll w folderze segmentation.";

struct Position {
    float x;
    float y;
};

struct UprightImage {
    float cosine;
    float sine;
    float halfWidth;
    float halfHeight;
    float width;
    float height;

    Position sourcePosition(int x, int y) const
    {
        const float dx = ((x + 0.5f) / modelExtent - 0.5f) * width;
        const float dy = ((y + 0.5f) / modelExtent - 0.5f) * height;
        return {cosine * dx + sine * dy + halfWidth - 0.5f,
               -sine * dx + cosine * dy + halfHeight - 0.5f};
    }

    Position maskPosition(int x, int y, int maskWidth, int maskHeight) const
    {
        const float dx = x + 0.5f - halfWidth;
        const float dy = y + 0.5f - halfHeight;
        return {((cosine * dx - sine * dy) / width + 0.5f) * maskWidth - 0.5f,
                ((sine * dx + cosine * dy) / height + 0.5f) * maskHeight - 0.5f};
    }
};

struct AxisSample {
    int lo;
    int hi;
    float fraction;
};

AxisSample sampleAxis(float coord, int extent)
{
    const float clamped = std::clamp(coord, 0.0f, float(extent - 1));
    const int lo = static_cast<int>(clamped);
    return {lo, std::min(lo + 1, extent - 1), clamped - lo};
}

template<typename Sample>
float bilinear(AxisSample x, AxisSample y, const Sample& sample)
{
    return std::lerp(std::lerp(sample(x.lo, y.lo), sample(x.hi, y.lo), x.fraction),
                     std::lerp(sample(x.lo, y.hi), sample(x.hi, y.hi), x.fraction), y.fraction);
}

void prepareInput(const AVFrame& image, const UprightImage& upright, std::vector<float>& input)
{
    const bool premultiplied = image.alpha_mode == AVALPHA_MODE_PREMULTIPLIED;
    for (int y = 0; y < modelExtent; ++y) {
        for (int x = 0; x < modelExtent; ++x) {
            const auto point = upright.sourcePosition(x, y);
            const auto sx = sampleAxis(point.x, image.width);
            const auto sy = sampleAxis(point.y, image.height);
            for (int c = 0; c < 3; ++c) {
                float component = 0.0f;
                if (point.x >= -0.5f && point.x <= image.width - 0.5f
                    && point.y >= -0.5f && point.y <= image.height - 0.5f) {
                    component = bilinear(sx, sy, [&](int px, int py) {
                        const auto* pixel = image.data[0] + std::size_t(py) * image.linesize[0] + px * channels;
                        if (!premultiplied) {
                            return float(pixel[2 - c]);
                        }
                        return pixel[3] ? std::min(pixel[2 - c] * 255.0f / pixel[3], 255.0f) : 0.0f;
                    });
                }
                input[c * modelPixels + y * modelExtent + x] = std::round(component) / 127.5f - 1.0f;
            }
        }
    }
}

struct LibraryDeleter {
    void operator()(std::remove_pointer_t<HMODULE>* module) const noexcept { FreeLibrary(module); }
};

class PersonSession {
public:
    PersonSession()
        : module_(loadRuntime()), api_(getApi(module_.get())),
          env_(nullptr, api_.ReleaseEnv), session_(nullptr, api_.ReleaseSession),
          memory_(nullptr, api_.ReleaseMemoryInfo)
    {
        const QDir bundle(QCoreApplication::applicationDirPath() + QStringLiteral("/segmentation"));
        QFile model(bundle.filePath(QString::fromLatin1(modelPath)));
        constexpr qint64 maxModelBytes = 16 * 1024 * 1024;
        if (!model.open(QIODevice::ReadOnly) || model.size() <= 0 || model.size() > maxModelBytes) {
            throw modelWarning;
        }
        const auto bytes = model.read(maxModelBytes + 1);
        if (model.error() != QFileDevice::NoError || bytes.isEmpty() || bytes.size() > maxModelBytes
            || bytes.size() != model.size()) {
            throw modelWarning;
        }

        OrtEnv* env = nullptr;
        check(api_.CreateEnv(ORT_LOGGING_LEVEL_FATAL, "MontazFilmow", &env), runtimeWarning);
        env_.reset(env);
        check(api_.DisableTelemetryEvents(env_.get()), runtimeWarning);
        OrtSessionOptions* options = nullptr;
        check(api_.CreateSessionOptions(&options), runtimeWarning);
        const std::unique_ptr<OrtSessionOptions, decltype(OrtApi::ReleaseSessionOptions)>
            sessionOptions(options, api_.ReleaseSessionOptions);
        // Domyślny dostawca CPU. Jedna sesja i jedno wywołanie naraz.
        check(api_.SetSessionExecutionMode(options, ORT_SEQUENTIAL), runtimeWarning);
        check(api_.SetIntraOpNumThreads(options, 1), runtimeWarning);
        check(api_.DisableCpuMemArena(options), runtimeWarning);
        OrtSession* session = nullptr;
        check(api_.CreateSessionFromArray(env_.get(), bytes.constData(), bytes.size(), options, &session), modelWarning);
        session_.reset(session);
        OrtMemoryInfo* memory = nullptr;
        check(api_.CreateCpuMemoryInfo(OrtDeviceAllocator, OrtMemTypeDefault, &memory), runtimeWarning);
        memory_.reset(memory);

        if (shape(false) != inputShape) {
            throw modelWarning;
        }
        outputShape_ = shape(true);
        if (outputShape_[0] != 1 || outputShape_[1] != 2
            || outputShape_[2] < 1 || outputShape_[2] > modelExtent
            || outputShape_[3] < 1 || outputShape_[3] > modelExtent) {
            throw modelWarning;
        }
        inputName_ = tensorName(false);
        outputName_ = tensorName(true);
        input_.resize(3 * modelPixels);
    }

    void apply(AVFrame& image, const UprightImage& upright, const core::BackgroundRemoval& settings)
    {
        const int rows = static_cast<int>(outputShape_[2]);
        const int columns = static_cast<int>(outputShape_[3]);
        const int planeSize = rows * columns;
        std::vector<float> output(2 * planeSize, -1.0f);
        {
            const std::lock_guard lock(mutex_);
            prepareInput(image, upright, input_);
            const auto inputTensor = tensor(input_, inputShape);
            const auto outputTensor = tensor(output, outputShape_);
            const OrtValue* inputValue = inputTensor.get();
            OrtValue* outputValue = outputTensor.get();
            const char* inputName = inputName_.c_str();
            const char* outputName = outputName_.c_str();
            check(api_.Run(session_.get(), nullptr, &inputName, &inputValue, 1, &outputName, 1, &outputValue),
                  inferenceWarning);
        }
        if (!std::ranges::all_of(output, [](float p) { return p >= 0.0f && p <= 1.0f; })) {
            throw inferenceWarning;
        }

        const auto* person = output.data() + planeSize;
        const float threshold = static_cast<float>(settings.threshold);
        const float halfSoftness = static_cast<float>(settings.softness * 0.5);
        const float low = std::max(0.0f, threshold - halfSoftness);
        const float high = std::min(1.0f, threshold + halfSoftness);
        multiplyAlpha(image, [&](const std::uint8_t*, int x, int y) {
            const auto point = upright.maskPosition(x, y, columns, rows);
            const float p = bilinear(sampleAxis(point.x, columns), sampleAxis(point.y, rows),
                                     [&](int px, int py) { return person[py * columns + px]; });
            return smoothMask(p, low, high);
        });
    }

private:
    static HMODULE loadRuntime()
    {
        const auto directory = QCoreApplication::applicationDirPath();
        if (directory.isEmpty() || !QDir::isAbsolutePath(directory)) {
            throw runtimeWarning;
        }
        const auto dll = QDir::toNativeSeparators(QDir(directory).filePath(
            QStringLiteral("segmentation/onnxruntime.dll"))).toStdWString();
        const auto module = LoadLibraryExW(dll.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            throw runtimeWarning;
        }
        return module;
    }

    static const OrtApi& getApi(HMODULE module)
    {
        using GetApiBase = decltype(&OrtGetApiBase);
        const auto entry = reinterpret_cast<GetApiBase>(GetProcAddress(module, "OrtGetApiBase"));
        const auto* base = entry ? entry() : nullptr;
        const auto* api = base ? base->GetApi(ORT_API_VERSION) : nullptr;
        if (!api) {
            throw runtimeWarning;
        }
        return *api;
    }

    void check(OrtStatus* status, const char* warning) const
    {
        if (status) {
            api_.ReleaseStatus(status);
            throw warning;
        }
    }

    std::array<std::int64_t, 4> shape(bool output) const
    {
        const auto countOf = output ? api_.SessionGetOutputCount : api_.SessionGetInputCount;
        const auto typeOf = output ? api_.SessionGetOutputTypeInfo : api_.SessionGetInputTypeInfo;
        std::size_t count = 0;
        check(countOf(session_.get(), &count), modelWarning);
        if (count != 1) {
            throw modelWarning;
        }
        OrtTypeInfo* type = nullptr;
        check(typeOf(session_.get(), 0, &type), modelWarning);
        const std::unique_ptr<OrtTypeInfo, decltype(OrtApi::ReleaseTypeInfo)> typeInfo(type, api_.ReleaseTypeInfo);
        const OrtTensorTypeAndShapeInfo* info = nullptr;
        check(api_.CastTypeInfoToTensorInfo(type, &info), modelWarning);
        if (!info) {
            throw modelWarning;
        }
        ONNXTensorElementDataType elementType{};
        std::size_t rank = 0;
        check(api_.GetTensorElementType(info, &elementType), modelWarning);
        check(api_.GetDimensionsCount(info, &rank), modelWarning);
        std::array<std::int64_t, 4> dimensions{};
        if (elementType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || rank != dimensions.size()) {
            throw modelWarning;
        }
        check(api_.GetDimensions(info, dimensions.data(), dimensions.size()), modelWarning);
        return dimensions;
    }

    std::string tensorName(bool output) const
    {
        OrtAllocator* allocator = nullptr;
        check(api_.GetAllocatorWithDefaultOptions(&allocator), runtimeWarning);
        const auto nameOf = output ? api_.SessionGetOutputName : api_.SessionGetInputName;
        char* name = nullptr;
        check(nameOf(session_.get(), 0, allocator, &name), modelWarning);
        const auto freeName = [allocator](char* value) { allocator->Free(allocator, value); };
        const std::unique_ptr<char, decltype(freeName)> ownedName(name, freeName);
        return std::string(ownedName.get());
    }

    using Tensor = std::unique_ptr<OrtValue, decltype(OrtApi::ReleaseValue)>;
    Tensor tensor(std::vector<float>& data, const std::array<std::int64_t, 4>& dimensions) const
    {
        OrtValue* value = nullptr;
        check(api_.CreateTensorWithDataAsOrtValue(memory_.get(), data.data(), data.size() * sizeof(float),
                  dimensions.data(), dimensions.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &value),
              inferenceWarning);
        return Tensor(value, api_.ReleaseValue);
    }

    std::unique_ptr<std::remove_pointer_t<HMODULE>, LibraryDeleter> module_;
    const OrtApi& api_;
    std::unique_ptr<OrtEnv, decltype(OrtApi::ReleaseEnv)> env_;
    std::unique_ptr<OrtSession, decltype(OrtApi::ReleaseSession)> session_;
    std::unique_ptr<OrtMemoryInfo, decltype(OrtApi::ReleaseMemoryInfo)> memory_;
    std::array<std::int64_t, 4> outputShape_{};
    std::string inputName_;
    std::string outputName_;
    std::mutex mutex_;
    std::vector<float> input_;
};

const char* maskPerson(AVFrame& image, const core::BackgroundRemoval& settings, double cosine, double sine)
{
    struct CachedSession {
        std::optional<PersonSession> session;
        const char* warning = nullptr;

        CachedSession()
        {
            try {
                session.emplace();
            } catch (const char* reason) {
                warning = reason;
            } catch (...) {
                warning = modelWarning;
            }
        }
    };
    static CachedSession cache;
    if (!cache.session) {
        return cache.warning;
    }
    const auto c = static_cast<float>(cosine);
    const auto s = static_cast<float>(sine);
    const UprightImage upright{c, s, image.width * 0.5f, image.height * 0.5f,
        std::abs(c) * image.width + std::abs(s) * image.height,
        std::abs(s) * image.width + std::abs(c) * image.height};
    try {
        cache.session->apply(image, upright, settings);
        return nullptr;
    } catch (const char* reason) {
        return reason;
    } catch (...) {
        return inferenceWarning;
    }
}
#endif

} // namespace

const char* applyBackgroundMask(AVFrame& image, const core::BackgroundRemoval& settings,
                                double cosine, double sine)
{
    if (settings.mode == core::BackgroundMode::Color) {
        keyColor(image, settings);
    }
    if (settings.mode == core::BackgroundMode::Person) {
#if defined(MONTAZ_HAS_ONNXRUNTIME_C_API)
        return maskPerson(image, settings, cosine, sine);
#else
        return "Usuwanie tła osoby: w tej kompilacji brakuje obsługi ONNX Runtime. Efekt pominięto.";
#endif
    }
    return nullptr;
}

} // namespace montaz::render
