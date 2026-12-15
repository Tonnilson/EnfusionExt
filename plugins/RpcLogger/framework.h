#pragma once

#include <image.h>
#include <platform.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN             // Exclude rarely-used stuff from Windows headers
// Windows Header Files
#include <windows.h>
#pragma comment( lib, "ntdll.lib" )
#endif

#include <vector>
#include <string>
#include <cassert>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <iostream>
#include <variant>
#include <array>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <chrono>
#include <format>

#include <hook.hpp>
#include <pluginsdk.h>
#include <simdjson.h>
#include "Logger.h"
#include <reforger/RplConnection.h>
#include <reforger/RplMessage.h>
#include <reforger/BackendPlayer.h>
#include <reforger/RplRpc.h>
#include "RpcArgs.h"
#include "RpcConfig.h"
#include "PatternSearch.hpp"
#include "LinuxSignatures.h"

// Target of a rip-relative operand: the 32-bit displacement at AddressOfCall + index, relative to the end of the instruction
static uintptr_t GetAddress(uintptr_t AddressOfCall, int index, int length)
{
    if (!AddressOfCall)
        return 0;

    int32_t delta;
    std::memcpy(&delta, reinterpret_cast<const void*>(AddressOfCall + index), sizeof(delta));
    return (AddressOfCall + delta + length);
}
