#pragma once

#include <stdint.h>

#define BRIDGE_MSG_HELLO      1
#define BRIDGE_MSG_TCP_OPEN   2
#define BRIDGE_MSG_TCP_DATA   3
#define BRIDGE_MSG_TCP_CLOSE  4
#define BRIDGE_MSG_UDP_PACKET 5
#define BRIDGE_MSG_KEEPALIVE  6

#pragma pack(push, 1)
typedef struct bridge_frame_hdr_s {
    uint8_t  type;
    uint8_t  flags;
    uint16_t reserved;
    uint32_t channel_id;
    uint32_t length;
} bridge_frame_hdr_t;
#pragma pack(pop)
