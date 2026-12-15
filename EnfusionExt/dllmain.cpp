// dllmain.cpp : Entry point of the plugin loader.
//   Windows: dbgcore.dll next to the executable, forwarding the crash-dump exports to the system copy.
//   Linux:   EnfusionExt.so, started with LD_PRELOAD.
#include "pch.h"
#ifdef _WIN32
#include <winver.h>
#pragma comment(lib, "version.lib")
#endif

struct Plugin
{
    platform::UniqueModule module;
    const PluginInfo* info;
    std::filesystem::path path;
};

extern Version GVersion;
extern std::list<Plugin> GPlugins;
Version GVersion;
std::list<Plugin> GPlugins;

#ifdef _WIN32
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
#endif

static constexpr std::string_view LOADED_PREFIX = "loaded_plugins";
static EngineLogFn gEngineLog = nullptr;

// msg is UTF-8
static void LogLoader(LogLevel level, const std::string& msg)
{
    if (!gEngineLog) {
#ifdef _WIN32
        std::wstring wide;
        if (const int len = MultiByteToWideChar(CP_UTF8, 0, msg.data(), static_cast<int>(msg.size()), nullptr, 0); len > 0) {
            wide.resize(len);
            MultiByteToWideChar(CP_UTF8, 0, msg.data(), static_cast<int>(msg.size()), wide.data(), len);
        }
        OutputDebugStringW((L"EnfusionExt: " + wide + L"\n").c_str());
#else
        std::fprintf(stderr, "EnfusionExt: %s\n", msg.c_str());
#endif
        return;
    }

    gEngineLog(EngineLogLevel(level), 1, "[EnfusionExt] %s", msg.c_str());
}

static std::string FileName(const std::filesystem::path& path)
{
    return platform::ToUtf8(path.filename());
}

static bool EqualsNoCase(std::wstring_view lhs, std::wstring_view rhs)
{
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), [](wchar_t a, wchar_t b) {
        return std::towlower(static_cast<wint_t>(a)) == std::towlower(static_cast<wint_t>(b));
    });
}

// A copy is named <original stem>_<pid><extension>. Returns the pid, or 0 if the name has no pid suffix.
static uint32_t PidFromCopyName(const std::filesystem::path& file)
{
    const std::wstring stem = file.stem().wstring();
    const size_t sep = stem.rfind(L'_');
    if (sep == std::wstring::npos || sep + 1 == stem.size())
        return 0;

    uint32_t pid = 0;
    for (size_t i = sep + 1; i < stem.size(); ++i) {
        if (stem[i] < L'0' || stem[i] > L'9' || pid > (UINT32_MAX - 9) / 10)
            return 0;
        pid = pid * 10 + (stem[i] - L'0');
    }
    return pid;
}

static bool IsProcessRunning(uint32_t pid)
{
#ifdef _WIN32
    wil::unique_handle process{ OpenProcess(SYNCHRONIZE, FALSE, pid) };
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;

    return WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT;
#else
    return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

// Removes copies left by earlier sessions. Copies of a process that is still running (another instance started from this install) are left alone, even the ones it has not loaded yet.
static void PurgeStaleCopies(const std::filesystem::path& loadedDir)
{
    const uint32_t self = platform::CurrentProcessId();
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator{ loadedDir, ec }) {
        const uint32_t pid = PidFromCopyName(entry.path());
        if (pid != 0 && pid != self && IsProcessRunning(pid))
            continue;

        std::error_code ignored;
        std::filesystem::remove_all(entry.path(), ignored);
    }
}

static void LoadPlugins()
{
    const std::filesystem::path exeDir = platform::ExecutableDir();
    if (exeDir.empty()) {
        LogLoader(LogLevel::Error, "cannot find the executable's directory, no plugins loaded");
        return;
    }

    const std::filesystem::path pluginsDir = exeDir / "plugins";
    const std::filesystem::path loadedDir = pluginsDir / LOADED_PREFIX;
    std::error_code ec;
    std::filesystem::create_directories(loadedDir, ec);
    if (ec) {
        LogLoader(LogLevel::Error, "cannot create " + platform::ToUtf8(loadedDir) + ", no plugins loaded");
        return;
    }

    PurgeStaleCopies(loadedDir);

    const std::wstring extension = std::filesystem::path(platform::ModuleFileExtension()).wstring();
    const std::wstring suffix = L"_" + std::to_wstring(platform::CurrentProcessId());

    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> copies;
    for (const auto& entry : std::filesystem::directory_iterator{ pluginsDir, ec }) {
        if (!entry.is_regular_file())
            continue;

        if (!EqualsNoCase(entry.path().extension().wstring(), extension))
            continue;

        std::filesystem::path copy = loadedDir / (entry.path().stem().wstring() + suffix + extension);
        std::error_code copyEc;
        std::filesystem::copy_file(entry.path(), copy, std::filesystem::copy_options::overwrite_existing, copyEc);
        if (copyEc) {
            LogLoader(LogLevel::Error, "cannot copy " + FileName(entry.path()) + ", skipped");
            continue;
        }

#ifdef _WIN32
        SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
        copies.emplace_back(entry.path(), std::move(copy));
    }

    for (const auto& [original, copy] : copies) {
        platform::UniqueModule lib{ platform::LoadModule(copy) };
        const std::string loadError = lib ? std::string() : platform::LastLoadError();
        const auto info = lib ? reinterpret_cast<const PluginInfo*>(platform::GetSymbol(lib.get(), "GPluginInfo")) : nullptr;

        if (info && (info->sdk_version.major != PLUGIN_SDK_VERSION.major || info->sdk_version > PLUGIN_SDK_VERSION)) {
            LogLoader(LogLevel::Warning, FileName(original) + " was built for an unsupported plugin SDK version, skipped");
            lib.reset();
        }
        else if (info) {
            GPlugins.emplace_back(std::move(lib), info, original);
            continue;
        }
        else if (!lib) {
            LogLoader(LogLevel::Error, "cannot load " + FileName(original) + ", " + loadError);
        }

        // Not a plugin. Nothing can import it by name under its renamed copy, so drop it.
        lib.reset();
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
        if (EqualsNoCase(plugin.path.filename().wstring(), name) || EqualsNoCase(plugin.path.stem().wstring(), name))
            return plugin.module.get();
    }

    return nullptr;
}

static EngineLogFn ResolveEngineLog()
{
    const auto module = image::get_module();
    if (!module)
        return nullptr;

    return reinterpret_cast<EngineLogFn>(EngineLog::Find(module, PatternSearch::ModuleRegions(module)));
}

#ifdef _WIN32
static Version ParseVersionString(std::wstring_view text)
{
    uint16_t parts[4]{};
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        uint32_t value = 0;
        const size_t start = pos;
        while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9' && pos - start < 5)
            value = value * 10 + (text[pos++] - L'0');

        const bool last = i == 3;
        if (pos == start || value > UINT16_MAX || (last ? pos != text.size() : (pos >= text.size() || text[pos] != L'.')))
            return {};

        parts[i] = static_cast<uint16_t>(value);
        ++pos;
    }
    return Version{ parts[0], parts[1], parts[2], parts[3] };
}

static Version ReadVersionResource()
{
    const HRSRC resInfo = FindResourceW(nullptr, MAKEINTRESOURCEW(VS_VERSION_INFO), VS_FILE_INFO);
    if (!resInfo)
        return {};

    const DWORD count = SizeofResource(nullptr, resInfo);
    const HGLOBAL res = LoadResource(nullptr, resInfo);
    if (!count || !res)
        return {};

    const auto* begin = static_cast<const uint8_t*>(res);
    std::vector<uint8_t> block(begin, begin + count);

    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&info), &length) && info && length == sizeof(VS_FIXEDFILEINFO) && info->dwSignature == VS_FFI_SIGNATURE) {
        const Version fixed{ HIWORD(info->dwProductVersionMS), LOWORD(info->dwProductVersionMS), HIWORD(info->dwProductVersionLS), LOWORD(info->dwProductVersionLS) };
        if (fixed.version != 0)
            return fixed;
    }

    struct Translation { WORD language; WORD codePage; };
    Translation* translations = nullptr;
    if (!VerQueryValueW(block.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translations), &length) || !translations)
        return {};

    for (UINT i = 0; i < length / sizeof(Translation); ++i) {
        wchar_t key[64];
        swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\ProductVersion", translations[i].language, translations[i].codePage);

        const wchar_t* text = nullptr;
        UINT chars = 0;
        if (VerQueryValueW(block.data(), key, reinterpret_cast<void**>(const_cast<wchar_t**>(&text)), &chars) && text && chars) {
            const Version parsed = ParseVersionString(std::wstring_view(text, wcsnlen(text, chars)));
            if (parsed.version != 0)
                return parsed;
        }
    }
    return {};
}
#endif

static Version ReadGameVersion()
{
#ifdef _WIN32
    if (const Version version = ReadVersionResource(); version.version != 0)
        return version;
#endif

    if (const auto module = image::get_module()) {
        if (const auto version = GameVersion::FromImage(*module))
            return *version;
    }

    return {};
}

static HostApi GHostApi{
    .sdk_version = PLUGIN_SDK_VERSION,
    .GetPluginModule = GetPluginModule,
    .FormatLogMessage = nullptr,
};

static void InitializePlugins()
{
    GHostApi.FormatLogMessage = ResolveEngineLog();
    gEngineLog = GHostApi.FormatLogMessage;
    if (!GHostApi.FormatLogMessage)
        LogLoader(LogLevel::Warning, "engine logger signature not found, HostApi::FormatLogMessage is null");

    GVersion = ReadGameVersion();
    if (GVersion.version == 0)
        LogLoader(LogLevel::Warning, "cannot read the game's product version, plugins get 0.0.0.0");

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
}

#ifdef _WIN32
static DWORD WINAPI InitializePluginsThread(LPVOID)
{
    InitializePlugins();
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

    wil::unique_handle thread{ CreateThread(nullptr, 0, InitializePluginsThread, nullptr, 0, nullptr) };

    return TRUE;
}
#else
// Takes this library out of LD_PRELOAD so processes the game starts, such as CrashReporter next to it, don't load the plugins too. Other preloaded libraries are kept.
static void RemoveSelfFromPreload()
{
    const char* preload = getenv("LD_PRELOAD");
    Dl_info info{};

    if (!preload || !dladdr(reinterpret_cast<void*>(&RemoveSelfFromPreload), &info) || !info.dli_fname)
        return;

    std::error_code ec;
    const std::filesystem::path self = std::filesystem::weakly_canonical(info.dli_fname, ec);

    std::string kept;
    std::string_view rest(preload);
    while (!rest.empty()) {
        const size_t sep = rest.find_first_of(" :");
        const std::string_view entry = rest.substr(0, sep);
        rest = sep == std::string_view::npos ? std::string_view() : rest.substr(sep + 1);

        if (entry.empty())
            continue;

        std::error_code entryEc;
        if (!ec && std::filesystem::weakly_canonical(std::filesystem::path(entry), entryEc) == self && !entryEc)
            continue;

        if (!kept.empty())
            kept += ':';

        kept += entry;
    }

    constexpr std::string_view key = "LD_PRELOAD=";
    for (char** entry = environ; *entry; ++entry) {
        if (std::strncmp(*entry, key.data(), key.size()) == 0)
            std::memcpy(*entry + key.size(), kept.c_str(), kept.size() + 1);
    }

    if (kept.empty())
        unsetenv("LD_PRELOAD");
}

__attribute__((constructor)) static void EnfusionExtAttach()
{
    // Runs before main, while the process has a single thread, so changing the environment is safe.
    RemoveSelfFromPreload();

    // Only a process started from an install with a plugins folder loads plugins.
    const std::filesystem::path exeDir = platform::ExecutableDir();
    std::error_code ec;
    if (exeDir.empty() || !std::filesystem::is_directory(exeDir / "plugins", ec))
        return;

    std::thread(InitializePlugins).detach();
}
#endif
