#pragma once

// Length-prefixed string owned by the engine, not NUL-terminated
struct EngineString
{
    const char* const* data = nullptr;
    const uint32_t* length = nullptr;

    std::string get() const
    {
        if (!data || !length)
            return {};

        // The engine stores the pointer before the length
        const char* p = *data;
        const uint32_t n = *length;
        return p && n ? std::string(p, n) : std::string();
    }
};

// If you want to add other files append to this
enum class LogChannel
{
    RPC_Incoming,
    Vulnerable_Functions,
    Count
};

class RplLogger
{
public:
    static RplLogger* Instance()
    {
        static RplLogger handler;
        return &handler;
    }

    std::filesystem::path GetModuleDir(HMODULE mod)
    {
        wchar_t buffer[MAX_PATH];
        DWORD n = GetModuleFileNameW(mod, buffer, MAX_PATH);
        if (n == 0 || n >= MAX_PATH)
            return {};
        return std::filesystem::path(buffer).parent_path();
    }

    std::filesystem::path GetLaunchArgValue(std::wstring_view flag)
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!argv) return {};

        std::filesystem::path result;
        for (int i = 0; i < argc - 1; ++i) {
            if (flag == std::wstring_view(argv[i])) {
                result = std::filesystem::path(argv[i + 1]);
                break;
            }
        }
        LocalFree(argv);
        return result;
    }

    // Plugins initialize before the engine sets up its file system, so the files are opened on the worker
    // once the engine's logs directory is known. Until then CanLog() is false.
    void Init(HMODULE pModule, EngineString engineLogsDir)
    {
        if (running_.exchange(true))
            return;

        module_ = pModule;
        engineLogsDir_ = engineLogsDir;
        worker_ = std::thread([this] { Run(); });
    }

    const std::filesystem::path& GetLogPath() const
    {
        return logPath_;
    }

    // Local time with milliseconds, e.g. 2026-10-14T17:00:34.123
    static void Timestamp(char (&buf)[32])
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%03u",
            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    }

    bool CanLog()
    {
        return bCanLog; 
    }

    void Write(LogChannel ch, std::string_view line)
    {
        if (!bCanLog)
            return;

        {
            std::lock_guard<std::mutex> lk(qMtx_);
            queue_.emplace_back((uint8_t)ch, std::string(line));
        }
        cv_.notify_one();
    }

    void Shutdown()
    {
        if (!running_.exchange(false))
            return;
        cv_.notify_all();
        if (worker_.joinable())
            worker_.join();
        for (auto& f : files_)
            if (f.is_open()) { f.flush(); f.close(); }
        bCanLog.exchange(false);
    }

private:
    RplLogger() {}
    ~RplLogger() { Shutdown(); }
    RplLogger(RplLogger&) = delete;
    RplLogger(RplLogger&&) = delete;
    RplLogger& operator=(const RplLogger&) = delete;
    RplLogger& operator=(RplLogger&&) = delete;

    // Waits for the engine to publish its logs directory, falling back to our own if it never does
    std::filesystem::path ResolveLogDir()
    {
        constexpr auto timeout = std::chrono::seconds(3);
        const auto deadline = std::chrono::steady_clock::now() + timeout;

        while (engineLogsDir_.data && running_ && std::chrono::steady_clock::now() < deadline) {
            if (std::string dir = engineLogsDir_.get(); !dir.empty()) {
                // -logsDir is stored as given, so it can be relative to the working directory
                const std::filesystem::path raw(std::u8string(dir.begin(), dir.end()));
                std::error_code ec;
                std::filesystem::path path = std::filesystem::absolute(raw, ec);
                return ec ? raw : path;
            }

            std::unique_lock<std::mutex> lk(qMtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(250), [this] { return !running_; });
        }
        if (!running_)
            return {};

        std::filesystem::path baseDir = GetLaunchArgValue(L"-profile");
        if (baseDir.empty())
            baseDir = GetModuleDir(module_);
        if (baseDir.empty())
            return {};

        auto now = std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now());
        std::chrono::zoned_time local{ std::chrono::current_zone(), now };
        return baseDir / L"logs" / std::format(L"logs_{:%Y-%m-%d_%H-%M-%S}", local);
    }

    bool OpenFiles()
    {
        logPath_ = ResolveLogDir();
        if (logPath_.empty())
            return false;

        std::error_code ec;
        std::filesystem::create_directories(logPath_, ec);

        // this is where other files can be appended.
        static constexpr std::array<const wchar_t*, (size_t)LogChannel::Count> names = {
            L"rpcIncomingMessages.jsonl",
            L"vulnerableRpcs.jsonl"
        };
        for (size_t i = 0; i < names.size(); ++i) {
            files_[i].open(logPath_ / names[i], std::ios::app | std::ios::binary);
            if (!files_[i].is_open())
                return false;
        }

        bCanLog = true;
        return true;
    }

    void Run()
    {
        if (!OpenFiles())
            return;

        std::vector<std::pair<uint8_t, std::string>> batch;
        while (true) {
            {
                std::unique_lock<std::mutex> lk(qMtx_);
                cv_.wait_for(lk, std::chrono::milliseconds(200),
                    [this] { return queue_.size() >= 128 || !running_; });

                if (queue_.empty() && !running_)
                    break;
                batch.swap(queue_);
            }

            for (auto& [ch, line] : batch) {
                auto& f = files_[ch];
                f.write(line.data(), (std::streamsize)line.size());
                f.put('\n');
            }
            if (!batch.empty())
                for (auto& f : files_)
                    f.flush();
            batch.clear();
        }

        std::vector<std::pair<uint8_t, std::string>> tail;
        { std::lock_guard<std::mutex> lk(qMtx_); tail.swap(queue_); }
        for (auto& [ch, line] : tail) {
            auto& f = files_[ch];
            f.write(line.data(), (std::streamsize)line.size());
            f.put('\n');
        }
    }

    HMODULE module_ = nullptr;
    EngineString engineLogsDir_;
    std::filesystem::path logPath_;
    std::array<std::ofstream, (size_t)LogChannel::Count> files_;

    std::vector<std::pair<uint8_t, std::string>> queue_;
    std::mutex qMtx_;
    std::condition_variable cv_;
    std::thread worker_;
    std::atomic<bool> running_{ false };
    std::atomic<bool> bCanLog{ false };
};