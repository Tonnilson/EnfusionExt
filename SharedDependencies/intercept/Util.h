// Ported from https://github.com/intercept/interceptAR (src/common/Util.ixx, commit b28a1e4).
// Licensed under the Arma Public License Share Alike, see LICENSE.md next to this file.
// Changes: C++ module turned into a header, ANSI WinAPI calls made explicit, #undef ERROR removed,
// the non-Windows branches implemented for Linux instead of raising SIGTRAP.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <compare>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
//#include <Psapi.h>
#include <Windows.h>
#else
#include <dlfcn.h>
#include <signal.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#endif


using namespace std::string_view_literals;

#define I_INLINE inline


namespace Util {
    I_INLINE std::vector<std::string_view>& split(std::string_view s, char delim, std::vector<std::string_view>& elems) {
        std::string::size_type lastPos = 0;
        const std::string::size_type length = s.length();

        while (lastPos < length + 1) {
            std::string::size_type pos = s.find_first_of(delim, lastPos);
            if (pos == std::string::npos) {
                pos = length;
            }

            // if (pos != lastPos || !trimEmpty)
            elems.emplace_back(s.data() + lastPos, pos - lastPos);

            lastPos = pos + 1;
        }

        return elems;
    }


    I_INLINE std::vector<std::string_view> split(std::string_view s, char delim) {
        std::vector<std::string_view> elems;
        split(s, delim, elems);
        return elems;
    }

    I_INLINE std::string_view trim(std::string_view string, std::string_view trimChars) {
        if (string.empty())
            return "";

        auto begin = string.find_first_not_of(trimChars);
        auto end = string.find_last_not_of(trimChars);
        if (begin == std::string::npos)
            return std::string_view();
        if (end == std::string::npos)
            end = string.length() - 1;
        return string.substr(begin, end - begin + 1);
    }


    I_INLINE std::string_view trim(std::string_view string) {
        /*
         * Trims tabs and spaces on either side of the string.
         */
        if (string.empty())
            return "";

        return trim(string, "\t "sv);
    }

    I_INLINE std::string toLower(std::string_view string) {
        std::string ret(string);
        std::transform(ret.begin(), ret.end(), ret.begin(), [](char x) -> char { return std::tolower(x); });

        return ret;
    }

    I_INLINE bool stringEqualsCaseInsensitive(std::string_view l, std::string_view r) {
        if (l.length() != r.length())
            return false;

        return std::equal(l.cbegin(), l.cend(),
                          r.cbegin(), r.cend(),
                          [](unsigned char l, unsigned char r) {
                              return l == r || tolower(l) == tolower(r);
                          });
    }

    I_INLINE float parseArmaNumber(std::string_view armaNumber) {
        return static_cast<float>(std::strtof(armaNumber.data(), nullptr));
    }
    I_INLINE int parseArmaNumberToInt(std::string_view armaNumber) {
        return static_cast<int>(std::round(parseArmaNumber(armaNumber)));
    }
    I_INLINE int64_t parseArmaNumberToInt64(std::string_view armaNumber) {
        int64_t ret;
        std::from_chars(armaNumber.data(), armaNumber.data() + armaNumber.length(), ret);
        // #TODO error checking?
        return ret;
    }

    I_INLINE bool isTrue(std::string_view string) {
        if (string.length() != 4) // small speed optimization
            return string.length() == 1 && string.at(0) == '1';
        return string == "true";
    }


    struct StringHash {
        using is_transparent = void;
        [[nodiscard]] size_t operator()(std::string_view txt) const { return std::hash<std::string_view>{}(txt); }
        [[nodiscard]] size_t operator()(const std::string& txt) const { return std::hash<std::string>{}(txt); }
    };

    I_INLINE std::filesystem::path GetCurrentDLLPath() {
#ifdef _WIN32
        char path[MAX_PATH];
        HMODULE hm = NULL;

        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (LPCSTR)&GetCurrentDLLPath, &hm) == 0) {
            int ret = GetLastError();
            //std::fprintf(stderr, "GetModuleHandle failed, error = %d\n", ret);
            // Return or however you want to handle an error.
        }
        if (GetModuleFileNameA(hm, path, sizeof(path)) == 0) {
            int ret = GetLastError();
            //std::fprintf(stderr, "GetModuleFileName failed, error = %d\n", ret);
            // Return or however you want to handle an error.
        }

        return std::filesystem::path(path);
#else
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(&GetCurrentDLLPath), &info) && info.dli_fname)
            return std::filesystem::path(info.dli_fname);
        return {};
#endif
    }

    I_INLINE std::wstring UTF8ToUTF16(std::string_view input) {
#ifdef _WIN32
        const auto wantedSize = MultiByteToWideChar(CP_UTF8, 0, input.data(), input.length(), nullptr, 0);
        std::wstring result;
        result.resize(wantedSize);
        MultiByteToWideChar(CP_UTF8, 0, input.data(), input.length(), result.data(), result.length());
        return result;
#else
        // wchar_t is UTF-32 on Linux
        const auto u8 = std::filesystem::path(std::u8string(input.begin(), input.end()));
        return u8.wstring();
#endif
    }

    I_INLINE std::string UTF16ToUTF8(std::wstring_view input) {
#ifdef _WIN32
        const auto wantedSize = WideCharToMultiByte(CP_UTF8, 0, input.data(), input.length(), nullptr, 0, nullptr, nullptr);
        std::string result;
        result.resize(wantedSize);
        WideCharToMultiByte(CP_UTF8, 0, input.data(), input.length(), result.data(), result.length(), nullptr, nullptr);
        return result;
#else
        const auto u8 = std::filesystem::path(std::wstring(input)).u8string();
        return std::string(u8.begin(), u8.end());
#endif
    }


    I_INLINE void* GetArmaHostProcAddress(std::string name) {
#ifdef _WIN32
        return GetProcAddress(GetModuleHandleA(nullptr), name.data());
#else
        return dlsym(RTLD_DEFAULT, name.data());
#endif
    }

    I_INLINE bool IsDebuggerPresent() {
#ifdef _WIN32
        return ::IsDebuggerPresent();
#else
        // A tracer such as gdb shows up as a non-zero TracerPid
        std::ifstream status("/proc/self/status");
        for (std::string line; std::getline(status, line);) {
            if (line.rfind("TracerPid:", 0) == 0)
                return std::strtol(line.c_str() + 10, nullptr, 10) != 0;
        }
        return false;
#endif
    }

   I_INLINE  void BreakToDebuggerIfPresent() {
#ifdef _WIN32
        if (::IsDebuggerPresent())
            __debugbreak();
#else
        if (IsDebuggerPresent())
            raise(SIGTRAP);
#endif
    }

    I_INLINE void WaitForDebuggerSilent() {
#ifdef _WIN32
        if (IsDebuggerPresent())
            return;

        while (!IsDebuggerPresent())
            Sleep(10);

        // We waited for attach, so break us there
        __debugbreak();
#else
        if (IsDebuggerPresent())
            return;

        while (!IsDebuggerPresent())
            usleep(10 * 1000);

        raise(SIGTRAP);
#endif
    }

    I_INLINE void WaitForDebuggerPrompt() {
#ifdef _WIN32
        if (IsDebuggerPresent())
            return;

        while (!IsDebuggerPresent())
            MessageBoxA(0, "Intercept Waiting for debugger!", "Waiting for debugger!", 0);

        // We waited for attach, so break us there
        __debugbreak();
#else
        if (IsDebuggerPresent())
            return;

        std::fprintf(stderr, "Intercept waiting for debugger, pid %d\n", static_cast<int>(getpid()));
        while (!IsDebuggerPresent())
            usleep(10 * 1000);

        raise(SIGTRAP);
#endif
    }


    I_INLINE void PrintDebugString(std::string message) {
#ifdef _WIN32
        OutputDebugStringA(message.data());
        OutputDebugStringA("\n");
#else
        std::fprintf(stderr, "%s\n", message.c_str());
#endif
    }
}; // namespace Util

template <unsigned N>
struct FixedString {
    std::array<char, N+1> buf{};
    constexpr FixedString(const char* s) {
        for (unsigned i = 0; i != N; ++i)
            buf[i] = s[i];
    }
    constexpr operator char const*() const { return buf.data(); }
    constexpr size_t size() const { return N; }

    auto operator<=>(const FixedString&) const = default;
};
template <unsigned N>
FixedString(char const (&)[N]) -> FixedString<N - 1>;

#undef I_INLINE
