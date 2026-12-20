/**
 * @file        xam/online/steam_bridge.h
 * @brief       Online play through Steam (kernel.online_steam): the title's side of its Steam
 *              helper (steam_link.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 */

#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/types.h>

#include "xam/online/virtual_net.h"

namespace rex::xam::online {

class SessionService;

/**
 * A transport for the virtual network: frames to a Steam endpoint (Endpoint::Steam, a Steam ID) go
 * to the helper, which sends them over Steam's relays; the others go out of the UDP socket it
 * wraps, the same socket that talks to the helper on this PC's loopback. So a title reaches its
 * friends through Steam and still takes direct players (kernel.online_host) at once.
 *
 * Every title keeps a friends-only Steam lobby; the lobby's owner is the hub its members join (the
 * virtual network's hub, as kernel.online_host's). Joining a friend's lobby (an invite accepted,
 * Steam's "Join game") makes its owner this title's hub; the sessions' own invite to the hub's
 * party follows. The friends list is the virtual network's peers and the Steam friends running
 * this title; an invite to a Steam friend not connected goes through the helpers, and accepted,
 * the friend's title joins the inviter's lobby and then the party.
 */
class SteamBridge final : public Transport {
 public:
  /** A Steam friend running this title. */
  struct Friend {
    u64 steam_id = 0;
    u64 xuid = 0;
    std::string name;    /**< The friend's profile name (its gamertag in the title). */
    std::string persona; /**< Its Steam name. */
    u64 lobby = 0;
  };

  /**
   * Starts the helper for the title's port and token.
   *
   * @return False when it could not start. The default runs rexsteam next to the executable;
   *         tests run helpers on threads.
   */
  using Launcher = std::function<bool(u16 port, u64 token)>;

  /**
   * @param inner The UDP transport.
   * @param port Its port, which the helper sends to on the loopback.
   */
  SteamBridge(std::unique_ptr<Transport> inner, u16 port);

  /** Says goodbye to the helper, which then ends. */
  ~SteamBridge() override;

  /**
   * Connects the bridge to the network (the lobby's owner as its hub) and the sessions (Steam
   * friends, invites). Before Start.
   */
  void Attach(VirtualNet* net, SessionService* sessions);

  /**
   * Starts the helper.
   *
   * @return False when it could not start.
   */
  bool Start(u32 title, u32 protocol, u64 xuid, const std::string& name, Launcher launcher = {});

  void SendTo(const Endpoint& to, const u8* data, size_t size) override;
  void Poll(u32 timeout_ms, const Receive& receive) override;

  /** Reports whether Steam is running for this title. */
  bool IsReady() const;

  u64 GetSelfSteamID() const;

  /** Returns the Steam friends running this title now. */
  std::vector<Friend> GetFriends() const;

  /**
   * Sends an invite (the session service's) to a Steam friend by its XUID.
   *
   * @return False when it is not one, or Steam is not running.
   */
  bool Invite(u64 xuid, const std::vector<u8>& invite);

  void JoinLobby(u64 lobby);

 private:
  void OnHelper(const u8* data, size_t size, const Endpoint& from, const Receive& receive);
  void SendHelper(const std::vector<u8>& message);
  void SendHello();

  std::unique_ptr<Transport> inner_;
  const u16 port_;
  u64 token_ = 0;
  VirtualNet* net_ = nullptr;
  SessionService* sessions_ = nullptr;

  mutable std::mutex mutex_;
  Endpoint helper_;
  bool started_ = false;
  bool ready_ = false;
  bool failed_ = false;
  u32 title_ = 0;
  u32 protocol_ = 0;
  u64 xuid_ = 0;
  std::string name_;
  u64 self_steam_id_ = 0;
  u64 hub_owner_ = 0; /**< The lobby's owner when it is another title's: this title's hub. */
  u64 lobby_ = 0;
  std::vector<Friend> friends_;
  i64 next_hello_ms_ = 0;
};

}  // namespace rex::xam::online
