#pragma once

// Portability layer for the parts of EnfusionExt that differ between Windows (MSVC, PE, Win64 ABI)
// and Linux (GCC/Clang, ELF, System V ABI).

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "pluginsdk.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
#include <fstream>
#include <vector>

// The engine functions are declared with MSVC calling convention keywords. On x86-64 Linux there is
// only the System V convention, so they mean nothing there.
#ifndef __fastcall
#define __fastcall
#endif
#ifndef __stdcall
#define __stdcall
#endif
#endif

namespace platform
{
    // Path of the running executable (the game or Workbench).
    inline std::filesystem::path ExecutablePath()
    {
#ifdef _WIN32
        std::wstring buffer(MAX_PATH, L'\0');
        for (;;) {
            const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (n == 0)
                return {};
            if (n < buffer.size()) {
                buffer.resize(n);
                return std::filesystem::path(buffer);
            }
            buffer.resize(buffer.size() * 2);
        }
#else
        std::error_code ec;
        auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
        return ec ? std::filesystem::path{} : path;
#endif
    }

    inline std::filesystem::path ExecutableDir()
    {
        auto path = ExecutablePath();
        return path.empty() ? path : path.parent_path();
    }

    // Value that follows flag on the process command line, empty if the flag isn't there.
    inline std::filesystem::path CommandLineValue(std::string_view flag)
    {
#ifdef _WIN32
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!argv)
            return {};

        const std::wstring wflag(flag.begin(), flag.end());
        std::filesystem::path result;
        for (int i = 0; i < argc - 1; ++i) {
            if (wflag == argv[i]) {
                result = std::filesystem::path(argv[i + 1]);
                break;
            }
        }
        LocalFree(argv);
        return result;
#else
        std::ifstream f("/proc/self/cmdline", std::ios::binary);
        std::vector<std::string> args;
        for (std::string arg; std::getline(f, arg, '\0');)
            args.push_back(std::move(arg));

        for (size_t i = 0; i + 1 < args.size(); ++i) {
            if (args[i] == flag)
                return std::filesystem::path(args[i + 1]);
        }
        return {};
#endif
    }

    inline uint32_t CurrentProcessId()
    {
#ifdef _WIN32
        return GetCurrentProcessId();
#else
        return static_cast<uint32_t>(getpid());
#endif
    }

    // Path as UTF-8, for log messages.
    inline std::string ToUtf8(const std::filesystem::path& path)
    {
        const auto u8 = path.u8string();
        return std::string(u8.begin(), u8.end());
    }

    // Loads a shared library without making its symbols visible to other modules.
    inline PluginModule LoadModule(const std::filesystem::path& path)
    {
#ifdef _WIN32
        // The library's folder and the system folders are the only search path for its dependencies.
        return reinterpret_cast<PluginModule>(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR));
#else
        return static_cast<PluginModule>(dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL));
#endif
    }

    inline void UnloadModule(PluginModule module)
    {
        if (!module)
            return;
#ifdef _WIN32
        FreeLibrary(reinterpret_cast<HMODULE>(module));
#else
        dlclose(module);
#endif
    }

    // An exported symbol of a module from LoadModule, or nullptr.
    inline void* GetSymbol(PluginModule module, const char* name)
    {
        if (!module)
            return nullptr;
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(module), name));
#else
        return dlsym(module, name);
#endif
    }

    // Why the last LoadModule failed.
    inline std::string LastLoadError()
    {
#ifdef _WIN32
        return "error " + std::to_string(GetLastError());
#else
        const char* error = dlerror();
        return error ? error : "unknown error";
#endif
    }

    // Owns a module from LoadModule.
    class UniqueModule
    {
    public:
        UniqueModule() = default;
        explicit UniqueModule(PluginModule module) : module_(module) {}
        UniqueModule(const UniqueModule&) = delete;
        UniqueModule& operator=(const UniqueModule&) = delete;
        UniqueModule(UniqueModule&& other) noexcept : module_(other.release()) {}
        UniqueModule& operator=(UniqueModule&& other) noexcept
        {
            if (this != &other)
                reset(other.release());
            return *this;
        }
        ~UniqueModule() { reset(); }

        PluginModule get() const { return module_; }
        explicit operator bool() const { return module_ != nullptr; }
        PluginModule release() { auto m = module_; module_ = nullptr; return m; }
        void reset(PluginModule module = nullptr)
        {
            UnloadModule(module_);
            module_ = module;
        }

    private:
        PluginModule module_ = nullptr;
    };

    inline const char* ModuleFileExtension()
    {
#ifdef _WIN32
        return ".dll";
#else
        return ".so";
#endif
    }
}
