#pragma once
#include <cstdint>

enum RplMsgCategory : uint8_t
{
    RPL_MSG_PROPERTY = 0,
    RPL_MSG_RPC = 1,
    RPL_MSG_SYSTEM = 2,
};

// What RplDispatchIncomingMessage gets per message
#pragma pack(push, 1)
struct RplMessage
{
    uint32_t channelHandle;
    uint16_t seqNum;
    uint16_t _pad6;
    uint32_t _reserved8;
    uint32_t itemId;
    uint8_t  category;
    uint8_t  _pad17[7];
    void*    payload;
};
#pragma pack(pop)
static_assert(sizeof(RplMessage) == 0x20);
