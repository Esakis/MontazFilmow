#include "audio/NoiseReduction.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace montaz::audio {

struct NoiseReduction::Transform {
    std::array<int, fftSize> reversed{};
    std::array<std::complex<float>, fftSize / 2> twiddle;
    std::array<float, fftSize> window;
    std::array<float, fftSize + 1> windowEnergy{};

    Transform()
    {
        for (int i = 0; i < fftSize; ++i) {
            reversed[i] = (reversed[i / 2] / 2) + (i % 2) * (fftSize / 2);
            // W analizie i syntezie używamy tego samego okna. Kwadraty
            // przesunięte o pół okna sumują się do jedności.
            window[i] = static_cast<float>(std::sin(std::numbers::pi * (i + 0.5) / fftSize));
            windowEnergy[i + 1] = windowEnergy[i] + window[i] * window[i];
        }
        for (int i = 0; i < fftSize / 2; ++i) {
            const auto angle = -2.0 * std::numbers::pi * i / fftSize;
            twiddle[i] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
        }
    }

    void fft(Spectrum& values, bool inverse) const
    {
        for (int i = 0; i < fftSize; ++i) {
            if (i < reversed[i]) {
                std::swap(values[i], values[reversed[i]]);
            }
        }
        for (int length = 2; length <= fftSize; length *= 2) {
            const int half = length / 2;
            const int step = fftSize / length;
            for (int i = 0; i < fftSize; i += length) {
                for (int j = 0; j < half; ++j) {
                    const auto root = inverse ? std::conj(twiddle[j * step]) : twiddle[j * step];
                    const auto even = values[i + j];
                    const auto odd = root * values[i + j + half];
                    values[i + j] = even + odd;
                    values[i + j + half] = even - odd;
                }
            }
        }
    }
};

struct NoiseReduction::Input {
    Sample length;
    const MappedRead& readMapped;
    std::stop_token shutdown;
    std::stop_token request;
    const Transform& transform;

    [[nodiscard]] bool cancelled() const noexcept
    {
        return shutdown.stop_requested() || request.stop_requested();
    }

    [[nodiscard]] Sample lastFrame() const noexcept { return (length - 1) / hop; }

    [[nodiscard]] AudioReadResult readHalf(Sample first, std::span<float> destination) const
    {
        if (cancelled()) {
            return {AudioReadStatus::Cancelled, {}};
        }
        if (first < 0 || first >= length) {
            std::ranges::fill(destination, 0.f);
            return {AudioReadStatus::Ok, {}};
        }
        const auto count = static_cast<std::size_t>(std::min<Sample>(hop, length - first)) * channels;
        std::ranges::fill(destination.subspan(count), 0.f);
        return readMapped(first, destination.first(count));
    }
};

void NoiseReduction::reset() noexcept
{
    spectrumFirst_ = spectrumEnd_ = -1;
    outputHop_ = -2;
    tail_.fill(0.f);
    for (auto& profile : profiles_) {
        profile.anchor = -2;
    }
}

NoiseReduction::Frame& NoiseReduction::frame(Sample index) noexcept
{
    return frames_[(index + 1) % retainedSpectra];
}

AudioReadResult NoiseReduction::loadSpectra(Sample first, Sample last, const Input& input)
{
    auto left = std::span{pcm_}.first(hop * channels);
    auto right = std::span{pcm_}.last(hop * channels);
    if (first < spectrumFirst_ || first >= spectrumEnd_) {
        if (auto result = input.readHalf(first * hop, left); !result) {
            return result;
        }
        spectrumFirst_ = spectrumEnd_ = first;
    }

    for (; spectrumEnd_ <= last; ++spectrumEnd_) {
        const auto start = spectrumEnd_ * hop;
        if (auto result = input.readHalf(start + hop, right); !result) {
            return result;
        }
        auto& current = frame(spectrumEnd_);
        const auto& transform = input.transform;
        for (int i = 0; i < fftSize; ++i) {
            const auto l = pcm_[i * channels];
            const auto r = pcm_[i * channels + 1];
            current.stereo[i] = std::complex<float>{std::isfinite(l) ? l : 0.f, std::isfinite(r) ? r : 0.f}
                * transform.window[i];
        }
        transform.fft(current.stereo, false);
        const auto& energy = transform.windowEnergy;
        const auto validFirst = std::max<Sample>(0, -start);
        const auto validEnd = std::min<Sample>(fftSize, input.length - start);
        const auto scale = energy.back() / (energy[validEnd] - energy[validFirst]);
        for (int k = 0; k < bins; ++k) {
            const int reflected = (fftSize - k) % fftSize;
            // Suma norm lustrzanych współczynników mierzy łączną moc L i R
            // zespolonego FFT. Dźwięk w przeciwfazie zachowuje swoją energię.
            const auto power = (std::norm(current.stereo[k]) + std::norm(current.stereo[reflected])) * scale;
            current.power[k] = std::isfinite(power) ? power : 0.f;
        }
        std::ranges::copy(right, left.begin());
        spectrumFirst_ = std::max(spectrumFirst_, spectrumEnd_ + 1 - retainedSpectra);
    }
    return {AudioReadStatus::Ok, {}};
}

bool NoiseReduction::estimate(Profile& profile, Sample anchor, const Input& input)
{
    auto first = std::max<Sample>(-1, anchor - profileRadius);
    auto last = std::min(input.lastFrame(), anchor + profileRadius - 1);
    const auto fullFirst = std::max<Sample>(0, first);
    const auto fullLast = std::min(last, input.length / hop - 2);
    if (fullLast - fullFirst >= 3) {
        first = fullFirst;
        last = fullLast;
    }
    Power lowerQuartile;
    std::array<float, 2 * profileRadius> values;
    const auto count = last - first + 1;
    for (int k = 0; k < bins; ++k) {
        if (k % 32 == 0 && input.cancelled()) {
            return false;
        }
        for (Sample i = 0; i < count; ++i) {
            values[i] = frame(first + i).power[k];
        }
        const auto quartile = values.begin() + (count - 1) / 4;
        std::nth_element(values.begin(), quartile, values.begin() + count);
        lowerQuartile[k] = *quartile;
    }
    // Mediana sąsiednich pasm chroni wąskie, stałe tony przed uznaniem ich za szum.
    // Przy kilku oknach ogranicz wpływ profilu, żeby nie traktować pojedynczego ataku jak tła.
    const auto confidence = std::min(1.f, static_cast<float>(count - 1) / 7.f);
    constexpr int radius = 4;
    std::array<float, 2 * radius + 1> neighbours;
    for (int k = 0; k < bins; ++k) {
        const auto begin = lowerQuartile.begin() + std::max(0, k - radius);
        const auto end = lowerQuartile.begin() + std::min(bins, k + radius + 1);
        const auto middle = neighbours.begin() + (end - begin) / 2;
        std::nth_element(neighbours.begin(), middle, std::copy(begin, end, neighbours.begin()));
        profile.noise[k] = (1.65f * confidence) * std::min(lowerQuartile[k], *middle);
    }
    profile.anchor = anchor;
    return true;
}

AudioReadResult NoiseReduction::synthesize(Sample index, float strength, const Input& input)
{
    const auto group = (index + 1) / profileStep;
    const auto anchor = group * profileStep - 1;
    const auto nextAnchor = anchor + profileStep;
    const auto first = std::max<Sample>(-1, anchor - profileRadius);
    const auto last = std::min(input.lastFrame(), nextAnchor + profileRadius - 1);
    if (auto result = loadSpectra(first, last, input); !result) {
        return result;
    }
    auto& left = profiles_[group % 2];
    auto& right = profiles_[(group + 1) % 2];
    if ((left.anchor != anchor && !estimate(left, anchor, input))
        || (right.anchor != nextAnchor && !estimate(right, nextAnchor, input))
        || input.cancelled()) {
        return {AudioReadStatus::Cancelled, {}};
    }
    const auto phase = static_cast<float>(index - anchor) / profileStep;
    const auto& current = frame(index);
    auto filtered = current.stereo;
    for (int k = 0; k < bins; ++k) {
        const auto noise = std::lerp(left.noise[k], right.noise[k], phase);
        const auto power = 0.6f * current.power[k]
            + 0.2f * (current.power[std::max(0, k - 1)] + current.power[std::min(bins - 1, k + 1)]);
        // Im silniejszy atak lub ton względem tła, tym bliżej jedności.
        // Podłoga wzmocnienia ogranicza artefakty w pasmach z małym SNR.
        const auto ratio = noise / std::max(power, 1.e-20f);
        const auto fullGain = std::sqrt(std::max(0.10f, 1.f - 1.40f * ratio));
        const auto gain = 1.f - strength * (1.f - fullGain);
        filtered[k] *= gain;
        if (k > 0 && k < fftSize / 2) {
            filtered[fftSize - k] *= gain;
        }
    }
    input.transform.fft(filtered, true);
    for (int i = 0; i < hop; ++i) {
        const auto leading = filtered[i] * (input.transform.window[i] / fftSize);
        const auto trailing = filtered[i + hop] * (input.transform.window[i + hop] / fftSize);
        output_[i * channels] = tail_[i * channels] + leading.real();
        output_[i * channels + 1] = tail_[i * channels + 1] + leading.imag();
        tail_[i * channels] = trailing.real();
        tail_[i * channels + 1] = trailing.imag();
    }
    outputHop_ = index;
    return {AudioReadStatus::Ok, {}};
}

AudioReadResult NoiseReduction::read(Sample first, Sample clipFrames, double strength,
    std::span<float> destination, const MappedRead& readMapped,
    std::stop_token shutdown, std::stop_token request)
{
    static const Transform transform;
    const Input input{clipFrames, readMapped, shutdown, request, transform};
    const auto amount = static_cast<float>(strength);
    while (!destination.empty()) {
        if (input.cancelled()) {
            return {AudioReadStatus::Cancelled, {}};
        }
        const auto index = first / hop;
        if (outputHop_ != index) {
            if (outputHop_ != index - 1) {
                if (auto result = synthesize(index - 1, amount, input); !result) {
                    return result;
                }
            }
            if (auto result = synthesize(index, amount, input); !result) {
                return result;
            }
        }
        const auto offset = static_cast<std::size_t>(first % hop);
        const auto count = std::min(destination.size() / channels, hop - offset);
        std::copy_n(output_.data() + offset * channels, count * channels, destination.data());
        first += static_cast<Sample>(count);
        destination = destination.subspan(count * channels);
    }
    return {AudioReadStatus::Ok, {}};
}

} // namespace montaz::audio
