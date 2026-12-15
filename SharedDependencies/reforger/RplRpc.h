#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

struct ScriptVarType
{
    void**      vtable;
    uint32_t    typeCode;
    uint32_t    _unk0C;
    const char* name;
};

struct ScriptVar
{
    void**      vtable;
    const char* name;
    uint32_t    typeInfo;        // low 28 bits index the module's type table, top 4 bits the category
    uint32_t    flags;           // 0x40 = static array (vector is one too)
    /* 0x18 */ uint8_t*    module;          // type table at +0x50
    /* 0x20 */ uint16_t    dim0;
    /* 0x22 */ uint16_t    dim1;

    static constexpr uint32_t kStaticArray = 0x40;

    uint32_t Category() const { return typeInfo >> 28; }
    bool IsStaticArray() const { return (flags & kStaticArray) != 0; }
    uint32_t ElementCount() const { return IsStaticArray() ? dim0 * (dim1 ? dim1 : 1) : 1; }

    const ScriptVarType* Type() const
    {
        if (!module)
            return nullptr;
        auto table = *(ScriptVarType***)(module + 0x50);
        return table ? table[typeInfo & 0x0FFFFFFF] : nullptr;
    }
};

// Script variable categories, the top 4 bits of ScriptVar::typeInfo
enum class ScriptVarCategory : uint32_t
{
    Bool = 1,       // 1 byte
    Int = 2,        // 4 bytes, 8 for EntityID and WorldTimestamp
    Float = 3,      // 4 bytes
    Vector = 4,     // 4 bytes per component, always a static array of 3
    String = 5,     // char*, also ResourceName and UUID
    Class = 6,      // script class or array, 16 bytes with the instance pointer first
};

// The Linux build has 8 more bytes in front of the parameters (SRpc's invoke reads them at 0x28 and 0x60)
struct ScriptFunction
{
#ifdef _WIN32
    /* 0x00 */ uint8_t     _pad00[0x20];
    /* 0x20 */ ScriptVar** params;
    /* 0x28 */ uint8_t     _pad28[0x30];
    /* 0x58 */ uint8_t     paramCount;
#else
    /* 0x00 */ uint8_t     _pad00[0x28];
    /* 0x28 */ ScriptVar** params;
    /* 0x30 */ uint8_t     _pad30[0x30];
    /* 0x60 */ uint8_t     paramCount;
#endif
};

// One entry of RplRpcDescriptor::params, built per parameter when the RPC is registered
struct RplRpcParam
{
    /* 0x00 */ const char* name;
    /* 0x08 */ uint8_t     _pad08[0x08];
    /* 0x10 */ uint32_t    size;            // bytes the argument takes in the payload
    /* 0x14 */ uint8_t     _pad14[0x64];
};
static_assert(sizeof(RplRpcParam) == 0x78);

struct RplRpcDescriptor
{
    /* 0x00 */ const char*  name;
    /* 0x08 */ uint8_t      _pad08[0x08];
    /* 0x10 */ bool         unreliable;
    /* 0x11 */ uint8_t      _pad11[0x17];
    /* 0x28 */ RplRpcParam* params;
    /* 0x30 */ uint32_t     paramCapacity;
    /* 0x34 */ uint32_t     paramCount;
};

struct RplRpcPayload
{
    /* 0x00 */ void**            vtable;    // SRpc or CRpc
    /* 0x08 */ int32_t           refCount;
    /* 0x0C */ uint32_t          _unk0C;
    /* 0x10 */ uint8_t           _argBuffer10[0x18];
    /* 0x28 */ uint8_t*          argData;   // argument i lives at argData + argOffsets[i]
    /* 0x30 */ uint8_t           _argBuffer30[0x20];
    /* 0x50 */ RplRpcDescriptor* descriptor;
    /* 0x58 */ uint32_t          itemId;
    /* 0x5C */ uint32_t          argOffsets[16];
    /* 0x9C */ uint32_t          argCount;
    /* 0xA0 */ bool              _unkA0;
    /* 0xA1 */ uint8_t           _padA1[0x07];
    /* 0xA8 */ ScriptFunction*   function;  // SRpc only, CRpc keeps its native method here
};
static_assert(offsetof(RplRpcPayload, descriptor) == 0x50);
static_assert(offsetof(RplRpcPayload, argCount) == 0x9C);
static_assert(offsetof(RplRpcPayload, function) == 0xA8);
