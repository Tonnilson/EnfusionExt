// dllmain.cpp : Defines the entry point for the DLL application.
#include "pch.h"
#include <shared_mutex>

void __cdecl init([[maybe_unused]] const Version version, [[maybe_unused]] const HostApi& host);
extern "C" __declspec(dllexport) PluginInfo GPluginInfo = {
    .init = init,
    .priority = 1
};

static uintptr_t g_ItemRegistry, g_BackendApi, g_NetServiceRecord, g_moduleBase = NULL;
static std::filesystem::path g_configPath;
static uintptr_t g_Game = 0;
static void* g_ScriptRpcVtable = nullptr;
static int32_t g_GameSessionOffset = 0;
static uint32_t g_IdManagerOffset = 0;

static const char* TypeName(uint8_t t)
{
    switch (t)
    {
        case 1: return "Server";
        case 2: return "Owner";
        case 3: return "Broadcast";
        default: return "?";
    }
}

EngineLogFn oFormatLogMessage;
uint64_t* (__fastcall* oRplResolveId)(uintptr_t rplId, uint32_t* outId, uintptr_t inst);
uint64_t(__fastcall* oRplGetDescriptorTable)(uint64_t rplId);
__int16* (__fastcall* oGetScriptRegistry)();
__int64(__fastcall* oGetItemByEntityId)(uint64_t req, uint64_t);
__int64(__fastcall* oRplGetRecord)(int64_t idManager, uint32_t itemId);
__int64(__fastcall* oNetServiceGetConnection)(void* netService, void* addr, int rplIdentity);
BackendPlayer* (__fastcall* oFindBackendPlayer)(void* backendApi, uint32_t rplIdentity);

typedef const char** (__fastcall* GetName_t)(uint64_t self, uint64_t* scratch);

static const char* GetRpcName(void* ctx)
{
    if (!ctx)
        return "";

    uintptr_t cls = *(uintptr_t*)(*(uintptr_t*)(*(uintptr_t*)ctx));
    if (!cls)
        return "";

    unsigned idx = *(unsigned short*)(cls + 16) - 1;

    uintptr_t p = *(uintptr_t*)(cls + 8);
    if (!p)
        return "";

    uintptr_t tmp = *(uintptr_t*)p;
    uintptr_t v17 = tmp ? tmp - 16 : 0;

    if (!v17)
        return "";

    uintptr_t A = *(uintptr_t*)(v17 + 8);
    if (!A)
        return "";

    uintptr_t B = *(uintptr_t*)(A + 104);
    if (!B)
        return "";

    uintptr_t C = *(uintptr_t*)(B + 8ull * idx);
    if (!C)
        return "";

    return *(const char**)(C + 72);
}

static inline const char* SafeRpcName(void* payload)
{
    if (!payload)
        return "";

    int64_t desc = *(int64_t*)((uint8_t*)payload + 80);
    if (!desc)
        return "";

    const char* n = *(const char**)desc;
    return n ? n : "";
}

static const char* GetItemType(uint64_t entityId)
{
    __int16* reg = oGetScriptRegistry();
    if (!reg)
        return "";

    __int64 item = oGetItemByEntityId((uint64_t)reg, entityId);
    if (!item)
        return "";

    const char* name = *(const char**)item;
    return name ? name : "";
}

static inline uint8_t Sys_Subtype(void* payload)
{
    return payload ? *(uint8_t*)payload : 0xFF;
}

static const char* Item_LayoutNameByItemId(int64_t ctx, uint32_t itemId)
{
    if (!g_IdManagerOffset)
        return "";

    int64_t idManager = *(int64_t*)(ctx + g_IdManagerOffset);
    if (!idManager || !oRplGetRecord)
        return "";

    int64_t rec = oRplGetRecord(idManager, itemId);
    if (!rec)
        return "";

    int64_t layout = *(int64_t*)(rec + 24);
    if (!layout) 
        return "";

    const char* n = *(const char**)layout;
    return n ? n : "";
}

template <typename T>
static void AppendField(simdjson::builder::string_builder& sb, std::string_view key, const T& value, bool first = false)
{
    if (!first)
        sb.append_comma();

    sb.escape_and_append_with_quotes(key);
    sb.append_colon();

    if constexpr (std::is_convertible_v<T, std::string_view>)
        sb.escape_and_append_with_quotes(std::string_view(value));
    else
        sb.append(value);
}

static std::atomic<std::shared_ptr<const RpcConfig>> g_config{
    std::make_shared<const RpcConfig>()
};

// Keeps the previous config if the file is missing or invalid
static void LoadConfig()
{
    std::string error;
    auto config = LoadRpcConfig(g_configPath, error);

    if (!config) {
        if (oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't load %s: %s", g_configPath.string().c_str(), error.c_str());

        return;
    }

    if (oFormatLogMessage)
        oFormatLogMessage(EngineLogLevel(LogLevel::Normal), 1, "[RPC_LOGGER] loaded %zu vulnerable and %zu ignored RPCs from %s", config->vulnerableCount, config->ignored.size(), g_configPath.string().c_str());

    g_config.store(std::move(config));
}

// Master endpoint for disconnecting
void(__fastcall* oRplConnection_Disconnect)(RplConnection* conn, unsigned int kickCode);
void* (__fastcall* oGetConnectionMap)(void* session);
RplConnection* (__fastcall* oFindConnection)(void* connectionMap, const uint32_t* identity);

// Same lookup PlayerManager uses before it kicks
static bool KickConnection(uint32_t identity, uint32_t kickCode)
{
    if (!g_Game || !oGetConnectionMap || !oFindConnection || !oRplConnection_Disconnect)
        return false;

    const uintptr_t game = *(uintptr_t*)g_Game;
    if (!game)
        return false;

    void* session = *(void**)(game + g_GameSessionOffset);
    if (!session)
        return false;

    RplConnection* conn = oFindConnection(oGetConnectionMap(session), &identity);
    if (!conn)
        return false;

    if (!conn->IsDisconnecting())
        oRplConnection_Disconnect(conn, kickCode);

    return true;
}

// rpl::Rpc vtable: +0x18 prepares the arguments, +0x20 invokes the function on the instance
constexpr size_t kRpcVtableSlots = 6;
constexpr size_t kRpcInvokeSlot = 4;

static void __fastcall NoOpRpcInvoke(void*, void*, void*) {}

static std::mutex g_blockedVtablesMutex;
static std::unordered_map<void**, std::unique_ptr<void*[]>> g_blockedVtables;

// Points the payload at a copy of its vtable that doesn't invoke anything, returns the original to restore
static void** SuppressRpcInvoke(void* payload)
{
    if (!payload)
        return nullptr;

    void** original = *(void***)payload;
    std::lock_guard<std::mutex> lk(g_blockedVtablesMutex);
    auto& copy = g_blockedVtables[original];
    if (!copy) {
        // Keep the RTTI locator in front so the copy still identifies as the same class
        copy = std::make_unique<void*[]>(kRpcVtableSlots + 1);
        std::memcpy(copy.get(), original - 1, sizeof(void*) * (kRpcVtableSlots + 1));
        copy[1 + kRpcInvokeSlot] = (void*)&NoOpRpcInvoke;
    }

    *(void***)payload = copy.get() + 1;
    return original;
}

char(__fastcall* oRplDispatchIncomingMessage)(int64_t ctx, int64_t conn, int64_t channel, RplMessage* msg);
static char __fastcall hkRplDispatchIncomingMessage(int64_t ctx, int64_t conn, int64_t channel, RplMessage* msg)
{
    // We only really want RPCs
    if (!msg || msg->channelHandle == 0xFFFFFFFF || msg->category != RPL_MSG_RPC)
        return oRplDispatchIncomingMessage(ctx, conn, channel, msg);

    const uint32_t connId = *(uint32_t*)(conn + 4);
    const char* func = SafeRpcName(msg->payload);
    const char* item = Item_LayoutNameByItemId(ctx, msg->itemId);

    const auto config = g_config.load();
    const VulnerableFunction* rule = config->FindVulnerable(func, item);

    // Blocking only swaps out the invoke, skipping the dispatch would leave the channel's sequence numbers behind
    // Arguments are read before dispatching, the script function can change them while it runs
    thread_local simdjson::builder::string_builder argsSb;
    std::string_view args;
    if ((rule || !config->IsIgnored(func)) && RplLogger::Instance()->CanLog()) {
        argsSb.clear();
        RpcArgs::Append(argsSb, msg->payload, g_ScriptRpcVtable);

        if (argsSb.view().get(args) != simdjson::SUCCESS)
            args = {};
    }

    void** originalVtable = rule && rule->block ? SuppressRpcInvoke(msg->payload) : nullptr;
    auto result = oRplDispatchIncomingMessage(ctx, conn, channel, msg);
    if (originalVtable)
        *(void***)msg->payload = originalVtable;

    const bool blocked = originalVtable != nullptr;
    const bool kicked = rule && rule->kick && KickConnection(connId, MakeKickCode((KickCauseGroup)rule->group, rule->reason));

    if (rule && oFormatLogMessage)
        oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] vulnerable RPC: con=0x%08X item=%s func='%s' blocked=%u kicked=%u", connId, item, func, blocked, kicked);

    // Vulnerable RPCs are always logged, even if their name is also ignored
    if (!rule && config->IsIgnored(func))
        return result;

    BackendPlayer* player = nullptr;
    if (g_BackendApi && oFindBackendPlayer && *(void**)g_BackendApi)
        player = oFindBackendPlayer(*(void**)g_BackendApi, connId);

    auto logger = RplLogger::Instance();

    if (!logger || !logger->CanLog()) {
        oFormatLogMessage(EngineLogLevel(LogLevel::Normal), 1, "[RPC_LOGGER] RPC recv: con=0x%08X item=%s seq=%u func='%s'", connId, item, msg->seqNum, func);
    }
    else {
        std::string uuid = "N/A";
        std::string pName = "N/A";

        if (player) {
            uuid = player->identityIdStr();
            pName = player->nameStr();
        }

        char time[32];
        RplLogger::Timestamp(time);

        char connHex[11];
        snprintf(connHex, sizeof(connHex), "0x%08X", connId);

        thread_local simdjson::builder::string_builder sb;
        sb.clear();
        sb.start_object();
        AppendField(sb, "time", time, true);
        AppendField(sb, "connId", connHex);
        AppendField(sb, "Name", pName);
        AppendField(sb, "UUID", uuid);
        AppendField(sb, "item", item);
        AppendField(sb, "func", func);
        AppendField(sb, "seq", (uint32_t)msg->seqNum);
        if (!args.empty()) {
            sb.append_comma();
            sb.escape_and_append_with_quotes("args");
            sb.append_colon();
            sb.append_raw(args);
        }

        // Vulnerable RPCs go to their own file along with what was done about them
        if (rule) {
            AppendField(sb, "blocked", blocked);
            AppendField(sb, "kicked", kicked);
        }
        sb.end_object();

        std::string_view line;
        if (sb.view().get(line) == simdjson::SUCCESS)
            logger->Write(rule ? LogChannel::Vulnerable_Functions : LogChannel::RPC_Incoming, line);
    }

    return result;
}

// These are dispatchers for sending messages out to others
__int64(__fastcall* oScriptRpcDispatch)(uintptr_t This, uint64_t entityId, uint64_t* argsCtx);
static __int64 __fastcall hkScriptRpcDispatch(uintptr_t This, uint64_t entityId, uint64_t* argsCtx)
{
    return oScriptRpcDispatch(This, entityId, argsCtx);
}

__int64(__fastcall* oNativeRpcDispatch)(uintptr_t context, uintptr_t item, uint32_t rpcIndex, void* args, int flags);
static __int64 __fastcall hkNativeRpcDispatch(uintptr_t context, uintptr_t item, uint32_t rpcIndex, void* args, int flags)
{
    return oNativeRpcDispatch(context, item, rpcIndex, args, flags);
}

// The crash reporter keeps the resolved logs directory for its "logs-path:" metadata line
static EngineString FindLogsPath(pe::module* module, gsl::span<const uint8_t> code)
{
    // Include the terminator so longer strings with the same prefix don't match
    constexpr std::string_view str("logs-path:", sizeof("logs-path:"));
    const auto* strAddr = PatternSearch::FindStringInDataSections(*module, str);
    if (!strAddr)
        return {};

    const auto* reference = PatternSearch::FindRelativeReference(code, 3, 0x1B, [&](const uint8_t* displacement) {
        return displacement[-3] == 0x48 && displacement[-2] == 0x8D && displacement[-1] == 0x15
            && PatternSearch::ReadRelativeTarget(displacement) == reinterpret_cast<uintptr_t>(strAddr);
    });

    if (!reference)
        return {};

    const auto* p = reference - 3;
    if (p[0x10] != 0x44 || p[0x11] != 0x8B || p[0x12] != 0x05 || p[0x1B] != 0x48 || p[0x1C] != 0x8B || p[0x1D] != 0x15)
        return {};

    return {
        reinterpret_cast<const char* const*>(PatternSearch::ReadRelativeTarget(p + 0x1E)),
        reinterpret_cast<const uint32_t*>(PatternSearch::ReadRelativeTarget(p + 0x13)),
    };
}

__int64(__fastcall* oDispatchRconCommand)(uintptr_t* registry, BYTE* cmdLine, __int64 ctxA, __int64 ctxB);
static __int64 __fastcall hkDispatchRconCommand(uintptr_t* registry, BYTE* cmdLine, __int64 ctxA, __int64 ctxB)
{
    if (cmdLine && (strcmp((const char*)cmdLine, "#rpc-reloadconfig") == 0 || strcmp((const char*)cmdLine, "#rpc-reloadfilters") == 0)) {
        LoadConfig();
        return 0;
    }
    else if (cmdLine && strcmp((const char*)cmdLine, "#shutdown") == 0)
        RplLogger::Instance()->Shutdown();

    return oDispatchRconCommand(registry, cmdLine, ctxA, ctxB);
}

static uint32_t FindIdManagerOffset(const uint8_t* dispatch, const uint8_t* getRecord)
{
    if (!dispatch || !getRecord)
        return 0;

    for (const uint8_t* p = dispatch, *end = dispatch + 0x2000; p < end; ++p) {
        if (p[0] == 0x49 && p[1] == 0x8B && p[2] == 0x4E && p[4] == 0xE8 && p + 9 + *(const int32_t*)(p + 5) == getRecord)
            return p[3];
    }
    return 0;
}

void __cdecl init([[maybe_unused]] const Version version, const HostApi& host)
{
    oFormatLogMessage = host.FormatLogMessage;

    if (const auto module = pe::get_module()) {
        const auto data = module->code_bytes();
        if (data.empty())
            return;

        DetourTransactionBegin();
        DetourUpdateThread(NtCurrentThread());

        const auto handle = module->handle();

        uintptr_t funcRef = 0;

        auto result = PatternSearch::FindPattern(data, "8B C2 81 E2 ?? ?? ?? ?? C1 E8 ?? 48 03 C0");
        if (result)
            oRplGetRecord = module->rva_to<std::remove_pointer_t<decltype(oRplGetRecord)>>((uintptr_t)result - handle);

        constexpr std::string_view disconnectMessage = "Disconnecting identity=0x%08X: group=%u reason=%u";
        funcRef = PatternSearch::ResolveFunction(module, { disconnectMessage });
        if (funcRef) {
            oRplConnection_Disconnect = module->rva_to<std::remove_pointer_t<decltype(oRplConnection_Disconnect)>>(funcRef - handle);
            funcRef = 0;
        }

        funcRef = PatternSearch::ResolveFunction(module, { "RpcError: Script RPC not found by function index!" });
        if (funcRef) {
            oGetScriptRegistry = module->rva_to<std::remove_pointer_t<decltype(oGetScriptRegistry)>>(GetAddress(funcRef + 0x6E, 1, 5) - handle);
            oGetItemByEntityId = module->rva_to<std::remove_pointer_t<decltype(oGetItemByEntityId)>>(GetAddress(funcRef + 0x79, 1, 5) - handle);
        }

        funcRef = 0;

        result = PatternSearch::FindPattern(data, "48 89 5C 24 ?? 4C 89 4C 24 ?? 4C 89 44 24 ?? 48 89 54 24 ?? 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 48 8B DA 4C 8B E9 48 85 D2 0F 84 ?? ?? ?? ?? 0F B6 02 84 C0 0F 84 ?? ?? ?? ?? 3C 23");
        if (result) {
            oDispatchRconCommand = module->rva_to<std::remove_pointer_t<decltype(oDispatchRconCommand)>>((uintptr_t)result - handle);
            DetourAttach(&(PVOID&)oDispatchRconCommand, &hkDispatchRconCommand);
        }

        funcRef = PatternSearch::ResolveFunction(module, { "Could not decode FrameCutoffBump message!" });
        if (funcRef) {
            oRplDispatchIncomingMessage = module->rva_to<std::remove_pointer_t<decltype(oRplDispatchIncomingMessage)>>(funcRef - handle);
            g_IdManagerOffset = FindIdManagerOffset(reinterpret_cast<uint8_t*>(funcRef), (const uint8_t*)oRplGetRecord);
            DetourAttach(&(PVOID&)oRplDispatchIncomingMessage, &hkRplDispatchIncomingMessage);
        }

        result = PatternSearch::FindPattern(data, "48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 44 88 64 24");
        if (result) {
            g_NetServiceRecord = GetAddress((uintptr_t)result, 3, 7);
            oNetServiceGetConnection = module->rva_to<std::remove_pointer_t<decltype(oNetServiceGetConnection)>>(GetAddress((uintptr_t)result + 0x7, 1, 5) - handle);
        }

        result = PatternSearch::FindPattern(data, "48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8B F0 48 85 C0 75 ?? 4C 8D 05");
        if (result) {
            g_BackendApi = GetAddress((uintptr_t)result, 3, 7);
            oFindBackendPlayer = module->rva_to<std::remove_pointer_t<decltype(oFindBackendPlayer)>>(GetAddress((uintptr_t)result + 0x7, 1, 5) - handle);
        }

        result = PatternSearch::FindPattern(data, "48 8D 05 ?? ?? ?? ?? 48 89 07 48 8B 43 38 48 89 87 A8 00 00 00 8B 43 40");
        if (result)
            g_ScriptRpcVtable = (void*)GetAddress((uintptr_t)result, 3, 7);

        result = PatternSearch::FindPattern(data, "48 8B 0D ?? ?? ?? ?? 48 8B 89 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 57 ?? 48 8B C8 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 8B D3 81 CA 00 00 06 00");
        if (result) {
            g_Game = GetAddress((uintptr_t)result, 3, 7);
            g_GameSessionOffset = *(const int32_t*)&result[0x0A];
            oGetConnectionMap = module->rva_to<std::remove_pointer_t<decltype(oGetConnectionMap)>>(GetAddress((uintptr_t)result + 0x0E, 1, 5) - handle);
            oFindConnection = module->rva_to<std::remove_pointer_t<decltype(oFindConnection)>>(GetAddress((uintptr_t)result + 0x1A, 1, 5) - handle);
        }

        g_configPath = RplLogger::Instance()->GetModuleDir((HMODULE)handle) / L"plugins/RpcLogger.json";
        LoadConfig();

        if (!oRplDispatchIncomingMessage && oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Error), 1, "[RPC_LOGGER] outdated signature, incoming RPCs won't be logged or blocked");
        if (oRplDispatchIncomingMessage && !g_IdManagerOffset && oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the item manager, item names won't be logged");
        if ((!g_Game || !oRplConnection_Disconnect) && oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] outdated signatures, vulnerable RPCs can't kick");

        const EngineString logsPath = FindLogsPath(module, data);
        if (!logsPath.data && oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the engine logs directory, using our own");

        RplLogger::Instance()->Init((HMODULE)handle, logsPath);

        DetourTransactionCommit();
    }
}

BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     )
{
    if (ul_reason_for_call == DLL_PROCESS_DETACH)
        RplLogger::Instance()->Shutdown();

    return TRUE;
}

