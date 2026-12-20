/**
 * @file        xam/online/title_data.h
 * @brief       Online play: a block of data each title shows its peers (kernel.online_play)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the fork's main branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#pragma once

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <rex/types.h>

namespace rex::xam::online {

class VirtualNet;

/**
 * The host app's block of data (IXAMOnline::SetTitleData) given to every connected peer, whole and
 * in any size up to kMaxSize, over the virtual network's control channel 2, whose frames are small
 * and may be lost. Each title says which block it has (its hash and size) when a peer connects,
 * when it changes and every kAnnounceInterval; a peer without it asks for its pieces, a few at a
 * time, and again for those that did not come. So only the receiver keeps what is missing, and a
 * build without this channel is simply a peer whose data never comes.
 */
class TitleData {
 public:
  using Block = std::shared_ptr<const std::vector<u8>>;

  static constexpr size_t kMaxSize = 16 * 1024 * 1024;
  static constexpr size_t kPieceSize = 1024;
  /** The pieces asked for at once. */
  static constexpr u32 kWindow = 16;
  static constexpr auto kAnnounceInterval = std::chrono::seconds(2);
  /** A window asked for again after this long without all of it. */
  static constexpr auto kRetryInterval = std::chrono::milliseconds(250);

  explicit TitleData(VirtualNet& net);
  ~TitleData();

  TitleData(const TitleData&) = delete;
  TitleData& operator=(const TitleData&) = delete;

  /** Sets this title's block, null for none. Any thread. */
  void Set(Block block);

  /** Returns a peer's block, null while it has not come whole or the peer has none. */
  Block Get(u64 peer) const;

  /** A peer connected or was lost (the network thread). */
  void OnPeer(u64 peer, bool connected);

  /** Announces this title's block and asks again for what did not come (the network thread). */
  void Tick();

 private:
  using Clock = std::chrono::steady_clock;

  /** What a peer announced, and as much of it as has come. */
  struct Incoming {
    u64 id = 0;
    std::vector<u8> bytes;
    std::vector<bool> have;
    u32 missing = 0;
    u32 first = 0; /**< The window asked for: the first piece missing. */
    Clock::time_point asked{};
    Block block; /**< The peer's block, once whole. */
  };

  void OnControl(u64 peer, const u8* data, size_t size);
  void OnAnnounce(u64 peer, u64 id, u32 size);
  void OnRequest(u64 peer, u64 id, u32 first, u32 mask);
  void OnPiece(u64 peer, u64 id, u32 index, const u8* data, size_t size);
  /** Asks a peer for the pieces missing in the window from the first one missing. Under mutex_. */
  void Ask(u64 peer, Incoming& incoming);
  /** Says which block this title has. Under mutex_. */
  void Announce(u64 peer) const;

  VirtualNet& net_;
  mutable std::mutex mutex_;
  Block own_;
  u64 own_id_ = 0;
  Clock::time_point announced_{};
  std::map<u64, Incoming> incoming_;
};

}  // namespace rex::xam::online
