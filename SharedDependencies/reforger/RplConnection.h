#pragma once
#include <cstddef>
#include <cstdint>

// Low 7 bits of RplConnection::stateFlags, the handshake a client goes through after connecting
enum class RplConnectionState : uint8_t
{
    Connected = 0,          // nothing exchanged yet
    Validating = 1,         // Rpc_Validation_S sent/received, checksum job running
    PreparingReload = 2,    // Rpc_PrepareReload_O
    ReadyForReload = 3,     // Rpc_ReadyForReload_S
    LoadingWorld = 4,       // Rpc_LoadWorldFromFilePath_O / Rpc_LoadMissionFromResourceId_O
    WorldLoaded = 5,        // Rpc_WorldLoaded_S
    InGame = 6,             // Rpc_ValidationPassed_O, registered with the RplSession
    Disconnecting = 7,      // disconnect requested while InGame
    Severed = 8,            // disconnect requested in any other state, further disconnects only log a warning
};

// What the engine allocates per client: gamelib::GameConnection, which derives from
// enf::RplConnection (0xC8 bytes) : enf::BaseItem, enf::RplNode
class RplConnection
{
public:
    // enf::BaseItem
    /* 0x00 */ void**   vtable;
    // enf::RplNode
    /* 0x08 */ void**   nodeVtable;
    /* 0x10 */ uint8_t  _node10[0x20];
    /* 0x30 */ uint16_t nodeFlags;
    /* 0x32 */ uint8_t  _pad32[0x06];
    // enf::RplServerStats (0x80 bytes), also the RpcBase this connection's RPCs are sent through
    /* 0x38 */ void**   statsVtable;
    /* 0x40 */ uint8_t  _stats40[0x78];
    // enf::RplConnection
    /* 0xB8 */ uint8_t  _unkB8;
    /* 0xB9 */ uint8_t  _padB9[0x03];
    /* 0xBC */ uint32_t identity;           // RplIdentity, the key in the session's connection map
    /* 0xC0 */ uint32_t _unkC0;
    /* 0xC4 */ uint8_t  _padC4[0x04];
    // gamelib::GameConnection
    /* 0xC8 */ uint8_t  stateFlags;         // RplConnectionState, 0x80 = reload queued
    /* 0xC9 */ uint8_t  _padC9[0x07];
    /* 0xD0 */ const char* worldPath;       // refcounted engine string from Rpc_LoadWorldFromFilePath_O
    /* 0xD8 */ uint64_t worldGuid;
    /* 0xE0 */ void*    session;            // gamelib::RplSession that owns this connection
    /* 0xE8 */ void*    checksumJob;        // GameConnection::ChecksumJob while validating

    RplConnectionState State() const { return (RplConnectionState)(stateFlags & 0x7F); }
    bool IsReloadQueued() const { return (stateFlags & 0x80) != 0; }
    bool IsInGame() const { return State() == RplConnectionState::InGame; }
    bool IsDisconnecting() const { return State() == RplConnectionState::Disconnecting || State() == RplConnectionState::Severed; }
};
static_assert(sizeof(RplConnection) == 0xF0);
static_assert(offsetof(RplConnection, statsVtable) == 0x38);
static_assert(offsetof(RplConnection, identity) == 0xBC);
static_assert(offsetof(RplConnection, stateFlags) == 0xC8);
static_assert(offsetof(RplConnection, session) == 0xE0);

// kickCode = (group << 16) | reason
enum class KickCauseGroup : uint16_t
{
    NONE = 0,
    REPLICATION = 1,
    BATTLEYE_INIT = 2,
    BATTLEYE = 3,
    DATA = 4,
    PLATFORM = 5,
    PLAYER_MANAGER = 6,
    STEELSHIELD = 7,
};

// group 1: REPLICATION
enum class RplError : uint16_t
{
    SYSTEM_FAILURE = 1,
    DISCONNECTION = 2,
    CONNECTION_FAILURE = 3,
    TIMEOUT = 4,
    FLOODED = 5,
    STALLED = 6,
    SERVICE_FAILURE = 7,
    JIP_ERROR = 8,
    SHUTDOWN = 9,
    CREATION_FAILURE = 10,
    SERVER_UNREACHABLE = 11,
    SERVER_FULL = 12,
    PROTOCOL_MISMATCH = 13,
};

// group 2: BATTLEYE_INIT
enum class BattlEyeInitError : uint16_t
{
    LOAD_ERROR = 3,
    UNSUPPORTED_VERSION = 4,
    OTHER_ERROR = 5,
};

// group 3: BATTLEYE
enum class BattlEyeKickReason : uint16_t
{
    UNKNOWN = 0,
    CLIENT_NOT_RESPONDING = 1,
    QUERY_TIMEOUT = 2,
    GAME_RESTART_REQUIRED = 3,
    BAD_SERVICE_VERSION = 4,
    DISALLOWED_PROGRAM = 5,
    CORRUPTED_MEMORY = 6,
    CORRUPTED_DATA = 7,
    WINAPI_FAILURE = 8,
    GLOBAL_BAN = 9,
    ADMIN_BAN = 10,
    ADMIN_KICK = 11,
    INVALID_SERVER_CONFIG = 12,
};

// group 4: DATA
enum class DataError : uint16_t
{
    VERSION_MISMATCH = 0,
    RDB_MISMATCH = 1,
    SCRIPT_MISMATCH = 2,
    WORLD_LOAD_ERROR = 3,
    WORLD_LOAD_INCONSISTENCY = 4,
    ADDON_LOAD_ERROR = 5,
    IS_DEV_BINARY_MISMATCH = 6,
    ADDON_LOAD_MISMATCH = 7,
    SCRIPT_PROTO_MISMATCH = 8,
};

// group 5: PLATFORM
enum class PlatformKickReason : uint16_t
{
    ACTIVE_USER_LOST = 0,
    NO_MP_PRIVILEGE = 1,
    NO_CROSSPLAY_PRIVILEGE = 2,
    USER_SIGNED_OUT = 3,
};

// group 6: PLAYER_MANAGER
enum class PlayerManagerKickReason : uint16_t
{
    KICK = 0,
    KICK_VOTED = 1,
    DUPLICATE_PLAYER_IDENTITY = 2,
    BAN = 3,
    TEMP_BAN = 4,
};

// group 7: STEELSHIELD
enum class SteelShieldKickReason : uint16_t
{
    CLIENT_ACTIVATION_FAILED = 0,
};

constexpr uint32_t MakeKickCode(KickCauseGroup group, uint16_t reason)
{
    return (static_cast<uint32_t>(group) << 16) | reason;
}

// What 1.9.0 onwards queues per connection change, older builds pass the same three values as separate ints
struct ConnectionEvent
{
    int32_t type;           // 0 = connected, 1 = disconnected or timed out
    uint32_t rplIdentity;
    uint32_t extra;         // kickCode ((group << 16) | reason) on disconnect
};
static_assert(sizeof(ConnectionEvent) == 0xC);
