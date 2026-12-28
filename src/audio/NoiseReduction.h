#pragma once

#include "audio/AudioReader.h"

#include <array>
#include <complex>
#include <functional>

namespace montaz::audio {

// Okna i profil szumu są zakotwiczone w pierwszej próbce klipu po mapowaniu czasu.
// Po nieudanym odczycie wywołujący musi wyczyścić stan przed ponowną próbą.
class NoiseReduction {
public:
    using MappedRead = std::function<AudioReadResult(std::int64_t, std::span<float>)>;

    void reset() noexcept;
    [[nodiscard]] AudioReadResult read(std::int64_t first, std::int64_t clipFrames, double strength,
        std::span<float> destination, const MappedRead& readMapped,
        std::stop_token shutdown, std::stop_token request);

private:
    using Sample = std::int64_t;
    static constexpr int fftSize = 1024;
    static constexpr int hop = fftSize / 2;
    static constexpr int bins = fftSize / 2 + 1;
    static constexpr int channels = AudioReader::channelCount;
    static_assert(channels == 2);
    static constexpr int profileStep = 16;
    static constexpr int profileRadius = 24;
    static constexpr int retainedSpectra = profileStep + 2 * profileRadius;

    using Spectrum = std::array<std::complex<float>, fftSize>;
    using Power = std::array<float, bins>;
    struct Frame {
        Spectrum stereo;
        Power power;
    };
    struct Profile {
        Sample anchor = -2;
        Power noise;
    };
    struct Transform;
    struct Input;

    [[nodiscard]] Frame& frame(Sample index) noexcept;
    [[nodiscard]] AudioReadResult loadSpectra(Sample first, Sample last, const Input& input);
    [[nodiscard]] bool estimate(Profile& profile, Sample anchor, const Input& input);
    [[nodiscard]] AudioReadResult synthesize(Sample index, float strength, const Input& input);

    std::array<Frame, retainedSpectra> frames_;
    std::array<Profile, 2> profiles_;
    std::array<float, fftSize * channels> pcm_;
    std::array<float, hop * channels> tail_{};
    std::array<float, hop * channels> output_;
    Sample spectrumFirst_ = -1;
    Sample spectrumEnd_ = -1;
    Sample outputHop_ = -2;
};

} // namespace montaz::audio
