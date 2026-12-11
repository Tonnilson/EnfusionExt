#pragma once
#include <intercept/InterceptCommon.h>

// Engine-side types. Only the parts ScriptLoader touches are known.

// What Intercept::ClassType points at
struct EnfScriptClass
{
    /* 0x00 */ void*                    _pad00;
    /* 0x08 */ VariableTypeInfo         type;
    /* 0x10 */ const char*              name;
    /* 0x18 */ struct EnfScriptModule*  module;
    /* 0x20 */ void*                    _pad20;
    /* 0x28 */ EnfScriptClass*          baseClass;
    /* 0x30 */ uint8_t                  _pad30[0x28];
    /* 0x58 */ ENF_Array<ENF_Variable*> variables;
};

// What Intercept::ScriptModule points at
struct EnfScriptModule
{
    /* 0x00 */ uint8_t                     _pad00[0x18];
    /* 0x18 */ const char*                 name;
    /* 0x20 */ ENF_Array<void*>            functions;
    /* 0x30 */ ENF_Array<ENF_Variable*>    variables;
    /* 0x40 */ uint8_t                     _pad40[0x10];
    /* 0x50 */ ENF_Array<EnfScriptClass*>  types;
};

struct CompilationContext
{
    /* 0x00 */ void*            _pad00;
    /* 0x08 */ void*            _pad08;
    /* 0x10 */ EnfScriptModule* module;     // script module that was just compiled
    /* 0x18 */ uint32_t         flags;      // bit 4 is set on the pass that binds native functions
};

// Node in the engine's singly linked list of script registrators. After a script module is
// compiled the engine walks the list and calls into every node that belongs to that module.
// The vtable has 9 slots, every engine registrator leaves 2-7 as the stubs below.
struct ScriptClassBase
{
    /* 0x00 */ virtual ~ScriptClassBase() = default;
    /* 0x08 */ virtual bool Slot1(void*) { return true; }                         // engine classes register themselves here
    /* 0x10 */ virtual bool OnAfterCompile(const CompilationContext&) { return true; }
    /* 0x18 */ virtual bool Slot3(const CompilationContext&) { return true; }     // called right after OnAfterCompile
    /* 0x20 */ virtual void Slot4(const CompilationContext&) {}
    /* 0x28 */ virtual bool Slot5() { return true; }
    /* 0x30 */ virtual void Slot6() {}
    /* 0x38 */ virtual void Slot7() {}
    /* 0x40 */ virtual int  Slot8() { return 0; }                                 // sort key the engine reads when it inserts a node

    /* 0x08 */ const char*      moduleName = nullptr;   // compared by pointer, not by content
    /* 0x10 */ ScriptClassBase* next = nullptr;
};

static_assert(offsetof(EnfScriptClass, variables) == 0x58 && offsetof(EnfScriptClass, baseClass) == 0x28);
static_assert(offsetof(EnfScriptModule, types) == 0x50 && offsetof(EnfScriptModule, variables) == 0x30);
static_assert(sizeof(ENF_Variable) == 0x28);
