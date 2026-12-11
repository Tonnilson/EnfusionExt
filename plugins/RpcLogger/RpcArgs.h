#pragma once
#include <algorithm>
#include <string_view>
#include <simdjson.h>
#include <reforger/RplRpc.h>

namespace RpcArgs
{
    // Clients pick these sizes, so keep a hostile RPC from flooding the log
    constexpr uint32_t kMaxElements = 32;
    constexpr size_t kMaxString = 256;
    constexpr uint32_t kMaxNativeBytes = 64;

    inline void AppendHex(simdjson::builder::string_builder& sb, const uint8_t* data, uint32_t size)
    {
        static constexpr char digits[] = "0123456789abcdef";
        sb.append('"');
        for (uint32_t i = 0; i < size; ++i) {
            sb.append(digits[data[i] >> 4]);
            sb.append(digits[data[i] & 0xF]);
        }
        sb.append('"');
    }

    inline void AppendElement(simdjson::builder::string_builder& sb, ScriptVarCategory category, bool wide, std::string_view typeName, const uint8_t* p)
    {
        switch (category) {
        case ScriptVarCategory::Bool:
            sb.append(*p != 0);
            break;
        case ScriptVarCategory::Int:
            if (typeName == "bool")
                sb.append(*(const int32_t*)p != 0);
            else if (!wide)
                sb.append(*(const int32_t*)p);
            else if (typeName == "EntityID")
                AppendHex(sb, p, 8);
            else
                sb.append(*(const uint64_t*)p);
            break;
        case ScriptVarCategory::Float:
        case ScriptVarCategory::Vector:
            sb.append(*(const float*)p);
            break;
        case ScriptVarCategory::String: {
            const char* s = *(const char* const*)p;
            if (!s) {
                sb.append_null();
                break;
            }
            std::string_view text(s);
            sb.escape_and_append_with_quotes(text.substr(0, kMaxString));
            break;
        }
        case ScriptVarCategory::Class:
            // Instances serialize through their own Encode/Decode, only say whether one was sent
            if (*(void* const*)p)
                sb.escape_and_append_with_quotes(typeName);
            else
                sb.append_null();
            break;
        default:
            sb.append_null();
            break;
        }
    }

    // Script RPC: every parameter has a typed script variable
    inline void AppendScriptArgs(simdjson::builder::string_builder& sb, const RplRpcPayload* rpc)
    {
        const ScriptFunction* fn = rpc->function;
        const uint32_t count = fn && fn->params ? std::min<uint32_t>({ fn->paramCount, rpc->argCount, 16 }) : 0;

        sb.start_array();
        for (uint32_t i = 0; i < count; ++i) {
            const ScriptVar* var = fn->params[i];
            if (i)
                sb.append_comma();
            sb.start_object();
            if (!var) {
                sb.end_object();
                continue;
            }

            const ScriptVarType* type = var->Type();
            const std::string_view typeName = type && type->name ? type->name : "?";
            const auto category = (ScriptVarCategory)var->Category();
            const bool wide = category == ScriptVarCategory::Int && (typeName == "EntityID" || typeName == "WorldTimestamp");

            uint32_t stride = 4;
            switch (category) {
            case ScriptVarCategory::Bool:   stride = 1; break;
            case ScriptVarCategory::Int:    stride = wide ? 8 : 4; break;
            case ScriptVarCategory::String: stride = 8; break;
            case ScriptVarCategory::Class:  stride = 16; break;
            default: break;
            }

            sb.escape_and_append_with_quotes("name");
            sb.append_colon();
            sb.escape_and_append_with_quotes(var->name ? std::string_view(var->name) : std::string_view());
            sb.append_comma();
            sb.escape_and_append_with_quotes("type");
            sb.append_colon();
            sb.escape_and_append_with_quotes(typeName);
            sb.append_comma();
            sb.escape_and_append_with_quotes("value");
            sb.append_colon();

            const uint8_t* slot = rpc->argData + rpc->argOffsets[i];
            if (!var->IsStaticArray()) {
                AppendElement(sb, category, wide, typeName, slot);
            }
            else {
                // Static arrays keep a pointer to their elements, which follow it inline
                const uint8_t* data = *(const uint8_t* const*)slot;
                const uint32_t n = data ? std::min(var->ElementCount(), kMaxElements) : 0;
                sb.start_array();
                for (uint32_t e = 0; e < n; ++e) {
                    if (e)
                        sb.append_comma();
                    AppendElement(sb, category, wide, typeName, data + e * stride);
                }
                sb.end_array();
            }
            sb.end_object();
        }
        sb.end_array();
    }

    // Native RPC: no type information, just the parameter names and raw bytes
    inline void AppendNativeArgs(simdjson::builder::string_builder& sb, const RplRpcPayload* rpc)
    {
        const RplRpcDescriptor* desc = rpc->descriptor;
        const uint32_t count = desc && desc->params ? std::min<uint32_t>({ desc->paramCount, rpc->argCount, 16 }) : 0;

        sb.start_array();
        for (uint32_t i = 0; i < count; ++i) {
            const RplRpcParam& param = desc->params[i];
            if (i)
                sb.append_comma();
            sb.start_object();
            sb.escape_and_append_with_quotes("name");
            sb.append_colon();
            sb.escape_and_append_with_quotes(param.name ? std::string_view(param.name) : std::string_view());
            sb.append_comma();
            sb.escape_and_append_with_quotes("size");
            sb.append_colon();
            sb.append(param.size);
            sb.append_comma();
            sb.escape_and_append_with_quotes("bytes");
            sb.append_colon();
            AppendHex(sb, rpc->argData + rpc->argOffsets[i], std::min(param.size, kMaxNativeBytes));
            sb.end_object();
        }
        sb.end_array();
    }

    // Writes the payload's arguments as a JSON array, scriptRpcVtable tells SRpc from CRpc
    inline void Append(simdjson::builder::string_builder& sb, const void* payload, const void* scriptRpcVtable)
    {
        const auto* rpc = (const RplRpcPayload*)payload;
        if (!rpc || !rpc->argData) {
            sb.start_array();
            sb.end_array();
            return;
        }

        if (scriptRpcVtable && rpc->vtable == scriptRpcVtable)
            AppendScriptArgs(sb, rpc);
        else
            AppendNativeArgs(sb, rpc);
    }
}
