#pragma once

// Where RpcLogger's engine functions and globals are in the Linux server (GCC, System V, non-PIE).
// Takes the region list instead of the running process, so the same code can be tested offline.
//
// GCC inlines RplDispatchIncomingMessage into the replication receive loop, so there is no dispatch
// function to hook like on Windows. Instead:
//  - the receive loop takes one argument, the replication context; hooking it gives us that context
//  - the loop sorts each connection's queued messages right before dispatching them; hooking the sort
//    gives us every message, where RPC payloads are pointed at a copy of their vtable with our invoke
//  - before invoking an RPC the loop records the sender in an invocation info block the context points to:
//      mov rcx, [ctx + infoOffset] ; mov byte [rcx + 0x10], 1 ; mov [rcx + 8], identity ; mov [rcx + 0xC], itemId
//      mov rax, [payload] ; call [rax + prepare] ; ... ; call [rax + invoke]

#ifndef _WIN32

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include <PatternSearch.hpp>

namespace RpcLoggerLinux
{
    struct Addresses
    {
        uintptr_t receiveLoop = 0;          // void (ctx)
        uintptr_t sortMessages = 0;         // void (count, messages, compare)
        uint32_t  invocationInfoOffset = 0; // ctx + this holds the invocation info pointer
        uint32_t  invokeSlot = 0;           // vtable slot of rpl::Rpc's invoke (payload, instance, layout)
        uintptr_t scriptRpcVtable = 0;      // enf::rpl::SRpc
        uintptr_t nativeRpcVtable = 0;      // enf::rpl::CRpc
        uintptr_t backendApi = 0;           // address of the BackendApi pointer
        uintptr_t findBackendPlayer = 0;    // BackendPlayer* (backendApi, rplIdentity)
        uintptr_t logsPathData = 0;         // address of the logs directory string pointer
        uintptr_t logsPathLength = 0;       // address of its length
        uintptr_t rconDispatch = 0;         // int64 (registry, cmdLine, ctxA, ctxB), same as on Windows
        uintptr_t game = 0;                 // address of the Game pointer
        uint32_t  sessionOffset = 0;        // game + this holds the session
        uint32_t  connectionMapOffset = 0;  // session + this is the identity -> RplConnection* map
        uintptr_t disconnect = 0;           // void (RplConnection*, kickCode)
        uint32_t  connectionStateOffset = 0; // RplConnection's state byte, low 7 bits are RplConnectionState
        uint32_t  connectionIdentityOffset = 0;
    };

    // The session's connection map, an open addressing table keyed by RplIdentity. The kick code
    // looks connections up inline:
    //   ctrl = id & 0x7F ; i = (id >> 7) & (capacity - 1) ; probe ctrl[i], i + 1, ... until 0x80 (empty)
    struct ConnectionMapSlot
    {
        uint32_t key;
        uint32_t _pad;
        void*    value;
    };

    struct ConnectionMap
    {
        /* 0x00 */ const uint8_t*           ctrl;
        /* 0x08 */ uint32_t                 count;
        /* 0x0C */ uint32_t                 _pad0C;
        /* 0x10 */ uint32_t                 capacity;     // a power of two
        /* 0x14 */ uint32_t                 _pad14;
        /* 0x18 */ const ConnectionMapSlot* slots;

        void* Find(uint32_t identity) const
        {
            if (!count || !capacity || (capacity & (capacity - 1)) || !ctrl || !slots)
                return nullptr;

            const uint8_t tag = identity & 0x7F;
            const uint32_t mask = capacity - 1;
            uint32_t i = (identity >> 7) & mask;
            for (uint32_t probes = 0; probes < capacity; ++probes, i = (i + 1) & mask) {
                if (ctrl[i] == tag && slots[i].key == identity)
                    return slots[i].value;
                if (ctrl[i] == 0x80)
                    return nullptr;
            }
            return nullptr;
        }
    };
    static_assert(offsetof(ConnectionMap, count) == 0x08);
    static_assert(offsetof(ConnectionMap, capacity) == 0x10);
    static_assert(offsetof(ConnectionMap, slots) == 0x18);

    // Where the invocation info keeps the sender, see the comment at the top
    constexpr size_t kInfoIdentity = 0x08;
    constexpr size_t kInfoItemId = 0x0C;
    constexpr size_t kInfoActive = 0x10;

    namespace detail {
        using PatternSearch::Region;

        inline bool Readable(const std::vector<Region>& regions, uintptr_t begin, size_t size, bool exec)
        {
            return std::any_of(regions.begin(), regions.end(), [&](const Region& r) {
                return r.exec == exec && begin >= r.begin && begin + size <= r.end;
            });
        }

        inline const Region* RegionOf(const std::vector<Region>& regions, uintptr_t address)
        {
            const auto it = std::find_if(regions.begin(), regions.end(), [&](const Region& r) {
                return address >= r.begin && address < r.end;
            });
            return it == regions.end() ? nullptr : &*it;
        }

        inline uintptr_t ReadPointer(uintptr_t address)
        {
            uintptr_t value;
            std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
            return value;
        }

        // First instruction in executable code whose operand is one of targets and accept(operand) holds.
        template <class Accept>
        const uint8_t* FindReference(const std::vector<Region>& regions, const std::vector<uintptr_t>& targets, Accept accept)
        {
            for (const auto& r : regions) {
                if (!r.exec || r.end - r.begin < 0x80)
                    continue;
                const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(r.begin), r.end - r.begin);
                const auto* found = PatternSearch::FindRelativeReference(code, 0x60, 0x60, [&](const uint8_t* operand) {
                    return std::find(targets.begin(), targets.end(), PatternSearch::OperandTarget(operand)) != targets.end()
                        && accept(operand);
                });
                if (found)
                    return found;
            }
            return nullptr;
        }

        // GCC aligns functions to 16 bytes and the receive loop saves registers before reserving its frame:
        //   push rbp / push r15 ... ; sub rsp, imm32
        inline bool LooksLikeFrameSetup(const uint8_t* p)
        {
            if (p[0] != 0x55 && p[0] != 0x53 && !(p[0] == 0x41 && p[1] >= 0x54 && p[1] <= 0x57))
                return false;
            for (size_t i = 0; i < 0x10; ++i) {
                if (p[i] == 0x48 && p[i + 1] == 0x81 && p[i + 2] == 0xEC)
                    return true;
            }
            return false;
        }

        // The function a reference sits in: the closest call target at or below it that sets up a frame.
        // The receive loop is only reached by a direct call, so its start is one.
        template <class Accept>
        uintptr_t CalledFunctionContaining(const std::vector<Region>& regions, uintptr_t address, size_t maxDistance, Accept accept)
        {
            const Region* code = RegionOf(regions, address);
            if (!code || !code->exec)
                return 0;

            uintptr_t best = 0;
            const auto* begin = reinterpret_cast<const uint8_t*>(code->begin);
            const auto* end = reinterpret_cast<const uint8_t*>(code->end) - 5;
            for (const auto* p = begin; p < end; ++p) {
                p = static_cast<const uint8_t*>(std::memchr(p, 0xE8, end - p));
                if (!p)
                    break;
                const uintptr_t target = PatternSearch::ReadRelativeTarget(p + 1);
                if (target <= address && target > best && address - target <= maxDistance && (target & 0xF) == 0
                    && target + 0x20 <= code->end && accept(reinterpret_cast<const uint8_t*>(target)))
                    best = target;
            }
            return best;
        }

        // Itanium RTTI: the vtable's address point follows offset-to-top (0) and the typeinfo pointer,
        // and the typeinfo's second field points at the mangled name.
        inline uintptr_t FindVtable(const std::vector<Region>& regions, std::string_view mangledName)
        {
            const auto names = PatternSearch::FindString(regions, mangledName);
            if (names.empty())
                return 0;

            std::vector<uintptr_t> typeinfos;
            for (const auto& r : regions) {
                if (r.exec)
                    continue;
                for (uintptr_t p = (r.begin + 7) & ~uintptr_t(7); p + 8 <= r.end; p += 8) {
                    if (std::find(names.begin(), names.end(), ReadPointer(p)) != names.end() && p - 8 >= r.begin)
                        typeinfos.push_back(p - 8);
                }
            }

            for (const auto& r : regions) {
                if (r.exec)
                    continue;
                for (uintptr_t p = (r.begin + 15) & ~uintptr_t(7); p + 16 <= r.end; p += 8) {
                    if (std::find(typeinfos.begin(), typeinfos.end(), ReadPointer(p)) == typeinfos.end())
                        continue;
                    if (ReadPointer(p - 8) == 0 && Readable(regions, ReadPointer(p + 8), 1, true))
                        return p + 8;
                }
            }
            return 0;
        }
    }

    inline Addresses Resolve(const std::vector<PatternSearch::Region>& regions)
    {
        Addresses a;

        // The receive loop logs this when a message arrives for a channel that doesn't exist
        const auto hbad = PatternSearch::FindString(regions, "IReplication::InvocationError: HBAD channel handle occured! con=0x%X item=0x%X");
        const uint8_t* hbadRef = detail::FindReference(regions, hbad, [](const uint8_t* operand) { return operand[-1] == 0xBA; });
        if (hbadRef) {
            constexpr size_t maxLoopSize = 0x8000;
            a.receiveLoop = detail::CalledFunctionContaining(regions, reinterpret_cast<uintptr_t>(hbadRef), maxLoopSize, detail::LooksLikeFrameSetup);
        }

        if (a.receiveLoop) {
            const gsl::span<const uint8_t> loop(reinterpret_cast<const uint8_t*>(a.receiveLoop), 0x5000);

            // mov rsi, [conn + messages] ; mov edi, [conn + count] ; mov edx, compare ; call sort
            // The loop sorts another queue the same way first; the messages are the one ordered by channel
            // handle, then sequence number:
            //   compare: mov eax, [rdi] ; sub eax, [rsi] ; jz ; ret ; movzx eax, word [rdi + 4] ; ...
            for (auto rest = loop; const auto* p = PatternSearch::FindPattern(rest, "8B ?? ?? ?? ?? ?? BA ?? ?? ?? ?? E8"); rest = rest.subspan(p - rest.data() + 1)) {
                uint32_t compare;
                std::memcpy(&compare, p + 7, sizeof(compare));
                const uintptr_t sort = PatternSearch::ResolveRelativeCall(p + 11);
                if (!detail::Readable(regions, compare, 0x20, true) || !detail::Readable(regions, sort, 16, true))
                    continue;
                const gsl::span<const uint8_t> body(reinterpret_cast<const uint8_t*>(compare), 0x20);
                if (PatternSearch::FindPattern(body.first(4), "8B 07 2B 06") && PatternSearch::FindPattern(body, "0F B7 47 04")) {
                    a.sortMessages = sort;
                    break;
                }
            }

            // mov r, [ctx + infoOffset] ; mov byte [r + 0x10], 1 ; mov [r + 8], identity ; ... call [rax + prepare] ; ... call [rax + invoke]
            for (auto rest = loop; const auto* p = PatternSearch::FindPattern(rest, "C6 ?? 10 01 89 ?? 08"); rest = rest.subspan(p - rest.data() + 1)) {
                if (p[-4] != 0x48 || p[-3] != 0x8B || (p[-2] & 0xC0) != 0x40)
                    continue;

                const uint8_t* calls[2]{};
                size_t found = 0;
                for (const uint8_t* q = p; q < p + 0x40 && found < 2; ++q) {
                    if (q[0] == 0xFF && q[1] == 0x50)
                        calls[found++] = q;
                }
                if (found == 2 && calls[1][2] == calls[0][2] + 8 && calls[1][2] % 8 == 0) {
                    a.invocationInfoOffset = p[-1];
                    a.invokeSlot = calls[1][2] / 8;
                    break;
                }
            }
        }

        a.scriptRpcVtable = detail::FindVtable(regions, "N3enf3rpl4SRpcE");
        a.nativeRpcVtable = detail::FindVtable(regions, "N3enf3rpl4CRpcE");

        // mov rdi, [rip + BackendApi] ; mov esi, [identity] ; call FindPlayer ; mov r15, rax ; test r15, r15 ; je log
        //   ... log: mov edx, "Trying to register connection of possibly unauthorized client."
        const auto unauthorized = PatternSearch::FindString(regions, "Trying to register connection of possibly unauthorized client.");
        detail::FindReference(regions, unauthorized, [&](const uint8_t* operand) {
            if (operand[-1] != 0xBA)
                return false;
            for (const uint8_t* p = operand - 0x10; p > operand - 0x60; --p) {
                if (p[0] != 0x48 || p[1] != 0x8B || p[2] != 0x3D)
                    continue;
                for (const uint8_t* c = p + 7; c < p + 0x10; ++c) {
                    if (*c != 0xE8)
                        continue;
                    const uintptr_t api = PatternSearch::ReadRelativeTarget(p + 3);
                    const uintptr_t find = PatternSearch::ResolveRelativeCall(c);
                    if (detail::Readable(regions, api, 8, false) && detail::Readable(regions, find, 16, true)) {
                        a.backendApi = api;
                        a.findBackendPlayer = find;
                        return true;
                    }
                }
            }
            return false;
        });

        // The crash reporter writes the logs directory after its "logs-path:" label:
        //   mov edi, "logs-path:" ; mov esi, 10 ; mov edx, 1 ; mov rcx, file ; call fwrite
        //   mov rdi, [rip + path] ; mov esi, [rip + length] ; ...
        const auto logsPath = PatternSearch::FindString(regions, "logs-path:");
        detail::FindReference(regions, logsPath, [&](const uint8_t* operand) {
            if (operand[-1] != 0xBF)
                return false;
            for (const uint8_t* p = operand + 4; p < operand + 0x30; ++p) {
                if (p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x3D && p[7] == 0x8B && p[8] == 0x35) {
                    const uintptr_t data = PatternSearch::ReadRelativeTarget(p + 3);
                    const uintptr_t length = PatternSearch::ReadRelativeTarget(p + 9);
                    if (detail::Readable(regions, data, 8, false) && detail::Readable(regions, length, 4, false)) {
                        a.logsPathData = data;
                        a.logsPathLength = length;
                        return true;
                    }
                }
            }
            return false;
        });

        // BattlEye's command callback hands the line to the same dispatcher RCON uses, then logs it:
        //   mov rsi, cmdLine ; call dispatch ; mov edi, 8 ; mov esi, 1 ; mov edx, "BattlEye Server: ExecCommand '%s'"
        const auto execCommand = PatternSearch::FindString(regions, "BattlEye Server: ExecCommand '%s'");
        detail::FindReference(regions, execCommand, [&](const uint8_t* operand) {
            if (operand[-1] != 0xBA)
                return false;
            for (const uint8_t* p = operand - 6; p > operand - 0x30; --p) {
                if (*p != 0xE8)
                    continue;
                const uintptr_t target = PatternSearch::ResolveRelativeCall(p);
                if (detail::Readable(regions, target, 0x20, true) && detail::LooksLikeFrameSetup(reinterpret_cast<const uint8_t*>(target))) {
                    a.rconDispatch = target;
                    return true;
                }
            }
            return false;
        });

        // RplConnection::Disconnect starts by checking whether the connection is already being severed:
        //   mov al, [rdi + state] ; and al, 0x7F ; mov ecx, [rdi + identity] ; cmp al, 8
        const auto disconnecting = PatternSearch::FindString(regions, "Disconnecting identity=0x%08X: group=%u reason=%u");
        if (const uint8_t* ref = detail::FindReference(regions, disconnecting, [](const uint8_t* operand) { return operand[-1] == 0xBA; })) {
            const uint8_t* stateCheck = nullptr;
            a.disconnect = detail::CalledFunctionContaining(regions, reinterpret_cast<uintptr_t>(ref), 0x100, [&](const uint8_t* start) {
                stateCheck = PatternSearch::FindPattern({ start, 0x20 }, "8A ?? ?? ?? 00 00 24 7F 8B ?? ?? ?? 00 00 3C 08");
                return stateCheck != nullptr;
            });
            if (a.disconnect && stateCheck) {
                std::memcpy(&a.connectionStateOffset, stateCheck + 2, sizeof(uint32_t));
                std::memcpy(&a.connectionIdentityOffset, stateCheck + 10, sizeof(uint32_t));
            }
            else {
                a.disconnect = 0;
            }
        }

        // PlayerManager's kick looks the player's connection up before disconnecting it:
        //   mov rax, [rip + game] ; mov rdi, [rax + session] ; call GetConnectionMap ; cmp dword [rax + 8], 0
        //   GetConnectionMap: lea rax, [rdi + map] ; ret
        const auto kickReason = PatternSearch::FindString(regions, "PlayerManagerKickReason::KICK");
        detail::FindReference(regions, kickReason, [&](const uint8_t* operand) {
            if ((operand[-1] & 0xF8) != 0xB8)
                return false;
            const auto* region = detail::RegionOf(regions, reinterpret_cast<uintptr_t>(operand));
            const auto* from = std::max(operand - 0x300, reinterpret_cast<const uint8_t*>(region->begin));
            const gsl::span<const uint8_t> before(from, operand - from);
            const auto* p = PatternSearch::FindPattern(before, "48 8B 05 ?? ?? ?? ?? 48 8B B8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 78 08 00");
            if (!p)
                return false;
            const uintptr_t game = PatternSearch::ReadRelativeTarget(p + 3);
            const uintptr_t getter = PatternSearch::ResolveRelativeCall(p + 14);
            if (!detail::Readable(regions, game, 8, false) || !detail::Readable(regions, getter, 8, true))
                return false;

            const auto* g = reinterpret_cast<const uint8_t*>(getter);
            uint32_t mapOffset = 0;
            if (g[0] == 0x48 && g[1] == 0x8D && g[2] == 0x47 && g[4] == 0xC3)
                mapOffset = g[3];
            else if (g[0] == 0x48 && g[1] == 0x8D && g[2] == 0x87 && g[7] == 0xC3)
                std::memcpy(&mapOffset, g + 3, sizeof(mapOffset));
            else
                return false;

            a.game = game;
            std::memcpy(&a.sessionOffset, p + 10, sizeof(uint32_t));
            a.connectionMapOffset = mapOffset;
            return true;
        });

        return a;
    }
}

#endif
