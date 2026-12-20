/**
 * @file        xam/online/steam_link.h
 * @brief       Online play through Steam: the messages between a title and its Steam helper
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 */

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

/**
 * Steam runs in a small process of its own, rexsteam (src/xam/online/steam_helper), never in the
 * title's: as app 480 (Spacewar) Steam takes over the controllers of the process that starts it
 * (Steam Input applies Spacewar's action set, and the title's pads go dead), and its overlay would
 * hook the title's renderer. The helper starts Steam, keeps a friends-only lobby, the rich presence
 * and the friends list, and carries the virtual network's frames over Steam's relays.
 *
 * The title and its helper talk over UDP on this PC's loopback: the title's online socket
 * (kernel.online_port) and the helper's. The title starts the helper with its port, a random token
 * the helper's messages carry, and its process ID (the helper ends with the title). Little endian.
 * The helper builds without the SDK's other code: plain integer types only.
 */
namespace rex::xam::online::steam_link {

inline constexpr std::uint8_t kMagic[4] = {'R', 'X', 'S', 'L'};
inline constexpr std::uint32_t kVersion = 1;
/** Steam's networking channels: the virtual network's frames, and the helpers' own messages. */
inline constexpr int kChannelFrames = 0;
inline constexpr int kChannelHelper = 1;
/** The app ID: Spacewar, Valve's example app, which any Steam account may run. */
inline constexpr std::uint32_t kAppId = 480;
/** The rich presence and lobby keys. */
inline constexpr const char* kKeyTitle = "rexglue_title"; /**< The title ID, 8 hex digits. */
inline constexpr const char* kKeyXuid = "rexglue_xuid";   /**< The online XUID, 16 hex digits. */
inline constexpr const char* kKeyName = "rexglue_name";   /**< The player's profile name. */
inline constexpr const char* kKeyProtocol = "rexglue_protocol";

enum class Message : std::uint8_t {
  // The title to its helper.
  kHello = 1,     /**< u32 version, u64 token, u32 title, u32 protocol, u64 xuid, str name. */
  kSend = 2,      /**< u64 Steam ID, bytes: a frame. */
  kJoinLobby = 3, /**< u64 lobby. */
  kInvite = 4,    /**< u64 Steam ID, bytes: the invite (the session service's). */
  kBye = 5,
  // The helper to the title.
  kStatus = 64,  /**< u64 token, u8 state (Status), u64 own Steam ID, str persona, str error. */
  kReceive = 65, /**< u64 token, u64 Steam ID, bytes: a frame. */
  kLobby = 66,   /**< u64 token, u64 lobby, u64 owner: the lobby the title is in now. */
  /** u64 token, u16 count, {u64 Steam ID, u64 XUID, str name, str persona, u64 lobby}. */
  kFriends = 67,
  kInvited = 68,  /**< u64 token, u64 Steam ID, u64 lobby, bytes: an invite from a friend. */
  kLog = 69,      /**< u64 token, u8 level (0 info, 1 warning, 2 error), str text. */
  kAnnounce = 70, /**< u64 token: the helper is up (every second until the title's hello). */
};

enum class Status : std::uint8_t {
  kReady = 1,
  kFailed = 2, /**< Steam could not start (not running, no DLL...): the error says why. */
};

/** Writes a message: the magic, its type, then its fields. */
struct Writer {
  std::vector<std::uint8_t> out;

  explicit Writer(Message type) {
    out.insert(out.end(), kMagic, kMagic + 4);
    out.push_back(static_cast<std::uint8_t>(type));
  }
  void U8(std::uint8_t v) { out.push_back(v); }
  void U16(std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
  }
  void U32(std::uint32_t v) {
    U16(static_cast<std::uint16_t>(v));
    U16(static_cast<std::uint16_t>(v >> 16));
  }
  void U64(std::uint64_t v) {
    U32(static_cast<std::uint32_t>(v));
    U32(static_cast<std::uint32_t>(v >> 32));
  }
  void Str(const std::string& s) {
    const std::uint16_t n = static_cast<std::uint16_t>(s.size() > 1024 ? 1024 : s.size());
    U16(n);
    out.insert(out.end(), s.begin(), s.begin() + n);
  }
  void Bytes(const std::uint8_t* data, std::size_t size) {
    out.insert(out.end(), data, data + size);
  }
};

/** Reads a message's fields after its type; ok turns false at the first read past its end. */
struct Reader {
  const std::uint8_t* data;
  std::size_t size;
  std::size_t at = 5;
  bool ok = true;

  /** Returns a message's type, 0 when the bytes are not one. */
  static std::uint8_t TypeOf(const std::uint8_t* data, std::size_t size) {
    return size >= 5 && std::memcmp(data, kMagic, 4) == 0 ? data[4] : 0;
  }
  const std::uint8_t* Take(std::size_t n) {
    if (at + n > size) {
      ok = false;
      return nullptr;
    }
    const std::uint8_t* p = data + at;
    at += n;
    return p;
  }
  std::uint8_t U8() {
    const std::uint8_t* p = Take(1);
    return p ? p[0] : 0;
  }
  std::uint16_t U16() {
    const std::uint8_t* p = Take(2);
    return p ? static_cast<std::uint16_t>(p[0] | (p[1] << 8)) : 0;
  }
  std::uint32_t U32() {
    const std::uint32_t lo = U16();
    return lo | (static_cast<std::uint32_t>(U16()) << 16);
  }
  std::uint64_t U64() {
    const std::uint64_t lo = U32();
    return lo | (static_cast<std::uint64_t>(U32()) << 32);
  }
  std::string Str() {
    const std::uint16_t n = U16();
    const std::uint8_t* p = Take(n);
    return p ? std::string(reinterpret_cast<const char*>(p), n) : std::string();
  }
  /** Returns the rest of the message. */
  const std::uint8_t* Rest(std::size_t* n) {
    *n = at <= size ? size - at : 0;
    const std::uint8_t* p = data + at;
    at = size;
    return p;
  }
};

}  // namespace rex::xam::online::steam_link
