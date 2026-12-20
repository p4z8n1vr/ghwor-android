/**
 * @file        xam/online/upnp.cpp
 * @brief       Online play: the host's port opened on its router by UPnP (see xam/online/upnp.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 99).
 */

#include "xam/online/upnp.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/platform.h>

#include "xam/categories.h"

#if REX_PLATFORM_WIN32
#include <WinSock2.h>

#include <WS2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace rex::xam::online::upnp {

namespace {

#if REX_PLATFORM_WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kNoSocket = INVALID_SOCKET;
using AddressLength = int;
void CloseNative(NativeSocket s) {
  closesocket(s);
}
void SetNonBlocking(NativeSocket s, bool on) {
  u_long value = on ? 1 : 0;
  ioctlsocket(s, FIONBIO, &value);
}
#else
using NativeSocket = int;
constexpr NativeSocket kNoSocket = -1;
using AddressLength = socklen_t;
void CloseNative(NativeSocket s) {
  close(s);
}
void SetNonBlocking(NativeSocket s, bool on) {
  const int flags = fcntl(s, F_GETFL, 0);
  fcntl(s, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
}
#endif

/** Winsock for one call's sockets, counted as the UDP transport's own. */
class Sockets {
 public:
  Sockets() {
#if REX_PLATFORM_WIN32
    WSADATA wsa;
    started_ = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#endif
  }
  ~Sockets() {
#if REX_PLATFORM_WIN32
    if (started_) {
      WSACleanup();
    }
#endif
  }
  Sockets(const Sockets&) = delete;
  Sockets& operator=(const Sockets&) = delete;

 private:
#if REX_PLATFORM_WIN32
  bool started_ = false;
#endif
};

constexpr u32 kHttpTimeoutMs = 2500;
constexpr u32 kLoopbackNet = 0x7F000000;

bool IsLoopback(u32 address) {
  return (address & 0xFF000000) == kLoopbackNet;
}

/**
 * A socket that talks to the loopback is bound to it first, so that it never takes every
 * address (the tests' fakes; a search's socket would otherwise be bound to all of them).
 */
bool BindForTarget(NativeSocket s, u32 target) {
  if (!IsLoopback(target)) {
    return true;
  }
  sockaddr_in self{};
  self.sin_family = AF_INET;
  self.sin_addr.s_addr = htonl(0x7F000001);
  return ::bind(s, reinterpret_cast<sockaddr*>(&self), sizeof(self)) == 0;
}

/** Reports whether the socket becomes readable (or writable) within timeout_ms. */
bool WaitSocket(NativeSocket s, bool write, u32 timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(s, &set);
  timeval timeout{static_cast<decltype(timeout.tv_sec)>(timeout_ms / 1000),
                  static_cast<decltype(timeout.tv_usec)>((timeout_ms % 1000) * 1000)};
  return ::select(static_cast<int>(s) + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr,
                  &timeout) > 0;
}

std::string Lower(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

/** Splits "http://host[:port]/path"; false if it is not one. */
bool SplitUrl(const std::string& url, std::string* host, u16* port, std::string* path) {
  const std::string scheme = "http://";
  if (Lower(url.substr(0, scheme.size())) != scheme) {
    return false;
  }
  const size_t slash = url.find('/', scheme.size());
  const std::string authority = url.substr(
      scheme.size(), slash == std::string::npos ? std::string::npos : slash - scheme.size());
  *path = slash == std::string::npos ? "/" : url.substr(slash);
  const size_t colon = authority.rfind(':');
  if (colon == std::string::npos) {
    *host = authority;
    *port = 80;
  } else {
    *host = authority.substr(0, colon);
    *port = static_cast<u16>(std::atoi(authority.c_str() + colon + 1));
  }
  return !host->empty() && *port != 0;
}

/** Returns an IPv4 address in numbers (host order); 0 if it is not one. */
u32 ParseAddress(const std::string& text) {
  in_addr addr{};
  if (inet_pton(AF_INET, text.c_str(), &addr) != 1) {
    return 0;
  }
  return ntohl(addr.s_addr);
}

/** Returns the host of an http URL as an IPv4 address (host order); 0 if it is not one. */
u32 UrlAddress(const std::string& url) {
  std::string host, path;
  u16 port = 0;
  if (!SplitUrl(url, &host, &port, &path)) {
    return 0;
  }
  return ParseAddress(host);
}

/** Puts a chunked body together. */
std::string Dechunk(const std::string& body) {
  std::string out;
  size_t at = 0;
  while (at < body.size()) {
    const size_t line_end = body.find("\r\n", at);
    if (line_end == std::string::npos) {
      break;
    }
    const size_t size = std::strtoul(body.substr(at, line_end - at).c_str(), nullptr, 16);
    if (size == 0) {
      break;
    }
    out += body.substr(line_end + 2, size);
    at = line_end + 2 + size + 2;
  }
  return out;
}

struct HttpResponse {
  int status = 0;
  std::string body;
};

/**
 * One HTTP/1.1 request, "Connection: close", to a LAN address given in numbers.
 *
 * @return The response, nullopt when the address is not one or it did not answer.
 */
std::optional<HttpResponse> Http(const std::string& url, const std::string& method,
                                 const std::string& extra_headers, const std::string& body) {
  std::string host, path;
  u16 port = 0;
  if (!SplitUrl(url, &host, &port, &path)) {
    return std::nullopt;
  }
  const u32 address = ParseAddress(host);
  if (!address || !IsPrivate(address)) {
    REXXAM_WARN("online: UPnP: {} is not an address inside the LAN, not contacted", host);
    return std::nullopt;
  }
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = htonl(address);
  to.sin_port = htons(port);

  const Sockets sockets;
  NativeSocket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kNoSocket) {
    return std::nullopt;
  }
  if (!BindForTarget(s, address)) {
    CloseNative(s);
    return std::nullopt;
  }
  SetNonBlocking(s, true);
  ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to));
  if (!WaitSocket(s, true, kHttpTimeoutMs)) {
    CloseNative(s);
    return std::nullopt;
  }
  int error = 0;
  AddressLength error_size = sizeof(error);
  getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &error_size);
  if (error != 0) {
    CloseNative(s);
    return std::nullopt;
  }
  SetNonBlocking(s, false);

  const std::string request = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" +
                              std::to_string(port) + "\r\n" + extra_headers +
                              "Content-Length: " + std::to_string(body.size()) +
                              "\r\nConnection: close\r\n\r\n" + body;
  size_t sent = 0;
  while (sent < request.size()) {
    if (!WaitSocket(s, true, kHttpTimeoutMs)) {
      CloseNative(s);
      return std::nullopt;
    }
    const int n = ::send(s, request.data() + sent, static_cast<int>(request.size() - sent), 0);
    if (n <= 0) {
      CloseNative(s);
      return std::nullopt;
    }
    sent += static_cast<size_t>(n);
  }
  std::string reply;
  char buffer[4096];
  while (reply.size() < (1u << 20) && WaitSocket(s, false, kHttpTimeoutMs)) {
    const int n = ::recv(s, buffer, sizeof(buffer), 0);
    if (n <= 0) {
      break;
    }
    reply.append(buffer, static_cast<size_t>(n));
  }
  CloseNative(s);

  const size_t header_end = reply.find("\r\n\r\n");
  if (reply.compare(0, 5, "HTTP/") != 0 || header_end == std::string::npos) {
    return std::nullopt;
  }
  HttpResponse response;
  const size_t space = reply.find(' ');
  response.status = std::atoi(reply.c_str() + space + 1);
  const std::string headers = Lower(reply.substr(0, header_end));
  response.body = reply.substr(header_end + 4);
  if (headers.find("transfer-encoding: chunked") != std::string::npos) {
    response.body = Dechunk(response.body);
  }
  return response;
}

/** Returns the text of the first <tag>...</tag> (or <prefix:tag>) at or after from; empty if none.
 */
std::string Element(const std::string& xml, const std::string& tag, size_t from = 0) {
  size_t at = from;
  while ((at = xml.find(tag, at)) != std::string::npos) {
    const size_t after = at + tag.size();
    size_t open = at;  // Back over a namespace prefix to the '<'.
    if (open > 0 && xml[open - 1] == ':') {
      --open;
      while (open > 0 && (std::isalnum(static_cast<u8>(xml[open - 1])) || xml[open - 1] == '_' ||
                          xml[open - 1] == '-')) {
        --open;
      }
    }
    if (open > 0 && xml[open - 1] == '<' && after < xml.size() &&
        (xml[after] == '>' || xml[after] == ' ' || xml[after] == '\t')) {
      const size_t text = xml.find('>', after);
      const size_t close = text == std::string::npos ? text : xml.find("</", text);
      if (close == std::string::npos) {
        return {};
      }
      return xml.substr(text + 1, close - text - 1);
    }
    at = after;
  }
  return {};
}

std::string Trim(std::string text) {
  while (!text.empty() && std::isspace(static_cast<u8>(text.back()))) {
    text.pop_back();
  }
  size_t start = 0;
  while (start < text.size() && std::isspace(static_cast<u8>(text[start]))) {
    ++start;
  }
  return text.substr(start);
}

/** A SOAP action on the gateway's service: the response, or nullopt when it did not answer. */
std::optional<HttpResponse> Soap(const Gateway& gateway, const std::string& action,
                                 const std::string& arguments) {
  const std::string body =
      "<?xml version=\"1.0\"?>\r\n"
      "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
      "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:" +
      action + " xmlns:u=\"" + gateway.service_type + "\">" + arguments + "</u:" + action +
      "></s:Body></s:Envelope>\r\n";
  const std::string headers = "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" +
                              gateway.service_type + "#" + action + "\"\r\n";
  return Http(gateway.control_url, "POST", headers, body);
}

/** A SOAP response's result: 0, the UPnP error code, or -1. */
int SoapResult(const std::optional<HttpResponse>& response) {
  if (!response) {
    return -1;
  }
  if (response->status == 200) {
    return 0;
  }
  const std::string code = Element(response->body, "errorCode");
  return code.empty() ? -1 : std::atoi(code.c_str());
}

std::string Dotted(u32 address) {
  return std::to_string(address >> 24) + "." + std::to_string((address >> 16) & 0xFF) + "." +
         std::to_string((address >> 8) & 0xFF) + "." + std::to_string(address & 0xFF);
}

std::string EscapeXml(const std::string& text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '&':
        out += "&amp;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

}  // namespace

std::vector<std::string> Discover(u32 timeout_ms, const std::atomic<bool>* stop, u32 address,
                                  u16 port) {
  std::vector<std::string> locations;
  const Sockets sockets;
  NativeSocket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) {
    return locations;
  }
  if (!BindForTarget(s, address)) {
    CloseNative(s);
    return locations;
  }
  const unsigned char ttl = 2;
  setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = htonl(address);
  to.sin_port = htons(port);
  for (const char* target : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                             "urn:schemas-upnp-org:device:InternetGatewayDevice:2"}) {
    const std::string search =
        "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: " +
        std::string(target) + "\r\n\r\n";
    ::sendto(s, search.data(), static_cast<int>(search.size()), 0, reinterpret_cast<sockaddr*>(&to),
             sizeof(to));
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  char buffer[2048];
  while (!(stop && stop->load())) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          deadline - std::chrono::steady_clock::now())
                          .count();
    if (left <= 0) {
      break;
    }
    if (!WaitSocket(s, false, static_cast<u32>(std::min<i64>(left, 200)))) {
      continue;
    }
    const int n = ::recv(s, buffer, sizeof(buffer) - 1, 0);
    if (n <= 0) {
      continue;
    }
    const std::string reply(buffer, static_cast<size_t>(n));
    const size_t at = Lower(reply).find("\r\nlocation:");
    if (at == std::string::npos) {
      continue;
    }
    const size_t value = at + 11;
    const size_t line_end = reply.find("\r\n", value);
    const std::string location = Trim(reply.substr(value, line_end - value));
    // Only routers inside the LAN.
    const u32 router = UrlAddress(location);
    if (!router || !IsPrivate(router)) {
      continue;
    }
    if (std::ranges::find(locations, location) == locations.end()) {
      locations.push_back(location);
    }
  }
  CloseNative(s);
  return locations;
}

std::optional<Gateway> ReadGateway(const std::string& location) {
  const auto response = Http(location, "GET", "", "");
  if (!response || response->status != 200) {
    return std::nullopt;
  }
  const std::string& xml = response->body;
  Gateway gateway;
  gateway.name = Trim(Element(xml, "friendlyName"));
  std::string base = Trim(Element(xml, "URLBase"));
  if (base.empty()) {
    base = location;
  }
  std::string host, path;
  u16 port = 0;
  if (!SplitUrl(base, &host, &port, &path)) {
    return std::nullopt;
  }
  const std::string root = "http://" + host + ":" + std::to_string(port);
  for (const char* kind : {"WANIPConnection", "WANPPPConnection"}) {
    size_t at = 0;
    while ((at = xml.find("<service>", at)) != std::string::npos) {
      const size_t end = xml.find("</service>", at);
      if (end == std::string::npos) {
        break;
      }
      const std::string service = xml.substr(at, end - at);
      at = end;
      const std::string type = Trim(Element(service, "serviceType"));
      const std::string control = Trim(Element(service, "controlURL"));
      if (type.find(kind) == std::string::npos || control.empty()) {
        continue;
      }
      gateway.service_type = type;
      if (Lower(control.substr(0, 7)) == "http://") {
        gateway.control_url = control;
      } else if (control[0] == '/') {
        gateway.control_url = root + control;
      } else {
        const size_t last = path.rfind('/');
        gateway.control_url = root + path.substr(0, last + 1) + control;
      }
      return gateway;
    }
  }
  return std::nullopt;
}

std::optional<u32> ExternalAddress(const Gateway& gateway) {
  const auto response = Soap(gateway, "GetExternalIPAddress", "");
  if (!response || response->status != 200) {
    return std::nullopt;
  }
  const u32 address = ParseAddress(Trim(Element(response->body, "NewExternalIPAddress")));
  if (!address) {
    return std::nullopt;
  }
  return address;
}

u32 LocalAddressTowards(const Gateway& gateway) {
  std::string host, path;
  u16 port = 0;
  const u32 router = UrlAddress(gateway.control_url);
  if (!router || !IsPrivate(router) || !SplitUrl(gateway.control_url, &host, &port, &path)) {
    return 0;
  }
  const Sockets sockets;
  NativeSocket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kNoSocket) {
    return 0;
  }
  // A connected datagram socket sends nothing: the system only picks the route's address.
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = htonl(router);
  to.sin_port = htons(port);
  u32 local = 0;
  if (BindForTarget(s, router) && ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) {
    sockaddr_in self{};
    AddressLength size = sizeof(self);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&self), &size) == 0) {
      local = ntohl(self.sin_addr.s_addr);
    }
  }
  CloseNative(s);
  return local;
}

int AddPortMapping(const Gateway& gateway, u16 port, u32 local, u32 lease_seconds,
                   const std::string& description) {
  const std::string arguments =
      "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
      "</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" + std::to_string(port) +
      "</NewInternalPort><NewInternalClient>" + Dotted(local) +
      "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>" +
      EscapeXml(description) + "</NewPortMappingDescription><NewLeaseDuration>" +
      std::to_string(lease_seconds) + "</NewLeaseDuration>";
  return SoapResult(Soap(gateway, "AddPortMapping", arguments));
}

int DeletePortMapping(const Gateway& gateway, u16 port) {
  const std::string arguments = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" +
                                std::to_string(port) +
                                "</NewExternalPort><NewProtocol>UDP</NewProtocol>";
  return SoapResult(Soap(gateway, "DeletePortMapping", arguments));
}

bool IsPrivate(u32 address) {
  const u32 b1 = address >> 24;
  const u32 b2 = (address >> 16) & 0xFF;
  return b1 == 10 || b1 == 127 || (b1 == 172 && b2 >= 16 && b2 <= 31) || (b1 == 192 && b2 == 168) ||
         (b1 == 100 && b2 >= 64 && b2 <= 127) || (b1 == 169 && b2 == 254);
}

std::string Masked(u32 address) {
  return std::to_string(address >> 24) + ".x.x.x";
}

PortMapping::PortMapping(u16 port, std::string description, std::string location)
    : port_(port), description_(std::move(description)), location_(std::move(location)) {
  thread_ = std::thread([this] { Run(); });
}

PortMapping::~PortMapping() {
  Release();
}

bool PortMapping::Wait(u32 seconds) {
  std::unique_lock lock(mutex_);
  return !cv_.wait_for(lock, std::chrono::seconds(seconds), [this] { return stop_.load(); });
}

void PortMapping::Run() {
  std::vector<std::string> locations;
  if (!location_.empty()) {
    locations.push_back(location_);
  } else {
    locations = Discover(3000, &stop_);
  }
  std::optional<Gateway> gateway;
  for (const std::string& location : locations) {
    if (stop_) {
      return;
    }
    if ((gateway = ReadGateway(location))) {
      break;
    }
  }
  if (stop_) {
    return;
  }
  if (!gateway) {
    REXXAM_INFO(
        "online: UPnP: no router answered{} (UPnP off on it, or none), friends over the internet "
        "need its UDP port {} forwarded to this PC by hand",
        locations.empty() ? "" : " with a WAN connection", port_);
    state_ = State::kNoRouter;
    return;
  }
  const std::string name =
      gateway->name.empty() ? std::string("the router") : "\"" + gateway->name + "\"";
  const std::optional<u32> external = ExternalAddress(*gateway);
  if (external && IsPrivate(*external)) {
    REXXAM_WARN(
        "online: UPnP: {}'s internet address is private ({}): the internet provider shares one "
        "address among its customers (carrier-grade NAT), or another router is in front of it. "
        "Friends cannot join this PC from the internet, with the port forwarded or not: one of "
        "them hosts, or Steam (kernel.online_steam), or a virtual network (ZeroTier, Tailscale, "
        "Radmin VPN)",
        name, Masked(*external));
    state_ = State::kBehindNat;
    return;
  }
  const u32 local = LocalAddressTowards(*gateway);
  if (!local) {
    REXXAM_WARN("online: UPnP: this PC's address towards {} not found, nothing mapped", name);
    state_ = State::kRefused;
    return;
  }
  u32 lease = kLeaseSeconds;
  int result = AddPortMapping(*gateway, port_, local, lease, description_);
  if (result == 725) {  // OnlyPermanentLeasesSupported
    lease = 0;
    result = AddPortMapping(*gateway, port_, local, lease, description_);
  }
  if (result != 0) {
    if (result == 718) {
      REXXAM_WARN(
          "online: UPnP: {} already forwards UDP port {} to another device (another PC "
          "hosting?), friends over the internet reach that one; choose another port "
          "(kernel.online_port) on one of them",
          name, port_);
    } else {
      REXXAM_WARN(
          "online: UPnP: {} {} the forwarding of UDP port {}{}, friends over the internet need it "
          "forwarded to this PC by hand",
          name, result < 0 ? "did not answer" : "refused", port_,
          result < 0 ? std::string() : " (UPnP error " + std::to_string(result) + ")");
    }
    state_ = State::kRefused;
    return;
  }
  {
    std::lock_guard lock(mutex_);
    gateway_ = *gateway;
  }
  lease_ = lease;
  state_ = State::kMapped;
  REXXAM_INFO(
      "online: UPnP: {} forwards UDP port {} to this PC ({}:{}){}; friends over the internet join "
      "its {} address{}",
      name, port_, Dotted(local), port_,
      lease ? ", renewed every " + std::to_string(lease / 120) + " minutes" : std::string(),
      external ? "public" : "internet",
      external ? " (" + Masked(*external) + "), port " + std::to_string(port_) : std::string());
  // Renewed at half the lease while the title hosts (a permanent one needs nothing).
  u32 wait = lease / 2;
  while (lease && Wait(wait)) {
    const int renewed = AddPortMapping(*gateway, port_, local, lease, description_);
    if (renewed != 0) {
      REXXAM_WARN(
          "online: UPnP: renewing the forwarding of UDP port {} failed ({}), tried again in a "
          "minute",
          port_, renewed);
      wait = 60;
    } else {
      wait = lease / 2;
    }
  }
}

void PortMapping::Release() {
  {
    std::lock_guard lock(mutex_);
    if (stop_) {
      return;
    }
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  if (state_ == State::kMapped) {
    const int result = DeletePortMapping(gateway_, port_);
    if (result == 0) {
      REXXAM_INFO("online: UPnP: UDP port {} no longer forwarded", port_);
    } else {
      REXXAM_WARN(
          "online: UPnP: the forwarding of UDP port {} could not be removed ({}), it ends with its "
          "lease",
          port_, result);
    }
    state_ = State::kReleased;
  }
}

}  // namespace rex::xam::online::upnp
