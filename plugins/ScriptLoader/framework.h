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
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <iostream>
#include <variant>
#include <format>
#include <thread>
#include <chrono>
#include <mutex>

#include <PatternSearch.hpp>
#include <pluginsdk.h>
