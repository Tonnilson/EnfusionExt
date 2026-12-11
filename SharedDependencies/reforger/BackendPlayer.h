#pragma once
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

// Engine strings are refcounted, the length sits 8 bytes before the characters
static std::string_view EngineStringView(const char* s)
{
    return s ? std::string_view(s, *(const uint32_t*)(s - 8)) : std::string_view();
}

enum class BackendPlayerState : int32_t
{
    Active = 0,             // connected, lookups only return players below SlotReserved
    AuditRequested = 1,     // backend player audit in progress
    AuditPassed = 2,
    SlotReserved = 3,       // disconnected, slot held until slotReserveTimer runs out, then Expired
    Removed = 4,
    Expired = 5,            // also used when the player never authenticated
    Unknown6 = 6,           // becomes AuditFailed when its timer runs out
    AuditFailed = 7,
};

// gamelib::online::BackendApi's entry for a player, created per connection by BackendApi_CreatePlayer
// and keyed by rplIdentity. No RTTI, the name is ours.
struct BackendPlayer {
    /* 0x00 */ BackendPlayerState state;
    /* 0x04 */ uint32_t    platformIdType;  // 0 = platformId is decimal text (Steam64), otherwise raw bytes; defaults to 4
    /* 0x08 */ const char* platformId;      // engine string, binary for consoles so use PlatformIdBytes()
    /* 0x10 */ const char* platform;        // e.g. "XBSX", "PS5"
    /* 0x18 */ const char* name;
    /* 0x20 */ const char* identityId;      // Bohemia identity UUID
    /* 0x28 */ int32_t     playerId;        // negative until the backend registers the player
    /* 0x2C */ float       slotReserveTimer;
    /* 0x30 */ float       saveTimer;       // counts down to the next cloud save, 120s by default
    /* 0x34 */ int32_t     requestStatus;   // result of the last backend request
    /* 0x38 */ uint32_t    rplIdentity;     // key in BackendApi's player map, -1 once the slot is reserved
    /* 0x3C */ uint32_t    _unk3C;
    /* 0x40 */ const char* playerData;      // cloud-saved player data
    /* 0x48 */ const char* _str48;
    /* 0x50 */ uint32_t    _unk50;
    /* 0x54 */ bool        saveRequested;
    /* 0x55 */ uint8_t     _pad55[0x03];
    /* 0x58 */ void*       _ref58;          // refcounted object
    /* 0x60 */ void**      authCallback;    // released once authentication finishes

    // ---- safe accessors ----------------------------------------------------
    std::string nameStr()       const { return name ? std::string(name) : std::string(); }
    std::string identityIdStr() const { return identityId ? std::string(identityId) : std::string(); }
    std::string platformStr()   const { return platform ? std::string(platform) : std::string(); }

    std::string_view PlatformIdBytes() const { return EngineStringView(platformId); }

    // Text IDs as they are, binary ones as hex
    std::string platformIdStr() const {
        const std::string_view id = PlatformIdBytes();
        if (platformIdType == 0)
            return std::string(id);

        std::string hex;
        hex.reserve(id.size() * 2);
        for (unsigned char c : id)
            hex += std::format("{:02x}", c);
        return hex;
    }

    bool IsSteam() const {
        const std::string_view id = PlatformIdBytes();
        if (platformIdType != 0 || id.size() != 17 || !id.starts_with("7656119"))
            return false;
        return std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isdigit(c); });
    }
};
static_assert(sizeof(BackendPlayer) == 0x68);
static_assert(offsetof(BackendPlayer, rplIdentity) == 0x38);
static_assert(offsetof(BackendPlayer, authCallback) == 0x60);
