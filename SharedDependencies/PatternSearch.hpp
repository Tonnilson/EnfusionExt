#pragma once

#include <image.h>
#ifdef _WIN32
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <gsl/span>
#include <initializer_list>
#include <set>
#include <string_view>
#include <vector>

#if defined(_WIN32) && !defined(UNW_FLAG_CHAININFO)
#define UNW_FLAG_CHAININFO 0x4
#endif

namespace PatternSearch {
    inline const uint8_t* FindBytes(gsl::span<const uint8_t> data, std::string_view bytes, bool nullTerminated = false)
    {
        if (data.empty() || bytes.size() > data.size() || (nullTerminated && bytes.size() == data.size()))
            return nullptr;

        if (bytes.empty() && !nullTerminated)
            return data.data();

        const size_t width = bytes.size() + static_cast<size_t>(nullTerminated);
        const auto* const stop = data.data() + (data.size() - width + 1);
        const auto firstByte = bytes.empty() ? 0 : static_cast<unsigned char>(bytes.front());

        for (auto* next = data.data(); next != stop; ) {
            const auto* candidate = static_cast<const uint8_t*>(std::memchr(next, firstByte, stop - next));
            if (!candidate)
                return nullptr;

            if ((bytes.empty() || std::memcmp(candidate, bytes.data(), bytes.size()) == 0) && (!nullTerminated || candidate[bytes.size()] == 0))
                return candidate;

            next = candidate + 1;
        }

        return nullptr;
    }

    namespace detail {
        constexpr int HexDigit(char ch)
        {
            if (ch >= '0' && ch <= '9')
                return ch - '0';

            if (ch >= 'A' && ch <= 'F')
                return ch - 'A' + 10;

            if (ch >= 'a' && ch <= 'f')
                return ch - 'a' + 10;
            
            return -1;
        }

        struct MaskedByte {
            size_t offset;
            uint8_t value;
            uint8_t mask;
        };
    }

    inline const uint8_t* FindPattern(gsl::span<const uint8_t> data, std::string_view pattern)
    {
        if (data.empty())
            return nullptr;

        std::vector<detail::MaskedByte> checks;
        checks.reserve(pattern.size() / 2 + pattern.size() % 2);
        size_t width = 0;
        size_t anchorIndex = 0;
        bool hasAnchor = false;
        uint8_t value = 0;
        uint8_t mask = 0;
        bool highNibble = true;

        for (char ch : pattern) {
            const int digit = detail::HexDigit(ch);
            if (digit >= 0) {
                const int shift = highNibble ? 4 : 0;
                value |= static_cast<uint8_t>(digit << shift);
                mask |= static_cast<uint8_t>(0xF << shift);
            } else if (ch != '?' && ch != '.') {
                continue;
            }

            if (!highNibble) {
                if (mask == 0xFF) {
                    // Use the last literal byte to skip candidates with a common prefix.
                    anchorIndex = checks.size();
                    hasAnchor = true;
                }

                if (mask)
                    checks.push_back({width, value, mask});

                ++width;
                value = 0;
                mask = 0;
            }

            highNibble = !highNibble;
        }

        // A trailing single nibble historically matches a zero low nibble.
        if (!highNibble)
            checks.push_back({width++, 0, 0x0F});

        if (width > data.size())
            return nullptr;

        if (checks.empty())
            return data.data();

        const auto matches = [&checks](const uint8_t* candidate) {
            for (const auto& check : checks) {
                if ((candidate[check.offset] & check.mask) != check.value)
                    return false;
            }

            return true;
        };

        const size_t candidates = data.size() - width + 1;
        if (!hasAnchor) {
            for (size_t i = 0; i < candidates; ++i) {
                if (matches(data.data() + i))
                    return data.data() + i;
            }

            return nullptr;
        }

        const auto& anchor = checks[anchorIndex];
        const auto* const stop = data.data() + anchor.offset + candidates;
        for (auto* next = data.data() + anchor.offset; next != stop; ) {
            const auto* hit = static_cast<const uint8_t*>(std::memchr(next, anchor.value, stop - next));

            if (!hit)
                return nullptr;

            const auto* candidate = hit - anchor.offset;
            if (matches(candidate))
                return candidate;

            next = hit + 1;
        }

        return nullptr;
    }

    struct Region {
        uintptr_t begin;
        uintptr_t end;
        bool      exec;
    };

    inline std::vector<Region> ModuleRegions(const image::module* mod)
    {
        std::vector<Region> out;
        if (!mod)
            return out;
#ifndef _WIN32
        for (const auto& segment : mod->segments())
            out.push_back({ segment.begin(), segment.end(), segment.executable() });

        return out;
#else
        auto base = mod->handle();
        MEMORY_BASIC_INFORMATION mbi{};
        for (uintptr_t p = base;
            VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi)) == sizeof(mbi) &&
            reinterpret_cast<uintptr_t>(mbi.AllocationBase) == base;
            p = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {

            if (mbi.State != MEM_COMMIT)
                continue;

            if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
                continue;

            const DWORD prot = mbi.Protect & 0xFF;
            const bool exec = prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
            const bool read = exec || prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == PAGE_WRITECOPY;

            if (!read)
                continue;

            auto b = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            out.push_back({ b, b + mbi.RegionSize, exec });
        }

        return out;
#endif
    }

    inline const uint8_t* FindStringInDataSections(const image::module& module, std::string_view bytes)
    {
        for (const auto& section : module.segments()) {
            if (section.contains_code())
                continue;

            if (const auto* match = FindBytes(section.as_bytes(), bytes))
                return match;
        }

        return nullptr;
    }

    // Callers bound the displacement before decoding it.
    inline uintptr_t ReadRelativeTarget(const uint8_t* displacement)
    {
        int32_t offset;
        std::memcpy(&offset, displacement, sizeof(offset));
        return reinterpret_cast<uintptr_t>(displacement + sizeof(offset)) + offset;
    }

    // Address the operand at operand refers to, or 0. operand[-1] is the byte in front of it:
    //  - a ModRM byte with mod 00 and r/m 101: [rip + disp32], as in lea/mov reg, [rip + X]
    //  - on Linux, the opcode of mov r32, imm32 (B8+r): an absolute address. Non-PIE executables such as
    //    the Linux server load string addresses this way; Windows images sit above 4 GiB so it never applies.
    inline uintptr_t OperandTarget(const uint8_t* operand)
    {
        if ((operand[-1] & 0xC7) == 0x05)
            return ReadRelativeTarget(operand);
#ifndef _WIN32
        if ((operand[-1] & 0xF8) == 0xB8) {
            uint32_t address;
            std::memcpy(&address, operand, sizeof(address));
            return address;
        }
#endif
        return 0;
    }

    inline uintptr_t ResolveRelativeCall(const uint8_t* opcode)
    {
        return *opcode == 0xE8 ? ReadRelativeTarget(opcode + 1) : 0;
    }

    template<class Match>
    const uint8_t* FindRelativeReference(gsl::span<const uint8_t> code, size_t prefixBytes, size_t trailingBytes, Match matches)
    {
        constexpr size_t displacementSize = sizeof(int32_t);
        if (prefixBytes > code.size() || code.size() - prefixBytes < displacementSize
            || trailingBytes > code.size() - prefixBytes - displacementSize)
            return nullptr;

        const size_t last = code.size() - displacementSize - trailingBytes;
        for (size_t offset = prefixBytes; offset <= last; ++offset) {
            const auto* displacement = code.data() + offset;
            if (matches(displacement))
                return displacement;
        }
        return nullptr;
    }

    inline const uint8_t* ResolveCallAfterString(const image::module& module, gsl::span<const uint8_t> code, std::string_view bytes, size_t callOffset)
    {
        const auto* string = FindStringInDataSections(module, bytes);
        if (!string || callOffset < sizeof(int32_t) || callOffset >= code.size())
            return nullptr;

        // The call opcode and its 32-bit displacement must fit after the string reference.
        const auto* reference = FindRelativeReference(code, 0, callOffset + 1, [&](const uint8_t* displacement) {
            return displacement[callOffset] == 0xE8
                && ReadRelativeTarget(displacement) == reinterpret_cast<uintptr_t>(string);
        });

        return reference ? reinterpret_cast<const uint8_t*>(ResolveRelativeCall(reference + callOffset)) : nullptr;
    }

    inline std::vector<uintptr_t> FindString(const std::vector<Region>& regions, std::string_view s)
    {
        std::vector<uintptr_t> hits;
        for (const auto& r : regions) {
            if (r.exec)
                continue;

            gsl::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(r.begin), r.end - r.begin);

            while (const auto* match = FindBytes(bytes, s, true)) {
                hits.push_back(reinterpret_cast<uintptr_t>(match));
                bytes = bytes.subspan((match - bytes.data()) + 1);
            }
        }

        return hits;
    }

#ifdef _WIN32
    inline PRUNTIME_FUNCTION PrimaryEntry(PRUNTIME_FUNCTION rf, DWORD64 imageBase)
    {
        for (int guard = 0; guard < 32; ++guard) {
            auto* ui = reinterpret_cast<const uint8_t*>(imageBase + rf->UnwindData);

            if (!((ui[0] >> 3) & UNW_FLAG_CHAININFO))
                return rf;

            const uint8_t codes = ui[2];
            rf = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<uint8_t*>(ui) + 4 + ((codes + 1) & ~1) * 2);
        }

        return rf;
    }
#endif

    inline uintptr_t StartByPadding(uintptr_t ea, uintptr_t regionBegin, size_t maxBack = 0x20000)
    {
        const uintptr_t floor = (ea - regionBegin > maxBack) ? ea - maxBack : regionBegin + 2;
        for (uintptr_t p = ea & ~uintptr_t(0xF); p >= floor; p -= 0x10) {
            auto* b = reinterpret_cast<const uint8_t*>(p);

            if (b[-1] == 0xCC && b[-2] == 0xCC && b[0] != 0xCC)
                return p;
        }

        return 0;
    }

    inline uintptr_t FunctionStart(uintptr_t ea, const Region& code)
    {
#ifdef _WIN32
        DWORD64 imageBase = 0;
        if (auto rf = RtlLookupFunctionEntry(ea, &imageBase, nullptr))
            return static_cast<uintptr_t>(imageBase + PrimaryEntry(rf, imageBase)->BeginAddress);
#else
        // The unwinder's FDE lookup gives the start of the function that contains ea, the
        // counterpart of RtlLookupFunctionEntry. Looked up at runtime so no unwind header is needed.
        struct EhBases { void* tbase; void* dbase; void* func; };
        using FindFdeFn = const void* (*)(void* pc, EhBases* bases);
        static const auto findFde = reinterpret_cast<FindFdeFn>(dlsym(RTLD_DEFAULT, "_Unwind_Find_FDE"));

        EhBases bases{};
        if (findFde && findFde(reinterpret_cast<void*>(ea), &bases) && bases.func)
            return reinterpret_cast<uintptr_t>(bases.func);
#endif

        return StartByPadding(ea, code.begin);
    }

    inline std::vector<std::set<uintptr_t>> FunctionsReferencing(const std::vector<Region>& regions,const std::vector<std::vector<uintptr_t>>& groups) 
    {
        std::vector<std::set<uintptr_t>> result(groups.size());

        struct T { uintptr_t addr; size_t group; };
        std::vector<T> targets;

        for (size_t g = 0; g < groups.size(); ++g)
            for (auto a : groups[g]) targets.push_back({ a, g });

        if (targets.empty())
            return result;

        for (const auto& r : regions) {
            if (!r.exec || r.end - r.begin < 8)
                continue;

            const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(r.begin), r.end - r.begin);
            FindRelativeReference(code, 1, 0, [&](const uint8_t* displacement) {
                const uintptr_t target = OperandTarget(displacement);
                if (!target)
                    return false;

                for (const auto& t : targets) {
                    if (t.addr - target <= 4) {
                        if (const auto function = FunctionStart(reinterpret_cast<uintptr_t>(displacement), r))
                            result[t.group].insert(function);
                    }
                }
                return false;
            });
        }

        return result;
    }

    inline std::vector<uintptr_t> ResolveFunctions(const image::module* mod, std::initializer_list<std::string_view> strings)
    {
        if (strings.size() == 0)
            return {};

        const auto regions = ModuleRegions(mod);

        std::vector<std::vector<uintptr_t>> groups;
        for (auto s : strings) {
            groups.push_back(FindString(regions, s));

            if (groups.back().empty())
                return {};
        }

        const auto perString = FunctionsReferencing(regions, groups);

        std::vector<uintptr_t> out;
        for (auto f : perString[0]) {
            bool inAll = true;
            for (size_t g = 1; g < perString.size() && inAll; ++g)
                inAll = perString[g].count(f) != 0;

            if (inAll)
                out.push_back(f);
        }
        
        return out;
    }

    inline uintptr_t ResolveFunction(const image::module* mod, std::initializer_list<std::string_view> strings)
    {
        auto v = ResolveFunctions(mod, strings);
        return v.size() == 1 ? v[0] : 0;
    }
}
