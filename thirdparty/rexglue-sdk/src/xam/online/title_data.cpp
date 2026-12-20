/**
 * @file        xam/online/title_data.cpp
 * @brief       Online play: a block of data each title shows its peers (see title_data.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the fork's main branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#include "xam/online/title_data.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "xam/categories.h"
#include "xam/online/virtual_net.h"

namespace rex::xam::online {

namespace {

constexpr u8 kChannel = 2;
constexpr u8 kMessageAnnounce = 1; /**< The sender's block: its hash (8), its size (4). */
constexpr u8 kMessageRequest = 2;  /**< Pieces wanted: the hash, the first one, a bit for each. */
constexpr u8 kMessagePiece = 3;    /**< One piece: the hash, its index, its bytes. */

void Put32(std::vector<u8>& out, u32 v) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<u8>(v >> (8 * i)));
  }
}

void Put64(std::vector<u8>& out, u64 v) {
  Put32(out, static_cast<u32>(v));
  Put32(out, static_cast<u32>(v >> 32));
}

u32 Get32(const u8* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24);
}

u64 Get64(const u8* p) {
  return Get32(p) | (static_cast<u64>(Get32(p + 4)) << 32);
}

/** FNV-1a, 64 bits; never 0, which means no block. */
u64 Hash(const std::vector<u8>& bytes) {
  u64 h = 0xCBF29CE484222325ull;
  for (const u8 b : bytes) {
    h = (h ^ b) * 0x100000001B3ull;
  }
  return h ? h : 1;
}

u32 PieceCount(size_t size) {
  return static_cast<u32>((size + TitleData::kPieceSize - 1) / TitleData::kPieceSize);
}

std::vector<u8> Message(u8 type, u64 id, u32 value) {
  std::vector<u8> message{type};
  Put64(message, id);
  Put32(message, value);
  return message;
}

}  // namespace

TitleData::TitleData(VirtualNet& net) : net_(net) {
  net_.SetControlHandler(
      kChannel, [this](u64 peer, const u8* data, size_t size) { OnControl(peer, data, size); });
}

TitleData::~TitleData() {
  net_.SetControlHandler(kChannel, {});
}

void TitleData::Set(Block block) {
  if (block && (block->empty() || block->size() > kMaxSize)) {
    if (!block->empty()) {
      REXXAM_ERROR("online: the title's data for its peers is too large ({} bytes), not sent",
                   block->size());
    }
    block.reset();
  }
  const u64 id = block ? Hash(*block) : 0;
  const std::vector<u64> peers = net_.GetConnectedPeers();
  std::lock_guard lock(mutex_);
  own_ = std::move(block);
  own_id_ = id;
  for (const u64 peer : peers) {
    Announce(peer);
  }
}

TitleData::Block TitleData::Get(u64 peer) const {
  std::lock_guard lock(mutex_);
  const auto it = incoming_.find(peer);
  return it == incoming_.end() ? nullptr : it->second.block;
}

void TitleData::OnPeer(u64 peer, bool connected) {
  std::lock_guard lock(mutex_);
  if (!connected) {
    incoming_.erase(peer);
    return;
  }
  Announce(peer);
}

void TitleData::Tick() {
  const auto now = Clock::now();
  bool announce = false;
  {
    std::lock_guard lock(mutex_);
    for (auto& [peer, incoming] : incoming_) {
      if (incoming.missing && now - incoming.asked >= kRetryInterval) {
        Ask(peer, incoming);
      }
    }
    if (own_ && now - announced_ >= kAnnounceInterval) {
      announced_ = now;
      announce = true;
    }
  }
  if (announce) {
    const std::vector<u64> peers = net_.GetConnectedPeers();
    std::lock_guard lock(mutex_);
    for (const u64 peer : peers) {
      Announce(peer);
    }
  }
}

void TitleData::OnControl(u64 peer, const u8* data, size_t size) {
  constexpr size_t kFixed = 1 + 8 + 4;
  if (size < kFixed) {
    return;
  }
  const u64 id = Get64(data + 1);
  const u32 value = Get32(data + 9);
  switch (data[0]) {
    case kMessageAnnounce:
      OnAnnounce(peer, id, value);
      break;
    case kMessageRequest:
      if (size >= kFixed + 4) {
        OnRequest(peer, id, value, Get32(data + kFixed));
      }
      break;
    case kMessagePiece:
      OnPiece(peer, id, value, data + kFixed, size - kFixed);
      break;
    default:
      break;
  }
}

void TitleData::OnAnnounce(u64 peer, u64 id, u32 size) {
  std::lock_guard lock(mutex_);
  if (!id || !size) {
    incoming_.erase(peer);
    return;
  }
  Incoming& incoming = incoming_[peer];
  if (incoming.id == id) {
    return;
  }
  incoming = {};
  incoming.id = id;
  if (size > kMaxSize) {
    REXXAM_WARN("online: {:016X}'s title data is too large ({} bytes), ignored", peer, size);
    return;
  }
  incoming.bytes.resize(size);
  incoming.missing = PieceCount(size);
  incoming.have.resize(incoming.missing);
  Ask(peer, incoming);
}

void TitleData::OnRequest(u64 peer, u64 id, u32 first, u32 mask) {
  std::lock_guard lock(mutex_);
  if (!own_ || id != own_id_) {
    return;
  }
  const u32 pieces = PieceCount(own_->size());
  for (u32 i = 0; i < kWindow && first < pieces && i < pieces - first; ++i) {
    if (!(mask & (1u << i))) {
      continue;
    }
    const size_t at = static_cast<size_t>(first + i) * kPieceSize;
    const size_t n = std::min(kPieceSize, own_->size() - at);
    std::vector<u8> message = Message(kMessagePiece, id, first + i);
    message.insert(message.end(), own_->data() + at, own_->data() + at + n);
    net_.SendControl(peer, kChannel, message.data(), message.size());
  }
}

void TitleData::OnPiece(u64 peer, u64 id, u32 index, const u8* data, size_t size) {
  std::lock_guard lock(mutex_);
  const auto it = incoming_.find(peer);
  if (it == incoming_.end() || it->second.id != id || !it->second.missing) {
    return;
  }
  Incoming& incoming = it->second;
  if (index >= incoming.have.size() || incoming.have[index]) {
    return;
  }
  const size_t at = static_cast<size_t>(index) * kPieceSize;
  if (size != std::min(kPieceSize, incoming.bytes.size() - at)) {
    return;
  }
  std::memcpy(incoming.bytes.data() + at, data, size);
  incoming.have[index] = true;
  if (--incoming.missing) {
    // The next window once this one is whole.
    const u32 end =
        std::min<u32>(incoming.first + kWindow, static_cast<u32>(incoming.have.size()));
    if (std::all_of(incoming.have.begin() + incoming.first, incoming.have.begin() + end,
                    [](bool have) { return have; })) {
      Ask(peer, incoming);
    }
    return;
  }
  if (Hash(incoming.bytes) != id) {
    REXXAM_WARN("online: {:016X}'s title data came damaged, asked for again", peer);
    incoming.missing = static_cast<u32>(incoming.have.size());
    incoming.have.assign(incoming.have.size(), false);
    Ask(peer, incoming);
    return;
  }
  REXXAM_INFO("online: {:016X}'s title data received ({} bytes)", peer, incoming.bytes.size());
  incoming.block = std::make_shared<const std::vector<u8>>(std::move(incoming.bytes));
  incoming.bytes = {};
  incoming.have = {};
}

void TitleData::Ask(u64 peer, Incoming& incoming) {
  const auto first = std::find(incoming.have.begin(), incoming.have.end(), false);
  incoming.first = static_cast<u32>(first - incoming.have.begin());
  u32 mask = 0;
  for (u32 i = 0; i < kWindow && incoming.first + i < incoming.have.size(); ++i) {
    if (!incoming.have[incoming.first + i]) {
      mask |= 1u << i;
    }
  }
  incoming.asked = Clock::now();
  std::vector<u8> message = Message(kMessageRequest, incoming.id, incoming.first);
  Put32(message, mask);
  net_.SendControl(peer, kChannel, message.data(), message.size());
}

void TitleData::Announce(u64 peer) const {
  const std::vector<u8> message =
      Message(kMessageAnnounce, own_id_, own_ ? static_cast<u32>(own_->size()) : 0);
  net_.SendControl(peer, kChannel, message.data(), message.size());
}

}  // namespace rex::xam::online
