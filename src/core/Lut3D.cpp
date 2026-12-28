#include "core/Lut3D.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace montaz::core {

namespace {

bool isNameSpace(wchar_t character) noexcept
{
    // Znaki Unicode White_Space inne niż odrzucane wcześniej sterujące ASCII.
    return character == L' ' || character == 0x0085 || character == 0x00a0
        || character == 0x1680 || (character >= 0x2000 && character <= 0x200a)
        || character == 0x2028 || character == 0x2029 || character == 0x202f
        || character == 0x205f || character == 0x3000;
}

} // namespace

Lut3D::Lut3D(int size, Rgb domainMin, Rgb domainMax, std::vector<Rgb> samples)
    : size_(size), domainMin_(domainMin), domainMax_(domainMax), samples_(std::move(samples))
{
    if (size < minSize || size > maxSize || samples_.size() != static_cast<std::size_t>(size * size * size)) {
        throw std::invalid_argument("Rozmiar lub liczba próbek LUT 3D jest nieprawidłowa.");
    }
    const auto finiteRgb = [](const Rgb& rgb) {
        return std::ranges::all_of(rgb, [](double value) { return std::isfinite(value); });
    };
    if (!finiteRgb(domainMin_) || !finiteRgb(domainMax_)
        || domainMin_[0] >= domainMax_[0] || domainMin_[1] >= domainMax_[1]
        || domainMin_[2] >= domainMax_[2] || !std::ranges::all_of(samples_, finiteRgb)) {
        throw std::invalid_argument("Domena lub próbki LUT 3D zawierają nieprawidłowe wartości.");
    }
}

const char* ClipLut::nameError(std::string_view name) noexcept
{
    if (name.size() > maxNameBytes) {
        return "Nazwa LUT przekracza limit 1024 bajtów UTF-8.";
    }

    constexpr auto emptyName = "Nazwa LUT musi zawierać znak inny niż odstęp.";
    bool hasNonAscii = false;
    bool hasNonSpace = false;
    for (const unsigned char byte : name) {
        if (byte < 0x20 || byte == 0x7f) {
            return "Nazwa LUT zawiera znak sterujący ASCII.";
        }
        hasNonAscii |= byte >= 0x80;
        hasNonSpace |= byte != ' ';
    }
    if (!hasNonAscii) {
        return hasNonSpace ? nullptr : emptyName;
    }

    std::array<wchar_t, maxNameBytes> decoded;
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                            name.data(), static_cast<int>(name.size()),
                                            decoded.data(), static_cast<int>(decoded.size()));
    if (!length) {
        return "Nazwa LUT musi być zapisana w UTF-8.";
    }
    const std::wstring_view characters(decoded.data(), static_cast<std::size_t>(length));
    return std::ranges::all_of(characters, isNameSpace) ? emptyName : nullptr;
}

bool ClipLut::operator==(const ClipLut& other) const
{
    return intensity == other.intensity && name == other.name
        && (data == other.data || (data && other.data && *data == *other.data));
}

} // namespace montaz::core
