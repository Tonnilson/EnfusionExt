#pragma once
#include <memory>

struct StringHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
};

struct VulnerableFunction
{
    std::string instance;   // case-insensitive substring of the item layout name, empty matches any
    bool block = false;
    bool kick = false;
    uint16_t group = (uint16_t)KickCauseGroup::PLAYER_MANAGER;
    uint16_t reason = (uint16_t)PlayerManagerKickReason::KICK;
};

struct RpcConfig
{
    std::unordered_map<std::string, std::vector<VulnerableFunction>, StringHash, std::equal_to<>> vulnerable;
    std::unordered_set<std::string, StringHash, std::equal_to<>> ignored;
    size_t vulnerableCount = 0;

    const VulnerableFunction* FindVulnerable(std::string_view name, std::string_view instance) const
    {
        const auto it = vulnerable.find(name);
        if (it == vulnerable.end())
            return nullptr;
        for (const auto& entry : it->second)
            if (ContainsNoCase(instance, entry.instance))
                return &entry;
        return nullptr;
    }

    static bool ContainsNoCase(std::string_view haystack, std::string_view needle)
    {
        auto lower = [](char c) { return (char)std::tolower((unsigned char)c); };
        return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
            [&](char a, char b) { return lower(a) == lower(b); }) != haystack.end() || needle.empty();
    }

    bool IsIgnored(std::string_view name) const
    {
        return ignored.contains(name);
    }
};

// Missing keys leave out untouched, a key with the wrong type is an error
template <typename T>
static bool ReadOptional(simdjson::dom::object obj, std::string_view key, T& out, std::string& error)
{
    auto field = obj[key];
    if (field.error() == simdjson::NO_SUCH_FIELD)
        return true;
    if (field.get(out) != simdjson::SUCCESS) {
        if constexpr (std::is_same_v<T, bool>)
            error = std::format("'{}' must be true or false", key);
        else if constexpr (std::is_same_v<T, std::string_view>)
            error = std::format("'{}' must be a string", key);
        else
            error = std::format("'{}' must be a whole number", key);
        return false;
    }
    return true;
}

static bool ReadUInt16(simdjson::dom::object obj, std::string_view key, uint16_t& out, std::string& error)
{
    uint64_t value = out;
    if (!ReadOptional(obj, key, value, error))
        return false;
    if (value > 0xFFFF) {
        error = std::format("'{}' must be between 0 and 65535", key);
        return false;
    }
    out = (uint16_t)value;
    return true;
}

// Returns nullptr and fills error if the file can't be read or doesn't match the expected layout
static std::shared_ptr<const RpcConfig> LoadRpcConfig(const std::filesystem::path& path, std::string& error)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        error = "couldn't open the file";
        return nullptr;
    }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.starts_with("\xEF\xBB\xBF"))
        text.erase(0, 3);

    simdjson::dom::parser parser;
    simdjson::dom::element doc;
    if (auto err = parser.parse(simdjson::padded_string(text)).get(doc)) {
        error = simdjson::error_message(err);
        return nullptr;
    }

    simdjson::dom::object root;
    if (doc.get(root) != simdjson::SUCCESS) {
        error = "the top level must be an object";
        return nullptr;
    }

    auto config = std::make_shared<RpcConfig>();

    simdjson::dom::array list;
    auto vulnerable = root["vulnerableFunctions"];
    if (vulnerable.error() != simdjson::NO_SUCH_FIELD) {
        if (vulnerable.get(list) != simdjson::SUCCESS) {
            error = "'vulnerableFunctions' must be an array";
            return nullptr;
        }

        size_t i = 0;
        for (simdjson::dom::element element : list) {
            simdjson::dom::object entry;
            std::string_view name;
            if (element.get(entry) != simdjson::SUCCESS || entry["name"].get(name) != simdjson::SUCCESS || name.empty()) {
                error = std::format("vulnerableFunctions[{}] needs a 'name'", i);
                return nullptr;
            }

            VulnerableFunction fn;
            std::string_view instance;
            if (!ReadOptional(entry, "instance", instance, error) ||
                !ReadOptional(entry, "block", fn.block, error) || !ReadOptional(entry, "kick", fn.kick, error) ||
                !ReadUInt16(entry, "group", fn.group, error) || !ReadUInt16(entry, "reason", fn.reason, error)) {
                error = std::format("vulnerableFunctions[{}]: {}", i, error);
                return nullptr;
            }
            fn.instance = instance;

            config->vulnerable[std::string(name)].push_back(std::move(fn));
            ++config->vulnerableCount;
            ++i;
        }
    }

    auto ignored = root["ignoreFunctionNames"];
    if (ignored.error() != simdjson::NO_SUCH_FIELD) {
        if (ignored.get(list) != simdjson::SUCCESS) {
            error = "'ignoreFunctionNames' must be an array";
            return nullptr;
        }

        size_t i = 0;
        for (simdjson::dom::element element : list) {
            std::string_view name;
            if (element.get(name) != simdjson::SUCCESS) {
                error = std::format("ignoreFunctionNames[{}] must be a string", i);
                return nullptr;
            }
            config->ignored.emplace(name);
            ++i;
        }
    }

    // Longer instance patterns are more specific, so they're checked first and an empty one (any) comes last
    for (auto& [name, entries] : config->vulnerable)
        std::stable_sort(entries.begin(), entries.end(), [](const VulnerableFunction& a, const VulnerableFunction& b) {
            return a.instance.size() > b.instance.size();
        });

    return config;
}
