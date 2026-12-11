// Ported from https://github.com/intercept/interceptAR (src/common/Wrappers/ScriptModule.ixx, commit b28a1e4).
// Licensed under the Arma Public License Share Alike, see LICENSE.md next to this file.
// Changes: C++ module turned into a header.
#pragma once

#include <span>
#include <string_view>
#include "DllInterface.h"
#include "EnfusionTypes.h"

namespace Intercept {

    extern "C++" class ClassType;
    extern "C++" class FunctionType;

    extern "C++" class ScriptModule {
    public:


        //ClassType* FindType(std::string_view name) {
        //    return GDllInterface.Type_ScriptModule_FindType(this, name);
        //}

        static ClassType* FindType(std::string_view name) {
            return (ClassType*)GDllInterface.Type_ScriptModule_FindType(nullptr, name);
        }

        std::string_view GetName() {
            return GDllInterface.Type_ScriptModule_GetName(this);
        }

        std::span<ENF_Variable*> GetVariables() const {
            auto varSpan = GDllInterface.Type_ScriptModule_GetVariables(this);

            return std::span<ENF_Variable*>((ENF_Variable**)varSpan.data(), varSpan.size());
        }

        std::span<FunctionType*> GetFunctions() const {
            auto varSpan = GDllInterface.Type_ScriptModule_GetFunctions(this);

            return std::span<FunctionType*>((FunctionType**)varSpan.data(), varSpan.size());
        }

        std::span<ClassType*> GetTypes() const {
            auto varSpan = GDllInterface.Type_ScriptModule_GetTypes(this);

            return std::span<ClassType*>((ClassType**)varSpan.data(), varSpan.size());
        }


    };


}
