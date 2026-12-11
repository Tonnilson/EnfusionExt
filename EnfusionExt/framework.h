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
#include <wil/stl.h>
#include <wil/win32_helpers.h>
#include <iostream>
#include <xstring>
#include <pluginsdk.h>
#include <PatternSearch.hpp>
#include <objbase.h>

#include <Shlwapi.h>
#pragma comment(lib, "Shlwapi.lib")

#if defined(_MSC_VER)
struct alignas(16) uint128_t { uint64_t lo, hi; };
#else
using uint128_t = unsigned __int128;
#endif