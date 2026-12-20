/**
 * @file        xam/online/upnp.h
 * @brief       Online play: the host's port opened on its router by UPnP (kernel.online_upnp)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 99).
 *
 * Friends over the internet reach the hosting PC's UDP port (kernel.online_port) only when its
 * router forwards it. A router with UPnP (an Internet Gateway Device, found by SSDP on the LAN) is
 * asked to forward it while the title runs: a mapping with a lease, renewed at half of it, deleted
 * when the title ends (and gone by itself when the lease ends after a crash). When the router's own
 * internet address is private (the internet provider's carrier-grade NAT, or a second router in
 * front of it), no mapping can make the PC reachable from the internet: the log says so, and
 * nothing is asked of the router.
 *
 * Only addresses inside the LAN are contacted, given as numbers (no name is looked up). The
 * router's internet address is never logged in full: players post their logs.
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <rex/types.h>

namespace rex::xam::online::upnp {

/** An Internet gateway's WAN connection service, from its description. */
struct Gateway {
  std::string control_url;  /**< "http://a.b.c.d:port/path" */
  std::string service_type; /**< "urn:schemas-upnp-org:service:WANIPConnection:1", or PPP's */
  std::string name;         /**< Its friendlyName. */
};

/** SSDP's multicast group and port, where Discover searches by default. */
inline constexpr u32 kSsdpAddress = 0xEFFFFFFA;  // 239.255.255.250
inline constexpr u16 kSsdpPort = 1900;

/**
 * Searches the LAN for Internet gateways by SSDP.
 *
 * @param timeout_ms How long to wait for answers.
 * @param stop Ends the wait early once set, when given.
 * @param address Where the search goes (host order): SSDP's multicast group, or a test's
 *        responder on the loopback, which the search's socket is then bound to as well.
 * @param port Its port.
 * @return The description URLs of the gateways that answered from LAN addresses.
 */
std::vector<std::string> Discover(u32 timeout_ms, const std::atomic<bool>* stop = nullptr,
                                  u32 address = kSsdpAddress, u16 port = kSsdpPort);

/** Reads a gateway's description: its WAN IP (else PPP) connection service. */
std::optional<Gateway> ReadGateway(const std::string& location);

/** Returns the router's own internet address (host order), as it reports it. */
std::optional<u32> ExternalAddress(const Gateway& gateway);

/** Returns the address this PC reaches the router from (host order), 0 if none. */
u32 LocalAddressTowards(const Gateway& gateway);

/**
 * AddPortMapping, UDP: the router's port to local:port.
 *
 * @return 0 when done, the router's UPnP error code when refused (718: the port goes to another
 *         device already; 725: only permanent leases), -1 when it did not answer.
 */
int AddPortMapping(const Gateway& gateway, u16 port, u32 local, u32 lease_seconds,
                   const std::string& description);

/** DeletePortMapping, UDP: as AddPortMapping's result. */
int DeletePortMapping(const Gateway& gateway, u16 port);

/** 10/8, 172.16/12, 192.168/16, 100.64/10 (carrier-grade NAT), 169.254/16, 127/8. */
bool IsPrivate(u32 address);

/** "a.x.x.x": an address's first number only, for the log. */
std::string Masked(u32 address);

/**
 * The host's mapping: the router found, the port mapped and renewed on a thread of its own;
 * deleted by Release or the destructor.
 */
class PortMapping {
 public:
  enum class State {
    kSearching,
    kNoRouter,  /**< No gateway answered (UPnP off on the router, or none). */
    kBehindNat, /**< The router's internet address is private: nothing mapped. */
    kMapped,
    kRefused, /**< The router answered AddPortMapping with an error, or not at all. */
    kReleased,
  };
  static constexpr u32 kLeaseSeconds = 3600;

  /**
   * Starts looking for the router and mapping the port.
   *
   * @param port The UDP port, the same outside and on this PC.
   * @param description The mapping's description, which the router shows.
   * @param location A gateway's description URL, to skip the SSDP search (tests).
   */
  PortMapping(u16 port, std::string description, std::string location = {});
  ~PortMapping();
  PortMapping(const PortMapping&) = delete;
  PortMapping& operator=(const PortMapping&) = delete;

  State GetState() const { return state_.load(); }

  /** Returns the lease the router took once mapped, 0 for a permanent one. */
  u32 GetLease() const { return lease_.load(); }

  /**
   * Stops the thread and deletes the mapping (the title ending). Bounded by the router's answer,
   * a few seconds at most. Twice does nothing more.
   */
  void Release();

 private:
  void Run();
  /** Waits for the renewal; false when stopped. */
  bool Wait(u32 seconds);

  const u16 port_;
  const std::string description_;
  const std::string location_;
  std::atomic<State> state_{State::kSearching};
  std::atomic<u32> lease_{0};
  std::atomic<bool> stop_{false};
  std::mutex mutex_;
  std::condition_variable cv_;
  Gateway gateway_;
  std::thread thread_;
};

}  // namespace rex::xam::online::upnp
