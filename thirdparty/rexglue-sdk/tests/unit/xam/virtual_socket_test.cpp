/**
 * @file        tests/unit/xam/virtual_socket_test.cpp
 * @brief       Online play's virtual datagram sockets, and the XNet exports on the virtual network
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#include "rex_test.h"

#include <chrono>
#include <cstring>
#include <format>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/platform/socket.h>
#include <rex/xam/user_profile.h>

#include "kernel/kernel_fixture.h"
#include "xam/online/virtual_net.h"
#include "xam/online/virtual_socket.h"
#include "xam/socket_object.h"
#include "xam/xam_state.h"

using rex::test::Caller;
using rex::test::KernelFixture;
using rex::xam::SocketObject;
using namespace rex::xam::online;

namespace {

constexpr u32 kLoopback = 0x7F000001;
constexpr u32 kSocketError = 0xFFFFFFFF;
constexpr u32 kWSAEINVAL = 10022;
constexpr u32 kWSAEWOULDBLOCK = 10035;
constexpr u32 kWSAEMSGSIZE = 10040;
constexpr u32 kWSAEOPNOTSUPP = 10045;
constexpr u32 kWSAEADDRINUSE = 10048;
constexpr u32 kWSAESHUTDOWN = 10058;
constexpr u32 kFIONREAD = 0x4004667F;
constexpr u32 kWSAIOPending = 997;
constexpr u64 kOnlineXUID = 0x0009000000ABCDEFull;

/** A network on a free UDP port of the loopback. */
std::unique_ptr<VirtualNet> MakeNet(u64 id, u32 title, Endpoint* endpoint = nullptr) {
  u16 port = 0;
  auto transport = CreateUdpTransport(0, &port, kLoopback);
  REQUIRE(transport);
  if (endpoint) {
    *endpoint = Endpoint::Udp(kLoopback, port);
  }
  return std::make_unique<VirtualNet>(id, title, std::move(transport));
}

std::unique_ptr<SocketObject> MakeSocket(VirtualNet& net) {
  auto socket = std::make_unique<SocketObject>(rex::xam::kXAFInet, rex::xam::kXSockDgram,
                                               rex::xam::kXIPProtoVDP);
  REQUIRE(socket->InitializeVirtual(&net) == rex::kernel::X_STATUS_SUCCESS);
  return socket;
}

rex::xam::N_XSOCKADDR_IN Address(u32 in_addr, u16 port) {
  rex::xam::N_XSOCKADDR_IN address;
  address.sin_family = 2;
  address.sin_port = port;
  address.sin_addr = in_addr;
  std::memset(address.x_sin_zero, 0, sizeof(address.x_sin_zero));
  return address;
}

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

u32 GuestAddress(Caller& c, u32 in_addr, u32 port) {
  const u32 name = c.Alloc(16);
  c.Store32(name, 0x00020000 | port);
  c.Store32(name + 4, in_addr);
  return name;
}

}  // namespace

REX_TEST_CASE("Online play: a virtual socket binds a virtual port and receives what is sent to it",
              "[xam][online]") {
  auto net = MakeNet(0x0009000000000101ull, 0x41560830);
  net->Start({});
  auto socket = MakeSocket(*net);
  CHECK(socket->IsVirtual());
  CHECK_FALSE(socket->socket.IsValid());
  u8 buffer[64] = {};

  // Unbound: a receive fails with WSAEINVAL, as on a datagram socket that was never bound.
  socket->nonblocking = true;
  CHECK(socket->RecvFrom(buffer, sizeof(buffer), 0, nullptr, nullptr) == -1);
  CHECK(rex::platform::GetSocketError() == kWSAEINVAL);

  rex::xam::N_XSOCKADDR_IN name = Address(0, 1000);
  REQUIRE(socket->Bind(&name, 16) == rex::kernel::X_STATUS_SUCCESS);
  rex::xam::N_XSOCKADDR local;
  REQUIRE(socket->GetName(&local) == rex::kernel::X_STATUS_SUCCESS);
  CHECK(static_cast<u8>(local.sa_data[0]) == 0x03);  // 1000, big endian.
  CHECK(static_cast<u8>(local.sa_data[1]) == 0xE8);

  // The port is taken for a second socket; a second bind of the first fails.
  auto second = MakeSocket(*net);
  CHECK(second->Bind(&name, 16) == rex::kernel::X_STATUS_UNSUCCESSFUL);
  CHECK(rex::platform::GetSocketError() == kWSAEADDRINUSE);
  CHECK(socket->Bind(&name, 16) == rex::kernel::X_STATUS_UNSUCCESSFUL);
  CHECK(rex::platform::GetSocketError() == kWSAEINVAL);

  // Nothing waits: WSAEWOULDBLOCK on a nonblocking socket, not readable.
  CHECK(socket->RecvFrom(buffer, sizeof(buffer), 0, nullptr, nullptr) == -1);
  CHECK(rex::platform::GetSocketError() == kWSAEWOULDBLOCK);
  CHECK(socket->TryRecvFrom(buffer, sizeof(buffer), 0).would_block);
  CHECK(socket->PollVirtual(rex::platform::SocketReady::kRead) ==
        rex::platform::SocketReady::kNone);
  CHECK(socket->PollVirtual(rex::platform::SocketReady::kWrite) ==
        rex::platform::SocketReady::kWrite);

  // To the title's own address: delivered here, from the sender's port (a free one, bound by
  // the send).
  const u8 data[] = {0x00, 0x03, 'G', 'H', '!'};
  rex::xam::N_XSOCKADDR_IN to = Address(net->GetSelfInAddr(), 1000);
  CHECK(second->SendTo(const_cast<u8*>(data), sizeof(data), 0, &to, 16) == sizeof(data));
  CHECK(socket->PollVirtual(rex::platform::SocketReady::kRead) ==
        rex::platform::SocketReady::kRead);
  u8 count[4] = {};
  REQUIRE(socket->IOControl(kFIONREAD, count) == rex::kernel::X_STATUS_SUCCESS);
  CHECK(count[3] == sizeof(data));
  rex::xam::N_XSOCKADDR_IN from;
  u32 from_len = 0;
  CHECK(socket->RecvFrom(buffer, sizeof(buffer), 0, &from, &from_len) == sizeof(data));
  CHECK(std::memcmp(buffer, data, sizeof(data)) == 0);
  CHECK(static_cast<u32>(from.sin_addr) == net->GetSelfInAddr());
  CHECK(static_cast<u16>(from.sin_port) >= 49152);
  CHECK(from_len == 16);

  // Larger than the buffer: its start, and WSAEMSGSIZE.
  CHECK(second->SendTo(const_cast<u8*>(data), sizeof(data), 0, &to, 16) == sizeof(data));
  CHECK(socket->RecvFrom(buffer, 2, 0, nullptr, nullptr) == -1);
  CHECK(rex::platform::GetSocketError() == kWSAEMSGSIZE);
  CHECK(buffer[1] == 0x03);

  // Options are kept; the type is a datagram's; listen is refused.
  u8 option[4] = {0, 0, 0, 1};
  CHECK(socket->SetOption(0xFFFF, 0x0020, option, 4) == rex::kernel::X_STATUS_SUCCESS);
  u8 value[4] = {};
  u32 value_len = 4;
  CHECK(socket->GetOption(0xFFFF, 0x0020, value, &value_len) == rex::kernel::X_STATUS_SUCCESS);
  CHECK(value[3] == 1);
  CHECK(socket->GetOption(0xFFFF, 0x1008, value, &value_len) == rex::kernel::X_STATUS_SUCCESS);
  CHECK(value[3] == 2);
  CHECK(socket->Listen(1) == rex::kernel::X_STATUS_UNSUCCESSFUL);
  CHECK(rex::platform::GetSocketError() == kWSAEOPNOTSUPP);

  // Shut down: a receive returns at once with WSAESHUTDOWN.
  CHECK(socket->Shutdown(2) == 0);
  CHECK(socket->PollVirtual(rex::platform::SocketReady::kRead) ==
        rex::platform::SocketReady::kRead);
  socket->nonblocking = false;
  CHECK(socket->RecvFrom(buffer, sizeof(buffer), 0, nullptr, nullptr) == -1);
  CHECK(rex::platform::GetSocketError() == kWSAESHUTDOWN);

  // Closed: the port is free again.
  CHECK(socket->Cancel());
  auto third = MakeSocket(*net);
  CHECK(third->Bind(&name, 16) == rex::kernel::X_STATUS_SUCCESS);
  third.reset();
  second.reset();
  socket.reset();
  net->Stop();
}

REX_TEST_CASE("Online play: two titles' virtual sockets on one port talk through their networks",
              "[xam][online]") {
  Endpoint host_endpoint;
  auto host = MakeNet(0x0009000000000201ull, 0x41560830, &host_endpoint);
  auto friend_net = MakeNet(0x0009000000000202ull, 0x41560830);
  host->Start({});
  friend_net->Start(host_endpoint);
  REQUIRE(WaitFor([&] { return friend_net->GetHub() == host->GetSelf(); }));

  // Both bind the title's port 1000: the ports are virtual.
  auto host_socket = MakeSocket(*host);
  auto friend_socket = MakeSocket(*friend_net);
  rex::xam::N_XSOCKADDR_IN name = Address(0, 1000);
  REQUIRE(host_socket->Bind(&name, 16) == rex::kernel::X_STATUS_SUCCESS);
  REQUIRE(friend_socket->Bind(&name, 16) == rex::kernel::X_STATUS_SUCCESS);

  XNADDR host_addr{};
  host->GetTitleXnAddr(&host_addr);
  u32 host_in_friend = 0;
  REQUIRE(friend_net->XnAddrToInAddr(host_addr, nullptr, &host_in_friend) == 0);
  const u8 data[] = {'h', 'i'};
  rex::xam::N_XSOCKADDR_IN to = Address(host_in_friend, 1000);
  CHECK(friend_socket->SendTo(const_cast<u8*>(data), sizeof(data), 0, &to, 16) == sizeof(data));

  // A blocking receive waits for it.
  u8 buffer[16] = {};
  REQUIRE(WaitFor([&] {
    return host_socket->PollVirtual(rex::platform::SocketReady::kRead) ==
           rex::platform::SocketReady::kRead;
  }));
  const auto result = host_socket->TryRecvFrom(buffer, sizeof(buffer), 0);
  REQUIRE(result.received == sizeof(data));
  XNADDR friend_addr{};
  friend_net->GetTitleXnAddr(&friend_addr);
  u32 friend_in_host = 0;
  REQUIRE(host->XnAddrToInAddr(friend_addr, nullptr, &friend_in_host) == 0);
  CHECK(static_cast<u32>(result.from.sin_addr) == friend_in_host);
  CHECK(static_cast<u16>(result.from.sin_port) == 1000);

  host_socket.reset();
  friend_socket.reset();
  friend_net->Stop();
  host->Stop();
}

REX_TEST_CASE("Online play: the XNet exports and the title's sockets use the virtual network",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    auto& xam = rex::xam::CurrentXAM();
    xam.GetUserProfile().SignInOnline({}, "0009000000ABCDEF");
    auto net = MakeNet(kOnlineXUID, 0x41560830);
    const u32 self = net->GetSelfInAddr();
    xam.SetOnlineNet(std::move(net));

    // The title's address: online, carrying its online XUID.
    const u32 xnaddr = c.Alloc(36);
    CHECK(c.XAM("NetDll_XNetGetTitleXnAddr", {1, xnaddr}) == (0x08u | 0x20u | 0x40u | 0x80u));
    CHECK(c.Load32(xnaddr) == self);
    CHECK(c.Load32(xnaddr + 4) == self);
    const u32 in_addr = c.Alloc(4);
    REQUIRE(c.XAM("NetDll_XNetXnAddrToInAddr", {1, xnaddr, 0, in_addr}) == 0);
    CHECK(c.Load32(in_addr) == self);
    const u32 text = c.Alloc(16);
    c.XAM("NetDll_XNetInAddrToString", {1, self, text, 16});
    const std::string expected =
        std::format("10.{}.{}.{}", (self >> 16) & 0xFF, (self >> 8) & 0xFF, self & 0xFF);
    std::string written;
    for (u32 i = 0; i < 16 && c.Load8(text + i); ++i) {
      written += static_cast<char>(c.Load8(text + i));
    }
    CHECK(written == expected);
    CHECK(c.XAM("NetDll_XNetConnect", {1, self}) == 0);
    CHECK(c.XAM("NetDll_XNetGetConnectStatus", {1, self}) == kConnectConnected);

    // A session's key: a peer session's ID.
    const u32 kid = c.Alloc(8);
    const u32 key = c.Alloc(16);
    CHECK(c.XAM("NetDll_XNetCreateKey", {1, kid, key}) == 0);
    CHECK((c.Load8(kid) & 0xF0) == 0x80);
    CHECK(c.XAM("NetDll_XNetRegisterKey", {1, kid, key}) == 0);
    CHECK(c.XAM("NetDll_XNetQosListen", {1, kid, 0, 0, 0, kQosListenEnable}) == 0);

    // A QoS lookup of the title itself: complete at once, the event set.
    const u32 addresses = c.Alloc(4);
    c.Store32(addresses, xnaddr);
    const u32 kids = c.Alloc(4);
    c.Store32(kids, kid);
    const u32 qos_out = c.Alloc(4);
    REQUIRE(c.XAM("NetDll_XNetQosLookup",
                  {1, 1, addresses, kids, 0, 0, 0, 0, 2, 0, 0, 0, qos_out}) == 0);
    const u32 qos = c.Load32(qos_out);
    REQUIRE(qos != 0);
    CHECK(c.Load32(qos) == 1);
    REQUIRE(WaitFor([&] { return c.LoadAcquire32(qos + 4) == 0; }));
    CHECK((c.Load8(qos + 8) & kQosComplete) != 0);
    CHECK(c.XAM("NetDll_XNetQosRelease", {1, qos}) == 0);

    // A VDP socket on the title's port, twice (a second title on this PC would too).
    REQUIRE(c.XAM("NetDll_WSAStartup", {0, 0x0202, c.Alloc(0x200)}) == 0);
    const u32 socket = c.XAM("NetDll_socket", {0, 2, 2, 254});
    REQUIRE(socket != kSocketError);
    REQUIRE(c.XAM("NetDll_bind", {0, socket, GuestAddress(c, 0, 1000), 16}) == 0);
    const u32 taken = c.XAM("NetDll_socket", {0, 2, 2, 17});
    REQUIRE(taken != kSocketError);
    CHECK(c.XAM("NetDll_bind", {0, taken, GuestAddress(c, 0, 1000), 16}) == kSocketError);
    CHECK(c.XAM("NetDll_WSAGetLastError") == kWSAEADDRINUSE);

    // Nothing waits: select times out with none ready.
    const u32 set = c.Alloc(8);
    c.Store32(set, 1);
    c.Store32(set + 4, socket);
    const u32 timeout = c.Alloc(8);
    CHECK(c.XAM("NetDll_select", {0, 0, set, 0, 0, timeout}) == 0);

    // A datagram to the title's own address: select sees it, recvfrom reads it.
    const u32 payload = c.Alloc(8);
    c.Store32(payload, 0x47482100);
    CHECK(c.XAM("NetDll_sendto", {0, taken, payload, 3, 0, GuestAddress(c, self, 1000), 16}) == 3);
    c.Store32(set, 1);
    c.Store32(set + 4, socket);
    CHECK(c.XAM("NetDll_select", {0, 0, set, 0, 0, 0}) == 1);
    CHECK(c.Load32(set) == 1);
    const u32 buffer = c.Alloc(16);
    const u32 from = c.Alloc(16);
    const u32 from_len = c.Alloc(4);
    c.Store32(from_len, 16);
    CHECK(c.XAM("NetDll_recvfrom", {0, socket, buffer, 16, 0, from, from_len}) == 3);
    CHECK((c.Load32(buffer) >> 8) == 0x474821);
    CHECK(c.Load32(from + 4) == self);

    // Nonblocking with nothing waiting: WSAEWOULDBLOCK.
    const u32 one = c.Alloc(4);
    c.Store32(one, 1);
    REQUIRE(c.XAM("NetDll_ioctlsocket", {0, socket, 0x8004667E, one}) == 0);
    CHECK(c.XAM("NetDll_recvfrom", {0, socket, buffer, 16, 0, from, from_len}) == kSocketError);
    CHECK(c.XAM("NetDll_WSAGetLastError") == kWSAEWOULDBLOCK);

    // An overlapped receive waits, and completes when a datagram arrives.
    const u32 event = c.XAM("NetDll_WSACreateEvent");
    REQUIRE(event != 0);
    const u32 overlapped = c.Alloc(20);
    c.Store32(overlapped + 16, event);
    const u32 wsabuf = c.Alloc(8);
    c.Store32(wsabuf, 16);
    c.Store32(wsabuf + 4, buffer);
    const u32 bytes = c.Alloc(4);
    const u32 flags = c.Alloc(4);
    c.Store32(from + 4, 0);
    CHECK(c.XAM("NetDll_WSARecvFrom", {0, socket, wsabuf, 1, bytes, flags, from, from_len,
                                       overlapped, 0}) == kSocketError);
    CHECK(c.XAM("NetDll_WSAGetLastError") == kWSAIOPending);
    CHECK(c.XAM("NetDll_sendto", {0, taken, payload, 3, 0, GuestAddress(c, self, 1000), 16}) == 3);
    const u32 transferred = c.Alloc(4);
    CHECK(c.XAM("NetDll_WSAGetOverlappedResult", {0, socket, overlapped, transferred, 1, flags}) ==
          1);
    CHECK(c.Load32(transferred) == 3);
    CHECK(c.Load32(from + 4) == self);
    CHECK(c.XAM("NetDll_WSACloseEvent", {event}) == 1);

    CHECK(c.XAM("NetDll_closesocket", {0, taken}) == 0);
    CHECK(c.XAM("NetDll_closesocket", {0, socket}) == 0);
    CHECK(c.XAM("NetDll_WSACleanup", {0}) == 0);
  });
}

REX_TEST_CASE("Online play: offline, the XNet calls of online play are the stubs they were",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    CHECK(rex::xam::CurrentXAM().GetOnlineNet() == nullptr);
    CHECK(c.XAM("NetDll_XNetConnect", {0x1234, 0x0A000001}) == 0x1234);
    CHECK(c.XAM("NetDll_XNetGetConnectStatus", {0x1234, 0x0A000001}) == 0x1234);
    CHECK(c.XAM("NetDll_XNetUnregisterInAddr", {0x1234, 0x0A000001}) == 0x1234);
    CHECK(c.XAM("NetDll_XNetCreateKey", {0x1234, c.Alloc(8), c.Alloc(16)}) == 0x1234);
    CHECK(c.XAM("NetDll_XNetRegisterKey", {0x1234, c.Alloc(8), c.Alloc(16)}) == 0x1234);
    CHECK(c.XAM("NetDll_XNetUnregisterKey", {0x1234, c.Alloc(8)}) == 0x1234);
    const u32 xnaddr = c.Alloc(36);
    CHECK(c.XAM("NetDll_XNetGetTitleXnAddr", {1, xnaddr}) == 0x04);
    CHECK(c.Load32(xnaddr) == kLoopback);
  });
}

REX_TEST_CASE("Online play: without it a VDP socket has no network, and takes no real port",
              "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    REQUIRE_FALSE(rex::xam::CurrentXAM().GetUserProfile().IsOnline());
    REQUIRE(c.XAM("NetDll_WSAStartup", {0, 0x0202, c.Alloc(0x200)}) == 0);
    // Guitar Hero: Warriors of Rock's network layer binds VDP port 1000 at every start.
    const u32 vdp = c.XAM("NetDll_socket", {0, 2, 2, 254});
    REQUIRE(vdp != kSocketError);
    {
      auto object = c.GetRuntime().GetObjectTable().Get<SocketObject>(SocketObject::HandleFor(vdp));
      // Required: a real socket would bind every address and send off this PC below.
      REQUIRE(object);
      REQUIRE(object->IsVirtual());
      REQUIRE_FALSE(object->socket.IsValid());
    }
    REQUIRE(c.XAM("NetDll_bind", {0, vdp, GuestAddress(c, 0, 1000), 16}) == 0);
    // Its datagrams go nowhere, and none arrive.
    const u32 payload = c.Alloc(4);
    CHECK(c.XAM("NetDll_sendto", {0, vdp, payload, 3, 0, GuestAddress(c, 0x0A000002, 1000), 16}) ==
          3);
    const u32 one = c.Alloc(4);
    c.Store32(one, 1);
    REQUIRE(c.XAM("NetDll_ioctlsocket", {0, vdp, 0x8004667E, one}) == 0);
    CHECK(c.XAM("NetDll_recvfrom", {0, vdp, c.Alloc(16), 16, 0, 0, 0}) == kSocketError);
    CHECK(c.XAM("NetDll_WSAGetLastError") == kWSAEWOULDBLOCK);
    // A UDP socket stays a real one.
    const u32 udp = c.XAM("NetDll_socket", {0, 2, 2, 17});
    REQUIRE(udp != kSocketError);
    {
      auto object = c.GetRuntime().GetObjectTable().Get<SocketObject>(SocketObject::HandleFor(udp));
      REQUIRE(object);
      CHECK_FALSE(object->IsVirtual());
    }
    CHECK(c.XAM("NetDll_closesocket", {0, udp}) == 0);
    CHECK(c.XAM("NetDll_closesocket", {0, vdp}) == 0);
    CHECK(c.XAM("NetDll_WSACleanup", {0}) == 0);
  });
}
