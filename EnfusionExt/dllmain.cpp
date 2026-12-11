// dllmain.cpp : Defines the entry point for the DLL application.
#include "pch.h"
#include <winver.h>
#pragma comment(lib, "version.lib")

struct Plugin
{
    wil::unique_hmodule hmodule;
    const PluginInfo* info;
    std::filesystem::path path;
};

extern Version GVersion;
extern std::list<Plugin> GPlugins;
Version GVersion;
std::list<Plugin> GPlugins;


BOOL(WINAPI* oMiniDumpReadDumpStream)(PVOID BaseOfDump, ULONG StreamNumber, void* Dir, void* StreamPointer, void* StreamSize);
BOOL(WINAPI* oMiniDumpWriteDump)(HANDLE hProcess, DWORD ProcessId, HANDLE hFile, DWORD DumpType, void* ExceptionParam, void* UserStreamParam, void* CallbackParam);

extern "C"
{
    __declspec(dllexport) BOOL MiniDumpReadDumpStream(PVOID BaseOfDump, ULONG StreamNumber, void* Dir, void* StreamPointer, void* StreamSize)
    {
        if (oMiniDumpReadDumpStream)
            return oMiniDumpReadDumpStream(BaseOfDump, StreamNumber, Dir, StreamPointer, StreamSize);
        
        return FALSE;
    }

    __declspec(dllexport) BOOL MiniDumpWriteDump(HANDLE hProcess, DWORD ProcessId, HANDLE hFile, DWORD Type, void* ExceptionParam, void* UserStreamParam, void* CallbackParam)
    {
        if (oMiniDumpWriteDump)
            return oMiniDumpWriteDump(hProcess, ProcessId, hFile, Type, ExceptionParam, UserStreamParam, CallbackParam);

        return FALSE;
    }
}

static constexpr std::wstring_view LOADED_PREFIX = L"loaded_plugins";
static EngineLogFn gEngineLog = nullptr;

static void LogLoader(LogLevel level, const std::wstring& msg)
{
    if (!gEngineLog) {
        OutputDebugStringW((L"EnfusionExt: " + msg + L"\n").c_str());
        return;
    }

    std::string utf8;
    if (const int len = WideCharToMultiByte(CP_UTF8, 0, msg.data(), static_cast<int>(msg.size()), nullptr, 0, nullptr, nullptr); len > 0) {
        utf8.resize(len);
        WideCharToMultiByte(CP_UTF8, 0, msg.data(), static_cast<int>(msg.size()), utf8.data(), len, nullptr, nullptr);
    }

    gEngineLog(EngineLogLevel(level), 1, "[EnfusionExt] %s", utf8.c_str());
}

// A copy is named <original stem>_<pid>.dll. Returns the pid, or 0 if the name has no pid suffix.
static DWORD PidFromCopyName(const std::filesystem::path& file)
{
    const std::wstring stem = file.stem().wstring();
    const size_t sep = stem.rfind(L'_');
    if (sep == std::wstring::npos || sep + 1 == stem.size())
        return 0;

    DWORD pid = 0;
    for (size_t i = sep + 1; i < stem.size(); ++i) {
        if (stem[i] < L'0' || stem[i] > L'9' || pid > (MAXDWORD - 9) / 10)
            return 0;
        pid = pid * 10 + (stem[i] - L'0');
    }
    return pid;
}

static bool IsProcessRunning(DWORD pid)
{
    wil::unique_handle process{ OpenProcess(SYNCHRONIZE, FALSE, pid) };
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;

    return WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
}

// Removes copies left by earlier sessions. Copies of a process that is still running (another instance started from this install) are left alone, even the ones it has not loaded yet.
static void PurgeStaleCopies(const std::filesystem::path& loadedDir)
{
    const DWORD self = GetCurrentProcessId();
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator{ loadedDir, ec }) {
        const DWORD pid = PidFromCopyName(entry.path());
        if (pid != 0 && pid != self && IsProcessRunning(pid))
            continue;

        std::error_code ignored;
        std::filesystem::remove_all(entry.path(), ignored);
    }
}

// Copies are loaded with the copy's folder and the system folders as the only search path. The plugins folder is never searched, so nothing there is ever mapped and every file stays writable.
static constexpr DWORD kCopyLoadFlags = LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR;

static void LoadPlugins()
{
    std::filesystem::path pluginsDir(wil::GetModuleFileNameW<std::wstring>(nullptr));
    pluginsDir.remove_filename();
    pluginsDir /= L"plugins";

    const std::filesystem::path loadedDir = pluginsDir / LOADED_PREFIX;
    std::error_code ec;
    std::filesystem::create_directories(loadedDir, ec);
    if (ec) {
        // Loading the originals would lock them, so load nothing.
        LogLoader(LogLevel::Error, L"cannot create " + loadedDir.wstring() + L", no plugins loaded");
        return;
    }
    PurgeStaleCopies(loadedDir);

    const std::wstring suffix = L"_" + std::to_wstring(GetCurrentProcessId());

    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> copies;
    for (const auto& entry : std::filesystem::directory_iterator{ pluginsDir, ec }) {
        if (!entry.is_regular_file())
            continue;

        if (_wcsicmp(entry.path().extension().c_str(), L".dll") != 0)
            continue;

        std::filesystem::path copy = loadedDir / (entry.path().stem().wstring() + suffix + L".dll");
        std::error_code copyEc;
        std::filesystem::copy_file(entry.path(), copy, std::filesystem::copy_options::overwrite_existing, copyEc);
        if (copyEc) {
            LogLoader(LogLevel::Error, L"cannot copy " + entry.path().filename().wstring() + L", skipped");
            continue;
        }

        SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL);
        copies.emplace_back(entry.path(), std::move(copy));
    }

    for (const auto& [original, copy] : copies) {
        wil::unique_hmodule hlib{ LoadLibraryExW(copy.c_str(), nullptr, kCopyLoadFlags) };
        const auto info = hlib ? reinterpret_cast<const PluginInfo*>(GetProcAddress(hlib.get(), "GPluginInfo")) : nullptr;

        if (info && (info->sdk_version.major != PLUGIN_SDK_VERSION.major || info->sdk_version > PLUGIN_SDK_VERSION)) {
            LogLoader(LogLevel::Warning, original.filename().wstring() + L" was built for an unsupported plugin SDK version, skipped");
            hlib.reset();
        }
        else if (info) {
            GPlugins.emplace_back(std::move(hlib), info, original);
            continue;
        }
        else if (!hlib) {
            LogLoader(LogLevel::Error, L"cannot load " + original.filename().wstring() + L", error " + std::to_wstring(GetLastError()));
        }

        // Not a plugin. Nothing can import it by name under its renamed copy, so drop it.
        hlib.reset();
        std::error_code ignored;
        std::filesystem::remove(copy, ignored);
    }

    GPlugins.sort([](const auto& lhs, const auto& rhs) {
        return lhs.info->priority > rhs.info->priority;
    });
}

static PluginModule __cdecl GetPluginModule(const wchar_t* name)
{
    if (!name)
        return nullptr;

    for (const auto& plugin : GPlugins) {
        if (_wcsicmp(plugin.path.filename().c_str(), name) == 0 || _wcsicmp(plugin.path.stem().c_str(), name) == 0)
            return plugin.hmodule.get();
    }

    return nullptr;
}

static EngineLogFn ResolveEngineLog()
{
    const auto module = pe::get_module();
    if (!module)
        return nullptr;

    constexpr std::string_view message = "Disconnecting identity=0x%08X: group=%u reason=%u";
    const uintptr_t disconnect = PatternSearch::ResolveFunction(module, { message });
    if (!disconnect)
        return nullptr;

    const auto regions = PatternSearch::ModuleRegions(module);
    const auto region = std::find_if(regions.begin(), regions.end(), [disconnect](const auto& r) {
        return r.exec && disconnect >= r.begin && disconnect < r.end;
    });

    if (region == regions.end())
        return nullptr;

    const auto strings = PatternSearch::FindString(regions, message);
    if (strings.empty())
        return nullptr;

    constexpr size_t searchLength = 0x200;
    constexpr size_t callOffset = 0x19;
    constexpr size_t instructionLength = callOffset + 1 + sizeof(int32_t);

    const gsl::span<const uint8_t> code(reinterpret_cast<const uint8_t*>(disconnect),
        std::min<size_t>(region->end - disconnect, searchLength + instructionLength - 1));

    const auto* reference = PatternSearch::FindRelativeReference(code, 3, instructionLength - 7,
        [&](const uint8_t* displacement) {
            if (displacement[-3] != 0x4C || displacement[-2] != 0x8D || displacement[-1] != 0x05)
                return false;

            const auto target = PatternSearch::ReadRelativeTarget(displacement);
            return std::find(strings.begin(), strings.end(), target) != strings.end();
        });

    return reference ? reinterpret_cast<EngineLogFn>(PatternSearch::ResolveRelativeCall(reference - 3 + callOffset)) : nullptr;
}

static HostApi GHostApi{
    .sdk_version = PLUGIN_SDK_VERSION,
    .GetPluginModule = GetPluginModule,
    .FormatLogMessage = nullptr,
};

static DWORD WINAPI InitliazePlugins(LPVOID)
{
    GHostApi.FormatLogMessage = ResolveEngineLog();
    gEngineLog = GHostApi.FormatLogMessage;
    if (!GHostApi.FormatLogMessage)
        LogLoader(LogLevel::Warning, L"engine logger signature not found, HostApi::FormatLogMessage is null");

    if (const HRSRC resInfo = FindResourceW(nullptr, MAKEINTRESOURCEW(VS_VERSION_INFO), VS_FILE_INFO)) {
        const DWORD count = SizeofResource(nullptr, resInfo);
        const HGLOBAL res = LoadResource(nullptr, resInfo);
        if (count && res) {
            const auto* begin = static_cast<const uint8_t*>(res);
            std::vector<uint8_t> block(begin, begin + count);

            VS_FIXEDFILEINFO* info = nullptr;
            UINT length = 0;
            if (VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&info), &length) && info && length == sizeof(VS_FIXEDFILEINFO) && info->dwSignature == VS_FFI_SIGNATURE)
                GVersion = Version{ HIWORD(info->dwProductVersionMS), LOWORD(info->dwProductVersionMS), HIWORD(info->dwProductVersionLS), LOWORD(info->dwProductVersionLS) };
        }
    }

    if (GVersion.version == 0)
        LogLoader(LogLevel::Warning, L"cannot read the game's product version, plugins get 0.0.0.0");

    LoadPlugins();

    for (const auto& plugin : GPlugins) {
        if (!plugin.info->init)
            continue;

        // SDK 1.0 plugins take the version only.
        if (plugin.info->sdk_version < Version{ 1, 1 })
            reinterpret_cast<void(__cdecl*)(const Version)>(plugin.info->init)(GVersion);
        else
            plugin.info->init(GVersion, GHostApi);
    }

    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD fdwReason, LPVOID lpvReserved)
{
    if (fdwReason != DLL_PROCESS_ATTACH)
        return TRUE;

    // Load the original dbgcore.dll from the system directory and proxy the functions
    try {
        wil::unique_cotaskmem_string path;
        if (SUCCEEDED(wil::GetModuleFileNameW(hInstance, path))) {
            PCWSTR full = path.get();
            PCWSTR name = PathFindFileNameW(full);
            std::wstring result;
            THROW_IF_NTSTATUS_FAILED(wil::GetSystemDirectoryW(result));
            std::filesystem::path newPath(std::move(result));
            newPath /= name;

            const HMODULE hModule = LoadLibraryExW(newPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (hModule) {
                oMiniDumpReadDumpStream = ((decltype(oMiniDumpReadDumpStream))GetProcAddress(hModule, "MiniDumpReadDumpStream"));
                oMiniDumpWriteDump = ((decltype(oMiniDumpWriteDump))GetProcAddress(hModule, "MiniDumpWriteDump"));
            }
        }
    }
    catch (...) {
        // this is fine.
    }

    wil::unique_handle thread{ CreateThread(nullptr, 0, InitliazePlugins, nullptr, 0, nullptr) };

    return TRUE;
}

