// dllmain.cpp : Defines the entry point for the DLL application.
#include "pch.h"
#include <shared_mutex>

void __cdecl init([[maybe_unused]] const Version version, [[maybe_unused]] const HostApi& host);
extern "C" {
    PLUGIN_EXPORT PluginInfo GPluginInfo = {
        .init = init,
        .priority = 1
    };
}

static uintptr_t g_BackendApi = 0;
static std::filesystem::path g_configPath;
static uintptr_t g_Game = 0;
static void* g_ScriptRpcVtable = nullptr;
static int32_t g_GameSessionOffset = 0;
static uint32_t g_IdManagerOffset = 0;

EngineLogFn oFormatLogMessage;
int64_t(__fastcall* oRplGetRecord)(int64_t idManager, uint32_t itemId);
BackendPlayer* (__fastcall* oFindBackendPlayer)(void* backendApi, uint32_t rplIdentity);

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
#ifdef _MSC_VER
// MSVC keeps the RTTI complete object locator in the slot in front of the vtable
constexpr size_t kVtablePrefixSlots = 1;
#else
// The Itanium ABI keeps the offset to top and the type info in front of the vtable
constexpr size_t kVtablePrefixSlots = 2;
#endif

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
        // Keep the RTTI data in front so the copy still identifies as the same class
        copy = std::make_unique<void*[]>(kRpcVtableSlots + kVtablePrefixSlots);
        std::memcpy(copy.get(), original - kVtablePrefixSlots, sizeof(void*) * (kRpcVtableSlots + kVtablePrefixSlots));
        copy[kVtablePrefixSlots + kRpcInvokeSlot] = (void*)&NoOpRpcInvoke;
    }

    *(void***)payload = copy.get() + kVtablePrefixSlots;
    return original;
}

// Arguments are read before the RPC runs, the script function can change them while it runs.
// The view stays valid until the next call on this thread.
static std::string_view CaptureRpcArgs(const RpcConfig& config, const VulnerableFunction* rule, const char* func, void* payload)
{
    thread_local simdjson::builder::string_builder argsSb;
    std::string_view args;
    if ((rule || !config.IsIgnored(func)) && RplLogger::Instance()->CanLog()) {
        argsSb.clear();
        RpcArgs::Append(argsSb, payload, g_ScriptRpcVtable);

        if (argsSb.view().get(args) != simdjson::SUCCESS)
            args = {};
    }
    return args;
}

// Writes one received RPC to the engine log (vulnerable ones) and to our own files
static void LogIncomingRpc(const RpcConfig& config, const VulnerableFunction* rule, uint32_t connId, const char* item, const char* func,
    uint32_t seq, std::string_view args, bool blocked, bool kicked)
{
    if (rule && oFormatLogMessage)
        oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] vulnerable RPC: con=0x%08X item=%s func='%s' blocked=%u kicked=%u", connId, item, func, blocked, kicked);

    // Vulnerable RPCs are always logged, even if their name is also ignored
    if (!rule && config.IsIgnored(func))
        return;

    BackendPlayer* player = nullptr;
    if (g_BackendApi && oFindBackendPlayer && *(void**)g_BackendApi)
        player = oFindBackendPlayer(*(void**)g_BackendApi, connId);

    auto logger = RplLogger::Instance();

    if (!logger || !logger->CanLog()) {
        if (oFormatLogMessage)
            oFormatLogMessage(EngineLogLevel(LogLevel::Normal), 1, "[RPC_LOGGER] RPC recv: con=0x%08X item=%s seq=%u func='%s'", connId, item, seq, func);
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
        AppendField(sb, "seq", seq);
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
    const std::string_view args = CaptureRpcArgs(*config, rule, func, msg->payload);

    // Blocking only swaps out the invoke, skipping the dispatch would leave the channel's sequence numbers behind
    void** originalVtable = rule && rule->block ? SuppressRpcInvoke(msg->payload) : nullptr;
    auto result = oRplDispatchIncomingMessage(ctx, conn, channel, msg);
    if (originalVtable)
        *(void***)msg->payload = originalVtable;

    const bool blocked = originalVtable != nullptr;
    const bool kicked = rule && rule->kick && KickConnection(connId, MakeKickCode((KickCauseGroup)rule->group, rule->reason));

    LogIncomingRpc(*config, rule, connId, item, func, msg->seqNum, args, blocked, kicked);
    return result;
}

#ifndef _WIN32
// GCC inlines the dispatch into the receive loop (see LinuxSignatures.h). The loop hook keeps the context
// for this thread, the sort hook points each queued RPC payload at a copy of its vtable whose invoke is
// ours, and our invoke puts the original vtable back before logging and running the RPC.
static RpcLoggerLinux::Addresses g_linux;

void(*oReceiveLoop)(int64_t* ctx);
void(*oSortMessages)(uint32_t count, uint8_t* messages, void* compare);

thread_local int64_t* t_receiveCtx = nullptr;
// Sequence numbers of the payloads queued in this receive pass, our invoke only gets the payload
thread_local std::unordered_map<void*, uint16_t> t_payloadSeq;

using RpcInvokeFn = void(*)(void* payload, void* instance, void* layout);

struct WrappedVtable
{
    void** original = nullptr;
    std::unique_ptr<void*[]> copy;

    void** AddressPoint() const { return copy ? copy.get() + kVtablePrefixSlots : nullptr; }
    RpcInvokeFn OriginalInvoke() const { return (RpcInvokeFn)original[g_linux.invokeSlot]; }
};

static WrappedVtable g_wrappedScriptRpc;
static WrappedVtable g_wrappedNativeRpc;

// Same lookup PlayerManager's kick does, which GCC inlines (see RpcLoggerLinux::ConnectionMap)
static RplConnection* FindConnectionLinux(uint32_t identity)
{
    if (!g_linux.game || !g_linux.connectionMapOffset)
        return nullptr;

    const uintptr_t game = *(const uintptr_t*)g_linux.game;
    if (!game)
        return nullptr;

    const uintptr_t session = *(const uintptr_t*)(game + g_linux.sessionOffset);
    if (!session)
        return nullptr;

    const auto* map = (const RpcLoggerLinux::ConnectionMap*)(session + g_linux.connectionMapOffset);
    auto* conn = (uint8_t*)map->Find(identity);
    if (!conn || *(const uint32_t*)(conn + g_linux.connectionIdentityOffset) != identity)
        return nullptr;

    return (RplConnection*)conn;
}

static bool IsDisconnectingLinux(const RplConnection* conn)
{
    const auto state = (RplConnectionState)(*((const uint8_t*)conn + g_linux.connectionStateOffset) & 0x7F);
    return state == RplConnectionState::Disconnecting || state == RplConnectionState::Severed;
}

// Kicks wait until the receive loop is done: disconnecting from inside it would change the
// connection the loop is still walking the messages of
thread_local std::vector<std::pair<uint32_t, uint32_t>> t_pendingKicks;

static bool QueueKick(uint32_t identity, uint32_t kickCode)
{
    if (!oRplConnection_Disconnect)
        return false;

    const RplConnection* conn = FindConnectionLinux(identity);
    if (!conn || IsDisconnectingLinux(conn))
        return false;

    t_pendingKicks.emplace_back(identity, kickCode);
    return true;
}

static void RunPendingKicks()
{
    // Swapped out first: Disconnect logs and could in theory get here again
    auto kicks = std::move(t_pendingKicks);
    t_pendingKicks.clear();
    for (const auto& [identity, kickCode] : kicks) {
        RplConnection* conn = FindConnectionLinux(identity);
        if (conn && !IsDisconnectingLinux(conn))
            oRplConnection_Disconnect(conn, kickCode);
    }
}

static void HandleInvoke(const WrappedVtable& wrapped, void* payload, void* instance, void* layout)
{
    // Back to the original first, so anything that looks at the payload sees the real class
    *(void***)payload = wrapped.original;

    const int64_t* ctx = t_receiveCtx;
    const uint8_t* info = ctx ? *(const uint8_t* const*)((const uint8_t*)ctx + g_linux.invocationInfoOffset) : nullptr;
    if (!info || !info[RpcLoggerLinux::kInfoActive])
        return wrapped.OriginalInvoke()(payload, instance, layout);

    const uint32_t connId = *(const uint32_t*)(info + RpcLoggerLinux::kInfoIdentity);
    const char* func = SafeRpcName(payload);
    const char* layoutName = layout ? *(const char* const*)layout : nullptr;
    const char* item = layoutName ? layoutName : "";

    uint32_t seq = 0;
    if (const auto it = t_payloadSeq.find(payload); it != t_payloadSeq.end()) {
        seq = it->second;
        t_payloadSeq.erase(it);
    }

    const auto config = g_config.load();
    const VulnerableFunction* rule = config->FindVulnerable(func, item);
    const std::string_view args = CaptureRpcArgs(*config, rule, func, payload);

    // Blocking skips only the invoke: the loop has already advanced the channel's sequence numbers
    // and releases the payload afterwards either way
    const bool blocked = rule && rule->block;
    if (!blocked)
        wrapped.OriginalInvoke()(payload, instance, layout);

    const bool kicked = rule && rule->kick && QueueKick(connId, MakeKickCode((KickCauseGroup)rule->group, rule->reason));

    LogIncomingRpc(*config, rule, connId, item, func, seq, args, blocked, kicked);
}

static void hkInvokeScriptRpc(void* payload, void* instance, void* layout) { HandleInvoke(g_wrappedScriptRpc, payload, instance, layout); }
static void hkInvokeNativeRpc(void* payload, void* instance, void* layout) { HandleInvoke(g_wrappedNativeRpc, payload, instance, layout); }

static void WrapVtable(WrappedVtable& wrapped, uintptr_t vtable, RpcInvokeFn invoke)
{
    if (!vtable)
        return;

    // Keep the RTTI data in front so the copy still identifies as the same class
    constexpr size_t slots = 8;
    wrapped.original = (void**)vtable;
    wrapped.copy = std::make_unique<void*[]>(kVtablePrefixSlots + slots);
    std::memcpy(wrapped.copy.get(), wrapped.original - kVtablePrefixSlots, sizeof(void*) * (kVtablePrefixSlots + slots));
    wrapped.copy[kVtablePrefixSlots + g_linux.invokeSlot] = (void*)invoke;
}

static void hkReceiveLoop(int64_t* ctx)
{
    int64_t* const previous = t_receiveCtx;
    t_receiveCtx = ctx;
    oReceiveLoop(ctx);
    t_receiveCtx = previous;

    if (!previous) {
        // Payloads that were queued but not run this pass keep our vtable and get their sequence number again next pass
        t_payloadSeq.clear();
        if (!t_pendingKicks.empty())
            RunPendingKicks();
    }
}

static void hkSortMessages(uint32_t count, uint8_t* messages, void* compare)
{
    oSortMessages(count, messages, compare);
    if (!t_receiveCtx || !messages)
        return;

    for (uint32_t i = 0; i < count; ++i) {
        const auto* msg = (const RplMessage*)(messages + i * sizeof(RplMessage));
        if (msg->category != RPL_MSG_RPC || msg->channelHandle == 0xFFFFFFFF || !msg->payload)
            continue;

        void**& vtable = *(void***)msg->payload;
        if (vtable == g_wrappedScriptRpc.original)
            vtable = g_wrappedScriptRpc.AddressPoint();
        else if (vtable == g_wrappedNativeRpc.original)
            vtable = g_wrappedNativeRpc.AddressPoint();
        else if (vtable != g_wrappedScriptRpc.AddressPoint() && vtable != g_wrappedNativeRpc.AddressPoint())
            continue;

        t_payloadSeq[msg->payload] = msg->seqNum;
    }
}
#endif

// The crash reporter keeps the resolved logs directory for its "logs-path:" metadata line
static EngineString FindLogsPath(image::module* module, gsl::span<const uint8_t> code)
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

int64_t(__fastcall* oDispatchRconCommand)(uintptr_t* registry, uint8_t* cmdLine, int64_t ctxA, int64_t ctxB);
static int64_t __fastcall hkDispatchRconCommand(uintptr_t* registry, uint8_t* cmdLine, int64_t ctxA, int64_t ctxB)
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

static const uint8_t* FindBackendLookupSite(const image::module* module)
{
    constexpr std::string_view message = "Trying to register connection of possibly unauthorized client.";
    constexpr size_t siteToLea = 0x14;
    constexpr size_t searchLength = 0x400;

    const uintptr_t function = PatternSearch::ResolveFunction(module, { message });
    if (!function)
        return nullptr;

    const auto regions = PatternSearch::ModuleRegions(module);
    const auto region = std::find_if(regions.begin(), regions.end(), [function](const auto& r) {
        return r.exec && function >= r.begin && function < r.end;
    });
    if (region == regions.end())
        return nullptr;

    const auto strings = PatternSearch::FindString(regions, message);
    const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(function), std::min<size_t>(region->end - function, searchLength));

    // The prefix keeps the whole call site inside the function
    const auto* reference = PatternSearch::FindRelativeReference(code, siteToLea + 3, 0, [&](const uint8_t* displacement) {
        return displacement[-3] == 0x4C && displacement[-2] == 0x8D && displacement[-1] == 0x05
            && std::find(strings.begin(), strings.end(), PatternSearch::ReadRelativeTarget(displacement)) != strings.end();
    });
    if (!reference)
        return nullptr;

    const uint8_t* site = reference - 3 - siteToLea;
    constexpr uint8_t testResult[] = { 0x4C, 0x8B, 0xF0, 0x48, 0x85, 0xC0 };
    if (site[0] != 0x48 || site[1] != 0x8B || site[2] != 0x0D || site[7] != 0xE8
        || std::memcmp(site + 12, testResult, sizeof(testResult)) != 0 || site[18] != 0x75)
        return nullptr;

    return site;
}

void __cdecl init([[maybe_unused]] const Version version, const HostApi& host)
{
    oFormatLogMessage = host.FormatLogMessage;

    g_configPath = RplLogger::Instance()->GetModuleDir() / "plugins" / "RpcLogger.json";

#ifndef _WIN32
    const auto module = image::get_module();
    if (!module)
        return;

    g_linux = RpcLoggerLinux::Resolve(PatternSearch::ModuleRegions(module));

    g_ScriptRpcVtable = (void*)g_linux.scriptRpcVtable;
    if (g_linux.backendApi && g_linux.findBackendPlayer) {
        g_BackendApi = g_linux.backendApi;
        oFindBackendPlayer = (decltype(oFindBackendPlayer))g_linux.findBackendPlayer;
    }
    if (g_linux.disconnect && g_linux.game && g_linux.connectionMapOffset)
        oRplConnection_Disconnect = (decltype(oRplConnection_Disconnect))g_linux.disconnect;

    LoadConfig();

    if (g_linux.rconDispatch) {
        hook::Transaction hooks;
        oDispatchRconCommand = (decltype(oDispatchRconCommand))g_linux.rconDispatch;
        if (!hooks.Attach(oDispatchRconCommand, &hkDispatchRconCommand))
            oDispatchRconCommand = nullptr;
    }

    bool canHook = g_linux.receiveLoop && g_linux.sortMessages && g_linux.invocationInfoOffset && g_linux.invokeSlot
        && (g_linux.scriptRpcVtable || g_linux.nativeRpcVtable);
    if (canHook) {
        WrapVtable(g_wrappedScriptRpc, g_linux.scriptRpcVtable, &hkInvokeScriptRpc);
        WrapVtable(g_wrappedNativeRpc, g_linux.nativeRpcVtable, &hkInvokeNativeRpc);

        hook::Transaction hooks;
        oReceiveLoop = (decltype(oReceiveLoop))g_linux.receiveLoop;
        oSortMessages = (decltype(oSortMessages))g_linux.sortMessages;
        // Both or neither: the sort hook only does something while the loop hook has the context
        if (!hooks.Attach(oReceiveLoop, &hkReceiveLoop) || !hooks.Attach(oSortMessages, &hkSortMessages)) {
            oReceiveLoop = nullptr;
            oSortMessages = nullptr;
            canHook = false;
        }
    }

    if (oFormatLogMessage) {
        if (!canHook)
            oFormatLogMessage(EngineLogLevel(LogLevel::Error), 1, "[RPC_LOGGER] outdated signature, incoming RPCs won't be logged or blocked");
        if (canHook && !oRplConnection_Disconnect)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] outdated signatures, vulnerable RPCs can't kick");
        if (!oDispatchRconCommand)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the RCON command dispatch, #rpc-reloadconfig won't work");
        if (canHook && (!g_linux.scriptRpcVtable || !g_linux.nativeRpcVtable))
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the %s RPC class, those RPCs won't be logged", g_linux.scriptRpcVtable ? "native" : "script");
        if (!g_BackendApi)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the backend player lookup, player names won't be logged");
        if (!g_linux.logsPathData)
            oFormatLogMessage(EngineLogLevel(LogLevel::Warning), 1, "[RPC_LOGGER] couldn't find the engine logs directory, using our own");
    }

    RplLogger::Instance()->Init({ (const char* const*)g_linux.logsPathData, (const uint32_t*)g_linux.logsPathLength });
#else
    if (const auto module = image::get_module()) {
        const auto data = module->code_bytes();
        if (data.empty())
            return;

        hook::Transaction hooks;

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

        result = PatternSearch::FindPattern(data, "48 89 5C 24 ?? 4C 89 4C 24 ?? 4C 89 44 24 ?? 48 89 54 24 ?? 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 48 8B DA 4C 8B E9 48 85 D2 0F 84 ?? ?? ?? ?? 0F B6 02 84 C0 0F 84 ?? ?? ?? ?? 3C 23");
        if (result) {
            oDispatchRconCommand = module->rva_to<std::remove_pointer_t<decltype(oDispatchRconCommand)>>((uintptr_t)result - handle);
            hooks.Attach(oDispatchRconCommand, &hkDispatchRconCommand);
        }

        funcRef = PatternSearch::ResolveFunction(module, { "Could not decode FrameCutoffBump message!" });
        if (funcRef) {
            oRplDispatchIncomingMessage = module->rva_to<std::remove_pointer_t<decltype(oRplDispatchIncomingMessage)>>(funcRef - handle);
            g_IdManagerOffset = FindIdManagerOffset(reinterpret_cast<uint8_t*>(funcRef), (const uint8_t*)oRplGetRecord);
            hooks.Attach(oRplDispatchIncomingMessage, &hkRplDispatchIncomingMessage);
        }

        // mov rcx, [BackendApi]; call BackendApi_FindPlayer
        if (const uint8_t* site = FindBackendLookupSite(module)) {
            g_BackendApi = GetAddress((uintptr_t)site, 3, 7);
            oFindBackendPlayer = module->rva_to<std::remove_pointer_t<decltype(oFindBackendPlayer)>>(GetAddress((uintptr_t)site + 0x7, 1, 5) - handle);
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

        RplLogger::Instance()->Init(logsPath);

        hooks.Commit();
    }
#endif
}

#ifdef _WIN32
BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     )
{
    if (ul_reason_for_call == DLL_PROCESS_DETACH)
        RplLogger::Instance()->Shutdown();

    return TRUE;
}
#else
__attribute__((destructor)) static void RpcLoggerDetach()
{
    RplLogger::Instance()->Shutdown();
}
#endif

