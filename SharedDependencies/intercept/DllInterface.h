// Ported from https://github.com/intercept/interceptAR (src/common/DllInterface.ixx, commit b28a1e4).
// Licensed under the Arma Public License Share Alike, see LICENSE.md next to this file.
// Changes: C++ module turned into a header, the plugin entry point is replaced by Intercept::Init (see the bottom),
// ScriptLoader is looked up through dlsym on Linux.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include "Util.h"
#include "../pluginsdk.h"

#ifdef _WIN32
#include <Windows.h>
#else
#include <dlfcn.h>
#endif


extern "C++" class VariableDataHolder;
extern "C++" class FunctionArgumentsHandler;
extern "C++" class FunctionResultHandler;
extern "C++" class ENF_Variable;


typedef void (*ScriptFunc)(FunctionArgumentsHandler& args, FunctionResultHandler& result);
extern "C++" class IScriptClassBaseSimple;
typedef void (*registerClassT)(IScriptClassBaseSimple* self, std::string_view name, bool doReg);

// LogLevel lives in pluginsdk.h, next to the engine logger it maps to.

//#TODO move into internal namespace, need exported for host, but normal users don't access this
extern "C++" class DllInterface {
public:
    static const uint64_t CurrentVersion = 2;
    uint64_t version = CurrentVersion;

    // Unused: Intercept::Print logs through HostApi::FormatLogMessage. Kept so the layout stays the same.
    void (*printLogMessage)(LogLevel level, std::string_view msg);

    // To not add/remove entries above here, even with changing CurrentVersion, thats not allowed.

    registerClassT regClass;
    bool (*varIsNull)(const VariableDataHolder* ivar);

    // Important, for now inputString needs to be null terminated, real std::string_view is not supported. That needs a change on host side, we still take std::string_view here so we don't need to change API version when this gets fixed
    void (*copyStringIntoVariable)(std::string_view inputString, const ENF_Variable* targetVariableType, VariableDataHolder* targetVariableDataHolder);


    // Intercept::FunctionType

    std::string_view (*Type_Function_GetName)(const void* functionType);
    void* (*Type_Function_GetModule)(const void* functionType);

    // Intercept::ClassType

    std::string_view (*Type_Class_GetName)(const void* classType);
    void* (*Type_Class_GetModule)(const void* classType);
    void* (*Type_Class_GetBaseClass)(const void* classType);
    std::span<void*> (*Type_Class_GetVariables)(const void* classType);
    std::span<void*> (*Type_Class_GetFunctions)(const void* classType);

    // Intercept::ScriptModule

    std::string_view (*Type_ScriptModule_GetName)(const void* scriptModule);
    void* (*Type_ScriptModule_FindType)(const void* scriptModule, std::string_view typeName);
    std::span<void*> (*Type_ScriptModule_GetVariables)(const void* scriptModule);
    std::span<void*> (*Type_ScriptModule_GetFunctions)(const void* scriptModule);
    std::span<void*> (*Type_ScriptModule_GetTypes)(const void* scriptModule);


};
inline DllInterface GDllInterface;
//#TODO move this

namespace Intercept {

    namespace internal {
        // The host's logger, set by Init.
        inline EngineLogFn GEngineLog = nullptr;
    }

    // Writes to the script log, as ScriptLoader does. Does nothing before Init.
    inline void Print(LogLevel level, std::string_view msg)
    {
        EngineLogText(internal::GEngineLog, level, 9, msg);
    }

};

/*
* ---------------------------------------------------------------------------------------
* ScriptLoader glue replaces interceptAR's InterceptEntryPoint.
*
* Our plugin loader gives a plugin no way to reach the host before its globals are
* constructed, so script classes created before Init are kept here and handed to the host
* once the plugin calls Intercept::Init from its init function.
* ---------------------------------------------------------------------------------------
*/
namespace Intercept {

    namespace internal {

        inline std::vector<std::pair<IScriptClassBaseSimple*, std::string_view>>& PendingClasses() {
            static std::vector<std::pair<IScriptClassBaseSimple*, std::string_view>> pending;
            return pending;
        }

        inline void RegClass(IScriptClassBaseSimple* self, std::string_view name) {
            if (GDllInterface.regClass)
                GDllInterface.regClass(self, name, true);
            else
                PendingClasses().emplace_back(self, name);
        }

    }

    /*
    * Fetches the interface from ScriptLoader (.dll or .so) and registers the script classes of this plugin.
    * The plugin loader loads every dll before it calls any init, so the priority doesn't matter.
    * Pass the HostApi your plugin's init received: the loader runs plugins from renamed copies,
    * so GetModuleHandleW(L"ScriptLoader.dll") would not find it.
    */
    inline bool Init(const HostApi& hostApi) {
        internal::GEngineLog = hostApi.FormatLogMessage;

        // No extension, so it matches ScriptLoader.dll and ScriptLoader.so
        const PluginModule host = hostApi.GetPluginModule ? hostApi.GetPluginModule(L"ScriptLoader") : nullptr;
        using GetInterfaceFn = const DllInterface* (__cdecl*)();
#ifdef _WIN32
        const auto getInterface = host ? reinterpret_cast<GetInterfaceFn>(GetProcAddress(reinterpret_cast<HMODULE>(host), "ScriptLoader_GetDllInterface")) : nullptr;
#else
        const auto getInterface = host ? reinterpret_cast<GetInterfaceFn>(dlsym(host, "ScriptLoader_GetDllInterface")) : nullptr;
#endif
        const DllInterface* hostDllInterface = getInterface ? getInterface() : nullptr;
        if (!hostDllInterface || hostDllInterface->version != DllInterface::CurrentVersion)
            return false;

        GDllInterface = *hostDllInterface;

        for (const auto& [self, name] : internal::PendingClasses())
            GDllInterface.regClass(self, name, true);
        internal::PendingClasses().clear();
        return true;
    }

};
