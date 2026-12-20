/**
 * @file        xam/online/session_service.cpp
 * @brief       Online play: Xbox Live's sessions between friends (see session_service.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 91).
 */

#include "xam/online/session_service.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <random>

#include "xam/categories.h"
#include "xam/online/virtual_net.h"

namespace rex::xam::online {

namespace {

/** The sessions' channel on the virtual network, and its messages. */
constexpr u8 kChannel = 1;
constexpr u8 kMessageSessions = 1; /**< The sender's hosted sessions, all of them. */
constexpr u8 kMessageRequest = 2;  /**< Asks for the receiver's. */
/** An invite to the sender's party: its info, the sender's name. */
constexpr u8 kMessageInvite = 3;

void Put16(std::vector<u8>& out, u16 v) {
  out.push_back(static_cast<u8>(v));
  out.push_back(static_cast<u8>(v >> 8));
}

void Put32(std::vector<u8>& out, u32 v) {
  Put16(out, static_cast<u16>(v));
  Put16(out, static_cast<u16>(v >> 16));
}

/** Reads a message's little endian fields; ok turns false at the first read past its end. */
struct Reader {
  const u8* data;
  size_t size;
  size_t at = 0;
  bool ok = true;

  const u8* Bytes(size_t n) {
    if (at + n > size) {
      ok = false;
      return nullptr;
    }
    const u8* p = data + at;
    at += n;
    return p;
  }
  u8 U8() {
    const u8* p = Bytes(1);
    return p ? p[0] : 0;
  }
  u16 U16() {
    const u8* p = Bytes(2);
    return p ? static_cast<u16>(p[0] | (p[1] << 8)) : 0;
  }
  u32 U32() {
    const u32 lo = U16();
    return lo | (static_cast<u32>(U16()) << 16);
  }
};

std::string KidText(const std::array<u8, kXnKidSize>& kid) {
  std::string text;
  for (const u8 b : kid) {
    text += std::format("{:02X}", b);
  }
  return text;
}

/** UTF-16 big endian with its terminator, as a guest's unicode property. */
std::vector<u8> Utf16Be(const std::string& text) {
  std::vector<u8> out;
  for (const unsigned char c : text) {
    out.push_back(0);
    out.push_back(c);
  }
  out.push_back(0);
  out.push_back(0);
  return out;
}

}  // namespace

SessionService::SessionService(VirtualNet& net, u64 self_xuid, std::string self_name,
                               std::function<void(u32)> invite)
    : net_(net),
      self_xuid_(self_xuid),
      self_name_(std::move(self_name)),
      invite_(std::move(invite)),
      title_data_(net),
      answer_target_(std::make_shared<AnswerTarget>()) {
  answer_target_->service = this;
  net_.SetControlHandler(
      kChannel, [this](u64 peer, const u8* data, size_t size) { OnControl(peer, data, size); });
  net_.SetPeerHandler([this](u64 peer, bool connected) { OnPeer(peer, connected); });
  net_.SetTickHandler([this] { Tick(); });
}

SessionService::~SessionService() {
  net_.SetTickHandler({});
  net_.SetPeerHandler({});
  net_.SetControlHandler(kChannel, {});
  std::lock_guard lock(answer_target_->mutex);
  answer_target_->service = nullptr;
}

void SessionService::SetInviteGate(std::function<bool()> gate) {
  std::lock_guard lock(mutex_);
  invite_gate_ = std::move(gate);
}

void SessionService::Deliver(u32 user_index) {
  bool gated;
  {
    std::lock_guard lock(mutex_);
    deliver_ = true;
    deliver_user_ = user_index;
    gate_open_since_ = {};
    gated = static_cast<bool>(invite_gate_);
  }
  if (gated) {
    REXXAM_INFO("online: the title is told of the invite once it allows (its gate open for {} ms)",
                std::chrono::duration_cast<std::chrono::milliseconds>(kInviteGateSettle).count());
  }
  TryDeliver();
}

void SessionService::TryDeliver() {
  std::function<bool()> gate;
  {
    std::lock_guard lock(mutex_);
    if (!deliver_) {
      return;
    }
    gate = invite_gate_;
  }
  // Asked with no lock held: the gate reads the title's state.
  const bool open = !gate || gate();
  const auto now = std::chrono::steady_clock::now();
  u32 user_index;
  {
    std::lock_guard lock(mutex_);
    if (!deliver_) {
      return;
    }
    if (gate) {
      if (!open) {
        gate_open_since_ = {};
        return;
      }
      if (gate_open_since_ == std::chrono::steady_clock::time_point{}) {
        gate_open_since_ = now;
      }
      if (now - gate_open_since_ < kInviteGateSettle) {
        return;
      }
    }
    deliver_ = false;
    gate_open_since_ = {};
    user_index = deliver_user_;
    // The party gone while the title was not told yet (its gate closed or settling): the inviter
    // deleted it (it left its online lobby, or the title) or left. Told now, the title would join
    // nothing and say "the session is no longer available"; dropped, it stays where it is, as
    // when its host leaves.
    if (accepted_invite_ && !KnowsSession(accepted_invite_->info.xnkid)) {
      REXXAM_INFO("online: {:016X}'s party (id {}) is gone, its invite is dropped",
                  accepted_invite_->inviter, KidText(accepted_invite_->info.xnkid));
      if (followed_party_ == accepted_invite_->info.xnkid) {
        // The join not served yet: the hub's next party takes its place.
        followed_join_ = 0;
      }
      followed_party_.reset();
      accepted_invite_.reset();
      return;
    }
  }
  if (gate) {
    REXXAM_INFO("online: the title is told of the invite now");
  }
  invite_(user_index);
}

void SessionService::Tick() {
  title_data_.Tick();
  const auto now = std::chrono::steady_clock::now();
  std::function<void()> friends_changed;
  {
    std::lock_guard lock(mutex_);
    if (pending_invite_ && now - pending_since_ > kPendingInviteTimeout) {
      REXXAM_WARN(
          "online: the party of the invite from {:016X} was never found, the invite is dropped",
          pending_invite_->inviter);
      pending_invite_.reset();
    }
    if (friends_changed_ && now - friends_checked_ >= kFriendsCheckInterval) {
      friends_checked_ = now;
      friends_changed = friends_changed_;
    }
  }
  if (friends_changed) {
    // GetFriends takes the lock (and asks Steam's bridge): outside it.
    std::vector<u8> signature = FriendsSignature();
    bool changed;
    {
      std::lock_guard lock(mutex_);
      changed = signature != friends_signature_;
      if (changed) {
        friends_signature_ = std::move(signature);
      }
    }
    if (changed) {
      REXXAM_DEBUG("online: the friends list changed, the title is told");
      friends_changed();
    }
  }
  TryDeliver();
}

void SessionService::SetFriendsChanged(std::function<void()> changed) {
  std::lock_guard lock(mutex_);
  friends_changed_ = std::move(changed);
}

std::vector<u8> SessionService::FriendsSignature() const {
  std::vector<u8> signature;
  for (const Friend& f : GetFriends()) {
    for (int i = 0; i < 8; ++i) {
      signature.push_back(static_cast<u8>(f.xuid >> (i * 8)));
    }
    signature.push_back(f.has_party ? 1 : 0);
    if (f.has_party) {
      signature.insert(signature.end(), f.party.xnkid.begin(), f.party.xnkid.end());
    }
    signature.insert(signature.end(), f.name.begin(), f.name.end());
    signature.push_back(0);
  }
  return signature;
}

u64 SessionService::LocalUserXuid(u32 user_index) const {
  // As XamUserGetSigninInfo gives them: the profile's online XUID, a guest's from it.
  return user_index == 0 ? self_xuid_ : self_xuid_ ^ (static_cast<u64>(user_index) << 32);
}

bool SessionService::IsAdvertised(const LocalSession& session) {
  // A host's sessions of a peer network (a party, a match), not a single player's.
  return session.host && (session.flags & kUsesPeerNetwork);
}

void SessionService::SetContext(u32 user_index, u32 id, u32 value) {
  std::lock_guard lock(mutex_);
  users_[user_index].contexts[id] = value;
}

void SessionService::SetProperty(u32 user_index, u32 id, const std::vector<u8>& value) {
  std::lock_guard lock(mutex_);
  users_[user_index].properties[id] = value;
}

void SessionService::Create(u32 obj, u32 flags, u32 user_index, u32 max_public, u32 max_private,
                            SessionInfo* info, u64* nonce) {
  std::random_device random;
  if (flags & kUsesArbitration) {
    // Ranked matches are not offered between friends (there is no arbitration service): a
    // ranked session is a player match.
    REXXAM_WARN("online: session {:08X} asked for arbitration (ranked), made a player match", obj);
    flags &= ~kUsesArbitration;
  }
  LocalSession session;
  session.obj = obj;
  session.flags = flags;
  session.user_index = user_index;
  session.max_public = max_public;
  session.max_private = max_private;
  session.host = (flags & kHost) != 0;
  session.nonce = (static_cast<u64>(random()) << 32) | random();
  if (session.host) {
    // A new session: its key ID (XNET_XNKID_ONLINE_PEER) and key, this title as its host.
    for (u8& b : session.info.xnkid) {
      b = static_cast<u8>(random());
    }
    session.info.xnkid[0] = static_cast<u8>(0x80 | (session.info.xnkid[0] & 0x0F));
    for (u8& b : session.info.xnkey) {
      b = static_cast<u8>(random());
    }
    net_.GetTitleXnAddr(&session.info.host);
    *info = session.info;
  } else {
    // Joining the session the title found (a search, an invite): its info as given.
    session.info = *info;
  }
  *nonce = session.nonce;
  // XSessionCreate registers the session's key with XNet, as the XDK's later session library
  // does: Guitar Hero: Warriors of Rock never calls XNetRegisterKey (it does not import it; it
  // unregisters the key itself when it deletes the session). Unregistered, the key's QoS probes
  // were answered as an unknown session, and a friend's join, which needs the party's host
  // contacted, failed with "the session is no longer available". A title that also registers it
  // (Guitar Hero: Metallica) only registers it again.
  net_.RegisterKey(session.info.xnkid.data(), session.info.xnkey.data());
  REXXAM_INFO("online: session {:08X} created ({}), flags {:08X}, {} + {} slots, id {}", obj,
              session.host ? "host" : "joined", flags, max_public, max_private,
              KidText(session.info.xnkid));
  bool invite;
  {
    std::lock_guard lock(mutex_);
    sessions_[obj] = session;
    invite = MaybeInvite();
  }
  if (IsAdvertised(session)) {
    Advertise(0);
  }
  if (invite) {
    Deliver(0);
  }
}

void SessionService::Delete(u32 obj) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    advertised = IsAdvertised(it->second);
    REXXAM_INFO("online: session {:08X} deleted (id {})", obj, KidText(it->second.info.xnkid));
    sessions_.erase(it);
  }
  if (advertised) {
    Advertise(0);
  }
}

void SessionService::JoinLocal(u32 obj, const std::vector<u32>& user_indices,
                               const std::vector<bool>& is_private) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    auto& members = it->second.members;
    for (size_t i = 0; i < user_indices.size(); ++i) {
      const u64 xuid = LocalUserXuid(user_indices[i]);
      if (std::ranges::none_of(members, [&](const SessionMember& m) { return m.xuid == xuid; })) {
        members.push_back({xuid, user_indices[i], i < is_private.size() && is_private[i]});
      }
    }
    advertised = IsAdvertised(it->second);
  }
  if (advertised) {
    Advertise(0);
  }
}

void SessionService::JoinRemote(u32 obj, const std::vector<u64>& xuids,
                                const std::vector<bool>& is_private) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    auto& members = it->second.members;
    for (size_t i = 0; i < xuids.size(); ++i) {
      if (std::ranges::none_of(members,
                               [&](const SessionMember& m) { return m.xuid == xuids[i]; })) {
        members.push_back({xuids[i], 0xFE, i < is_private.size() && is_private[i]});
        REXXAM_INFO("online: {:016X} joined session {:08X}", xuids[i], obj);
      }
    }
    advertised = IsAdvertised(it->second);
  }
  if (advertised) {
    Advertise(0);
  }
}

void SessionService::LeaveLocal(u32 obj, const std::vector<u32>& user_indices) {
  std::vector<u64> xuids;
  for (const u32 user_index : user_indices) {
    xuids.push_back(LocalUserXuid(user_index));
  }
  LeaveRemote(obj, xuids);
}

void SessionService::LeaveRemote(u32 obj, const std::vector<u64>& xuids) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    std::erase_if(it->second.members, [&](const SessionMember& m) {
      return std::ranges::find(xuids, m.xuid) != xuids.end();
    });
    advertised = IsAdvertised(it->second);
  }
  if (advertised) {
    Advertise(0);
  }
}

void SessionService::Modify(u32 obj, u32 flags, u32 max_public, u32 max_private) {
  bool advertised = false;
  bool invite = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    // The flags that can change (invites, joining); the rest stay the creation's.
    constexpr u32 kModifiable = 0xF00;
    it->second.flags = (it->second.flags & ~kModifiable) | (flags & kModifiable);
    it->second.max_public = max_public;
    it->second.max_private = max_private;
    advertised = IsAdvertised(it->second);
    invite = MaybeInvite();
  }
  if (advertised) {
    Advertise(0);
  }
  if (invite) {
    Deliver(0);
  }
}

void SessionService::Start(u32 obj) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    it->second.started = true;
    advertised = IsAdvertised(it->second);
  }
  if (advertised) {
    Advertise(0);
  }
}

void SessionService::End(u32 obj) {
  bool advertised = false;
  {
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(obj);
    if (it == sessions_.end()) {
      return;
    }
    it->second.started = false;
    advertised = IsAdvertised(it->second);
  }
  if (advertised) {
    Advertise(0);
  }
}

std::optional<LocalSession> SessionService::GetDetails(u32 obj) const {
  std::lock_guard lock(mutex_);
  const auto it = sessions_.find(obj);
  if (it == sessions_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::vector<AdvertisedSession> SessionService::Search(
    const std::vector<std::pair<u32, u32>>& contexts, u32 max_results) const {
  std::vector<AdvertisedSession> results;
  std::lock_guard lock(mutex_);
  for (const auto& [peer, sessions] : remote_) {
    for (const AdvertisedSession& session : sessions) {
      if (!(session.flags & kUsesMatchmaking)) {
        continue;
      }
      if (session.started && (session.flags & kJoinInProgressDisabled)) {
        continue;
      }
      if (session.max_public <= session.filled_public) {
        continue;
      }
      // Ranked or not, and the game mode, where both say.
      bool matches = true;
      for (const auto& [id, value] : contexts) {
        if (id != kContextGameType && id != kContextGameMode) {
          continue;
        }
        for (const auto& [session_id, session_value] : session.contexts) {
          if (session_id == id && session_value != value) {
            matches = false;
          }
        }
      }
      if (matches && results.size() < max_results) {
        results.push_back(session);
      }
    }
  }
  return results;
}

std::optional<AdvertisedSession> SessionService::FindById(
    const std::array<u8, kXnKidSize>& xnkid) const {
  std::lock_guard lock(mutex_);
  for (const auto& [peer, sessions] : remote_) {
    for (const AdvertisedSession& session : sessions) {
      if (session.info.xnkid == xnkid) {
        return session;
      }
    }
  }
  return std::nullopt;
}

std::optional<AcceptedInvite> SessionService::GetAcceptedInvite() const {
  std::lock_guard lock(mutex_);
  return accepted_invite_;
}

std::vector<u8> SessionService::EncodeSessions() const {
  std::vector<u8> out;
  out.push_back(kMessageSessions);
  std::vector<const LocalSession*> advertised;
  for (const auto& [obj, session] : sessions_) {
    if (IsAdvertised(session)) {
      advertised.push_back(&session);
    }
  }
  Put16(out, static_cast<u16>(advertised.size()));
  for (const LocalSession* session : advertised) {
    out.insert(out.end(), session->info.xnkid.begin(), session->info.xnkid.end());
    out.insert(out.end(), session->info.xnkey.begin(), session->info.xnkey.end());
    const auto* host = reinterpret_cast<const u8*>(&session->info.host);
    out.insert(out.end(), host, host + sizeof(XNADDR));
    u32 filled_public = 0;
    u32 filled_private = 0;
    for (const SessionMember& member : session->members) {
      ++(member.is_private ? filled_private : filled_public);
    }
    Put32(out, session->flags);
    Put32(out, session->max_public);
    Put32(out, session->max_private);
    Put32(out, filled_public);
    Put32(out, filled_private);
    out.push_back(session->started ? 1 : 0);
    // The host user's contexts and properties, and the host's name.
    const auto user = users_.find(session->user_index);
    std::vector<std::pair<u32, u32>> contexts;
    std::vector<SessionProperty> properties;
    if (user != users_.end()) {
      contexts.assign(user->second.contexts.begin(), user->second.contexts.end());
      for (const auto& [id, value] : user->second.properties) {
        properties.push_back({id, value});
      }
    }
    properties.push_back({kPropertyHostName, Utf16Be(self_name_)});
    Put16(out, static_cast<u16>(contexts.size()));
    for (const auto& [id, value] : contexts) {
      Put32(out, id);
      Put32(out, value);
    }
    Put16(out, static_cast<u16>(properties.size()));
    for (const SessionProperty& property : properties) {
      Put32(out, property.id);
      Put16(out, static_cast<u16>(property.value.size()));
      out.insert(out.end(), property.value.begin(), property.value.end());
    }
  }
  return out;
}

std::vector<AdvertisedSession> SessionService::DecodeSessions(const u8* data, size_t size,
                                                              u64 owner) {
  std::vector<AdvertisedSession> sessions;
  Reader r{data, size};
  if (r.U8() != kMessageSessions) {
    return sessions;
  }
  const u16 count = r.U16();
  for (u16 i = 0; i < count && r.ok; ++i) {
    AdvertisedSession session;
    session.owner = owner;
    const u8* kid = r.Bytes(kXnKidSize);
    const u8* key = r.Bytes(kXnKeySize);
    const u8* host = r.Bytes(sizeof(XNADDR));
    if (!r.ok) {
      break;
    }
    std::memcpy(session.info.xnkid.data(), kid, kXnKidSize);
    std::memcpy(session.info.xnkey.data(), key, kXnKeySize);
    std::memcpy(&session.info.host, host, sizeof(XNADDR));
    session.flags = r.U32();
    session.max_public = r.U32();
    session.max_private = r.U32();
    session.filled_public = r.U32();
    session.filled_private = r.U32();
    session.started = r.U8() != 0;
    const u16 contexts = r.U16();
    for (u16 k = 0; k < contexts && r.ok; ++k) {
      const u32 id = r.U32();
      const u32 value = r.U32();
      session.contexts.push_back({id, value});
    }
    const u16 properties = r.U16();
    for (u16 k = 0; k < properties && r.ok; ++k) {
      SessionProperty property;
      property.id = r.U32();
      const u16 length = r.U16();
      const u8* value = r.Bytes(length);
      if (value) {
        property.value.assign(value, value + length);
      }
      session.properties.push_back(std::move(property));
    }
    if (r.ok) {
      sessions.push_back(std::move(session));
    }
  }
  return sessions;
}

void SessionService::Advertise(u64 to) {
  std::vector<u8> message;
  {
    std::lock_guard lock(mutex_);
    message = EncodeSessions();
  }
  const std::vector<u64> peers = to ? std::vector<u64>{to} : net_.GetConnectedPeers();
  for (const u64 peer : peers) {
    net_.SendControl(peer, kChannel, message.data(), message.size());
  }
}

void SessionService::OnControl(u64 peer, const u8* data, size_t size) {
  if (!size) {
    return;
  }
  if (data[0] == kMessageRequest) {
    Advertise(peer);
    return;
  }
  if (data[0] == kMessageInvite) {
    OnInvite(peer, data, size);
    return;
  }
  if (data[0] != kMessageSessions) {
    return;
  }
  std::vector<AdvertisedSession> sessions = DecodeSessions(data, size, peer);
  bool invite;
  {
    std::lock_guard lock(mutex_);
    REXXAM_DEBUG("online: {:016X} hosts {} session(s)", peer, sessions.size());
    remote_[peer] = std::move(sessions);
    invite = MaybeAcceptPending() || MaybeInvite();
  }
  if (invite) {
    Deliver(0);
  }
}

void SessionService::OnPeer(u64 peer, bool connected) {
  title_data_.OnPeer(peer, connected);
  if (!connected) {
    std::lock_guard lock(mutex_);
    remote_.erase(peer);
    return;
  }
  // Ours to it, and its to us.
  Advertise(peer);
  const u8 request = kMessageRequest;
  net_.SendControl(peer, kChannel, &request, 1);
  // Joining an inviter's group through its hub: the inviter, reached through the hub, too.
  u64 inviter = 0;
  {
    std::lock_guard lock(mutex_);
    if (pending_invite_ && pending_invite_->inviter != peer && peer == net_.GetHub()) {
      inviter = pending_invite_->inviter;
    }
  }
  if (inviter) {
    net_.SendControl(inviter, kChannel, &request, 1);
  }
}

std::vector<SessionService::TitlePeer> SessionService::GetTitlePeers() const {
  std::map<u64, TitlePeer> peers;
  for (const u64 peer : net_.GetConnectedPeers()) {
    peers[peer].connected = true;
  }
  {
    std::lock_guard lock(mutex_);
    for (const auto& [obj, session] : sessions_) {
      for (const SessionMember& member : session.members) {
        if (member.xuid != self_xuid_ && member.user_index == 0xFE) {
          peers[member.xuid].in_session = true;
        }
      }
    }
  }
  std::vector<TitlePeer> result;
  for (auto& [xuid, peer] : peers) {
    peer.xuid = xuid;
    peer.data = title_data_.Get(xuid);
    result.push_back(std::move(peer));
  }
  return result;
}

void SessionService::SetInvitePrompt(InvitePrompt prompt) {
  std::lock_guard lock(mutex_);
  invite_prompt_ = std::move(prompt);
}

std::vector<Friend> SessionService::GetFriends() const {
  std::vector<Friend> friends;
  const std::vector<u64> peers = net_.GetConnectedPeers();
  std::lock_guard lock(mutex_);
  for (const u64 peer : peers) {
    Friend f;
    f.xuid = peer;
    f.name = net_.GetPeerName(peer);
    const auto remote = remote_.find(peer);
    if (remote != remote_.end()) {
      for (const AdvertisedSession& session : remote->second) {
        if ((session.flags & kUsesPresence) && !(session.flags & kInvitesDisabled)) {
          f.has_party = true;
          f.party = session.info;
          break;
        }
      }
    }
    friends.push_back(std::move(f));
  }
  if (external_.list) {
    for (Friend& f : external_.list()) {
      const bool listed =
          f.xuid == self_xuid_ ||
          std::ranges::any_of(friends, [&](const Friend& known) { return known.xuid == f.xuid; });
      if (!listed) {
        friends.push_back(std::move(f));
      }
    }
  }
  return friends;
}

void SessionService::SetExternalFriends(ExternalFriends friends) {
  std::lock_guard lock(mutex_);
  external_ = std::move(friends);
}

bool SessionService::SendInvite(u64 invitee) {
  std::vector<u8> message;
  {
    std::lock_guard lock(mutex_);
    // The party this title is in: a session with presence and a peer network, hosted or joined.
    const LocalSession* party = nullptr;
    for (const auto& [obj, session] : sessions_) {
      if ((session.flags & kUsesPresence) && (session.flags & kUsesPeerNetwork)) {
        party = &session;
        if (session.host) {
          break;
        }
      }
    }
    if (!party) {
      REXXAM_WARN("online: an invite to {:016X} with no party to invite to", invitee);
      return false;
    }
    message.push_back(kMessageInvite);
    message.insert(message.end(), party->info.xnkid.begin(), party->info.xnkid.end());
    message.insert(message.end(), party->info.xnkey.begin(), party->info.xnkey.end());
    const auto* host = reinterpret_cast<const u8*>(&party->info.host);
    message.insert(message.end(), host, host + sizeof(XNADDR));
    const std::string name = self_name_.substr(0, 255);
    message.push_back(static_cast<u8>(name.size()));
    message.insert(message.end(), name.begin(), name.end());
  }
  const std::vector<u64> peers = net_.GetConnectedPeers();
  if (std::ranges::find(peers, invitee) == peers.end()) {
    std::function<bool(u64, const std::vector<u8>&)> external;
    {
      std::lock_guard lock(mutex_);
      external = external_.invite;
    }
    // Through Steam: the inviter's XUID, then the message.
    std::vector<u8> carried;
    for (int b = 0; b < 8; ++b) {
      carried.push_back(static_cast<u8>(self_xuid_ >> (8 * b)));
    }
    carried.insert(carried.end(), message.begin(), message.end());
    if (external && external(invitee, carried)) {
      REXXAM_INFO("online: invited {:016X} through Steam", invitee);
      return true;
    }
    REXXAM_WARN("online: an invite to {:016X}, who is not connected", invitee);
    return false;
  }
  net_.SendControl(invitee, kChannel, message.data(), message.size());
  REXXAM_INFO("online: invited \"{}\" ({:016X})", net_.GetPeerName(invitee), invitee);
  return true;
}

bool SessionService::ParseInvite(const u8* data, size_t size, SessionInfo* party,
                                 std::string* name) {
  Reader r{data, size};
  if (r.U8() != kMessageInvite) {
    return false;
  }
  const u8* kid = r.Bytes(kXnKidSize);
  const u8* key = r.Bytes(kXnKeySize);
  const u8* host = r.Bytes(sizeof(XNADDR));
  const u8 name_length = r.U8();
  const u8* text = r.Bytes(name_length);
  if (!r.ok) {
    return false;
  }
  std::memcpy(party->xnkid.data(), kid, kXnKidSize);
  std::memcpy(party->xnkey.data(), key, kXnKeySize);
  std::memcpy(&party->host, host, sizeof(XNADDR));
  name->assign(reinterpret_cast<const char*>(text), name_length);
  return true;
}

void SessionService::AskAboutInvite(
    const std::string& inviter, const AcceptedInvite& invite,
    std::function<void(SessionService&, const AcceptedInvite&)> accepted) {
  InvitePrompt prompt;
  {
    std::lock_guard lock(mutex_);
    prompt = invite_prompt_;
  }
  REXXAM_INFO("online: \"{}\" ({:016X}) invites this title to its party", inviter, invite.inviter);
  if (!prompt) {
    REXXAM_INFO("online: no invite prompt, the invite is ignored");
    return;
  }
  // The answer may come after the service is gone (the title ended): it reaches nothing then.
  prompt(inviter, [target = answer_target_, invite, accepted = std::move(accepted)](bool accept) {
    std::lock_guard lock(target->mutex);
    if (!target->service) {
      return;
    }
    if (!accept) {
      REXXAM_INFO("online: the invite from {:016X} ignored", invite.inviter);
      return;
    }
    accepted(*target->service, invite);
  });
}

void SessionService::OnInvite(u64 peer, const u8* data, size_t size) {
  AcceptedInvite invite;
  std::string inviter;
  if (!ParseInvite(data, size, &invite.info, &inviter)) {
    return;
  }
  invite.user_index = 0;
  invite.invitee = LocalUserXuid(0);
  invite.inviter = peer;
  AskAboutInvite(inviter, invite, [](SessionService& service, const AcceptedInvite& answered) {
    service.AcceptInvite(answered);
  });
}

void SessionService::AcceptInvite(const AcceptedInvite& invite) {
  {
    std::lock_guard lock(mutex_);
    accepted_invite_ = invite;
    invited_.insert(invite.info.xnkid);
    pending_invite_.reset();
    InviteServedJoin();
  }
  REXXAM_INFO("online: the invite from {:016X} accepted, the title joins its party",
              invite.inviter);
  Deliver(invite.user_index);
}

void SessionService::OnExternalInvite(const u8* data, size_t size, std::function<void()> join) {
  if (size < 8) {
    return;
  }
  u64 inviter_xuid = 0;
  for (int b = 0; b < 8; ++b) {
    inviter_xuid |= static_cast<u64>(data[b]) << (8 * b);
  }
  AcceptedInvite invite;
  std::string inviter;
  if (!ParseInvite(data + 8, size - 8, &invite.info, &inviter)) {
    return;
  }
  invite.user_index = 0;
  invite.invitee = LocalUserXuid(0);
  invite.inviter = inviter_xuid;
  AskAboutInvite(inviter, invite,
                 [join = std::move(join)](SessionService& service, const AcceptedInvite& answered) {
                   service.AcceptExternalInvite(answered, join);
                 });
}

void SessionService::AcceptExternalInvite(const AcceptedInvite& invite,
                                          const std::function<void()>& join) {
  bool known;
  {
    std::lock_guard lock(mutex_);
    invited_.insert(invite.info.xnkid);
    known = KnowsSession(invite.info.xnkid);
    if (known) {
      accepted_invite_ = invite;
      pending_invite_.reset();
      InviteServedJoin();
    } else {
      pending_invite_ = invite;
      pending_since_ = std::chrono::steady_clock::now();
    }
  }
  if (known) {
    REXXAM_INFO("online: the invite from {:016X} accepted, the title joins its party",
                invite.inviter);
    Deliver(invite.user_index);
    return;
  }
  REXXAM_INFO("online: the invite from {:016X} accepted, joining its group first", invite.inviter);
  join();
  // Already connected to the inviter (one group): its sessions asked for now.
  const std::vector<u64> peers = net_.GetConnectedPeers();
  if (std::ranges::find(peers, invite.inviter) != peers.end()) {
    const u8 request = kMessageRequest;
    net_.SendControl(invite.inviter, kChannel, &request, 1);
  }
}

bool SessionService::KnowsSession(const std::array<u8, kXnKidSize>& xnkid) const {
  for (const auto& [peer, sessions] : remote_) {
    for (const AdvertisedSession& session : sessions) {
      if (session.info.xnkid == xnkid) {
        return true;
      }
    }
  }
  return false;
}

bool SessionService::MaybeAcceptPending() {
  if (!pending_invite_) {
    return false;
  }
  if (std::chrono::steady_clock::now() - pending_since_ > kPendingInviteTimeout) {
    REXXAM_WARN(
        "online: the party of the invite from {:016X} was never found, the invite is "
        "dropped",
        pending_invite_->inviter);
    pending_invite_.reset();
    return false;
  }
  if (!KnowsSession(pending_invite_->info.xnkid)) {
    return false;
  }
  accepted_invite_ = pending_invite_;
  pending_invite_.reset();
  InviteServedJoin();
  REXXAM_INFO("online: the invite from {:016X}: its party found, the title joins it",
              accepted_invite_->inviter);
  return true;
}

void SessionService::InviteServedJoin() {
  // An invite accepted takes the title to a party of the group it joined: that join is served, as
  // MaybeInvite would have served it. Left unspent, the follow fired later, at the hub's next
  // party: a friend who joined by an invite and whose title went back to its own lobby when the
  // host quit a song was taken into the host's new party unasked (Guitar Hero: Warriors of Rock
  // between two PCs), where one who joined without an invite stays until invited again.
  followed_join_ = net_.GetHubJoins();
  followed_party_.reset();
}

bool SessionService::MaybeInvite() {
  if (pending_invite_) {
    // Joining an inviter's party, not the hub's.
    return false;
  }
  const u64 hub = net_.GetHub();
  if (!net_.GetHubEndpoint().IsValid() || !hub) {
    return false;
  }
  // Once per join: the joiner is taken to one of the hub's parties, not to every party the hub
  // makes after it (the host leaving its party, or going online again, makes a new one; the friend
  // joins it when invited, as on the console).
  const u64 join = net_.GetHubJoins();
  if (join == followed_join_) {
    return false;
  }
  // In its own online lobby: a party it hosts.
  const bool in_lobby = std::ranges::any_of(sessions_, [](const auto& entry) {
    const LocalSession& s = entry.second;
    return s.host && (s.flags & kUsesPresence) && (s.flags & kUsesPeerNetwork);
  });
  if (!in_lobby) {
    return false;
  }
  const auto remote = remote_.find(hub);
  if (remote == remote_.end()) {
    return false;
  }
  for (const AdvertisedSession& party : remote->second) {
    if (!(party.flags & kUsesPresence) || (party.flags & kInvitesDisabled) ||
        invited_.contains(party.info.xnkid)) {
      continue;
    }
    // Not one this title already joined.
    const bool joined = std::ranges::any_of(
        sessions_, [&](const auto& entry) { return entry.second.info.xnkid == party.info.xnkid; });
    if (joined) {
      continue;
    }
    invited_.insert(party.info.xnkid);
    followed_join_ = join;
    followed_party_ = party.info.xnkid;
    AcceptedInvite invite;
    invite.user_index = 0;
    invite.invitee = LocalUserXuid(0);
    invite.inviter = hub;
    invite.info = party.info;
    accepted_invite_ = invite;
    REXXAM_INFO("online: invited to \"{}\"'s party (id {}), the title joins it",
                net_.GetPeerName(hub), KidText(party.info.xnkid));
    return true;
  }
  return false;
}

}  // namespace rex::xam::online
