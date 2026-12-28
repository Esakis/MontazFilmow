#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace montaz::core {

class Lut3D {
public:
    using Rgb = std::array<double, 3>;
    static constexpr int minSize = 2;
    static constexpr int maxSize = 65;

    Lut3D(int size, Rgb domainMin, Rgb domainMax, std::vector<Rgb> samples);

    [[nodiscard]] int size() const noexcept { return size_; }
    [[nodiscard]] const Rgb& domainMin() const noexcept { return domainMin_; }
    [[nodiscard]] const Rgb& domainMax() const noexcept { return domainMax_; }
    [[nodiscard]] const std::vector<Rgb>& samples() const noexcept { return samples_; }
    bool operator==(const Lut3D&) const = default;

private:
    int size_;
    Rgb domainMin_;
    Rgb domainMax_;
    std::vector<Rgb> samples_;
};

struct ClipLut {
    static constexpr std::size_t maxNameBytes = 1024;
    [[nodiscard]] static const char* nameError(std::string_view name) noexcept;

    // Migawki, historia i kopie klipów współdzielą dane tablicy.
    std::shared_ptr<const Lut3D> data;
    std::string name;
    double intensity = 0.0;

    [[nodiscard]] static bool validIntensity(double value) noexcept
    {
        return value >= 0.0 && value <= 1.0;
    }

    [[nodiscard]] bool isValid() const noexcept
    {
        return data ? !nameError(name) && validIntensity(intensity) : name.empty() && intensity == 0.0;
    }

    bool operator==(const ClipLut& other) const;
};

} // namespace montaz::core
