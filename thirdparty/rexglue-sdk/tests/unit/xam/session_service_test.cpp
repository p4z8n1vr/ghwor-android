/**
 * @file        tests/unit/xam/session_service_test.cpp
 * @brief       Online play's sessions: a host and a friend that joined it, two networks over UDP
 *              on the loopback; the XGI and XLiveBase messages on them
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 91).
 */

#include "rex_test.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/module.h>
#include <rex/utility.h>
#include <rex/xam/online.h>
#include <rex/xam/user_profile.h>

#include "kernel/kernel_fixture.h"
#include "xam/online/session_service.h"
#include "xam/online/virtual_net.h"
#include "xam/xam_state.h"

using rex::test::Caller;
using rex::test::KernelFixture;
using namespace rex::xam::online;

namespace {

constexpr u32 kTitle = 0x41560830;
constexpr u32 kLoopback = 0x7F000001;
constexpr u32 kParty = 0x23;  // GROUP_LOBBY + HOST
constexpr u32 kGame = 0x42D;  // GROUP_GAME + HOST + JOIN_IN_PROGRESS_DISABLED
constexpr u32 kJoinedParty = 0x22;

struct Player {
  Player(u64 id, const std::string& name) {
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    endpoint = Endpoint::Udp(kLoopback, port);
    net = std::make_unique<VirtualNet>(id, kTitle, std::move(transport));
    net->SetSelfName(name);
    sessions = std::make_unique<SessionService>(*net, id, name, [this](u32) { ++invites; });
  }
  ~Player() { net->Stop(); }
  Endpoint endpoint;
  std::unique_ptr<VirtualNet> net;
  std::unique_ptr<SessionService> sessions;
  std::atomic<int> invites = 0;
};

template <typename Condition>
bool WaitFor(Condition condition, int timeout_ms = 3000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return condition();
}

}  // namespace

REX_TEST_CASE("Online play: a friend finds the host's match, by its mode", "[xam][online]") {
  Player host(0x0009000000000101ull, "Host");
  Player friend_(0x0009000000000102ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));

  // The host's user: standard (not ranked) competitive.
  host.sessions->SetContext(0, SessionService::kContextGameType, 1);
  host.sessions->SetContext(0, SessionService::kContextGameMode, 8);
  host.sessions->SetContext(0, 3, 1);
  host.sessions->SetProperty(0, 0x1000000C, {0, 0, 0, 2});
  SessionInfo party_info, game_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  host.sessions->JoinLocal(0x1000, {0}, {false});
  host.sessions->Create(0x2000, kGame, 0, 2, 0, &game_info, &nonce);
  host.sessions->JoinLocal(0x2000, {0}, {false});
  CHECK(party_info.xnkid != game_info.xnkid);
  CHECK((party_info.xnkid[0] & 0xF0) == 0x80);
  XNADDR host_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  CHECK(std::memcmp(&game_info.host, &host_addr, sizeof(XNADDR)) == 0);

  const std::vector<std::pair<u32, u32>> query = {
      {SessionService::kContextGameType, 1}, {SessionService::kContextGameMode, 8}, {3, 2}};
  // Advertised at its creation, then again with the host's user in it.
  REQUIRE(WaitFor([&] {
    const auto results = friend_.sessions->Search(query, 30);
    return results.size() == 1 && results[0].filled_public == 1;
  }));
  const auto found = friend_.sessions->Search(query, 30);
  // Only the match (matchmaking), not the party; one of its two slots filled.
  CHECK(found[0].info.xnkid == game_info.xnkid);
  CHECK(found[0].max_public == 2);
  CHECK(found[0].filled_public == 1);
  CHECK(found[0].owner == host.net->GetSelf());
  bool has_name = false;
  for (const auto& property : found[0].properties) {
    if (property.id == SessionService::kPropertyHostName) {
      // "Host" in UTF-16 big endian, with its terminator.
      CHECK(property.value.size() == 10);
      CHECK(property.value[1] == 'H');
      has_name = true;
    }
  }
  CHECK(has_name);
  // Another mode (coop) or ranked: nothing.
  CHECK(friend_.sessions->Search({{SessionService::kContextGameMode, 7}}, 30).empty());
  CHECK(friend_.sessions->Search({{SessionService::kContextGameType, 0}}, 30).empty());

  // The party by its ID (an invite's search).
  const auto party = friend_.sessions->FindById(party_info.xnkid);
  REQUIRE(party);
  CHECK(party->flags == kParty);

  // The match full: no longer found.
  host.sessions->JoinRemote(0x2000, {friend_.net->GetSelf()}, {false});
  REQUIRE(WaitFor([&] { return friend_.sessions->Search(query, 30).empty(); }));
  const auto details = host.sessions->GetDetails(0x2000);
  REQUIRE(details);
  CHECK(details->members.size() == 2);
  host.sessions->LeaveRemote(0x2000, {friend_.net->GetSelf()});
  REQUIRE(WaitFor([&] { return friend_.sessions->Search(query, 30).size() == 1; }));
  // Deleted: gone.
  host.sessions->Delete(0x2000);
  REQUIRE(WaitFor([&] { return friend_.sessions->Search(query, 30).empty(); }));
}

REX_TEST_CASE("Online play: a friend in its own lobby is invited once to the host's party",
              "[xam][online]") {
  Player host(0x0009000000000201ull, "Host");
  Player friend_(0x0009000000000202ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));

  SessionInfo party_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  // Not in its lobby yet: no invite.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(friend_.invites == 0);

  // Its own party (the online lobby): invited to the host's.
  SessionInfo own_info;
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->inviter == host.net->GetSelf());
  CHECK(invite->invitee == friend_.net->GetSelf());
  CHECK(invite->info.xnkid == party_info.xnkid);

  // The title leaves its party and joins the host's: no second invite.
  friend_.sessions->Delete(0x3000);
  SessionInfo joined = invite->info;
  friend_.sessions->Create(0x3001, kJoinedParty, 0, 8, 0, &joined, &nonce);
  CHECK(joined.xnkid == party_info.xnkid);
  host.sessions->Modify(0x1000, kParty, 8, 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(friend_.invites == 1);

  // The host's party closed to invites (matchmaking): not offered.
  Player other(0x0009000000000203ull, "Other");
  other.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return other.net->GetHub() == host.net->GetSelf(); }));
  host.sessions->Modify(0x1000, kParty | SessionService::kInvitesDisabled, 8, 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  SessionInfo other_own;
  other.sessions->Create(0x4000, kParty, 0, 8, 0, &other_own, &nonce);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(other.invites == 0);
}

REX_TEST_CASE("Online play: the XGI session messages fill the title's structures",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    auto& xam = rex::xam::CurrentXAM();
    xam.GetUserProfile().SignInOnline({}, "0009000000ABCDEF");
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    auto net = std::make_unique<VirtualNet>(0x0009000000ABCDEFull, kTitle, std::move(transport));
    XNADDR own{};
    net->GetTitleXnAddr(&own);
    xam.SetOnlineNet(std::move(net));
    REQUIRE(xam.GetOnlineSessions() != nullptr);

    // XSessionCreate of a hosted party: a new XSESSION_INFO and nonce.
    const u32 obj = c.Alloc(16);
    const u32 info = c.Alloc(60);
    const u32 nonce = c.Alloc(8);
    const u32 create = c.Alloc(28);
    const u32 fields[] = {obj, kParty, 8, 2, 0, info, nonce};
    for (u32 i = 0; i < 7; ++i) {
      c.Store32(create + 4 * i, fields[i]);
    }
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B0010, create, 28}) == 0);
    CHECK((c.Load8(info) & 0xF0) == 0x80);
    // The host's XNADDR, the title's own (its fields big endian, as the guest's).
    for (u32 i = 0; i < sizeof(XNADDR); ++i) {
      INFO(i);
      CHECK(c.Load8(info + 8 + i) == reinterpret_cast<const u8*>(&own)[i]);
    }
    const u64 nonce_value = (static_cast<u64>(c.Load32(nonce)) << 32) | c.Load32(nonce + 4);
    CHECK(nonce_value != 0);

    // The local user joins; XSessionGetDetails reports the session and its member.
    const u32 indices = c.Alloc(4);
    const u32 join = c.Alloc(20);
    c.Store32(join, obj);
    c.Store32(join + 4, 1);
    c.Store32(join + 12, indices);
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B0012, join, 20}) == 0);
    const u32 details = c.Alloc(128 + 16);
    const u32 get = c.Alloc(24);
    c.Store32(get, obj);
    c.Store32(get + 4, 128 + 16);
    c.Store32(get + 8, details);
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B001D, get, 24}) == 0);
    CHECK(c.Load32(details + 0) == 0);  // The host user.
    CHECK(c.Load32(details + 12) == kParty);
    CHECK(c.Load32(details + 16) == 8);
    CHECK(c.Load32(details + 20) == 2);
    CHECK(c.Load32(details + 24) == 7);  // Open public slots.
    CHECK(c.Load32(details + 32) == 1);  // Members.
    CHECK(c.Load32(details + 36) == 1);  // Returned.
    CHECK(c.Load32(details + 40) == 0);  // In the lobby.
    CHECK(((static_cast<u64>(c.Load32(details + 48)) << 32) | c.Load32(details + 52)) ==
          nonce_value);
    CHECK(c.Load32(details + 124) == details + 128);
    CHECK(c.Load32(details + 128) == 0x00090000);
    CHECK(c.Load32(details + 132) == 0x00ABCDEF);

    // XSessionStart: in game.
    const u32 start = c.Alloc(16);
    c.Store32(start, obj);
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B0014, start, 16}) == 0);
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B001D, get, 24}) == 0);
    CHECK(c.Load32(details + 40) == 2);

    // A search with no friend hosting: nothing found.
    const u32 results = c.Alloc(256);
    c.Store32(results, 0xFFFFFFFF);
    const u32 search = c.Alloc(36);
    c.Store32(search + 8, 10);
    c.Store32(search + 24, 256);
    c.Store32(search + 28, results);
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B001C, search, 36}) == 0);
    CHECK(c.Load32(results) == 0);

    // XUserMuteListQuery: nobody is muted.
    const u32 mute = c.Alloc(20);
    c.Store32(mute + 16, 1);
    CHECK(c.XAM("XMsgInProcessCall", {0xFC, 0x0005800E, mute, 20}) == 0);
    CHECK(c.Load32(mute + 16) == 0);

    // No invite accepted: XInviteGetAcceptedInfo fails.
    const u32 args = c.Alloc(32);
    CHECK(c.XAM("XMsgInProcessCall", {0xFC, 0x00058023, 0, args}) != 0);
  });
}

REX_TEST_CASE("Online play: the friends list, and an invite sent from it", "[xam][online]") {
  Player host(0x0009000000000301ull, "Host");
  Player friend_(0x0009000000000302ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));

  // The friend's prompt: answered at once, yes the first time, no after.
  std::atomic<int> prompts = 0;
  std::string inviter;
  friend_.sessions->SetInvitePrompt([&](const std::string& name, std::function<void(bool)> answer) {
    inviter = name;
    answer(prompts++ == 0);
  });

  // No party yet: nothing to invite to. Not connected: not sent.
  CHECK_FALSE(host.sessions->SendInvite(friend_.net->GetSelf()));
  CHECK_FALSE(host.sessions->SendInvite(0x0009000000000399ull));

  SessionInfo party_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  // The host in the friend's list, with its party.
  REQUIRE(WaitFor([&] {
    const auto friends = friend_.sessions->GetFriends();
    return friends.size() == 1 && friends[0].has_party;
  }));
  const auto friends = friend_.sessions->GetFriends();
  CHECK(friends[0].xuid == host.net->GetSelf());
  CHECK(friends[0].name == "Host");
  CHECK(friends[0].party.xnkid == party_info.xnkid);
  // The friend has no party: listed without one.
  const auto host_friends = host.sessions->GetFriends();
  REQUIRE(host_friends.size() == 1);
  CHECK(host_friends[0].xuid == friend_.net->GetSelf());
  CHECK(host_friends[0].name == "Friend");
  CHECK_FALSE(host_friends[0].has_party);

  // Accepted: the title's invite notification, the host's party as the accepted invite.
  REQUIRE(host.sessions->SendInvite(friend_.net->GetSelf()));
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  CHECK(inviter == "Host");
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->inviter == host.net->GetSelf());
  CHECK(invite->info.xnkid == party_info.xnkid);
  XNADDR host_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  CHECK(std::memcmp(&invite->info.host, &host_addr, sizeof(XNADDR)) == 0);

  // Ignored: nothing for the title.
  REQUIRE(host.sessions->SendInvite(friend_.net->GetSelf()));
  REQUIRE(WaitFor([&] { return prompts == 2; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(friend_.invites == 1);
}

REX_TEST_CASE("Online play: an invite answered after its service is gone reaches nothing",
              "[xam][online]") {
  Player host(0x0009000000000311ull, "Host");
  std::function<void(bool)> late_answer;
  std::atomic<bool> asked = false;
  {
    Player friend_(0x0009000000000312ull, "Friend");
    host.net->Start({});
    friend_.net->Start(host.endpoint);
    REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
    friend_.sessions->SetInvitePrompt([&](const std::string&, std::function<void(bool)> answer) {
      late_answer = std::move(answer);
      asked = true;
    });
    SessionInfo party_info;
    u64 nonce = 0;
    host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
    REQUIRE(WaitFor([&] { return host.sessions->GetFriends().size() == 1; }));
    REQUIRE(host.sessions->SendInvite(friend_.net->GetSelf()));
    REQUIRE(WaitFor([&] { return asked.load(); }));
    friend_.net->Stop();
  }
  // The player answers once the title ended: nothing happens.
  late_answer(true);
}

REX_TEST_CASE("Online play: a ranked session is made a player match", "[xam][online]") {
  Player host(0x0009000000000401ull, "Host");
  host.net->Start({});
  SessionInfo info;
  u64 nonce = 0;
  host.sessions->Create(0x2000, kGame | SessionService::kUsesArbitration, 0, 2, 0, &info, &nonce);
  const auto details = host.sessions->GetDetails(0x2000);
  REQUIRE(details);
  CHECK(details->flags == kGame);
}

REX_TEST_CASE("Online play: XFriendsCreateEnumerator lists a friend and XInviteSend reaches it",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    auto& xam = rex::xam::CurrentXAM();
    xam.GetUserProfile().SetName("Host");
    xam.GetUserProfile().SignInOnline({}, "0009000000ABCDEF");
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    xam.SetOnlineNet(
        std::make_unique<VirtualNet>(0x0009000000ABCDEFull, kTitle, std::move(transport)));
    Player friend_(0x0009000000000502ull, "Friend");
    friend_.net->Start(Endpoint::Udp(kLoopback, port));
    REQUIRE(WaitFor([&] { return friend_.net->GetHub() == 0x0009000000ABCDEFull; }));
    std::atomic<int> prompts = 0;
    friend_.sessions->SetInvitePrompt([&](const std::string&, std::function<void(bool)> answer) {
      ++prompts;
      answer(true);
    });

    // The friends list: the friend, online and playing this title.
    const u32 args = c.Alloc(5 * 16);
    const u32 buffer_size = c.Alloc(4);
    const u32 handle = c.Alloc(4);
    const u32 values[] = {0, 0, 4, buffer_size, handle};
    for (u32 i = 0; i < 5; ++i) {
      c.Store32(args + 16 * i + 12, values[i]);
    }
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFC, 0x00058020, 0, args}) == 0);
    CHECK(c.Load32(buffer_size) == 4 * 196);
    const u32 items = c.Alloc(4 * 196);
    const u32 returned = c.Alloc(4);
    REQUIRE(c.XAM("XamEnumerate", {c.Load32(handle), 0, items, 4 * 196, returned, 0}) == 0);
    REQUIRE(c.Load32(returned) == 1);
    CHECK(c.Load32(items) == 0x00090000);
    CHECK(c.Load32(items + 4) == 0x00000502);
    CHECK(c.Load8(items + 8) == 'F');
    CHECK((c.Load32(items + 24) & 0x3) == 0x3);
    CHECK(c.Kernel("NtClose", {c.Load32(handle)}) == 0);

    // A party, then XInviteSend (the XLive request of method 1411) to the friend: it accepts.
    const u32 obj = c.Alloc(16);
    const u32 info = c.Alloc(60);
    const u32 create = c.Alloc(28);
    const u32 fields[] = {obj, kParty, 8, 0, 0, info, c.Alloc(8)};
    for (u32 i = 0; i < 7; ++i) {
      c.Store32(create + 4 * i, fields[i]);
    }
    REQUIRE(c.XAM("XMsgInProcessCall", {0xFB, 0x000B0010, create, 28}) == 0);
    const u32 body = c.Alloc(16);
    c.Store32(body + 4, 1);
    c.Store32(body + 8, 0x00090000);
    c.Store32(body + 12, 0x00000502);
    const u32 request = c.Alloc(32);
    c.Store32(request, 0x583);
    c.Store32(request + 24, body);
    c.Store32(request + 28, 16);
    const u32 message = c.Alloc(4);
    c.Store32(message, request);
    CHECK(c.XAM("XMsgInProcessCall", {0xFC, 0x00050002, message, 0}) == 0);
    REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
    CHECK(prompts == 1);
    const auto invite = friend_.sessions->GetAcceptedInvite();
    REQUIRE(invite);
    CHECK(invite->inviter == 0x0009000000ABCDEFull);
    for (u32 i = 0; i < kXnKidSize; ++i) {
      CHECK(invite->info.xnkid[i] == c.Load8(info + i));
    }
  });
}

REX_TEST_CASE("Online play: an invite is told to the title once its gate has been open a second",
              "[xam][online]") {
  Player host(0x0009000000000701ull, "Host");
  Player friend_(0x0009000000000702ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
  std::atomic<bool> open = false;
  friend_.sessions->SetInviteGate([&] { return open.load(); });

  SessionInfo party_info, own_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own_info, &nonce);
  // Accepted (the hub's party), not told while the title loads.
  REQUIRE(WaitFor([&] { return friend_.sessions->GetAcceptedInvite().has_value(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(friend_.invites == 0);
  const auto opened = std::chrono::steady_clock::now();
  open = true;
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  CHECK(std::chrono::steady_clock::now() - opened >= SessionService::kInviteGateSettle);
}

REX_TEST_CASE("Online play: the app's invite gate (IXAMOnline) holds the title's notification",
              "[xam][online]") {
  KernelFixture fixture;
  rex::xam::IXAMOnline* online = REX_INTERFACE(rex::xam::IXAMOnline);
  REQUIRE(online != nullptr);
  std::atomic<bool> open = false;
  // Set before the title's network is made, as an app sets it at its start; the module may
  // outlive the test.
  online->SetInviteGate([&open] { return open.load(); });
  const rex::ScopeGuard reset([online] { online->SetInviteGate({}); });
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& xam = rex::xam::CurrentXAM();
    xam.GetUserProfile().SetName("Friend");
    xam.GetUserProfile().SignInOnline({}, "0009000000ABCDEF");
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    xam.SetOnlineNet(
        std::make_unique<VirtualNet>(0x0009000000ABCDEFull, kTitle, std::move(transport)));
    // The player accepts (no UI here to ask).
    xam.GetOnlineSessions()->SetInvitePrompt(
        [](const std::string&, std::function<void(bool)> answer) { answer(true); });
    const u32 listener = c.XAM("XamNotifyCreateListener", {~0ull, 0});
    REQUIRE(listener != 0);
    const u32 id_ptr = c.Alloc(4);
    const u32 param_ptr = c.Alloc(4);
    constexpr u32 kInviteAccepted = 0x02000002;

    // A friend joins this title, opens its party and invites the title.
    Player host(0x0009000000000801ull, "Host");
    host.net->Start(Endpoint::Udp(kLoopback, port));
    REQUIRE(WaitFor([&] { return host.net->GetHub() == 0x0009000000ABCDEFull; }));
    SessionInfo party_info;
    u64 nonce = 0;
    host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
    REQUIRE(host.sessions->SendInvite(0x0009000000ABCDEFull));
    REQUIRE(WaitFor([&] { return xam.GetOnlineSessions()->GetAcceptedInvite().has_value(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(c.XAM("XNotifyGetNext", {listener, kInviteAccepted, id_ptr, param_ptr}) == 0);

    // The gate opens: told a second later.
    open = true;
    REQUIRE(WaitFor([&] {
      return c.XAM("XNotifyGetNext", {listener, kInviteAccepted, id_ptr, param_ptr}) == 1;
    }));
    CHECK(c.Load32(id_ptr) == kInviteAccepted);
    CHECK(c.Kernel("NtClose", {listener}) == 0);
    host.net->Stop();
  });
}

REX_TEST_CASE("Online play: an invite whose party is gone before the title is told is dropped",
              "[xam][online]") {
  Player host(0x0009000000000901ull, "Host");
  Player friend_(0x0009000000000902ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
  std::atomic<bool> open = false;
  friend_.sessions->SetInviteGate([&] { return open.load(); });

  // The friend back in its own lobby, auto-invited to the host's new party while its gate is
  // closed.
  SessionInfo party_info, own_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->GetAcceptedInvite().has_value(); }));

  // The host leaves its online lobby: its party deleted before the gate opens.
  host.sessions->Delete(0x1000);
  REQUIRE(WaitFor([&] { return !friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  open = true;
  REQUIRE(WaitFor([&] { return !friend_.sessions->GetAcceptedInvite().has_value(); }));
  std::this_thread::sleep_for(SessionService::kInviteGateSettle + std::chrono::milliseconds(300));
  CHECK(friend_.invites == 0);

  // A party of the host's again: invited, and told (the old party's invite does not stand in the
  // way).
  SessionInfo second_info;
  host.sessions->Create(0x1001, kParty, 0, 8, 0, &second_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }, 4000));
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->info.xnkid == second_info.xnkid);
}

REX_TEST_CASE(
    "Online play: a friend is taken to its host's party once per join, not to the "
    "host's next parties",
    "[xam][online]") {
  Player host(0x0009000000000A01ull, "Host");
  Player friend_(0x0009000000000A02ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));

  // Joined: taken to the host's party from its own lobby.
  SessionInfo party_info, own_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  friend_.sessions->Create(0x3000, kParty, 0, 8, 0, &own_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  friend_.sessions->Delete(0x3000);
  SessionInfo joined = party_info;
  friend_.sessions->Create(0x3001, kJoinedParty, 0, 8, 0, &joined, &nonce);

  // The host leaves its party (a new one of its own at once), and the friend is back in its own
  // lobby: not taken to the host's new party.
  host.sessions->Delete(0x1000);
  SessionInfo second_info;
  host.sessions->Create(0x1001, kParty, 0, 8, 0, &second_info, &nonce);
  friend_.sessions->Delete(0x3001);
  friend_.sessions->Create(0x3002, kParty, 0, 8, 0, &own_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(second_info.xnkid).has_value(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(friend_.invites == 1);

  // The friend joins the host again (Steam's "Join game", or its address): taken to its party once
  // more.
  friend_.net->SetHub({});
  friend_.net->SetHub(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
  REQUIRE(WaitFor([&] { return friend_.invites == 2; }, 4000));
  const auto invite = friend_.sessions->GetAcceptedInvite();
  REQUIRE(invite);
  CHECK(invite->info.xnkid == second_info.xnkid);
}

REX_TEST_CASE("Online play: a session's key is registered by its creation, its host is contacted",
              "[xam][online]") {
  // Guitar Hero: Warriors of Rock never calls XNetRegisterKey; a friend joining its party needs
  // the host contacted.
  Player host(0x0009000000000451ull, "Host");
  Player friend_(0x0009000000000452ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
  SessionInfo party_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);

  XNADDR host_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  std::mutex mutex;
  std::vector<QosResult> results;
  const auto lookup = [&](const std::array<u8, kXnKidSize>& xnkid) {
    {
      std::lock_guard lock(mutex);
      results.clear();
    }
    friend_.net->QosLookup({{host_addr, xnkid}}, 1, [&](size_t, const QosResult& result) {
      std::lock_guard lock(mutex);
      results.push_back(result);
    });
    REQUIRE(WaitFor([&] {
      std::lock_guard lock(mutex);
      return results.size() == 1;
    }));
    std::lock_guard lock(mutex);
    return results[0].flags;
  };
  CHECK(lookup(party_info.xnkid) == (kQosComplete | kQosTargetContacted));
  // Another session's key: never contacted.
  std::array<u8, kXnKidSize> other = party_info.xnkid;
  other[7] ^= 0xFF;
  CHECK(lookup(other) == kQosComplete);
  // The title unregisters the key after deleting the session (Warriors of Rock does): unknown
  // again.
  host.sessions->Delete(0x1000);
  host.net->UnregisterKey(party_info.xnkid.data());
  CHECK(lookup(party_info.xnkid) == kQosComplete);
}

REX_TEST_CASE("Online play: the friends list's changes are told, as XN_FRIENDS_PRESENCE_CHANGED",
              "[xam][online]") {
  // Guitar Hero: Warriors of Rock reads its friends list once, and again on that notification.
  Player host(0x0009000000000461ull, "Host");
  std::atomic<int> changes = 0;
  host.sessions->SetFriendsChanged([&] { ++changes; });
  host.net->Start({});
  std::this_thread::sleep_for(SessionService::kFriendsCheckInterval * 2);
  CHECK(changes == 0);  // Nobody yet: nothing to tell.
  auto friend_ = std::make_unique<Player>(0x0009000000000462ull, "Friend");
  friend_->net->Start(host.endpoint);
  // The friend connects.
  REQUIRE(WaitFor([&] { return changes == 1; }));
  // It hosts a party (advertised to the host).
  SessionInfo party_info;
  u64 nonce = 0;
  friend_->sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return changes == 2; }));
  const auto friends = host.sessions->GetFriends();
  REQUIRE(friends.size() == 1);
  CHECK(friends[0].has_party);
  // Nothing new: nothing told.
  std::this_thread::sleep_for(SessionService::kFriendsCheckInterval * 2);
  CHECK(changes == 2);
  // It goes.
  friend_.reset();
  REQUIRE(WaitFor([&] { return changes == 3; }, 20000));
  CHECK(host.sessions->GetFriends().empty());
}

REX_TEST_CASE("Online play: a friend connecting sends the title XN_FRIENDS_PRESENCE_CHANGED",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    auto& xam = rex::xam::CurrentXAM();
    xam.GetUserProfile().SignInOnline({}, "0009000000ABCDEF");
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    xam.SetOnlineNet(
        std::make_unique<VirtualNet>(0x0009000000ABCDEFull, kTitle, std::move(transport)));
    const u32 listener = c.XAM("XamNotifyCreateListener", {~0ull, 0});
    REQUIRE(listener != 0);
    const u32 id_ptr = c.Alloc(4);
    const u32 param_ptr = c.Alloc(4);
    constexpr u32 kFriendsPresenceChanged = 0x04000001;
    std::this_thread::sleep_for(SessionService::kFriendsCheckInterval * 2);
    CHECK(c.XAM("XNotifyGetNext", {listener, kFriendsPresenceChanged, id_ptr, param_ptr}) == 0);

    Player friend_(0x0009000000000C01ull, "Friend");
    friend_.net->Start(Endpoint::Udp(kLoopback, port));
    REQUIRE(WaitFor([&] {
      return c.XAM("XNotifyGetNext", {listener, kFriendsPresenceChanged, id_ptr, param_ptr}) == 1;
    }));
    CHECK(c.Load32(id_ptr) == kFriendsPresenceChanged);
    CHECK(c.Kernel("NtClose", {listener}) == 0);
    friend_.net->Stop();
  });
}

REX_TEST_CASE("Online play: a friend who joined by an invite is not taken to the host's next party",
              "[xam][online]") {
  Player host(0x0009000000000B01ull, "Host");
  Player friend_(0x0009000000000B02ull, "Friend");
  host.net->Start({});
  friend_.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return friend_.net->GetHub() == host.net->GetSelf(); }));
  friend_.sessions->SetInvitePrompt(
      [](const std::string&, std::function<void(bool)> answer) { answer(true); });

  // The host's party, the friend not in an online lobby yet; the host invites it, the friend
  // accepts and joins.
  SessionInfo party_info, own_info;
  u64 nonce = 0;
  host.sessions->Create(0x1000, kParty, 0, 8, 0, &party_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(party_info.xnkid).has_value(); }));
  REQUIRE(host.sessions->SendInvite(friend_.net->GetSelf()));
  REQUIRE(WaitFor([&] { return friend_.invites == 1; }));
  SessionInfo joined = party_info;
  friend_.sessions->Create(0x3001, kJoinedParty, 0, 8, 0, &joined, &nonce);

  // The host quits a song: its party deleted and a new one made, the friend's title back in its
  // own lobby. The join was served by the invite: the friend stays (Guitar Hero: Warriors of Rock
  // between two PCs took it in unasked).
  host.sessions->Delete(0x1000);
  SessionInfo second_info;
  host.sessions->Create(0x1001, kParty, 0, 8, 0, &second_info, &nonce);
  friend_.sessions->Delete(0x3001);
  friend_.sessions->Create(0x3002, kParty, 0, 8, 0, &own_info, &nonce);
  REQUIRE(WaitFor([&] { return friend_.sessions->FindById(second_info.xnkid).has_value(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(friend_.invites == 1);
}

namespace {

/** Loses one frame in every `every`, as the internet may. */
class LossyTransport final : public Transport {
 public:
  LossyTransport(std::unique_ptr<Transport> inner, u32 every)
      : inner_(std::move(inner)), every_(every) {}
  void SendTo(const Endpoint& to, const u8* data, size_t size) override {
    if (++sent_ % every_ != 0) {
      inner_->SendTo(to, data, size);
    }
  }
  void Poll(u32 timeout_ms, const Receive& receive) override { inner_->Poll(timeout_ms, receive); }

 private:
  std::unique_ptr<Transport> inner_;
  const u32 every_;
  std::atomic<u32> sent_ = 0;
};

TitleData::Block MakeBlock(size_t size, u8 seed) {
  std::vector<u8> bytes(size);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<u8>(seed + i * 7 + (i >> 9));
  }
  return std::make_shared<const std::vector<u8>>(std::move(bytes));
}

}  // namespace

REX_TEST_CASE("Online play: each title's data reaches its peers whole", "[xam][online]") {
  constexpr u64 kHostId = 0x0009000000000301ull;
  constexpr u64 kFriendId = 0x0009000000000302ull;
  u16 port = 0;
  auto host_transport = CreateUdpTransport(0, &port, kLoopback);
  REQUIRE(host_transport);
  const Endpoint host_endpoint = Endpoint::Udp(kLoopback, port);
  auto friend_transport = CreateUdpTransport(0, &port, kLoopback);
  REQUIRE(friend_transport);
  VirtualNet host_net(kHostId, kTitle,
                      std::make_unique<LossyTransport>(std::move(host_transport), 5));
  VirtualNet friend_net(kFriendId, kTitle,
                        std::make_unique<LossyTransport>(std::move(friend_transport), 3));
  SessionService host(host_net, kHostId, "Host", [](u32) {});
  SessionService friend_(friend_net, kFriendId, "Friend", [](u32) {});

  // Set before and after the other connects; sizes past one window, and not a whole piece.
  const TitleData::Block first = MakeBlock(40 * TitleData::kPieceSize + 13, 1);
  const TitleData::Block small = MakeBlock(5, 9);
  host.SetTitleData(first);
  host_net.Start({});
  friend_net.Start(host_endpoint);
  const auto peer = [](const SessionService& service, u64 xuid) {
    for (const SessionService::TitlePeer& p : service.GetTitlePeers()) {
      if (p.xuid == xuid) {
        return p;
      }
    }
    return SessionService::TitlePeer{};
  };
  const auto has = [&](const SessionService& service, u64 xuid, const TitleData::Block& block) {
    const TitleData::Block data = peer(service, xuid).data;
    return data && *data == *block;
  };
  REQUIRE(WaitFor([&] { return has(friend_, kHostId, first); }, 20000));
  CHECK(!peer(host, kFriendId).data);
  friend_.SetTitleData(small);
  REQUIRE(WaitFor([&] { return has(host, kFriendId, small); }, 10000));

  // Another block takes the first's place; taken back, there is none.
  const TitleData::Block second = MakeBlock(3 * TitleData::kPieceSize, 77);
  host.SetTitleData(second);
  REQUIRE(WaitFor([&] { return has(friend_, kHostId, second); }, 10000));

  // Connected is not playing together: a member of a session is.
  CHECK(peer(host, kFriendId).connected);
  CHECK(!peer(host, kFriendId).in_session);
  SessionInfo info;
  u64 nonce = 0;
  host.Create(0x1000, kParty, 0, 8, 0, &info, &nonce);
  host.JoinLocal(0x1000, {0}, {false});
  host.JoinRemote(0x1000, {kFriendId}, {false});
  CHECK(peer(host, kFriendId).in_session);
  CHECK(host.GetTitlePeers().size() == 1);
  host.LeaveRemote(0x1000, {kFriendId});
  CHECK(!peer(host, kFriendId).in_session);

  // Gone: nothing is known of it.
  friend_net.Stop();
  CHECK(WaitFor([&] { return !peer(host, kFriendId).data; }, 20000));
  host_net.Stop();
}
