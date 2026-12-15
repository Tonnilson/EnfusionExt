#pragma once

#include <image.h>
#include <platform.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN             // Exclude rarely-used stuff from Windows headers
// Windows Header Files
#include <windows.h>
#include <wil/stl.h>
#include <wil/win32_helpers.h>
#include <Shlwapi.h>
#pragma comment(lib, "Shlwapi.lib")
#else
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/types.h>
#endif

#include <algorithm>
#include <cwctype>
#include <vector>
#include <string>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <string_view>
#include <thread>
#include <iostream>
#include <pluginsdk.h>
#include <PatternSearch.hpp>
#include <GameVersion.hpp>
#include <EngineLog.hpp>
