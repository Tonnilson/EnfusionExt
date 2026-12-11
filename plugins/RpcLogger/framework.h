#pragma once

#define WIN32_LEAN_AND_MEAN             // Exclude rarely-used stuff from Windows headers
// Windows Header Files
#include <pe/module.h>

#include <windows.h>
#include <vector>
#include <string>
#include <cassert>
#include <ShlObj.h>
#include <KnownFolders.h>
#include <codecvt>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <wil/stl.h>
#include <wil/win32_helpers.h>
#include <iostream>
#include <variant>
#include <shellapi.h>
#include <array>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <chrono>
#include <format>

#include <detours.hpp>
#include <pluginsdk.h>
#include <io.h>
#include <simdjson.h>
#include "Logger.h"
#include <reforger/RplConnection.h>
#include <reforger/RplMessage.h>
#include <reforger/BackendPlayer.h>
#include <reforger/RplRpc.h>
#include "RpcArgs.h"
#include "RpcConfig.h"
#include "PatternSearch.hpp"

#pragma comment( lib, "ntdll.lib" )

#if defined(_MSC_VER)
struct alignas(16) uint128_t { uint64_t lo, hi; };
#else
using uint128_t = unsigned __int128;
#endif

static uintptr_t GetAddress(uintptr_t AddressOfCall, int index, int length)
{
    if (!AddressOfCall)
        return 0;

    long delta = *(long*)(AddressOfCall + index);
    return (AddressOfCall + delta + length);
}