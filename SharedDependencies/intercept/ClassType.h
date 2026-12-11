// Ported from https://github.com/intercept/interceptAR (src/common/Wrappers/ClassType.ixx, commit b28a1e4).
// Licensed under the Arma Public License Share Alike, see LICENSE.md next to this file.
// Changes: C++ module turned into a header.
#pragma once

#include <span>
#include <string_view>
#include "DllInterface.h"
#include "EnfusionContainers.h"
#include "EnfusionTypes.h"

namespace Intercept {

    extern "C++" class ScriptModule;

    extern "C++" class FunctionType {
    public:

        std::string_view GetName() const {
            return GDllInterface.Type_Function_GetName(this);
        }
        ScriptModule* GetModule() const { return nullptr; }
    };


    extern "C++" class ClassType {
    public:

        std::string_view (*Type_Class_GetName)(void* classType);
        void* (*Type_Class_GetModule)(void* classType);
        void* (*Type_Class_GetBaseClass)(void* classType);
        std::span<void*> (*Type_Class_GetVariables)(void* classType);
        std::span<void*> (*Type_Class_GetFunctions)(void* classType);

        std::string_view GetName() const {
            return GDllInterface.Type_Class_GetName(this);
        }
        ScriptModule* GetModule() const {
            return (ScriptModule*)GDllInterface.Type_Class_GetModule(this);
        }
        ClassType* GetBaseClass() const {
            return (ClassType*)GDllInterface.Type_Class_GetBaseClass(this);
        }

        void* GetVariable() const { return nullptr; }
        void GetFunction(std::string_view name) const {}


        std::span<ENF_Variable*> GetVariables() const {
            auto varSpan = GDllInterface.Type_Class_GetVariables(this);

            return std::span<ENF_Variable*>((ENF_Variable**)varSpan.data(), varSpan.size());
        }
    };


}
