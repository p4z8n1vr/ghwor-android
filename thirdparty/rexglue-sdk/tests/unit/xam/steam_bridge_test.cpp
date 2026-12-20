/**
 * @file        tests/unit/xam/steam_bridge_test.cpp
 * @brief       Online play through Steam: titles with their Steam helpers on threads, over a fake
 *              Steam (lobbies, friends, rich presence, messages), on this PC's loopback
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 *
 * Never Steam itself: the helpers run with FakeBackend, and every socket is bound to 127.0.0.1.
 */

#include "rex_test.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "helper.h"
#include "xam/online/session_service.h"
#include "xam/online/steam_bridge.h"
#include "xam/online/steam_link.h"
#include "xam/online/virtual_net.h"

using namespace rex::xam::online;
using steam_helper::Backend;

namespace {

constexpr u32 kTitle = 0x41560830;
constexpr u32 kLoopback = 0x7F000001;
constexpr u32 kParty = 0x23;  // GROUP_LOBBY + HOST

// Steam for the tests: users, friendships, lobbies, rich presence and messages, all in memory.
struct FakeSteam {
  struct User {
    std::string persona;
    std::set<u64> friends;
    bool running = false;
    /** Its game not shown to its friends (a profile whose game details are private). */
    bool game_hidden = false;
    std::map<std::string, std::string> presence;
    std::deque<std::function<void(const Backend::Events&)>> events;
    std::map<int, std::deque<std::pair<u64, std::vector<u8>>>> inbox;
    // Sessions: the users whose messages this one takes (accepted, or written to first).
    std::set<u64> sessions;
    std::map<u64, std::vector<std::pair<int, std::vector<u8>>>> held;
  };
  struct Lobby {
    u64 owner = 0;
    std::vector<u64> members;
    std::map<std::string, std::string> data;
  };

  std::mutex mutex;
  std::map<u64, User> users;
  std::map<u64, Lobby> lobbies;
  u64 next_lobby = 0x0186000000000001ull;

  void AddUser(u64 id, const std::string& persona) {
    std::lock_guard lock(mutex);
    users[id].persona = persona;
  }
  void Befriend(u64 a, u64 b) {
    std::lock_guard lock(mutex);
    users[a].friends.insert(b);
    users[b].friends.insert(a);
  }
  void Post(u64 user, std::function<void(const Backend::Events&)> event) {
    users[user].events.push_back(std::move(event));
  }
  u64 LobbyOf(u64 user) {
    for (auto& [id, lobby] : lobbies) {
      if (std::ranges::find(lobby.members, user) != lobby.members.end()) {
        return id;
      }
    }
    return 0;
  }
  void Leave(u64 lobby_id, u64 user) {
    auto it = lobbies.find(lobby_id);
    if (it == lobbies.end()) {
      return;
    }
    auto& members = it->second.members;
    std::erase(members, user);
    if (members.empty()) {
      lobbies.erase(it);
      return;
    }
    if (it->second.owner == user) {
      it->second.owner = members.front();
    }
    for (u64 member : members) {
      Post(member, [lobby_id](const Backend::Events& e) { e.lobby_changed(lobby_id); });
    }
  }
};

class FakeBackend : public Backend {
 public:
  FakeBackend(FakeSteam* steam, u64 id) : steam_(steam), id_(id) {}

  bool Init(std::string*) override {
    std::lock_guard lock(steam_->mutex);
    steam_->users[id_].running = true;
    return true;
  }
  void Shutdown() override {
    std::lock_guard lock(steam_->mutex);
    steam_->users[id_].running = false;
  }
  u64 SelfId() override { return id_; }
  std::string SelfName() override {
    std::lock_guard lock(steam_->mutex);
    return steam_->users[id_].persona;
  }
  void RunCallbacks(const Events& events) override {
    std::deque<std::function<void(const Events&)>> pending;
    {
      std::lock_guard lock(steam_->mutex);
      pending.swap(steam_->users[id_].events);
    }
    for (auto& event : pending) {
      event(events);
    }
  }
  void SetRichPresence(const char* key, const std::string& value) override {
    std::lock_guard lock(steam_->mutex);
    steam_->users[id_].presence[key] = value;
    for (u64 f : steam_->users[id_].friends) {
      steam_->Post(f, [](const Events& e) { e.friends_changed(); });
    }
  }
  void CreateLobby(int) override {
    std::lock_guard lock(steam_->mutex);
    u64 id = steam_->next_lobby++;
    steam_->lobbies[id] = {id_, {id_}, {}};
    steam_->Post(id_, [id](const Events& e) { e.lobby_entered(true, id); });
  }
  void JoinLobby(u64 lobby) override {
    std::lock_guard lock(steam_->mutex);
    auto it = steam_->lobbies.find(lobby);
    if (it == steam_->lobbies.end()) {
      steam_->Post(id_, [](const Events& e) { e.lobby_entered(false, 0); });
      return;
    }
    it->second.members.push_back(id_);
    for (u64 member : it->second.members) {
      if (member != id_) {
        steam_->Post(member, [lobby](const Events& e) { e.lobby_changed(lobby); });
      }
    }
    steam_->Post(id_, [lobby](const Events& e) { e.lobby_entered(true, lobby); });
  }
  void LeaveLobby(u64 lobby) override {
    std::lock_guard lock(steam_->mutex);
    steam_->Leave(lobby, id_);
  }
  u64 LobbyOwner(u64 lobby) override {
    std::lock_guard lock(steam_->mutex);
    auto it = steam_->lobbies.find(lobby);
    return it == steam_->lobbies.end() ? 0 : it->second.owner;
  }
  std::string LobbyData(u64 lobby, const char* key) override {
    std::lock_guard lock(steam_->mutex);
    auto it = steam_->lobbies.find(lobby);
    return it == steam_->lobbies.end() ? std::string() : it->second.data[key];
  }
  void SetLobbyData(u64 lobby, const char* key, const std::string& value) override {
    std::lock_guard lock(steam_->mutex);
    auto it = steam_->lobbies.find(lobby);
    if (it != steam_->lobbies.end() && it->second.owner == id_) {
      it->second.data[key] = value;
    }
  }
  bool IsLobbyMember(u64 lobby, u64 user) override {
    std::lock_guard lock(steam_->mutex);
    auto it = steam_->lobbies.find(lobby);
    return it != steam_->lobbies.end() &&
           std::ranges::find(it->second.members, user) != it->second.members.end();
  }
  bool IsFriend(u64 user) override {
    std::lock_guard lock(steam_->mutex);
    return steam_->users[id_].friends.count(user) != 0;
  }
  std::vector<FriendInfo> FriendsInApp() override {
    std::lock_guard lock(steam_->mutex);
    std::vector<FriendInfo> list;
    for (u64 f : steam_->users[id_].friends) {
      if (steam_->users[f].running && !steam_->users[f].game_hidden) {
        list.push_back({f, steam_->users[f].persona, steam_->LobbyOf(f)});
      }
    }
    return list;
  }
  std::string FriendPresence(u64 user, const char* key) override {
    std::lock_guard lock(steam_->mutex);
    return steam_->users[user].presence[key];
  }
  void RequestFriendPresence(u64) override {}
  bool Send(u64 to, int channel, const u8* data, size_t size, bool) override {
    std::lock_guard lock(steam_->mutex);
    auto& receiver = steam_->users[to];
    if (!receiver.running) {
      return false;
    }
    // Writing to a user opens this side's session with it.
    steam_->users[id_].sessions.insert(to);
    std::vector<u8> message(data, data + size);
    if (receiver.sessions.count(id_)) {
      receiver.inbox[channel].push_back({id_, std::move(message)});
    } else {
      bool first = receiver.held[id_].empty();
      receiver.held[id_].push_back({channel, std::move(message)});
      if (first) {
        u64 from = id_;
        steam_->Post(to, [from](const Events& e) { e.session_requested(from); });
      }
    }
    return true;
  }
  void Receive(int channel, const ReceiveFn& receive) override {
    std::deque<std::pair<u64, std::vector<u8>>> messages;
    {
      std::lock_guard lock(steam_->mutex);
      messages.swap(steam_->users[id_].inbox[channel]);
    }
    for (auto& [from, message] : messages) {
      receive(from, message.data(), message.size());
    }
  }
  void AcceptSession(u64 user) override {
    std::lock_guard lock(steam_->mutex);
    auto& self = steam_->users[id_];
    self.sessions.insert(user);
    for (auto& [channel, message] : self.held[user]) {
      self.inbox[channel].push_back({user, std::move(message)});
    }
    self.held.erase(user);
  }

 private:
  FakeSteam* steam_;
  u64 id_;
};

// A title: its network, sessions and Steam bridge, its helper on a thread.
struct Game {
  Game(FakeSteam* steam, u64 steam_id, u64 xuid, const std::string& name,
       SessionService::InvitePrompt prompt = {})
      : backend(steam, steam_id) {
    u16 port = 0;
    auto udp = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(udp);
    auto owned = std::make_unique<SteamBridge>(std::move(udp), port);
    bridge = owned.get();
    net = std::make_unique<VirtualNet>(xuid, kTitle, std::move(owned));
    net->SetSelfName(name);
    sessions = std::make_unique<SessionService>(*net, xuid, name, [this](u32) { ++invites; });
    if (prompt) {
      sessions->SetInvitePrompt(std::move(prompt));
    }
    bridge->Attach(net.get(), sessions.get());
    net->Start({});
    bridge->Start(kTitle, VirtualNet::kProtocolVersion, xuid, name,
                  [this](u16 game_port, u64 token) {
                    helper = std::thread([this, game_port, token] {
                      steam_helper::Options options;
                      options.game_port = game_port;
                      options.token = token;
                      steam_helper::Run(&backend, options, &stop_helper);
                    });
                    return true;
                  });
  }
  ~Game() {
    net->Stop();
    stop_helper = true;
    if (helper.joinable()) {
      helper.join();
    }
  }
  FakeBackend backend;
  SteamBridge* bridge = nullptr;
  /** The network outlives its sessions, which unhook from it; its thread stops first. */
  std::unique_ptr<VirtualNet> net;
  std::unique_ptr<SessionService> sessions;
  std::thread helper;
  std::atomic<bool> stop_helper = false;
  std::atomic<int> invites = 0;
};

template <typename Condition>
bool WaitFor(Condition condition, int timeout_ms = 5000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return condition();
}

bool Lists(SessionService& sessions, u64 xuid, const std::string& name) {
  return std::ranges::any_of(sessions.GetFriends(),
                             [&](const Friend& f) { return f.xuid == xuid && f.name == name; });
}

}  // namespace

REX_TEST_CASE("Steam: a friend invited from the friends list joins the host's party",
              "[xam][online]") {
  FakeSteam steam;
  constexpr u64 kSteamHost = 0x0110000100000501ull, kSteamFriend = 0x0110000100000502ull;
  constexpr u64 kXuidHost = 0x0009000000000501ull, kXuidFriend = 0x0009000000000502ull;
  steam.AddUser(kSteamHost, "host_persona");
  steam.AddUser(kSteamFriend, "friend_persona");
  steam.Befriend(kSteamHost, kSteamFriend);

  std::atomic<int> prompts = 0;
  std::atomic<bool> prompted_by_host = false;
  Game host(&steam, kSteamHost, kXuidHost, "Host");
  Game friend_(&steam, kSteamFriend, kXuidFriend, "Friend",
               [&](const std::string& name, std::function<void(bool)> answer) {
                 prompted_by_host = name == "Host";
                 ++prompts;
                 answer(true);
               });
  REQUIRE(WaitFor([&] { return host.bridge->IsReady() && friend_.bridge->IsReady(); }));
  CHECK(host.bridge->GetSelfSteamID() == kSteamHost);

  // Each in its own lobby, not connected: Steam lists the other by its profile name.
  REQUIRE(WaitFor([&] { return Lists(*host.sessions, kXuidFriend, "Friend"); }));
  REQUIRE(WaitFor([&] { return Lists(*friend_.sessions, kXuidHost, "Host"); }));
  CHECK(host.net->GetConnectedPeers().empty());

  // The host's party, the friend in its own online lobby.
  SessionInfo party, own;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party, &nonce);
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own, &nonce);

  // Invited through Steam; accepted, the friend joins the host's lobby, then its party.
  REQUIRE(host.sessions->SendInvite(kXuidFriend));
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  CHECK(prompts == 1);
  CHECK(prompted_by_host);
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->inviter == kXuidHost);
  CHECK(invite->info.xnkid == party.xnkid);
  CHECK(friend_.net->GetHub() == kXuidHost);
  CHECK(friend_.net->GetHubEndpoint() == Endpoint::Steam(kSteamHost));
  CHECK(host.net->KnowsPeer(kXuidFriend));
  // Connected now: listed once.
  CHECK(std::ranges::count(host.sessions->GetFriends(), kXuidFriend, &Friend::xuid) == 1);
  // No second invite to the same party.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(friend_.invites == 1);
}

REX_TEST_CASE("Steam: \"Join game\" from Steam takes a friend to the host's party",
              "[xam][online]") {
  FakeSteam steam;
  constexpr u64 kSteamHost = 0x0110000100000601ull, kSteamFriend = 0x0110000100000602ull;
  constexpr u64 kXuidHost = 0x0009000000000601ull, kXuidFriend = 0x0009000000000602ull;
  steam.AddUser(kSteamHost, "host_persona");
  steam.AddUser(kSteamFriend, "friend_persona");
  steam.Befriend(kSteamHost, kSteamFriend);

  Game host(&steam, kSteamHost, kXuidHost, "Host");
  Game friend_(&steam, kSteamFriend, kXuidFriend, "Friend");
  REQUIRE(WaitFor([&] { return host.bridge->IsReady() && friend_.bridge->IsReady(); }));
  u64 host_lobby = 0;
  REQUIRE(WaitFor([&] {
    for (const auto& f : friend_.bridge->GetFriends()) {
      if (f.xuid == kXuidHost && f.lobby) {
        host_lobby = f.lobby;
        return true;
      }
    }
    return false;
  }));

  SessionInfo party, own;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party, &nonce);
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own, &nonce);

  // The friend chooses "Join game" in Steam's friends list.
  {
    std::lock_guard lock(steam.mutex);
    steam.Post(kSteamFriend,
               [host_lobby](const Backend::Events& e) { e.join_requested(host_lobby); });
  }
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->info.xnkid == party.xnkid);
  CHECK(friend_.net->GetHub() == kXuidHost);
}

REX_TEST_CASE("Steam: a friend whose game Steam does not show is listed and invited all the same",
              "[xam][online]") {
  FakeSteam steam;
  constexpr u64 kSteamHost = 0x0110000100000701ull, kSteamFriend = 0x0110000100000702ull;
  constexpr u64 kXuidHost = 0x0009000000000701ull, kXuidFriend = 0x0009000000000702ull;
  steam.AddUser(kSteamHost, "host_persona");
  steam.AddUser(kSteamFriend, "friend_persona");
  steam.Befriend(kSteamHost, kSteamFriend);
  // The friend's game details are private: the host's Steam never shows it in a game.
  steam.users[kSteamFriend].game_hidden = true;

  std::atomic<int> prompts = 0;
  std::atomic<bool> prompted_by_host = false;
  Game host(&steam, kSteamHost, kXuidHost, "Host");
  Game friend_(&steam, kSteamFriend, kXuidFriend, "Friend",
               [&](const std::string& name, std::function<void(bool)> answer) {
                 prompted_by_host = name == "Host";
                 ++prompts;
                 answer(true);
               });
  REQUIRE(WaitFor([&] { return host.bridge->IsReady() && friend_.bridge->IsReady(); }));

  // The friend sees the host and tells it that it is here: both lists, though the host's Steam
  // shows no game.
  REQUIRE(WaitFor([&] { return Lists(*friend_.sessions, kXuidHost, "Host"); }));
  REQUIRE(WaitFor([&] { return Lists(*host.sessions, kXuidFriend, "Friend"); }, 10000));

  // The host invites the friend from its list; the friend joins its party.
  SessionInfo party, own;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party, &nonce);
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own, &nonce);
  REQUIRE(host.sessions->SendInvite(kXuidFriend));
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  CHECK(prompts == 1);
  CHECK(prompted_by_host);
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->info.xnkid == party.xnkid);
  CHECK(friend_.net->GetHub() == kXuidHost);
}
