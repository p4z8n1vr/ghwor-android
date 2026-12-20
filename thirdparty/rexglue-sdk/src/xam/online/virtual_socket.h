/**
 * @file        xam/online/virtual_socket.h
 * @brief       Online play: a title's datagram socket on the virtual network
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#pragma once

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <rex/platform/sync.h>
#include <rex/types.h>

#include "xam/online/virtual_net.h"

namespace rex::xam::online {

/**
 * A title's datagram socket (VDP or UDP) with online play: bound to a virtual port of the virtual
 * network instead of a real one, so no real port is taken (two instances on one PC both bind the
 * title's port), its datagrams carried unchanged to and from the peers. Every call answers at once;
 * the socket object waits on its readable event for a blocking receive.
 */
class VirtualSocket final : public PacketSink {
 public:
  /** The WSA errors of its calls. */
  static constexpr u32 kWSAEINVAL = 10022;
  static constexpr u32 kWSAEWOULDBLOCK = 10035;
  static constexpr u32 kWSAEMSGSIZE = 10040;
  static constexpr u32 kWSAEADDRINUSE = 10048;
  static constexpr u32 kWSAENOTCONN = 10057;
  static constexpr u32 kWSAESHUTDOWN = 10058;
  static constexpr u32 kWSAEHOSTUNREACH = 10065;

  /** The most datagrams waiting; past it the oldest are dropped. */
  static constexpr size_t kMaxQueued = 512;

  /**
   * @param net The network, which outlives the socket; null for a VDP socket without online play,
   *        which has no network: bound, its datagrams go nowhere and none arrive, as on a console
   *        without one.
   * @param readable A manual reset event, set while a datagram waits or a receive returns at once
   *        (the socket shut down or closed). It outlives the socket.
   */
  VirtualSocket(VirtualNet* net, rex::platform::Event& readable);
  ~VirtualSocket() override;

  VirtualSocket(const VirtualSocket&) = delete;
  VirtualSocket& operator=(const VirtualSocket&) = delete;

  /**
   * Binds to a virtual port.
   *
   * @param port The port, 0 for a free one.
   * @return 0, or WSAEINVAL when already bound, WSAEADDRINUSE when the port is taken.
   */
  u32 Bind(u16 port);

  bool IsBound() const;

  /** Returns the bound port, 0 when unbound. */
  u16 GetPort() const;

  /** Sets the destination of a send without an address (connect on a datagram socket). */
  void SetPeer(u32 in_addr, u16 port);

  /** Returns the destination SetPeer set, nothing before. */
  std::optional<std::pair<u32, u16>> GetPeer() const;

  /**
   * Takes the next datagram.
   *
   * @param buf Receives at most buf_len bytes of it; the rest of a larger one is lost.
   * @param src_in_addr Receives the sender's virtual IN_ADDR.
   * @param src_port Receives the sender's port.
   * @param error Receives the WSA error of a failure: WSAEWOULDBLOCK when none waits, WSAEMSGSIZE
   *        when it did not fit, WSAESHUTDOWN after a receive shutdown.
   * @return The bytes received, or -1.
   */
  int Receive(u8* buf, u32 buf_len, u32* src_in_addr, u16* src_port, u32* error);

  bool HasDatagram() const;

  /** Reports whether a receive returns at once: a datagram waits, or receives are shut down. */
  bool IsReadable() const;

  /** Returns the size of the next datagram, 0 when none waits (FIONREAD). */
  u32 GetNextSize() const;

  /**
   * Sends a datagram, binding to a free port first when unbound. A broadcast reaches nobody
   * online and is reported sent.
   *
   * @param error Receives the WSA error of a failure: WSAEMSGSIZE when too large,
   *        WSAEHOSTUNREACH for an address that is no peer's, WSAESHUTDOWN after a send shutdown.
   * @return The bytes sent, or -1.
   */
  int SendTo(u32 dst_in_addr, u16 dst_port, const u8* data, u32 size, u32* error);

  /**
   * Shuts the socket down: later receives (how 0 or 2) or sends (how 1 or 2) fail with
   * WSAESHUTDOWN, and a waiting receive returns.
   */
  void Shutdown(int how);

  /** Unbinds, drops the datagrams waiting and wakes every wait. */
  void Close();

  /** A manual reset event set once the socket is closed. */
  rex::platform::Event& GetClosedEvent() { return *closed_event_; }

  /** Keeps an option's value (setsockopt), for GetOption. */
  void SetOption(u32 level, u32 name, u32 value);

  /** Returns an option's value SetOption kept, nothing for one never set. */
  std::optional<u32> GetOption(u32 level, u32 name) const;

  void Deliver(u32 src_in_addr, u16 src_port, const u8* data, size_t size) override;

 private:
  struct Datagram {
    u32 src_in_addr = 0;
    u16 src_port = 0;
    std::vector<u8> data;
  };

  /** Sets or resets the readable event from the queue and the shutdown. Under mutex_. */
  void UpdateReadableLocked();

  /** Null for a socket with no network. */
  VirtualNet* net_;
  rex::platform::Event& readable_;
  std::unique_ptr<rex::platform::Event> closed_event_;

  /**
   * Guards the binding. Taken before the network's lock, never inside it: the network delivers
   * under its lock, and that takes mutex_.
   */
  mutable std::mutex bind_mutex_;
  u16 port_ = 0;
  bool bound_ = false;

  /** Guards the rest. The network's lock may be held when it is taken. */
  mutable std::mutex mutex_;
  std::deque<Datagram> queue_;
  bool closed_ = false;
  bool receive_shut_down_ = false;
  bool send_shut_down_ = false;
  std::optional<std::pair<u32, u16>> peer_;
  std::map<std::pair<u32, u32>, u32> options_;
};

}  // namespace rex::xam::online
