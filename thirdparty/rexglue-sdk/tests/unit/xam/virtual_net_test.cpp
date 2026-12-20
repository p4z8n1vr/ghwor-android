/**
 * @file        tests/unit/xam/virtual_net_test.cpp
 * @brief       Online play's virtual network: peers over real UDP sockets on the loopback, as two
 *              or three title processes would be
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#include "rex_test.h"

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "xam/online/virtual_net.h"

using namespace rex::xam::online;

namespace {

constexpr u32 kTitle = 0x41560830;
constexpr u32 kLoopback = 0x7F000001;

struct Received {
  u32 src_in_addr = 0;
  u16 src_port = 0;
  std::vector<u8> data;
};

class FakeSocket : public PacketSink {
 public:
  void Deliver(u32 src_in_addr, u16 src_port, const u8* data, size_t size) override {
    std::lock_guard lock(mutex);
    received.push_back({src_in_addr, src_port, std::vector<u8>(data, data + size)});
  }
  size_t Count() {
    std::lock_guard lock(mutex);
    return received.size();
  }
  std::mutex mutex;
  std::vector<Received> received;
};

/** A peer: its network on a free UDP port of the loopback. */
struct TestPeer {
  explicit TestPeer(u64 id, u32 title = kTitle) {
    u16 port = 0;
    auto transport = CreateUdpTransport(0, &port, kLoopback);
    REQUIRE(transport);
    endpoint = Endpoint::Udp(kLoopback, port);
    net = std::make_unique<VirtualNet>(id, title, std::move(transport));
  }
  Endpoint endpoint;
  std::unique_ptr<VirtualNet> net;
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

REX_TEST_CASE("Online play: an endpoint is parsed from address:port", "[xam][online]") {
  const Endpoint e = Endpoint::Parse("192.168.1.20:3074");
  CHECK(e.IsValid());
  CHECK(e.GetIPv4() == 0xC0A80114);
  CHECK(e.GetPort() == 3074);
  CHECK(e.ToString() == "192.168.1.20:3074");
  CHECK_FALSE(Endpoint::Parse("192.168.1:3074").IsValid());
  CHECK_FALSE(Endpoint::Parse("192.168.1.20").IsValid());
  CHECK_FALSE(Endpoint::Parse("192.168.1.300:3074").IsValid());
  CHECK_FALSE(Endpoint::Parse("192.168.1.20:0").IsValid());
  CHECK_FALSE(Endpoint::Parse(" 192.168.1.20:3074").IsValid());
  CHECK_FALSE(Endpoint::Parse("192.168.1.20:3074x").IsValid());
}

REX_TEST_CASE("Online play: a peer's XNADDR becomes its IN_ADDR and back", "[xam][online]") {
  TestPeer a(0x0009000000000A01ull);
  XNADDR own{};
  a.net->GetTitleXnAddr(&own);
  u32 in_addr = 0;
  REQUIRE(a.net->XnAddrToInAddr(own, nullptr, &in_addr) == 0);
  CHECK(in_addr == a.net->GetSelfInAddr());
  CHECK((in_addr >> 24) == 10);
  CHECK(static_cast<u32>(own.inaOnline) == in_addr);
  CHECK(static_cast<u16>(own.wPortOnline) == VirtualNet::kXnAddrPort);

  // Another peer's address, before it ever sent anything.
  TestPeer b(0x0009000000000B02ull);
  XNADDR other{};
  b.net->GetTitleXnAddr(&other);
  u32 other_in_addr = 0;
  REQUIRE(a.net->XnAddrToInAddr(other, nullptr, &other_in_addr) == 0);
  CHECK(other_in_addr != in_addr);
  XNADDR back{};
  REQUIRE(a.net->InAddrToXnAddr(other_in_addr, &back, nullptr) == 0);
  CHECK(std::memcmp(back.abOnline, other.abOnline, sizeof(back.abOnline)) == 0);

  // Not one of the virtual network's.
  XNADDR zero{};
  CHECK(a.net->XnAddrToInAddr(zero, nullptr, &in_addr) != 0);
  CHECK(a.net->InAddrToXnAddr(0x0A0B0C0D, &back, nullptr) != 0);
}

REX_TEST_CASE("Online play: datagrams reach a peer's virtual port, also through the hub",
              "[xam][online]") {
  TestPeer host(0x0009000000000001ull);
  TestPeer b(0x0009000000000002ull);
  TestPeer c(0x0009000000000003ull);
  host.net->Start({});
  b.net->Start(host.endpoint);
  c.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return b.net->GetHub() == host.net->GetSelf(); }));
  REQUIRE(WaitFor([&] { return c.net->GetHub() == host.net->GetSelf(); }));

  FakeSocket host_socket, b_socket, c_socket;
  u16 port = 1000;
  REQUIRE(host.net->Bind(&host_socket, &port));
  port = 1000;
  REQUIRE(b.net->Bind(&b_socket, &port));
  port = 1000;
  REQUIRE(c.net->Bind(&c_socket, &port));
  port = 1000;
  FakeSocket second;
  CHECK_FALSE(host.net->Bind(&second, &port));  // Taken.

  XNADDR host_addr{}, b_addr{}, c_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  b.net->GetTitleXnAddr(&b_addr);
  c.net->GetTitleXnAddr(&c_addr);

  // B to the host.
  u32 host_in_b = 0;
  REQUIRE(b.net->XnAddrToInAddr(host_addr, nullptr, &host_in_b) == 0);
  const u8 game_data[] = {0x00, 0x03, 'G', 'H', '!'};
  CHECK(b.net->SendTo(1000, host_in_b, 1000, game_data, sizeof(game_data)) == sizeof(game_data));
  REQUIRE(WaitFor([&] { return host_socket.Count() == 1; }));
  u32 b_in_host = 0;
  REQUIRE(host.net->XnAddrToInAddr(b_addr, nullptr, &b_in_host) == 0);
  CHECK(host_socket.received[0].src_in_addr == b_in_host);
  CHECK(host_socket.received[0].src_port == 1000);
  CHECK(host_socket.received[0].data == std::vector<u8>(game_data, game_data + 5));

  // B to C: neither knows where the other is; the host forwards.
  u32 c_in_b = 0;
  REQUIRE(b.net->XnAddrToInAddr(c_addr, nullptr, &c_in_b) == 0);
  CHECK(b.net->SendTo(1000, c_in_b, 1000, game_data, sizeof(game_data)) == sizeof(game_data));
  REQUIRE(WaitFor([&] { return c_socket.Count() == 1; }));
  u32 b_in_c = 0;
  REQUIRE(c.net->XnAddrToInAddr(b_addr, nullptr, &b_in_c) == 0);
  CHECK(c_socket.received[0].src_in_addr == b_in_c);

  // A connection to C from B, through the hub.
  CHECK(b.net->Connect(c_in_b) == 0);
  REQUIRE(WaitFor([&] { return b.net->GetConnectStatus(c_in_b) == kConnectConnected; }));

  // To one's own address: delivered here.
  CHECK(host.net->SendTo(1000, host.net->GetSelfInAddr(), 1000, game_data, sizeof(game_data)) ==
        sizeof(game_data));
  REQUIRE(WaitFor([&] { return host_socket.Count() == 2; }));

  // To nobody, or too large.
  CHECK(b.net->SendTo(1000, 0x0A0B0C0D, 1000, game_data, sizeof(game_data)) == -1);
  const std::vector<u8> large(VirtualNet::kMaxDatagram + 1);
  CHECK(b.net->SendTo(1000, host_in_b, 1000, large.data(), large.size()) == -1);

  host.net->Unbind(&host_socket, 1000);
  port = 1000;
  CHECK(host.net->Bind(&second, &port));
  c.net->Stop();
  b.net->Stop();
  host.net->Stop();
}

REX_TEST_CASE("Online play: a peer in two sessions is two addresses, as XNet's associations",
              "[xam][online]") {
  TestPeer host(0x0009000000000031ull);
  TestPeer b(0x0009000000000032ull);
  host.net->Start({});
  b.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return b.net->GetHub() == host.net->GetSelf(); }));
  FakeSocket host_socket;
  u16 port = 1000;
  REQUIRE(host.net->Bind(&host_socket, &port));

  XNADDR host_addr{}, b_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  b.net->GetTitleXnAddr(&b_addr);
  const u8 party[kXnKidSize] = {0x81, 1, 1, 1, 1, 1, 1, 1};
  const u8 match[kXnKidSize] = {0x82, 2, 2, 2, 2, 2, 2, 2};
  u32 party_in_b = 0, match_in_b = 0;
  REQUIRE(b.net->XnAddrToInAddr(host_addr, party, &party_in_b) == 0);
  REQUIRE(b.net->XnAddrToInAddr(host_addr, match, &match_in_b) == 0);
  CHECK(party_in_b != match_in_b);
  u8 kid[kXnKidSize] = {};
  XNADDR back{};
  REQUIRE(b.net->InAddrToXnAddr(match_in_b, &back, kid) == 0);
  CHECK(std::memcmp(kid, match, kXnKidSize) == 0);
  CHECK(std::memcmp(back.abOnline, host_addr.abOnline, sizeof(back.abOnline)) == 0);
  CHECK(static_cast<u32>(back.ina) == host.net->GetSelfInAddr());

  // A datagram in each session: two sources at the host, its own addresses for B in each.
  const u8 data[] = {0, 1, 'x'};
  CHECK(b.net->SendTo(1000, party_in_b, 1000, data, sizeof(data)) == sizeof(data));
  CHECK(b.net->SendTo(1000, match_in_b, 1000, data, sizeof(data)) == sizeof(data));
  REQUIRE(WaitFor([&] { return host_socket.Count() == 2; }));
  u32 b_party_in_host = 0, b_match_in_host = 0;
  REQUIRE(host.net->XnAddrToInAddr(b_addr, party, &b_party_in_host) == 0);
  REQUIRE(host.net->XnAddrToInAddr(b_addr, match, &b_match_in_host) == 0);
  CHECK(host_socket.received[0].src_in_addr == b_party_in_host);
  CHECK(host_socket.received[1].src_in_addr == b_match_in_host);
  CHECK(b_party_in_host != b_match_in_host);

  // The names said in the hello; the peers connected; a control message on its channel.
  host.net->SetSelfName("Host");
  std::mutex mutex;
  std::vector<std::pair<u64, std::vector<u8>>> messages;
  host.net->SetControlHandler(7, [&](u64 peer, const u8* message, size_t size) {
    std::lock_guard lock(mutex);
    messages.push_back({peer, std::vector<u8>(message, message + size)});
  });
  const u8 hello[] = {'h', 'i'};
  b.net->SendControl(host.net->GetSelf(), 7, hello, sizeof(hello));
  REQUIRE(WaitFor([&] {
    std::lock_guard lock(mutex);
    return messages.size() == 1;
  }));
  CHECK(messages[0].first == b.net->GetSelf());
  CHECK(messages[0].second == std::vector<u8>{'h', 'i'});
  CHECK(host.net->GetConnectedPeers() == std::vector<u64>{b.net->GetSelf()});
  b.net->Stop();
  host.net->Stop();
}

REX_TEST_CASE("Online play: a QoS lookup gets the target's listen data and round trip",
              "[xam][online]") {
  TestPeer host(0x0009000000000011ull);
  TestPeer b(0x0009000000000012ull);
  host.net->Start({});
  b.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return b.net->GetHub() == host.net->GetSelf(); }));

  const std::array<u8, kXnKidSize> kid = {0x80, 1, 2, 3, 4, 5, 6, 7};
  const std::array<u8, kXnKidSize> other_kid = {0x80, 9, 9, 9, 9, 9, 9, 9};
  const u8 data[] = {0x01};
  host.net->QosListen(kid.data(), data, 1, kQosListenEnable | kQosListenSetData);

  XNADDR host_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  std::mutex mutex;
  std::vector<std::pair<size_t, QosResult>> results;
  auto record = [&](size_t index, const QosResult& result) {
    std::lock_guard lock(mutex);
    results.push_back({index, result});
  };
  auto count = [&] {
    std::lock_guard lock(mutex);
    return results.size();
  };
  b.net->QosLookup({{host_addr, kid}, {host_addr, other_kid}}, 4, record);
  REQUIRE(WaitFor([&] { return count() == 2; }));
  for (const auto& [index, result] : results) {
    if (index == 0) {
      CHECK((result.flags & kQosComplete));
      CHECK((result.flags & kQosTargetContacted));
      CHECK_FALSE((result.flags & kQosTargetDisabled));
      CHECK((result.flags & kQosDataReceived));
      CHECK(result.data == std::vector<u8>{0x01});
      CHECK(result.probes_recv == 4);
      CHECK(result.up_bits_per_sec > 0);
    } else {
      // Not listening for that session: complete, never contacted.
      CHECK(result.flags == kQosComplete);
    }
  }

  // A session's key registered without listening (a party): contacted, no data.
  const std::array<u8, kXnKidSize> party_kid = {0x80, 7, 7, 7, 7, 7, 7, 7};
  const u8 party_key[kXnKeySize] = {};
  host.net->RegisterKey(party_kid.data(), party_key);
  {
    std::lock_guard lock(mutex);
    results.clear();
  }
  b.net->QosLookup({{host_addr, party_kid}}, 1, record);
  REQUIRE(WaitFor([&] { return count() == 1; }));
  CHECK(results[0].second.flags == (kQosComplete | kQosTargetContacted));

  // Listening turned off: the target answers as disabled.
  host.net->QosListen(kid.data(), nullptr, 0, kQosListenDisable);
  {
    std::lock_guard lock(mutex);
    results.clear();
  }
  b.net->QosLookup({{host_addr, kid}}, 2, record);
  REQUIRE(WaitFor([&] { return count() == 1; }));
  CHECK((results[0].second.flags & kQosTargetDisabled));
  b.net->Stop();
  host.net->Stop();
}

REX_TEST_CASE("Online play: a peer of another title is refused", "[xam][online]") {
  TestPeer host(0x0009000000000021ull);
  TestPeer stranger(0x0009000000000022ull, 0x415607F7);
  host.net->Start({});
  stranger.net->Start(host.endpoint);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(stranger.net->GetHub() == 0);
  CHECK_FALSE(host.net->KnowsPeer(stranger.net->GetSelf()));
  stranger.net->Stop();
  host.net->Stop();
}

REX_TEST_CASE(
    "Online play: a connection the peer's title closes is lost here, its other "
    "session's not",
    "[xam][online]") {
  TestPeer host(0x0009000000000041ull);
  TestPeer b(0x0009000000000042ull);
  host.net->Start({});
  b.net->Start(host.endpoint);
  REQUIRE(WaitFor([&] { return b.net->GetHub() == host.net->GetSelf(); }));
  XNADDR host_addr{}, b_addr{};
  host.net->GetTitleXnAddr(&host_addr);
  b.net->GetTitleXnAddr(&b_addr);
  const u8 party[kXnKidSize] = {0x81, 4, 4, 4, 4, 4, 4, 4};
  const u8 match[kXnKidSize] = {0x82, 5, 5, 5, 5, 5, 5, 5};
  u32 party_in_b = 0, match_in_b = 0, b_party_in_host = 0, b_match_in_host = 0;
  REQUIRE(b.net->XnAddrToInAddr(host_addr, party, &party_in_b) == 0);
  REQUIRE(b.net->XnAddrToInAddr(host_addr, match, &match_in_b) == 0);
  REQUIRE(host.net->XnAddrToInAddr(b_addr, party, &b_party_in_host) == 0);
  REQUIRE(host.net->XnAddrToInAddr(b_addr, match, &b_match_in_host) == 0);
  CHECK(b.net->GetConnectStatus(match_in_b) == kConnectConnected);

  // The host's title leaves the match: its address for B there, unregistered.
  CHECK(host.net->UnregisterInAddr(b_match_in_host) == 0);
  REQUIRE(WaitFor([&] { return b.net->GetConnectStatus(match_in_b) == kConnectLost; }));
  CHECK(b.net->GetConnectStatus(party_in_b) == kConnectConnected);

  // The party's key unregistered: every connection of it.
  CHECK(host.net->UnregisterKey(party) == 0);
  REQUIRE(WaitFor([&] { return b.net->GetConnectStatus(party_in_b) == kConnectLost; }));

  // B's title lets the match go too, then joins a session with that key again: a new connection
  // with an address of its own, while the old address stays lost (a title may still hold it for
  // the dead connection).
  CHECK(b.net->UnregisterInAddr(match_in_b) == 0);
  u32 again = 0;
  REQUIRE(b.net->XnAddrToInAddr(host_addr, match, &again) == 0);
  CHECK(again != match_in_b);
  CHECK(b.net->GetConnectStatus(again) == kConnectConnected);
  CHECK(b.net->GetConnectStatus(match_in_b) == kConnectLost);
  // Nothing is sent on the released address; the new one reaches the host, at a new address of B
  // there too.
  FakeSocket host_socket;
  u16 port = 1000;
  REQUIRE(host.net->Bind(&host_socket, &port));
  const u8 data[] = {0, 1, 'x'};
  b.net->SendTo(1000, match_in_b, 1000, data, sizeof(data));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(host_socket.Count() == 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(2100));  // past kReopenAfter
  CHECK(b.net->SendTo(1000, again, 1000, data, sizeof(data)) == static_cast<int>(sizeof(data)));
  REQUIRE(WaitFor([&] { return host_socket.Count() == 1; }));
  {
    std::lock_guard lock(host_socket.mutex);
    CHECK(host_socket.received[0].src_in_addr != b_match_in_host);
  }
  CHECK(host.net->GetConnectStatus(b_match_in_host) == kConnectLost);
  host.net->Unbind(&host_socket, port);
  b.net->Stop();
  host.net->Stop();
}
