/**
 * @file        xam/online/xnet_types.h
 * @brief       The XNet structures as the title sees them, shared by the XNet exports and the
 *              virtual network of online play
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#pragma once

#include <cstddef>

#include <rex/types.h>

namespace rex::xam::online {

/**
 * An XNet address (https://github.com/pmrowla/hl2sdk-csgo/blob/master/common/xbox/xboxstubs.h).
 * IN_ADDRs are kept as their numeric value, a.b.c.d as 0xAABBCCDD, as a guest register holds them:
 * big endian, so their bytes are in network order.
 */
struct XNADDR {
  be_u32 ina;       /**< IP address, zero unless static or DHCP. */
  be_u32 inaOnline; /**< Online IP address, zero when not online. */
  be_u16 wPortOnline;
  u8 abEnet[6];    /**< Ethernet MAC address. */
  u8 abOnline[20]; /**< Online identification. */
};
static_assert(sizeof(XNADDR) == 36);

/** The sizes of a session's key ID (XNKID) and key (XNKEY). */
inline constexpr size_t kXnKidSize = 8;
inline constexpr size_t kXnKeySize = 16;

/** One target of a QoS lookup. */
struct XNQOSINFO {
  u8 flags;
  u8 reserved;
  be_u16 xmit_count;
  be_u16 recv_count;
  be_u16 data_len;
  be_u32 data_ptr;
  be_u16 rtt_min_in_msecs;
  be_u16 rtt_med_in_msecs;
  be_u32 up_bits_per_sec;
  be_u32 down_bits_per_sec;
};
static_assert(sizeof(XNQOSINFO) == 24);

/** A QoS lookup's results, one XNQOSINFO per target. */
struct XNQOS {
  be_u32 count;
  be_u32 count_pending;
  XNQOSINFO info[1];
};

/** XNetGetConnectStatus. */
inline constexpr u32 kConnectIdle = 0;
inline constexpr u32 kConnectPending = 1;
inline constexpr u32 kConnectConnected = 2;
inline constexpr u32 kConnectLost = 3;

/** XNQOSINFO::flags. */
inline constexpr u8 kQosComplete = 0x01;
inline constexpr u8 kQosTargetContacted = 0x02;
inline constexpr u8 kQosTargetDisabled = 0x04;
inline constexpr u8 kQosDataReceived = 0x08;

/** XNetQosListen's flags. */
inline constexpr u32 kQosListenEnable = 0x01;
inline constexpr u32 kQosListenDisable = 0x02;
inline constexpr u32 kQosListenSetData = 0x04;
inline constexpr u32 kQosListenSetBitsPerSec = 0x08;
inline constexpr u32 kQosListenRelease = 0x10;

}  // namespace rex::xam::online
