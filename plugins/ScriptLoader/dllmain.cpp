// dllmain.cpp : Defines the entry point for the DLL application.
#include "pch.h"
#include "Enfusion.h"
#include "LinuxSignatures.h"
#include <mutex>

void __cdecl init([[maybe_unused]] const Version version, [[maybe_unused]] const HostApi& host);
extern "C" {
    PLUGIN_EXPORT PluginInfo GPluginInfo = {
        .init = init,
        .priority = 999
    };
}

static ScriptClassBase** g_registratorHead = nullptr;

EnfScriptClass* (__fastcall* oFindClass)(EnfScriptModule* module, const char* name);
#ifdef _WIN32
void(__fastcall* oRegisterScriptFunc)(EnfScriptModule* module, EnfScriptClass* scriptClass, const char* name, ScriptFunc fn, int a5, bool a6);
#else
// The Linux build has no int parameter before the flag
void(*oRegisterScriptFunc)(EnfScriptModule* module, EnfScriptClass* scriptClass, const char* name, ScriptFunc fn, bool a5);
#endif
bool(__fastcall* oIsNullHolder)(const VariableDataHolder* holder);
void(__fastcall* oSetString)(const char* str, const ENF_Variable* variable, VariableDataHolder* holder, bool a4);

static void RegisterNative(EnfScriptModule* module, EnfScriptClass* cls, const char* name, ScriptFunc fn)
{
#ifdef _WIN32
    oRegisterScriptFunc(module, cls, name, fn, 0, true);
#else
    oRegisterScriptFunc(module, cls, name, fn, true);
#endif
}

static EngineLogFn g_engineLog = nullptr;

static void Log(LogLevel level, std::string_view msg)
{
    EngineLogText(g_engineLog, level, 9, std::format("ScriptLoader: {}", msg));
}

/*
* static proto bool IsLoaded();
* Bound on every registered class, a script call only gets here once the native functions are bound
*/
static void IsLoaded(FunctionArgumentsHandler& args, FunctionResultHandler& result)
{
    // The handler is { data holder, variable }. Written directly because the typed setter refuses a result that is typed as a real bool rather than as an int.
    const auto [holder, var] = *reinterpret_cast<std::pair<VariableDataHolder*, ENF_Variable*>*>(&result);
    if (!holder || !var || (oIsNullHolder && oIsNullHolder(holder)))
        return;

    const VariableType type = var->GetVariableType();
    if ((type == VariableType::BoolT || type == VariableType::IntT) && !var->GetVariableSubType().isSet(VariableSubType::Pointer))
        holder->GetAs<int>() = 1;
}

class NativeScriptClass final : public ScriptClassBase
{
public:
    NativeScriptClass(IScriptClassBaseSimple* desc, std::string_view name)
        : desc_(desc), name_(name)
    {
    }

    const std::string& Name() const
    {
        return name_;
    }

    bool OnAfterCompile(const CompilationContext& ctx) override
    {
        if (!((ctx.flags >> 4) & 1))
            return true;

        EnfScriptClass* cls = oFindClass(ctx.module, name_.c_str());
        if (!cls) {
            Log(LogLevel::Warning, std::format("Tried to register class {} but didn't find its script declaration", name_));
            return true;
        }

        // The plugin binds its native functions here
        EnfScriptModule* module = ctx.module;
        bool hasIsLoaded = false;
        desc_->DoSetup([module, cls, &hasIsLoaded](std::string_view name, ScriptFunc fn) {
            hasIsLoaded |= name == "IsLoaded";
            RegisterNative(module, cls, std::string(name).c_str(), fn);
            }, reinterpret_cast<Intercept::ClassType*>(cls));

        // Base function of every class, unless the plugin brought its own
        if (!hasIsLoaded)
            RegisterNative(module, cls, "IsLoaded", &IsLoaded);

        // The name is read from the engine's class, so a wrong layout shows here
        Log(LogLevel::Normal, std::format("Bound native functions to script class {}", cls->name ? cls->name : "?"));

        return true;
    }

private:
    IScriptClassBaseSimple* desc_;
    std::string name_;
};

static std::mutex g_classesMutex;
static std::vector<NativeScriptClass*> g_pendingClasses;
static const char* g_moduleName = nullptr;

// g_classesMutex has to be held
static void LinkScriptClass(NativeScriptClass* cls)
{
    // The engine only calls registrators whose module name is the same pointer as its own
    cls->moduleName = g_moduleName;

    ScriptClassBase** link = g_registratorHead;

    while (*link)
        link = &(*link)->next;

    *link = cls;

    Log(LogLevel::Normal, std::format("Registered class {}", cls->Name()));
}

static void RegClass(IScriptClassBaseSimple* self, std::string_view name, bool doReg)
{
    // First slot of the plugin object's internal buffer, unregistering isn't supported
    void*& registrator = reinterpret_cast<void**>(self)[1];
    if (!doReg || registrator)
        return;

    const auto cls = new NativeScriptClass(self, name);
    registrator = cls;

    std::lock_guard<std::mutex> lk(g_classesMutex);
    if (g_moduleName)
        LinkScriptClass(cls);
    else
        g_pendingClasses.push_back(cls);
}

static bool VarIsNull(const VariableDataHolder* holder)
{
    return !oIsNullHolder || oIsNullHolder(holder);
}

static void CopyStringIntoVariable(std::string_view str, const ENF_Variable* variable, VariableDataHolder* holder)
{
    // The engine copies the string into its own memory
    if (oSetString)
        oSetString(str.data(), variable, holder, false);
    else
        Log(LogLevel::Error, "Can't write a string to script, SetString wasn't found");
}

template <class T>
static std::span<void*> AsVoidSpan(const ENF_Array<T*>& array)
{
    return { (void**)array.data, array.size };
}

extern "C" PLUGIN_EXPORT const DllInterface* __cdecl ScriptLoader_GetDllInterface()
{
    GDllInterface.regClass = RegClass;
    GDllInterface.varIsNull = VarIsNull;
    GDllInterface.copyStringIntoVariable = CopyStringIntoVariable;

    // Function types aren't known yet
    GDllInterface.Type_Function_GetName = [](const void*) { return std::string_view(); };
    GDllInterface.Type_Function_GetModule = [](const void*) -> void* { return nullptr; };

    GDllInterface.Type_Class_GetName = [](const void* cls) { return std::string_view(((const EnfScriptClass*)cls)->name); };
    GDllInterface.Type_Class_GetModule = [](const void* cls) -> void* { return ((const EnfScriptClass*)cls)->module; };
    GDllInterface.Type_Class_GetBaseClass = [](const void* cls) -> void* { return ((const EnfScriptClass*)cls)->baseClass; };
    GDllInterface.Type_Class_GetVariables = [](const void* cls) { return AsVoidSpan(((const EnfScriptClass*)cls)->variables); };
    GDllInterface.Type_Class_GetFunctions = [](const void*) { return std::span<void*>(); };

    GDllInterface.Type_ScriptModule_GetName = [](const void* module) { return std::string_view(((const EnfScriptModule*)module)->name); };
    GDllInterface.Type_ScriptModule_FindType = [](const void*, std::string_view) -> void* { return nullptr; };
    GDllInterface.Type_ScriptModule_GetVariables = [](const void* module) { return AsVoidSpan(((const EnfScriptModule*)module)->variables); };
    GDllInterface.Type_ScriptModule_GetFunctions = [](const void* module) { return AsVoidSpan(((const EnfScriptModule*)module)->functions); };
    GDllInterface.Type_ScriptModule_GetTypes = [](const void* module) { return AsVoidSpan(((const EnfScriptModule*)module)->types); };

    return &GDllInterface;
}

static const char* FindModuleName(const char* name)
{
    for (auto node = *g_registratorHead; node; node = node->next) {
        if (node->moduleName && strcmp(node->moduleName, name) == 0)
            return node->moduleName;
    }

    return nullptr;
}

static void RegisterScriptClasses()
{
    // The list is filled by the engine's static initializers, which might not have run yet
    const char* moduleName = nullptr;
    for (int i = 0; i < 3000 && !moduleName; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        moduleName = FindModuleName("ModuleGame");
    }
    if (!moduleName) {
        Log(LogLevel::Error, "Couldn't find the game script module, no classes were registered");
        return;
    }

    std::lock_guard<std::mutex> lk(g_classesMutex);
    g_moduleName = moduleName;

    for (const auto cls : g_pendingClasses)
        LinkScriptClass(cls);

    g_pendingClasses.clear();
}

void __cdecl init([[maybe_unused]] const Version version, const HostApi& host)
{
    g_engineLog = host.FormatLogMessage;

#ifndef _WIN32
    if (const auto module = image::get_module()) {
        const auto data = module->code_bytes();
        if (data.empty())
            return;

        const auto found = ScriptLoaderLinux::Resolve(PatternSearch::ModuleRegions(module), data);
        g_registratorHead = reinterpret_cast<ScriptClassBase**>(found.registratorHead);
        oFindClass = reinterpret_cast<decltype(oFindClass)>(found.findClass);
        oRegisterScriptFunc = reinterpret_cast<decltype(oRegisterScriptFunc)>(found.registerScriptFunc);
        oIsNullHolder = reinterpret_cast<decltype(oIsNullHolder)>(found.isNullHolder);
        oSetString = reinterpret_cast<decltype(oSetString)>(found.setString);
#else
    if (const auto module = image::get_module()) {
        const auto data = module->code_bytes();
        if (data.empty())
            return;

        const uint8_t* result = nullptr;


        // Walks the registrator list, the head is loaded by the mov rbx, [rip+X] at +0x0F
        result = PatternSearch::FindPattern(data, "48 89 5C 24 ?? 48 89 74 24 ?? 57 48 83 EC ?? 48 8B 1D ?? ?? ?? ?? 48 8B F1 48 8B 3D");
        if (result)
            g_registratorHead = (ScriptClassBase**)(result + 0x16 + *(const int32_t*)(result + 0x12));

        result = PatternSearch::FindPattern(data, "48 83 EC 38 4C 8B C2 41 B1 02 48 8D 54 24 ?? E8 ?? ?? ?? ?? 48 8B 00 48 83 C4 38 C3");
        oFindClass = (decltype(oFindClass))result;

        // Include the terminator so longer strings with the same prefix don't match
        result = PatternSearch::ResolveCallAfterString(*module, data, std::string_view("IsVariableSetDirectly", sizeof("IsVariableSetDirectly")), 0x0A);
        oRegisterScriptFunc = (decltype(oRegisterScriptFunc))result;

        // Same helpers the engine's own natives use for null checks and string results
        result = PatternSearch::FindPattern(data, "48 8B 05 ?? ?? ?? ?? 48 3B 88 ?? ?? ?? ?? 74 ?? 48 3B 88 ?? ?? ?? ?? 74 ?? 32 C0 C3 B0 01 C3");
        oIsNullHolder = (decltype(oIsNullHolder))result;

        result = PatternSearch::FindPattern(data, "48 83 EC 38 4C 8B 15 ?? ?? ?? ?? 48 85 C9 75 ?? 49 8B 8A ?? ?? ?? ?? 49 8B 00 48 85 C0 75 ?? 49 8B 82 ?? ?? ?? ?? 49 89 00 44 88 4C 24 20 4D 8B C8 4C 8B C2 48 8B D1 48 8B 0D ?? ?? ?? ?? E8");
        oSetString = (decltype(oSetString))result;
#endif

        // Without these native functions still work, but can't write any values back to script
        if (!oIsNullHolder || !oSetString)
            Log(LogLevel::Warning, std::format("Outdated signatures (IsNull: {}, SetString: {})", oIsNullHolder != nullptr, oSetString != nullptr));

        if (!g_registratorHead || !oFindClass || !oRegisterScriptFunc) {
            Log(LogLevel::Error, std::format("Outdated signatures (registrators: {}, FindClass: {}, RegisterScriptFunc: {})",
                g_registratorHead != nullptr, oFindClass != nullptr, oRegisterScriptFunc != nullptr));

            return;
        }

        std::thread(RegisterScriptClasses).detach();
    }
}

#ifdef _WIN32
BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     )
{
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH:
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
    case DLL_PROCESS_DETACH:
        break;
    }
    return TRUE;
}
#endif

