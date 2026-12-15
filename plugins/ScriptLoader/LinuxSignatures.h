#pragma once

// Where ScriptLoader's engine functions are in the Linux server (GCC, System V, non-PIE).
// Takes the region list instead of the running process, so the same code can be tested offline.

#ifndef _WIN32

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include <PatternSearch.hpp>

namespace ScriptLoaderLinux
{
    struct Addresses
    {
        uintptr_t registratorHead = 0;      // ScriptClassBase**
        uintptr_t findClass = 0;            // EnfScriptClass* (module, name)
        uintptr_t registerScriptFunc = 0;   // void (module, class, name, fn, bool)
        uintptr_t isNullHolder = 0;         // bool (holder)
        uintptr_t setString = 0;            // void (str, variable, holder, bool), same as on Windows
    };

    namespace detail {
        using PatternSearch::Region;

        inline bool Readable(const std::vector<Region>& regions, uintptr_t begin, size_t size, bool exec)
        {
            return std::any_of(regions.begin(), regions.end(), [&](const Region& r) {
                return r.exec == exec && begin >= r.begin && begin + size <= r.end;
            });
        }

        // Calls visit(match) for every match of pattern in data until it returns true.
        template <class Visit>
        const uint8_t* FindEach(gsl::span<const uint8_t> data, std::string_view pattern, Visit visit)
        {
            while (const uint8_t* match = PatternSearch::FindPattern(data, pattern)) {
                if (visit(match))
                    return match;
                data = data.subspan((match - data.data()) + 1);
            }
            return nullptr;
        }

        // First call (E8) or tail call (E9) in [from, from + length), checked by accept.
        template <class Accept>
        uintptr_t NextCall(const std::vector<Region>& regions, const uint8_t* from, size_t length, Accept accept)
        {
            for (const uint8_t* p = from; p < from + length; ++p) {
                if (*p != 0xE8 && *p != 0xE9)
                    continue;
                const uintptr_t target = PatternSearch::ReadRelativeTarget(p + 1);
                if (Readable(regions, target, 16, true) && accept(target))
                    return target;
            }
            return 0;
        }

        // Every instruction in executable code whose operand is one of targets (rip-relative or absolute imm32).
        template <class Visit>
        void ForEachReference(const std::vector<Region>& regions, const std::vector<uintptr_t>& targets, Visit visit)
        {
            for (const auto& r : regions) {
                if (!r.exec || r.end - r.begin < 8)
                    continue;
                const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(r.begin), r.end - r.begin);
                bool done = false;
                PatternSearch::FindRelativeReference(code, 3, 0x60, [&](const uint8_t* operand) {
                    if (std::find(targets.begin(), targets.end(), PatternSearch::OperandTarget(operand)) == targets.end())
                        return false;
                    done = visit(operand);
                    return done;
                });
                if (done)
                    return;
            }
        }
    }

    // RegisterScriptFunc: every engine native is registered as
    //   mov edx, "Name" ; mov ecx, fn ; mov r8d, 1 ; mov rdi, module ; mov rsi, class ; call RegisterScriptFunc
    inline uintptr_t FindRegisterScriptFunc(const std::vector<PatternSearch::Region>& regions)
    {
        const auto strings = PatternSearch::FindString(regions, "IsVariableSetDirectly");
        uintptr_t found = 0;
        detail::ForEachReference(regions, strings, [&](const uint8_t* operand) {
            const bool movEdx = operand[-1] == 0xBA;
            const bool leaRdx = operand[-3] == 0x48 && operand[-2] == 0x8D && operand[-1] == 0x15;
            if (!movEdx && !leaRdx)
                return false;
            found = detail::NextCall(regions, operand + 4, 0x20, [](uintptr_t) { return true; });
            return found != 0;
        });
        return found;
    }

    // The registrator list head. A global holds the "ModuleGame" pointer every game registrator is
    // built with; their static initializers load it and then call a getter for the head:
    //   mov rax, [rip + moduleName] ; ... ; call GetHead ; ...    GetHead: mov eax, head ; ret
    inline uintptr_t FindRegistratorHead(const std::vector<PatternSearch::Region>& regions)
    {
        const auto strings = PatternSearch::FindString(regions, "ModuleGame");
        if (strings.empty())
            return 0;

        std::vector<uintptr_t> pointers;
        for (const auto& r : regions) {
            if (r.exec)
                continue;
            for (uintptr_t p = (r.begin + 7) & ~uintptr_t(7); p + 8 <= r.end; p += 8) {
                uintptr_t value;
                std::memcpy(&value, reinterpret_cast<const void*>(p), sizeof(value));
                if (std::find(strings.begin(), strings.end(), value) != strings.end())
                    pointers.push_back(p);
            }
        }

        uintptr_t head = 0;
        detail::ForEachReference(regions, pointers, [&](const uint8_t* operand) {
            detail::NextCall(regions, operand + 4, 0x60, [&](uintptr_t target) {
                const auto* t = reinterpret_cast<const uint8_t*>(target);
                if (t[0] == 0xB8 && t[5] == 0xC3) {                     // mov eax, imm32 ; ret
                    uint32_t address;
                    std::memcpy(&address, t + 1, sizeof(address));
                    head = address;
                }
                else if (t[0] == 0x48 && t[1] == 0x8D && t[2] == 0x05 && t[7] == 0xC3) {  // lea rax, [rip + X] ; ret
                    head = PatternSearch::ReadRelativeTarget(t + 3);
                }
                return head != 0;
            });
            return head != 0 && detail::Readable(regions, head, 8, false);
        });
        return detail::Readable(regions, head, 8, false) ? head : 0;
    }

    inline Addresses Resolve(const std::vector<PatternSearch::Region>& regions, gsl::span<const uint8_t> code)
    {
        Addresses a;
        a.registerScriptFunc = FindRegisterScriptFunc(regions);
        a.registratorHead = FindRegistratorHead(regions);

        // FindClass: engine registrators look up their class in OnAfterCompile
        //   test byte [ctx + 0x18], 0x10 ; je ; mov rdi, [ctx + 0x10] ; mov esi, "Class" ; call FindClass
        // FindClass itself is mov edx, 2 ; jmp/call lookup
        detail::FindEach(code, "F6 ?? 18 10 74 ?? 48 8B ?? 10 BE ?? ?? ?? ?? E8", [&](const uint8_t* match) {
            const uintptr_t target = PatternSearch::ResolveRelativeCall(match + 15);
            if (!detail::Readable(regions, target, 10, true))
                return false;
            const auto* t = reinterpret_cast<const uint8_t*>(target);
            if (t[0] != 0xBA || t[1] != 0x02 || t[2] || t[3] || t[4] || (t[5] != 0xE9 && t[5] != 0xE8))
                return false;
            a.findClass = target;
            return true;
        });

        // IsNullHolder: holder == ctx->null0 || holder == ctx->null1
        if (const auto* p = PatternSearch::FindPattern(code, "48 8B 05 ?? ?? ?? ?? 48 39 B8 50 02 00 00 74 ?? 48 39 B8 58 02 00 00 0F 94 C0 C3"))
            a.isNullHolder = reinterpret_cast<uintptr_t>(p);

        // SetString (str, variable, holder, bool): a null string and an unset holder both become the
        // engine's empty string, then it tail calls the core with the script context:
        //   mov rax, rdx ; mov rdx, rsi ; mov rsi, rdi ; test rsi, rsi ; je ; mov rdi, [rax] ; test rdi, rdi ; je ;
        //   mov [rax], rdi ; mov rdi, [rip + context] ; movzx r8d, cl ; mov rcx, rax ; jmp core
        // Natives such as GetVarName call it for string results.
        if (const auto* p = PatternSearch::FindPattern(code, "48 89 D0 48 89 F2 48 89 FE 48 85 F6 74 ?? 48 8B 38 48 85 FF 74 ?? 48 89 38 48 8B 3D ?? ?? ?? ?? 44 0F B6 C1 48 89 C1 E9")) {
            const uintptr_t context = PatternSearch::ReadRelativeTarget(p + 28);
            if (detail::Readable(regions, context, 8, false))
                a.setString = reinterpret_cast<uintptr_t>(p);
        }

        return a;
    }
}

#endif
