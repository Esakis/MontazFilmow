#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

extern "C" {
#include <libavutil/intreadwrite.h>
}

namespace montaz::media::detail {

using Bytes = std::span<const std::uint8_t>;

inline bool plainSei(Bytes payload)
{
    unsigned zeros = 0;
    const auto nextByte = [&]() -> int {
        if (payload.empty()) {
            return -1;
        }
        if (zeros == 2 && payload.front() < 3) {
            return -1;
        }
        if (zeros == 2 && payload.front() == 3) {
            payload = payload.subspan(1);
            zeros = 0;
            if (payload.empty() || payload.front() > 3) {
                return -1;
            }
        }
        const auto byte = payload.front();
        payload = payload.subspan(1);
        zeros = byte == 0 ? zeros + 1 : 0;
        return byte;
    };
    while (!payload.empty()) {
        const int type = nextByte();
        if (type == 0x80 && payload.empty()) {
            return true;
        }
        // Zwykła sygnalizacja czasu, punkt odzyskania lub informacja kodera.
        // Pozostałe komunikaty mogą zmienić sposób prezentacji, np. obrót lub kolor.
        if (type != 0 && type != 1 && type != 5 && type != 6) {
            return false;
        }
        std::size_t size = 0;
        int sizeByte;
        do {
            sizeByte = nextByte();
            if (sizeByte < 0 || size > payload.size()
                || static_cast<std::size_t>(sizeByte) > payload.size() - size) {
                return false;
            }
            size += static_cast<std::size_t>(sizeByte);
        } while (sizeByte == 255);
        for (std::size_t i = 0; i < size; ++i) {
            if (nextByte() < 0) {
                return false;
            }
        }
    }
    return false;
}

// avc1 przechowuje konfigurację poza pakietami. Dopuszczamy też powtórzenie
// identycznych SPS/PPS. Zmiana zestawu parametrów może zmienić obraz bez
// odpowiedniego wpisu w metadanych strumienia albo w side data pakietu.
struct AvcConfig {
    unsigned lengthBytes = 0;
    Bytes sps;
    Bytes pps;

    bool read(Bytes bytes)
    {
        if (bytes.size() < 7 || bytes[0] != 1 || bytes[5] != 0xe1) {
            return false;
        }
        lengthBytes = (bytes[4] & 3u) + 1;
        if (lengthBytes == 3 || (bytes[4] & 0xfcu) != 0xfcu) {
            return false;
        }
        const auto readParameterSet = [](Bytes& remaining, unsigned type) -> Bytes {
            if (remaining.size() < 3) {
                return {};
            }
            const auto length = AV_RB16(remaining.data());
            remaining = remaining.subspan(2);
            if (length < 2 || length > remaining.size()
                || (remaining.front() & 0x9fu) != type) {
                return {};
            }
            const auto result = remaining.first(length);
            remaining = remaining.subspan(length);
            return result;
        };
        auto remaining = bytes.subspan(6);
        sps = readParameterSet(remaining, 7);
        if (sps.size() < 4 || remaining.empty() || remaining.front() != 1
            || !std::ranges::equal(bytes.subspan(1, 3), sps.subspan(1, 3))) {
            return false;
        }
        remaining = remaining.subspan(1);
        pps = readParameterSet(remaining, 8);
        // Opcjonalne pola avcC dla 4:2:0, 8 bitów, bez rozszerzeń SPS.
        constexpr std::array<std::uint8_t, 4> avcExtension{0xfd, 0xf8, 0xf8, 0};
        return !pps.empty()
            && (remaining.empty() || std::ranges::equal(remaining, avcExtension));
    }

    struct Picture {
        bool idr;
        bool referenceIdr;
        bool singleNonReferenceB;
    };

    [[nodiscard]] std::optional<Picture> inspectPacket(Bytes remaining) const
    {
        unsigned pictureType = 0;
        bool allSlicesReferenced = true;
        bool singleNonReferenceB = false;
        bool firstNal = true;
        while (!remaining.empty()) {
            if (remaining.size() <= lengthBytes) {
                return {};
            }
            std::uint32_t length = 0;
            for (const auto byte : remaining.first(lengthBytes)) {
                length = (length << 8) | byte;
            }
            remaining = remaining.subspan(lengthBytes);
            if (!length || length > remaining.size() || (remaining.front() & 0x80u)) {
                return {};
            }
            const auto nal = remaining.first(length);
            remaining = remaining.subspan(length);
            const unsigned type = nal.front() & 31u;
            switch (type) {
            case 1:
            case 5: {
                if (nal.size() < 2) {
                    return {};
                }
                // first_mb_in_slice == 0 zaczyna się kodem Exp-Golomba „1”.
                const bool firstSlice = (nal[1] & 0x80u) != 0;
                if (pictureType == 0 ? !firstSlice : firstSlice || pictureType != type) {
                    return {};
                }
                // Jeden NAL bez SEI, konfiguracji i dodatkowych obrazów.
                // Po first_mb_in_slice == 0 kod B to ue(v) 1 lub 6.
                const auto prefix = nal[1];
                singleNonReferenceB = firstNal && remaining.empty() && nal.front() == 1
                    && ((prefix & 0xf0u) == 0xa0u || (prefix & 0xfcu) == 0x9cu);
                allSlicesReferenced = allSlicesReferenced && (nal.front() & 0x60u) != 0;
                pictureType = type;
                break;
            }
            case 6:
                if (!plainSei(nal.subspan(1))) {
                    return {};
                }
                break;
            case 9: // AUD
            case 12: // wypełnienie
                break;
            case 7:
                if (!std::ranges::equal(nal, sps)) {
                    return {};
                }
                break;
            case 8:
                if (!std::ranges::equal(nal, pps)) {
                    return {};
                }
                break;
            default:
                return {};
            }
            firstNal = false;
        }
        if (pictureType == 0) {
            return {};
        }
        return Picture{pictureType == 5, pictureType == 5 && allSlicesReferenced, singleNonReferenceB};
    }

    [[nodiscard]] bool checkPacket(Bytes bytes, bool requireIdr) const
    {
        const auto picture = inspectPacket(bytes);
        return picture && (!requireIdr || picture->idr);
    }
};

} // namespace montaz::media::detail
