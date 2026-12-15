#pragma once

// Finds the engine's printf style logger (see EngineLogFn in pluginsdk.h) from the one call to it that
// logs "Disconnecting identity=0x%08X: group=%u reason=%u" in RplConnection::Disconnect.

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include <PatternSearch.hpp>

namespace EngineLog
{
    constexpr std::string_view kAnchor = "Disconnecting identity=0x%08X: group=%u reason=%u";

    namespace detail {
        inline bool InExecRegion(const std::vector<PatternSearch::Region>& regions, uintptr_t begin, size_t size)
        {
            return std::any_of(regions.begin(), regions.end(), [&](const PatternSearch::Region& r) {
                return r.exec && begin >= r.begin && begin + size <= r.end;
            });
        }
    }

#ifdef _WIN32
    // MSVC, Win64: lea r8, [anchor] ... call Log at +0x19 from the lea, inside the function that references the anchor.
    inline uintptr_t Find(const image::module* module, const std::vector<PatternSearch::Region>& regions)
    {
        const uintptr_t disconnect = PatternSearch::ResolveFunction(module, { kAnchor });
        if (!disconnect)
            return 0;

        const auto region = std::find_if(regions.begin(), regions.end(), [disconnect](const auto& r) {
            return r.exec && disconnect >= r.begin && disconnect < r.end;
        });

        if (region == regions.end())
            return 0;

        const auto strings = PatternSearch::FindString(regions, kAnchor);
        if (strings.empty())
            return 0;

        constexpr size_t searchLength = 0x200;
        constexpr size_t callOffset = 0x19;
        constexpr size_t instructionLength = callOffset + 1 + sizeof(int32_t);

        const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(disconnect),
            std::min<size_t>(region->end - disconnect, searchLength + instructionLength - 1));

        // lea r8, [anchor]: the format is the third argument in the Win64 convention
        const auto* reference = PatternSearch::FindRelativeReference(code, 3, instructionLength - 7,
            [&](const uint8_t* displacement) {
                if (displacement[-3] != 0x4C || displacement[-2] != 0x8D || displacement[-1] != 0x05)
                    return false;

                const auto target = PatternSearch::ReadRelativeTarget(displacement);
                return std::find(strings.begin(), strings.end(), target) != strings.end();
            });

        return reference ? PatternSearch::ResolveRelativeCall(reference - 3 + callOffset) : 0;
    }
#else
    // GCC/Clang, System V:
    //   mov edi, level ; mov esi, category ; mov edx, anchor ; xor eax, eax ; call Log
    // The format is the third argument (rdx). The non-PIE server loads it as an absolute imm32
    // (BA imm32); a PIE build would use lea rdx, [rip + X] (48 8D 15 disp32).
    inline uintptr_t Find(const image::module*, const std::vector<PatternSearch::Region>& regions)
    {
        const auto strings = PatternSearch::FindString(regions, kAnchor);
        if (strings.empty())
            return 0;

        // A varargs function, al holds the number of vector registers used: sub rsp, imm ; test al, al
        const auto isVarargsLogger = [&](uintptr_t function) {
            if (!detail::InExecRegion(regions, function, 9))
                return false;
            const auto* p = reinterpret_cast<const uint8_t*>(function);
            if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xEC)
                return p[7] == 0x84 && p[8] == 0xC0;
            if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xEC)
                return p[4] == 0x84 && p[5] == 0xC0;
            return false;
        };

        constexpr size_t callSearch = 0x20;
        for (const auto& r : regions) {
            if (!r.exec)
                continue;

            const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(r.begin), r.end - r.begin);
            uintptr_t log = 0;
            PatternSearch::FindRelativeReference(code, 3, callSearch, [&](const uint8_t* operand) {
                const bool movEdx = operand[-1] == 0xBA;
                const bool leaRdx = operand[-3] == 0x48 && operand[-2] == 0x8D && operand[-1] == 0x15;
                if (!movEdx && !leaRdx)
                    return false;

                if (std::find(strings.begin(), strings.end(), PatternSearch::OperandTarget(operand)) == strings.end())
                    return false;

                // The call follows the remaining argument setup, with xor eax, eax right in front of it
                for (const uint8_t* p = operand + 4; p + 7 <= operand + 4 + callSearch; ++p) {
                    if (p[0] == 0x31 && p[1] == 0xC0 && p[2] == 0xE8) {
                        const uintptr_t function = PatternSearch::ResolveRelativeCall(p + 2);
                        if (isVarargsLogger(function)) {
                            log = function;
                            return true;
                        }
                    }
                }
                return false;
            });

            if (log)
                return log;
        }

        return 0;
    }
#endif
}
