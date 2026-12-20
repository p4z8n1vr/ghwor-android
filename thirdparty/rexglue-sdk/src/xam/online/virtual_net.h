/**
 * @file        xam/online/virtual_net.h
 * @brief       Online play: the virtual network under XNet (kernel.online_play)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/types.h>

#include "xam/online/xnet_types.h"

namespace rex::xam::online {

/**
 * Where a transport sends a frame: an IPv4 address and port (UDP: ip << 16 | port, 48 bits), or a
 * Steam user (its Steam ID, whose bits above the 48th an account's always has: steam_bridge.h).
 */
struct Endpoint {
  u64 value = 0;

  bool IsValid() const { return value != 0; }
  bool operator==(const Endpoint& other) const = default;
  bool operator<(const Endpoint& other) const { return value < other.value; }

  static Endpoint Udp(u32 ipv4, u16 port) { return {(static_cast<u64>(ipv4) << 16) | port}; }
  u32 GetIPv4() const { return static_cast<u32>(value >> 16); }
  u16 GetPort() const { return static_cast<u16>(value); }

  static Endpoint Steam(u64 steam_id) { return {steam_id}; }
  bool IsSteam() const { return (value >> 48) != 0; }
  u64 GetSteamID() const { return value; }

  /** Returns "a.b.c.d:port", or "Steam user <id>". */
  std::string ToString() const;

  /**
   * Parses "a.b.c.d:port", nothing else.
   *
   * @return The endpoint, invalid when the text is not one.
   */
  static Endpoint Parse(std::string_view text);
};

/** Carries frames between endpoints: one real UDP socket. */
class Transport {
 public:
  using Receive = std::function<void(const Endpoint& from, const u8* data, size_t size)>;

  virtual ~Transport() = default;

  virtual void SendTo(const Endpoint& to, const u8* data, size_t size) = 0;

  /** Waits up to timeout_ms for frames and passes each to receive. */
  virtual void Poll(u32 timeout_ms, const Receive& receive) = 0;
};

/** A virtual socket bound to a port: receives the datagrams peers send to it. */
class PacketSink {
 public:
  virtual ~PacketSink() = default;

  /**
   * Takes a datagram. Called on the network thread with the network's lock held.
   *
   * @param src_in_addr The sender's virtual IN_ADDR in this process.
   */
  virtual void Deliver(u32 src_in_addr, u16 src_port, const u8* data, size_t size) = 0;
};

/** One target's QoS lookup result (XNQOSINFO without the guest's pointers). */
struct QosResult {
  u8 flags = 0;
  u16 probes_xmit = 0;
  u16 probes_recv = 0;
  u16 rtt_min_ms = 0;
  u16 rtt_med_ms = 0;
  u32 up_bits_per_sec = 0;
  u32 down_bits_per_sec = 0;
  std::vector<u8> data;
};

/**
 * Every title process in an online match is a peer, known by its id: its profile's online XUID.
 * A peer's XNADDR carries that id (abOnline: "RXNP" and the id), never a real address. As XNet's
 * secure addresses, an IN_ADDR stands for a peer and a session's key ID together (a security
 * association): each process gives every (peer, XNKID) pair it meets a virtual IN_ADDR (10.x.y.z)
 * of its own, and every datagram carries its key ID, so a title that talks to one host in two
 * sessions (Guitar Hero: Metallica's party and match, both on port 1000) sees two connections.
 * The title's datagram sockets are virtual: a socket bound to a port receives what peers send to
 * that port, and a send to an IN_ADDR reaches its peer through one transport, a real UDP port:
 * frames between peers, with the title's datagram unchanged inside.
 *
 * Routing: a peer that joined by an address (kernel.online_host) knows only that peer, the hub;
 * frames to any other peer go through the hub, which forwards them. So the players connect to the
 * host, and the title's peer-to-peer traffic between members still reaches every member.
 */
class VirtualNet {
 public:
  /** Frames carried by the transport; peers of other builds are refused by version. */
  static constexpr u32 kProtocolVersion = 2;
  /** A title datagram's largest size (VDP: 2-byte length, data and voice; Guitar Hero: 1200). */
  static constexpr size_t kMaxDatagram = 1264;
  /** The port an XNADDR reports (wPortOnline), not a real port. */
  static constexpr u16 kXnAddrPort = 3074;

  /**
   * @param self This process's peer id, its profile's online XUID.
   * @param title_id A peer of another title is refused.
   */
  VirtualNet(u64 self, u32 title_id, std::unique_ptr<Transport> transport);
  ~VirtualNet();

  VirtualNet(const VirtualNet&) = delete;
  VirtualNet& operator=(const VirtualNet&) = delete;

  /**
   * Starts the network thread.
   *
   * @param hub The peer to join (kernel.online_host), invalid to be one.
   */
  void Start(const Endpoint& hub);

  /** Says goodbye to the peers and joins the network thread. */
  void Stop();

  /**
   * Joins another hub (a Steam lobby joined, or its owner changed), or none to be one: the peers
   * of the old group are told goodbye and lost; the new hub is greeted.
   */
  void SetHub(const Endpoint& hub);

  u64 GetSelf() const { return self_; }
  /** Returns the title this network plays: its peers all play it. */
  u32 GetTitleID() const { return title_id_; }
  u32 GetSelfInAddr() const { return self_in_addr_; }

  /** XNetGetTitleXnAddr: this process's XNADDR. */
  void GetTitleXnAddr(XNADDR* addr) const;

  /**
   * The IN_ADDR of a peer in a session (a security association), made the first time.
   *
   * @param xnkid The session's key ID, null for none.
   * @return 0, or a WSA error (WSAEINVAL: not one of the virtual network's XNADDRs).
   */
  u32 XnAddrToInAddr(const XNADDR& addr, const u8* xnkid, u32* in_addr);

  /**
   * The peer's XNADDR and the association's key ID.
   *
   * @param xnkid Receives the key ID, may be null.
   * @return 0, or a WSA error (WSAEINVAL: no association has the IN_ADDR).
   */
  u32 InAddrToXnAddr(u32 in_addr, XNADDR* addr, u8* xnkid);
  u32 UnregisterInAddr(u32 in_addr);
  u32 Connect(u32 in_addr);
  u32 GetConnectStatus(u32 in_addr);
  u32 RegisterKey(const u8* xnkid, const u8* xnkey);
  u32 UnregisterKey(const u8* xnkid);
  u32 QosListen(const u8* xnkid, const u8* data, u32 size, u32 flags);

  /** Called on the network thread once for each target, with its index, when it is done. */
  using QosDone = std::function<void(size_t index, const QosResult& result)>;

  /**
   * Probes each target, an XNADDR and its session's key ID, probes times; a target is done when
   * it answered them all or after 2 seconds.
   */
  void QosLookup(const std::vector<std::pair<XNADDR, std::array<u8, kXnKidSize>>>& targets,
                 u32 probes, QosDone done);

  /**
   * Binds a virtual socket to a port.
   *
   * @param port The port, 0 takes a free one, which is written back.
   * @return False when the port is taken.
   */
  bool Bind(PacketSink* sink, u16* port);
  void Unbind(PacketSink* sink, u16 port);

  /**
   * Sends a datagram from a bound port to a peer's IN_ADDR and port; to this process's own
   * address (or the loopback) it is delivered here.
   *
   * @return The datagram's size, or -1 when it is too large or dst_in_addr is no peer's.
   */
  int SendTo(u16 src_port, u32 dst_in_addr, u16 dst_port, const u8* data, size_t size);

  /** Reports whether a peer is connected now. */
  bool KnowsPeer(u64 peer) const;

  /** Returns the hub this process joined, 0 while it has not answered or with none. */
  u64 GetHub() const;

  /** Returns the hub this process joins (kernel.online_host), invalid when it hosts. */
  Endpoint GetHubEndpoint() const;

  /**
   * Returns the joins of a hub so far (Start or SetHub with a valid one): each is the player's
   * choice to play with that host.
   */
  u64 GetHubJoins() const;

  /** Sets the player's name, sent in the hello: a peer's is known once it said hello. */
  void SetSelfName(const std::string& name);

  /** Returns a peer's name, empty before its hello. */
  std::string GetPeerName(u64 peer) const;

  /** Returns the peers connected now. */
  std::vector<u64> GetConnectedPeers() const;

  /**
   * Called with a control message of the services above the network (the sessions), on the
   * network thread with no lock held.
   */
  using ControlHandler = std::function<void(u64 peer, const u8* data, size_t size)>;

  /** Sets the handler of a numbered control channel, or removes it with an empty one. */
  void SetControlHandler(u8 channel, ControlHandler handler);

  /** Sends a control message to a peer on a channel. */
  void SendControl(u64 peer, u8 channel, const u8* data, size_t size);

  /**
   * Called when a peer connects (it said hello or answered) or is lost, on the network thread
   * with no lock held.
   */
  using PeerHandler = std::function<void(u64 peer, bool connected)>;

  /** Sets the peer handler, or removes it with an empty one. */
  void SetPeerHandler(PeerHandler handler);

  /**
   * Sets the function called on the network thread every few milliseconds with no lock held, or
   * removes it with an empty one.
   */
  void SetTickHandler(std::function<void()> handler);

 private:
  enum class FrameType : u8 {
    kHello = 1,
    kHelloAck = 2,
    kData = 3,
    kPing = 4,
    kPong = 5,
    kQosProbe = 6,
    kQosReply = 7,
    kBye = 8,
    kControl = 9,
    /** The sender's title unregistered its association (the key ID) with the receiver. */
    kClose = 10,
  };
  using Clock = std::chrono::steady_clock;

  struct Peer {
    u64 id = 0;
    Endpoint endpoint; /**< Known once it sent a frame itself (not forwarded). */
    u32 status = kConnectIdle;
    Clock::time_point heard{};
    Clock::time_point connect_started{};
    Clock::time_point pinged{};
    std::string name;
  };
  struct QosListenEntry {
    bool enabled = false;
    std::vector<u8> data;
  };
  struct QosTarget {
    u64 peer = 0;
    std::array<u8, kXnKidSize> xnkid{};
    u32 sent = 0;
    std::vector<u32> rtts;
    bool answered = false;
    /**
     * The target's answer: 0 an unknown session, 1 listening, 2 listening disabled, 3 the key
     * registered without listening.
     */
    u8 listening = 0;
    std::vector<u8> data;
    bool done = false;
  };
  struct QosLookupState {
    u32 probes = 0;
    std::vector<QosTarget> targets;
    QosDone done;
    Clock::time_point started{};
    Clock::time_point last_probe{};
  };

  void Run();
  void Tick();
  void OnFrame(const Endpoint& from, const u8* data, size_t size);
  void SendFrame(u64 to, FrameType type, const u8* payload, size_t size);
  void SendFrameTo(const Endpoint& to, u64 dst, FrameType type, const u8* payload, size_t size);
  using KeyId = std::array<u8, kXnKidSize>;
  /** A security association: a peer in a session. */
  struct Association {
    u64 peer = 0;
    KeyId xnkid{};
    /**
     * The peer's title unregistered it (XNetUnregisterInAddr or the session's key): lost here, as
     * XNet reports a security association the other side tore down.
     */
    bool closed = false;
    Clock::time_point closed_at{};
    /** Told to the peer. */
    bool close_sent = false;
    /**
     * This title unregistered it: nothing more is sent on it, and its next XNetXnAddrToInAddr for
     * the peer and key makes a new one.
     */
    bool released = false;
    Clock::time_point released_at{};
  };

  /**
   * Makes a new association, with an IN_ADDR of its own, for the peer and key in place of one
   * closed or released: XNet makes a new security association, and a title may still hold the old
   * address for its dead connection (Guitar Hero: Metallica's host kept its connection to a friend
   * that had left, and the friend's return reached it and never joined). The old IN_ADDR stays
   * lost. Under mutex_.
   */
  u32 Renew(u64 peer, const KeyId& xnkid);
  /** Releases the association and tells its peer that this title closed it, once. */
  void SendClose(Association& association);

  Peer& PeerFor(u64 id);
  /** Returns the association's IN_ADDR here, made the first time. */
  u32 InAddrFor(u64 peer, const KeyId& xnkid);
  const Association* AssociationByInAddr(u32 in_addr) const;
  void FinishQosTarget(QosLookupState& lookup, size_t index);
  /** Sets a peer's status, and queues the peer handler when it connects or is lost. */
  void SetStatus(Peer& peer, u32 status);
  std::vector<u8> HelloPayload() const;
  /** Runs the callbacks queued under the lock. */
  void RunCallbacks();

  const u64 self_;
  const u32 title_id_;
  const u32 self_in_addr_;
  std::unique_ptr<Transport> transport_;
  std::thread thread_;
  std::atomic<bool> running_ = false;

  mutable std::mutex mutex_;
  Endpoint hub_endpoint_;
  u64 hub_ = 0;
  u64 hub_joins_ = 0;
  Clock::time_point hello_sent_{};
  std::map<u64, Peer> peers_;
  std::map<u32, Association> in_addrs_;
  std::map<std::pair<u64, KeyId>, u32> association_in_addrs_;
  std::map<u16, PacketSink*> sockets_;
  std::map<std::array<u8, kXnKidSize>, std::array<u8, kXnKeySize>> keys_;
  std::map<std::array<u8, kXnKidSize>, QosListenEntry> qos_listen_;
  std::vector<QosLookupState> qos_lookups_;
  /** Callbacks to run once the lock is released (QoS results, control messages, peer events). */
  std::vector<std::function<void()>> pending_callbacks_;
  std::string self_name_;
  std::map<u8, ControlHandler> control_handlers_;
  PeerHandler peer_handler_;
  std::function<void()> tick_handler_;
  u16 next_port_ = 49152;
  u32 ping_seq_ = 0;
  u64 frames_forwarded_ = 0;
  u64 frames_dropped_ = 0;
};

/** Every IPv4 address of this PC, for a transport the friends reach. */
inline constexpr u32 kAnyAddress = 0;

/**
 * Opens the UDP transport: one real socket.
 *
 * @param port The port, 0 takes any free one.
 * @param bound_port Receives the port taken.
 * @param address The address to bind, kAnyAddress for every one (a test binds the loopback).
 * @return The transport, null when the port cannot be taken.
 */
std::unique_ptr<Transport> CreateUdpTransport(u16 port, u16* bound_port, u32 address = kAnyAddress);

}  // namespace rex::xam::online
