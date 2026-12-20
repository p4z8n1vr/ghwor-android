/**
 * @file        xam/online/virtual_socket.cpp
 * @brief       Online play: a title's datagram socket on the virtual network (virtual_socket.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 90).
 */

#include "xam/online/virtual_socket.h"

#include <algorithm>
#include <cstring>

namespace rex::xam::online {

namespace {

/** The broadcast address: a system link broadcast reaches nobody online. */
constexpr u32 kBroadcast = 0xFFFFFFFF;

}  // namespace

VirtualSocket::VirtualSocket(VirtualNet* net, rex::platform::Event& readable)
    : net_(net),
      readable_(readable),
      closed_event_(rex::platform::Event::CreateManualResetEvent(false)) {}

VirtualSocket::~VirtualSocket() {
  Close();
}

u32 VirtualSocket::Bind(u16 port) {
  std::lock_guard lock(bind_mutex_);
  if (bound_) {
    return kWSAEINVAL;
  }
  {
    std::lock_guard state(mutex_);
    if (closed_) {
      return kWSAEINVAL;
    }
  }
  if (net_ && !net_->Bind(this, &port)) {
    return kWSAEADDRINUSE;
  }
  port_ = port;
  bound_ = true;
  return 0;
}

bool VirtualSocket::IsBound() const {
  std::lock_guard lock(bind_mutex_);
  return bound_;
}

u16 VirtualSocket::GetPort() const {
  std::lock_guard lock(bind_mutex_);
  return bound_ ? port_ : 0;
}

void VirtualSocket::SetPeer(u32 in_addr, u16 port) {
  std::lock_guard lock(mutex_);
  peer_ = std::pair{in_addr, port};
}

std::optional<std::pair<u32, u16>> VirtualSocket::GetPeer() const {
  std::lock_guard lock(mutex_);
  return peer_;
}

int VirtualSocket::Receive(u8* buf, u32 buf_len, u32* src_in_addr, u16* src_port, u32* error) {
  std::lock_guard lock(mutex_);
  if (receive_shut_down_ || closed_) {
    *error = kWSAESHUTDOWN;
    return -1;
  }
  if (queue_.empty()) {
    *error = kWSAEWOULDBLOCK;
    return -1;
  }
  Datagram datagram = std::move(queue_.front());
  queue_.pop_front();
  UpdateReadableLocked();
  *src_in_addr = datagram.src_in_addr;
  *src_port = datagram.src_port;
  const u32 size = static_cast<u32>(datagram.data.size());
  std::memcpy(buf, datagram.data.data(), std::min(size, buf_len));
  if (size > buf_len) {
    // As a real datagram socket: the start of it, and WSAEMSGSIZE.
    *error = kWSAEMSGSIZE;
    return -1;
  }
  return static_cast<int>(size);
}

bool VirtualSocket::HasDatagram() const {
  std::lock_guard lock(mutex_);
  return !queue_.empty();
}

bool VirtualSocket::IsReadable() const {
  std::lock_guard lock(mutex_);
  return !queue_.empty() || receive_shut_down_ || closed_;
}

u32 VirtualSocket::GetNextSize() const {
  std::lock_guard lock(mutex_);
  return queue_.empty() ? 0 : static_cast<u32>(queue_.front().data.size());
}

int VirtualSocket::SendTo(u32 dst_in_addr, u16 dst_port, const u8* data, u32 size, u32* error) {
  {
    std::lock_guard lock(mutex_);
    if (send_shut_down_ || closed_) {
      *error = kWSAESHUTDOWN;
      return -1;
    }
  }
  u16 port = 0;
  {
    std::lock_guard lock(bind_mutex_);
    if (!bound_) {
      // A socket sending before bind() gets a port, as a real one does.
      if (!net_ || net_->Bind(this, &port)) {
        port_ = port;
        bound_ = true;
      }
    }
    port = port_;
  }
  if (dst_in_addr == kBroadcast) {
    return static_cast<int>(size);
  }
  if (!net_) {
    // No network: the datagram goes nowhere, as one sent where nobody listens.
    return static_cast<int>(size);
  }
  const int sent = net_->SendTo(port, dst_in_addr, dst_port, data, size);
  if (sent < 0) {
    *error = size > VirtualNet::kMaxDatagram ? kWSAEMSGSIZE : kWSAEHOSTUNREACH;
  }
  return sent;
}

void VirtualSocket::Shutdown(int how) {
  std::lock_guard lock(mutex_);
  if (how == 0 || how == 2) {
    receive_shut_down_ = true;
  }
  if (how == 1 || how == 2) {
    send_shut_down_ = true;
  }
  UpdateReadableLocked();
}

void VirtualSocket::Close() {
  {
    std::lock_guard lock(bind_mutex_);
    if (bound_) {
      // No delivery to this socket after it: they come under the network's lock.
      if (net_) {
        net_->Unbind(this, port_);
      }
      bound_ = false;
    }
  }
  std::lock_guard lock(mutex_);
  closed_ = true;
  queue_.clear();
  UpdateReadableLocked();
  if (closed_event_) {
    closed_event_->Set();
  }
}

void VirtualSocket::SetOption(u32 level, u32 name, u32 value) {
  std::lock_guard lock(mutex_);
  options_[{level, name}] = value;
}

std::optional<u32> VirtualSocket::GetOption(u32 level, u32 name) const {
  std::lock_guard lock(mutex_);
  const auto it = options_.find({level, name});
  return it == options_.end() ? std::nullopt : std::optional<u32>(it->second);
}

void VirtualSocket::Deliver(u32 src_in_addr, u16 src_port, const u8* data, size_t size) {
  std::lock_guard lock(mutex_);
  if (closed_) {
    return;
  }
  while (queue_.size() >= kMaxQueued) {
    queue_.pop_front();
  }
  queue_.push_back({src_in_addr, src_port, std::vector<u8>(data, data + size)});
  UpdateReadableLocked();
}

void VirtualSocket::UpdateReadableLocked() {
  // The readable event and IsReadable agree: a wait for it never spins.
  if (!queue_.empty() || receive_shut_down_ || closed_) {
    readable_.Set();
  } else {
    readable_.Reset();
  }
}

}  // namespace rex::xam::online
