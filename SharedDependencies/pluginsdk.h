#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

#ifdef _WIN32
// Put in front of GPluginInfo and anything else the loader or other plugins look up by name.
#define PLUGIN_EXPORT __declspec(dllexport)
#else
// x86-64 Linux has a single calling convention, the MSVC keywords are kept so declarations stay shared.
#ifndef __cdecl
#define __cdecl
#endif
// Build plugins with -fvisibility=hidden, only symbols marked with this are exported.
#define PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

struct Version
{
    union
    {
        struct
        {
            uint16_t major;
            uint16_t minor;
            uint16_t build;
            uint16_t revision;
        };
        uint64_t version;
    };

    constexpr Version()
        : version{ 0 }
    {
    }

    constexpr Version(uint64_t version)
        : version{ version }
    {
    }

    constexpr Version(uint16_t major, uint16_t minor, uint16_t build = 0, uint16_t revision = 0)
        : major{ major }, minor{ minor }, build{ build }, revision{ revision }
    {
    }

    constexpr Version& operator=(uint64_t rhs)
    {
        version = rhs;
        return *this;
    }

    constexpr int compare(const Version& other) const noexcept
    {
        if (major != other.major)
            return major > other.major ? 1 : -1;

        if (minor != other.minor)
            return minor > other.minor ? 1 : -1;

        if (build != other.build)
            return build > other.build ? 1 : -1;

        if (revision != other.revision)
            return revision > other.revision ? 1 : -1;

        return 0;
    }


    constexpr auto operator<=>(const Version& other) const noexcept
    {
        return compare(other);
    }
};

constexpr Version PLUGIN_SDK_VERSION{ 1,1,0,0 };

// The HMODULE of a plugin on Windows, its dlopen handle on Linux.
struct HINSTANCE__;
using PluginModule = HINSTANCE__*;

// Same as Enforce Script. The engine logger takes it as a bit: 1 << level.
enum class LogLevel : uint8_t {
    Spam,
    Verbose,
    Debug,
    Normal,
    Warning,
    Error,
    Fatal
};

constexpr int64_t EngineLogLevel(LogLevel level)
{
    return int64_t{ 1 } << static_cast<int>(level);
}

// The engine's printf style logger. Pass EngineLogLevel(level) as level; category 1 is the general log, ScriptLoader writes to 9.
using EngineLogFn = uint64_t(__cdecl*)(int64_t level, int64_t category, const char* format, ...);

// Writes msg as plain text (a '%' in it is printed, not read as a format). Does nothing if log is nullptr. Messages are cut at 1021 characters.
inline void EngineLogText(EngineLogFn log, LogLevel level, int64_t category, std::string_view msg)
{
    if (!log)
        return;

    const int len = static_cast<int>(std::min<size_t>(msg.size(), 1021));
    log(EngineLogLevel(level), category, "%.*s", len, msg.data());
}

// Services the host (dbgcore.dll on Windows, EnfusionExt.so on Linux) offers to plugins. Valid for the whole session.
struct HostApi
{
    Version sdk_version{ PLUGIN_SDK_VERSION };

    /*
    * Returns a loaded plugin by its file name in the plugins folder, such as L"ScriptLoader.dll" or
    * L"ScriptLoader", case insensitive; nullptr if no such plugin is loaded. Pass the name without
    * its extension to find the plugin on both Windows (.dll) and Linux (.so).
    * Use this instead of GetModuleHandleW or dlopen: plugins are loaded from a renamed copy, so their
    * module name is not their file name.
    */
    PluginModule(__cdecl* GetPluginModule)(const wchar_t* name);

    // The engine's logger, resolved once by the host before any init runs; nullptr if its signature was not found in this game build.
    EngineLogFn FormatLogMessage;
};

struct PluginInfo
{
    Version sdk_version{ PLUGIN_SDK_VERSION };
    void(__cdecl* init)(const Version version, const HostApi& host);
    int priority;
};