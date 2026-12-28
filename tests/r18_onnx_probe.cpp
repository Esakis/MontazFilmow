#include <onnxruntime_cxx_api.h>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <vector>

int wmain(int argc, wchar_t **argv)
{
    if (argc != 4) return 2;
    try {
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "r18-probe");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(4);
        Ort::Session session(env, argv[1], options);
        Ort::AllocatorWithDefaultOptions allocator;
        auto inputName = session.GetInputNameAllocated(0, allocator);
        auto outputName = session.GetOutputNameAllocated(0, allocator);
        auto inputShape = session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        auto outputShape = session.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        std::cout << "runtime=" << OrtGetApiBase()->GetVersionString() << " input=" << inputName.get();
        for (auto dim : inputShape) std::cout << ' ' << dim;
        std::cout << " output=" << outputName.get();
        for (auto dim : outputShape) std::cout << ' ' << dim;
        std::cout << '\n';
        if (inputShape != std::vector<std::int64_t>({1, 3, 192, 192}) ||
            outputShape != std::vector<std::int64_t>({1, 2, 192, 192})) return 3;
        std::vector<float> input(3 * 192 * 192);
        std::ifstream file(argv[2], std::ios::binary);
        if (!file.read(reinterpret_cast<char *>(input.data()), input.size() * sizeof(float))) return 4;
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), inputShape.data(), inputShape.size());
        const char *inputNames[] = {inputName.get()};
        const char *outputNames[] = {outputName.get()};
        auto output = session.Run(Ort::RunOptions{nullptr}, inputNames, &tensor, 1, outputNames, 1);
        const auto info = output[0].GetTensorTypeAndShapeInfo();
        if (info.GetElementCount() != 2 * 192 * 192) return 5;
        std::ofstream result(argv[3], std::ios::binary);
        result.write(reinterpret_cast<const char *>(output[0].GetTensorData<float>()), info.GetElementCount() * sizeof(float));
        return result ? 0 : 6;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
