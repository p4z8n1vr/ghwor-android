/**
 * @file        xam/online/session_service.h
 * @brief       Online play: Xbox Live's sessions between friends, without Xbox Live
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 91).
 */

#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <rex/types.h>

#include "xam/online/title_data.h"
#include "xam/online/xnet_types.h"

namespace rex::xam::online {

class VirtualNet;

/** XSESSION_INFO without the guest's layout. */
struct SessionInfo {
  std::array<u8, kXnKidSize> xnkid{};
  std::array<u8, kXnKeySize> xnkey{};
  XNADDR host{};
};

/**
 * A user property (XUSER_PROPERTY): its id gives its type (the high nibble); the value's bytes
 * big endian as the guest wrote them (numbers), UTF-16 big endian with the terminator (strings).
 */
struct SessionProperty {
  u32 id = 0;
  std::vector<u8> value;
};

/** A session a peer hosts, as it advertises it. */
struct AdvertisedSession {
  SessionInfo info;
  u32 flags = 0;
  u32 max_public = 0;
  u32 max_private = 0;
  u32 filled_public = 0;
  u32 filled_private = 0;
  bool started = false;
  u64 owner = 0; /**< The peer that hosts it. */
  std::vector<std::pair<u32, u32>> contexts;
  std::vector<SessionProperty> properties;
};

/** A session member (XSESSION_MEMBER). */
struct SessionMember {
  u64 xuid = 0;
  u32 user_index = 0xFE; /**< A local user's index, or XUSER_INDEX_NONE for a remote one. */
  bool is_private = false;
};

/** One of this title's sessions (XSessionGetDetails). */
struct LocalSession {
  u32 obj = 0;
  u32 flags = 0;
  u32 user_index = 0;
  u32 max_public = 0;
  u32 max_private = 0;
  u64 nonce = 0;
  SessionInfo info;
  bool host = false;
  bool started = false;
  std::vector<SessionMember> members;
};

/** A friend for the title's friends list (XONLINE_FRIEND): a peer connected now. */
struct Friend {
  u64 xuid = 0;
  std::string name;
  /** The party it hosts, if any: the friend's joinable session. */
  bool has_party = false;
  SessionInfo party;
};

/** An accepted invite (XINVITE_INFO). */
struct AcceptedInvite {
  u32 user_index = 0;
  u64 invitee = 0;
  u64 inviter = 0;
  SessionInfo info;
};

/**
 * The XSession calls of each title are kept here (create, join, leave, modify, start, end,
 * delete). A title's hosted sessions (those of its peer network, not a single player's) are
 * advertised to the peers it is connected to (virtual_net.h, control channel 1), with their info
 * (key ID, key, host's XNADDR), slots, and the host user's contexts and properties. A search
 * answers from the sessions the connected peers advertise (a friend's title hosting); a search by
 * ID finds one of them.
 *
 * Invites: a title that joined a host by its address (kernel.online_host) is invited once to each
 * party the host opens (a session with presence and invites), when it is itself in its online
 * lobby (a party of its own): the title's own invite path then leaves its lobby and joins the
 * host's, as when a player accepts a friend's invite on the console. An invite a player sends
 * from the title's friends list (XInviteSend) reaches the friend's title, which asks its player
 * (SetInvitePrompt) and joins the inviter's party if accepted.
 *
 * The friends list (XFriendsCreateEnumerator): the peers connected now, by their names, and the
 * friends known elsewhere (Steam: steam_bridge.h), invited through it when not connected; such an
 * invite accepted connects this title to the inviter's group first, then the title is told once
 * the party is known. Ranked matches are not offered between friends: there is no arbitration
 * service.
 */
class SessionService {
 public:
  /** XSESSION_CREATE flags. */
  static constexpr u32 kHost = 0x1;
  static constexpr u32 kUsesPresence = 0x2;
  static constexpr u32 kUsesStats = 0x4;
  static constexpr u32 kUsesMatchmaking = 0x8;
  static constexpr u32 kUsesArbitration = 0x10;
  static constexpr u32 kUsesPeerNetwork = 0x20;
  static constexpr u32 kInvitesDisabled = 0x100;
  static constexpr u32 kJoinViaPresenceDisabled = 0x200;
  static constexpr u32 kJoinInProgressDisabled = 0x400;
  /** X_CONTEXT_GAME_TYPE, X_CONTEXT_GAME_MODE; the host's name (X_PROPERTY_GAMER_HOSTNAME). */
  static constexpr u32 kContextGameType = 0x800A;
  static constexpr u32 kContextGameMode = 0x800B;
  static constexpr u32 kPropertyHostName = 0x40008109;

  /**
   * @param net The network, which outlives the service and is stopped before it is destroyed.
   * @param self_xuid This title's user's online XUID.
   * @param self_name The user's name, the host's name of its sessions.
   * @param invite Raises the console's "invite accepted" notification for a user. Called on the
   *        network thread or the title's thread that made the call, with no lock held.
   */
  SessionService(VirtualNet& net, u64 self_xuid, std::string self_name,
                 std::function<void(u32 user_index)> invite);

  /**
   * Unhooks the service from the network (stopped first: a handler may be running). An invite
   * answered after it is gone does nothing.
   */
  ~SessionService();

  SessionService(const SessionService&) = delete;
  SessionService& operator=(const SessionService&) = delete;

  /**
   * A user's contexts and properties (XUserSetContext, XUserSetProperty): a session advertises its
   * host user's.
   */
  void SetContext(u32 user_index, u32 id, u32 value);
  void SetProperty(u32 user_index, u32 id, const std::vector<u8>& value);

  /**
   * XSessionCreate: a host session gets a new info (written to *info) and nonce; a joining one
   * (no kHost) takes the info given (the session found).
   */
  void Create(u32 obj, u32 flags, u32 user_index, u32 max_public, u32 max_private,
              SessionInfo* info, u64* nonce);
  void Delete(u32 obj);
  void JoinLocal(u32 obj, const std::vector<u32>& user_indices,
                 const std::vector<bool>& is_private);
  void JoinRemote(u32 obj, const std::vector<u64>& xuids, const std::vector<bool>& is_private);
  void LeaveLocal(u32 obj, const std::vector<u32>& user_indices);
  void LeaveRemote(u32 obj, const std::vector<u64>& xuids);
  void Modify(u32 obj, u32 flags, u32 max_public, u32 max_private);
  void Start(u32 obj);
  void End(u32 obj);
  std::optional<LocalSession> GetDetails(u32 obj) const;

  /**
   * XSessionSearchEx: the open sessions the connected peers host, matching the query's game type
   * and game mode contexts where both have them; at most max_results.
   */
  std::vector<AdvertisedSession> Search(const std::vector<std::pair<u32, u32>>& contexts,
                                        u32 max_results) const;

  /** XSessionSearchByID. */
  std::optional<AdvertisedSession> FindById(const std::array<u8, kXnKidSize>& xnkid) const;

  /** XInviteGetAcceptedInfo: the invite last accepted. */
  std::optional<AcceptedInvite> GetAcceptedInvite() const;

  /** XFriendsCreateEnumerator: the peers connected now. */
  std::vector<Friend> GetFriends() const;

  /**
   * XInviteSend: invites a connected peer to the party this title is in (hosted or joined).
   *
   * @param invitee The peer's online XUID.
   * @return False when the peer is not connected or there is no party.
   */
  bool SendInvite(u64 invitee);

  /**
   * Asks the player about an invite received from a friend's title: called on the network thread
   * with the inviter's name and the function to call with the answer (any thread, once).
   */
  using InvitePrompt =
      std::function<void(const std::string& inviter, std::function<void(bool accept)> answer)>;

  /** Sets who asks the player (the UI's invite prompt). None: invites are ignored. */
  void SetInvitePrompt(InvitePrompt prompt);

  /**
   * Friends known outside the virtual network (Steam): listed with the connected peers, and
   * invited through it when not connected (invite gets the invite to carry; false: not one).
   */
  struct ExternalFriends {
    std::function<std::vector<Friend>()> list;
    std::function<bool(u64 xuid, const std::vector<u8>& invite)> invite;
  };
  void SetExternalFriends(ExternalFriends friends);

  /**
   * An invite carried outside the virtual network (what ExternalFriends::invite got): asked
   * about; accepted, join connects this title to the inviter's group, and the title is told once
   * the party is known (a peer advertises it), within kPendingInviteTimeout.
   */
  void OnExternalInvite(const u8* data, size_t size, std::function<void()> join);
  static constexpr auto kPendingInviteTimeout = std::chrono::seconds(30);

  /**
   * Sets when the title may be told of an accepted invite (XN_LIVE_INVITE_ACCEPTED). A title acts
   * on it at once, and one told while it loads (Guitar Hero: Metallica, leaving a song) may join
   * the party while its lobby menu is being built, and crash. The title is told once the gate has
   * been open for kInviteGateSettle. Asked on the title's threads and the network's, with no lock
   * of the service held.
   *
   * @param gate The test, or an empty function for at once.
   */
  void SetInviteGate(std::function<bool()> gate);
  static constexpr auto kInviteGateSettle = std::chrono::seconds(1);

  /**
   * Sets what is called, on the network thread with no lock held, when the friends list
   * (GetFriends) changes: a friend connects or goes, hosts or leaves a party, or Steam lists
   * another. A console tells the title with XN_FRIENDS_PRESENCE_CHANGED, and a title that keeps
   * its list (Guitar Hero: Warriors of Rock reads it once and again on that notification) needs
   * it. Looked at every kFriendsCheckInterval.
   */
  void SetFriendsChanged(std::function<void()> changed);
  static constexpr auto kFriendsCheckInterval = std::chrono::milliseconds(500);

  /** Sets the host app's block of data for the peers (title_data.h), null for none. */
  void SetTitleData(TitleData::Block block) { title_data_.Set(std::move(block)); }

  /** A connected peer, or a member of one of this title's sessions that is not this one. */
  struct TitlePeer {
    u64 xuid = 0;
    bool connected = false;
    bool in_session = false; /**< In a session this title is in: playing with it. */
    TitleData::Block data;   /**< Its block, null while it has not come. */
  };
  std::vector<TitlePeer> GetTitlePeers() const;

  /** Decodes an advertisement (tests). */
  static std::vector<AdvertisedSession> DecodeSessions(const u8* data, size_t size, u64 owner);

 private:
  struct UserValues {
    std::map<u32, u32> contexts;
    std::map<u32, std::vector<u8>> properties;
  };

  /** Sends this title's hosted sessions to a peer, 0 for every connected peer. */
  void Advertise(u64 to);
  std::vector<u8> EncodeSessions() const;
  void OnControl(u64 peer, const u8* data, size_t size);
  void OnPeer(u64 peer, bool connected);
  void OnInvite(u64 peer, const u8* data, size_t size);
  /** Reads an invite message (kMessageInvite): the party and the inviter's name. */
  static bool ParseInvite(const u8* data, size_t size, SessionInfo* party, std::string* name);
  /**
   * Asks the player about an invite; accepted, accepted runs with the service while it lives
   * (an answer that comes after it reaches nothing).
   */
  void AskAboutInvite(const std::string& inviter, const AcceptedInvite& invite,
                      std::function<void(SessionService&, const AcceptedInvite&)> accepted);
  /** Accepts an invite the player answered. */
  void AcceptInvite(const AcceptedInvite& invite);
  /** Accepts an invite carried outside the virtual network; join connects to its group. */
  void AcceptExternalInvite(const AcceptedInvite& invite, const std::function<void()>& join);
  /** Reports whether a connected peer advertises the session. Under mutex_. */
  bool KnowsSession(const std::array<u8, kXnKidSize>& xnkid) const;
  /**
   * The pending invite's party advertised: it becomes the accepted invite. Under mutex_.
   *
   * @return True when the title is to be told.
   */
  bool MaybeAcceptPending();
  /**
   * Tells the title of the accepted invite for the user, now or once the gate allows. Outside
   * mutex_.
   */
  void Deliver(u32 user_index);
  /** Tells the title of an invite waiting for the gate, if the gate allows. Outside mutex_. */
  void TryDeliver();
  /**
   * On the network thread: drops a pending invite whose party never came, tells a change of the
   * friends list, tries the gate.
   */
  void Tick();
  /** Returns the friends list as bytes, to tell a change. */
  std::vector<u8> FriendsSignature() const;
  /**
   * A joiner in its own lobby is invited to the hub's open party. Under mutex_.
   *
   * @return True when invite_ is to be called once the lock is released.
   */
  bool MaybeInvite();
  u64 LocalUserXuid(u32 user_index) const;
  static bool IsAdvertised(const LocalSession& session);

  VirtualNet& net_;
  const u64 self_xuid_;
  const std::string self_name_;
  std::function<void(u32)> invite_;

  TitleData title_data_;

  mutable std::mutex mutex_;
  std::map<u32, UserValues> users_;
  std::map<u32, LocalSession> sessions_;
  /** By the peer that hosts them. */
  std::map<u64, std::vector<AdvertisedSession>> remote_;
  std::set<std::array<u8, kXnKidSize>> invited_;
  std::optional<AcceptedInvite> accepted_invite_;
  /**
   * An invite accepted whose party is not known yet (an external invite: this title is joining
   * the inviter's group).
   */
  std::optional<AcceptedInvite> pending_invite_;
  std::chrono::steady_clock::time_point pending_since_{};
  /**
   * MaybeInvite takes a joiner to its hub's party once per join (VirtualNet::GetHubJoins): the
   * join it served, and the party until the title is told (an invite dropped as its party went
   * lets the hub's next party stand in).
   */
  u64 followed_join_ = 0;
  std::optional<std::array<u8, kXnKidSize>> followed_party_;
  /** An accepted invite serves the current join too. Under mutex_. */
  void InviteServedJoin();
  ExternalFriends external_;
  InvitePrompt invite_prompt_;
  std::function<bool()> invite_gate_;
  /** An accepted invite the title is still to be told of, for deliver_user_. */
  bool deliver_ = false;
  u32 deliver_user_ = 0;
  std::chrono::steady_clock::time_point gate_open_since_{};
  std::function<void()> friends_changed_;
  std::vector<u8> friends_signature_;
  std::chrono::steady_clock::time_point friends_checked_{};

  /** What an answer reaches: the service while it lives, nothing after. */
  struct AnswerTarget {
    std::mutex mutex;
    SessionService* service = nullptr;
  };
  std::shared_ptr<AnswerTarget> answer_target_;
};

}  // namespace rex::xam::online
