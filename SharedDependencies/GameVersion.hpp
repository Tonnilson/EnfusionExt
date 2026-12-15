#pragma once

// The game's version from the string the engine keeps in its read-only data, "Arma Reforger 1.9.0.42".
// ELF executables have no version resource, so this is how the Linux loader reads the version; on
// Windows it is the fallback when the resource can't be read.

#include <cstdint>
#include <optional>
#include <string_view>
#include <gsl/span>

#include <PatternSearch.hpp>
#include <pluginsdk.h>

namespace GameVersion
{
    constexpr std::string_view kPrefix = "Arma Reforger ";

    // Finds prefix followed by exactly four dot-separated numbers and a NUL, such as "<prefix>1.9.0.42".
    inline std::optional<Version> FindAfterPrefix(gsl::span<const uint8_t> data, std::string_view prefix = kPrefix)
    {
        while (const uint8_t* match = PatternSearch::FindBytes(data, prefix)) {
            const uint8_t* p = match + prefix.size();
            const uint8_t* const end = data.data() + data.size();

            uint16_t parts[4]{};
            bool valid = true;
            for (int i = 0; i < 4 && valid; ++i) {
                uint32_t value = 0;
                const uint8_t* start = p;
                while (p < end && *p >= '0' && *p <= '9' && p - start < 5)
                    value = value * 10 + (*p++ - '0');

                valid = p != start && value <= UINT16_MAX && p < end && *p == (i < 3 ? '.' : '\0');
                parts[i] = static_cast<uint16_t>(value);
                ++p;
            }

            if (valid)
                return Version{ parts[0], parts[1], parts[2], parts[3] };

            data = data.subspan((match - data.data()) + 1);
        }

        return std::nullopt;
    }

    // Searches the executable's data sections.
    inline std::optional<Version> FromImage(const image::module& module)
    {
        for (const auto& section : module.segments()) {
            if (section.contains_code())
                continue;

            if (auto version = FindAfterPrefix(section.as_bytes()))
                return version;
        }

        return std::nullopt;
    }
}
