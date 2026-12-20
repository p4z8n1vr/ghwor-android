/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include <rex/chrono.h>
#include "xam/xam_ui.h"
#include <rex/kernel/xboxkrnl.h>
#include <rex/logging/log_category.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/platform/socket.h>
#include <rex/ppc/hook.h>
#include <rex/kernel/object/object_pin.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/thread_registry.h>
#include <rex/types.h>
#include <rex/string/text.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/object.h>
#include "xam/socket_object.h"
#include <rex/kernel/thread_state.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/platform/sync.h>
#include <rex/kernel/types/status.h>
#include <rex/kernel/heap.h>
#include "xam/argument_check.h"
#include "xam/online/virtual_net.h"
#include "xam/online/virtual_socket.h"
#include "xam/xam_module.h"
#include "xam/online/xnet_types.h"
#include "xam/stub_log.h"
#include "xam/xam_bodies.h"
#include "xam/xam_state.h"

#if REX_PLATFORM_WIN32
// Must be included last, it expects windows.h to be included before it.
// NOLINTNEXTLINE(bugprone-reserved-identifier): Windows SDK macro name
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#elif REX_PLATFORM_LINUX || REX_PLATFORM_MAC
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#endif

namespace rex {
namespace xam {

constexpr u32 kWSAEINTR = 0x2714;
constexpr u32 kWSAEACCES = 0x271D;
constexpr u32 kWSAEFAULT = 0x271E;
constexpr u32 kWSAEINVAL = 0x2726;
constexpr u32 kWSAENOTSOCK = 0x2736;
constexpr u32 kWSAENOPROTOOPT = 0x277A;
constexpr u32 kWSAEWOULDBLOCK = 0x2733;
constexpr u32 kWSAECANCELLED = 0x2777;
constexpr u32 kWSAIOIncomplete = 996;
constexpr u32 kWSAIOPending = 997;
using namespace rex::kernel;

namespace {

kernel::ICallingThread& CurrentThread() {
  return *CurrentTitle().threads.GetCallingThread();
}

/** Returns the socket the title names by its number (SocketObject::GuestNumber), or none. */
Pinned<SocketObject> GetSocket(u32 socket_handle) {
  auto socket = CurrentTitle().objects.Get<SocketObject>(SocketObject::HandleFor(socket_handle));
  if (!socket || socket->closed) {
    CurrentThread().SetLastError(kWSAENOTSOCK);
    return {};
  }
  return socket;
}

u32 CallError(const SocketObject& socket) {
  return socket.closed ? kWSAEINTR : rex::platform::GetSocketError();
}

u32 OptionError(const SocketObject& socket, kernel::X_STATUS status) {
  switch (status) {
    case kernel::X_STATUS_NOT_SUPPORTED:
      return kWSAENOPROTOOPT;
    case kernel::X_STATUS_INVALID_PARAMETER_1:
      return kWSAEINVAL;
    case kernel::X_STATUS_BUFFER_TOO_SMALL:
    case kernel::X_STATUS_INVALID_PARAMETER:
      return kWSAEFAULT;
    default:
      return CallError(socket);
  }
}

void SetCallError(const SocketObject& socket) {
  CurrentThread().SetLastError(CallError(socket));
}

/** 127.0.0.1, in host order. */
constexpr u32 kLoopbackAddress = 0x7F000001;

bool IsValidNameLength(u32 name_len) {
  return name_len >= sizeof(XSOCKADDR_IN) && name_len <= kMaxSocketLength;
}

bool InGuestRange(kernel::ISystemHeap& heap, u32 address, u32 length) {
  if (length == 0) {
    return true;
  }
  const u32 last = address + length - 1;
  return address != 0 && last >= address && heap.IsAddressMapped(address) &&
         heap.IsAddressMapped(last);
}

void StoreFrom(GuestPtrT<XSOCKADDR_IN> from_ptr, MappedU32 from_len, const ReceiveResult& result) {
  if (!from_ptr || !from_len) {
    return;
  }
  XSOCKADDR_IN from{};
  from.sin_family = result.from.sin_family;
  from.sin_port = result.from.sin_port;
  from.sin_addr = result.from.sin_addr;
  std::memcpy(from_ptr.GetHostPtr(), &from, std::min<u32>(*from_len, sizeof(from)));
  *from_len = result.from_len;
}

kernel::X_STATUS SetGuestEvent(kernel::X_HANDLE handle) {
  auto event = CurrentTitle().objects.Get<kernel::IGuestEvent>(handle);
  if (!event) {
    return kernel::X_STATUS_INVALID_HANDLE;
  }
  event->Set();
  return kernel::X_STATUS_SUCCESS;
}

/** Online play: the virtual network (kernel.online_play), null when it is off. */
online::VirtualNet* OnlineNet() {
  return CurrentXAM().GetOnlineNet();
}

}  // namespace

enum : u8 {
  kXNCallerInvalid = 0x0,
  kXNCallerTitle = 0x1,
  kXNCallerSysApp = 0x2,
  kXNCallerXBDM = 0x3,
  kXNCallerTest = 0x4,
  kNumXNCallerTypes = 0x4,
};

using online::XNADDR;
using online::XNQOS;
using online::XNQOSINFO;

struct XNDNS {
  be_i32 status;
  be_u32 cina;
  in_addr aina[8];
};

struct Xsockaddr_t {
  be_u16 sa_family;
  char sa_data[14];
};

struct X_WSADATA {
  be_u16 version;
  be_u16 version_high;
  char description[256 + 1];
  char system_status[128 + 1];
  be_u16 max_sockets;
  be_u16 max_udpdg;
  be_u32 vendor_info_ptr;
};

struct XWSABUF {
  be_u32 len;
  be_u32 buf_ptr;
};

struct XWSAOVERLAPPED {
  be_u32 internal;
  be_u32 internal_high;
  union {
    struct {
      be_u32 low;
      be_u32 high;
    } offset;  // Named because GCC rejects members with constructors in an anonymous struct.
    be_u32 pointer;
  };
  be_u32 event_handle;
};

struct XNetStartupParams {
  u8 cfgSizeOfStruct;
  u8 cfgFlags;
  u8 cfgSockMaxDgramSockets;
  u8 cfgSockMaxStreamSockets;
  u8 cfgSockDefaultRecvBufsizeInK;
  u8 cfgSockDefaultSendBufsizeInK;
  u8 cfgKeyRegMax;
  u8 cfgSecRegMax;
  u8 cfgQosDataLimitDiv4;
  u8 cfgQosProbeTimeoutInSeconds;
  u8 cfgQosProbeRetries;
  u8 cfgQosSrvMaxSimultaneousResponses;
  u8 cfgQosPairWaitTimeInSeconds;
};

static_assert(sizeof(XNetStartupParams) == 13);

u32 NetDll_XNetStartup_entry([[maybe_unused]] u32 caller, GuestPtrT<XNetStartupParams> params) {
  if (params) {
    REX_ASSERT(params->cfgSizeOfStruct == sizeof(XNetStartupParams));
    std::memcpy(CurrentXAM().GetNetStartupParams().data(), params, sizeof(XNetStartupParams));
  }

  return 0;
}

u32 NetDll_XNetCleanup_entry([[maybe_unused]] u32 caller, [[maybe_unused]] MappedVoid params) {
  return 0;
}

u32 NetDll_XNetGetOpt_entry(u32 one, u32 option_id, MappedVoid buffer_ptr, MappedU32 buffer_size) {
  REX_ASSERT(one == 1);
  switch (option_id) {
    case 1:
      if (*buffer_size < sizeof(XNetStartupParams)) {
        *buffer_size = sizeof(XNetStartupParams);
        // WSAEMSGSIZE
        return 0x2738;
      }
      std::memcpy(buffer_ptr, CurrentXAM().GetNetStartupParams().data(), sizeof(XNetStartupParams));
      return 0;
    default:
      REX_XAM_STUB("NetDll_XNetGetOpt: option {}", option_id);
      // WSAEINVAL
      return 0x2726;
  }
}

u32 NetDll_XNetRandom_entry([[maybe_unused]] u32 caller, MappedVoid buffer_ptr, u32 length) {
  // Random bytes, as the console gives. Xenia filled the buffer with 0xBB ("constant values: this
  // makes replicating things easier"), so every caller got the same bytes: The Beatles: Rock Band
  // makes its users' GUIDs from them, its pool of remote users then matched the local player's band
  // slot, and its song list waited for their song sync forever (an empty screen after the band's
  // Start in Quickplay).
  if (!buffer_ptr || !length) {
    return 0;
  }
  std::random_device random;
  auto* bytes = static_cast<u8*>(static_cast<void*>(buffer_ptr));
  for (u32 i = 0; i < length; ++i) {
    bytes[i] = static_cast<u8>(random());
  }
  return 0;
}

u32 NetDll_WSAStartup_entry([[maybe_unused]] u32 caller, u16 version,
                            GuestPtrT<X_WSADATA> data_ptr) {
#if REX_PLATFORM_WIN32
  WSADATA wsa_data;
  ZeroMemory(&wsa_data, sizeof(WSADATA));
  int ret = WSAStartup(version, &wsa_data);

  if (data_ptr) {
    data_ptr->version = wsa_data.wVersion;
    data_ptr->version_high = wsa_data.wHighVersion;
    std::memcpy(&data_ptr->description, wsa_data.szDescription, 0x100);
    std::memcpy(&data_ptr->system_status, wsa_data.szSystemStatus, 0x80);
    data_ptr->max_sockets = wsa_data.iMaxSockets;
    data_ptr->max_udpdg = wsa_data.iMaxUdpDg;
  }
#else
  int ret = 0;
  if (data_ptr) {
    data_ptr->version = version;
    data_ptr->description[0] = '\0';
    data_ptr->system_status[0] = '\0';
    data_ptr->max_sockets = 100;
    data_ptr->max_udpdg = 1024;
  }
#endif

  return ret;
}

u32 NetDll_WSACleanup_entry([[maybe_unused]] u32 caller) {
  return 0;
}

u32 NetDll_WSAGetLastError_entry() {
  return CurrentThread().GetLastError();
}

namespace {

void CompleteReceive(GuestPtrT<XWSAOVERLAPPED> overlapped, GuestPtrT<XSOCKADDR_IN> from_ptr,
                     MappedU32 from_len, u32 event_handle, const ReceiveResult& result) {
  u32 status = 0;
  if (result.canceled) {
    status = kWSAECANCELLED;
    overlapped->internal_high = 0;
  } else if (result.received == -1) {
    status = result.error;
    overlapped->internal_high = 0;
  } else {
    overlapped->internal_high = static_cast<u32>(result.received);
    StoreFrom(from_ptr, from_len, result);
  }
  CurrentTitle().overlapped_dispatcher.Publish([&] {
    overlapped->internal.Store(status, std::memory_order_release);
    if (event_handle) {
      if (auto event = CurrentTitle().objects.Get<kernel::IGuestEvent>(event_handle)) {
        event->Set();
      }
    }
  });
}

}  // namespace

/**
 * Receives a datagram into buffer 0, at once or overlapped.
 *
 * @param socket_handle The socket to receive on.
 * @param buffers The buffers, only the first is used.
 * @param buffer_count Ignored.
 * @param num_bytes_recv Receives the byte count of a receive that completes at once.
 * @param flags_ptr Receives 0 for a receive that completes at once.
 * @param from_ptr Receives the sender, at most *from_len bytes of it.
 * @param from_len The size of the sender buffer, receives the size of the sender address.
 * @param overlapped Optional overlapped block that receives the result, and whose event is set.
 * @param completion_routine Ignored.
 * @return 0 when the receive completed, -1 with the last error set otherwise, kWSAIOPending for
 * a receive that completes later.
 */
u32 NetDll_WSARecvFrom_entry([[maybe_unused]] u32 caller, u32 socket_handle,
                             GuestPtrT<XWSABUF> buffers, [[maybe_unused]] u32 buffer_count,
                             MappedU32 num_bytes_recv, MappedU32 flags_ptr,
                             GuestPtrT<XSOCKADDR_IN> from_ptr, MappedU32 from_len,
                             GuestPtrT<XWSAOVERLAPPED> overlapped,
                             [[maybe_unused]] MappedVoid completion_routine) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }
  if (!buffers || !InGuestRange(CurrentTitle().heap, buffers->buf_ptr, buffers->len)) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }
  u8* buf = CurrentTitle().membase.TranslateVirtual<u8*>(buffers->buf_ptr);
  const u32 buf_len = buffers->len;

  ReceiveResult result;
  if (!overlapped) {
    result.received = socket->RecvFrom(buf, buf_len, 0, &result.from, &result.from_len);
    if (result.received == -1) {
      SetCallError(*socket);
      return -1;
    }
  } else {
    result = socket->TryRecvFrom(buf, buf_len, 0);
    if (result.would_block) {
      const u32 event_handle = overlapped->event_handle;
      overlapped->internal_high = 0;
      overlapped->internal.Store(kWSAIOIncomplete, std::memory_order_release);
      if (event_handle) {
        if (auto event = CurrentTitle().objects.Get<kernel::IGuestEvent>(event_handle)) {
          event->Reset();
        }
      }
      auto complete = [overlapped, from_ptr, from_len, event_handle](const ReceiveResult& outcome) {
        CompleteReceive(overlapped, from_ptr, from_len, event_handle, outcome);
      };
      const bool started =
          socket->StartReceive(CurrentTitle().objects,
                               CurrentTitle().objects.Get(SocketObject::HandleFor(socket_handle)),
                               buf, buf_len, 0, std::move(complete));
      CurrentThread().SetLastError(started ? kWSAIOPending : kWSAEWOULDBLOCK);
      return -1;
    }
    if (result.received == -1) {
      CurrentThread().SetLastError(result.error);
      return -1;
    }
  }
  if (num_bytes_recv) {
    *num_bytes_recv = static_cast<u32>(result.received);
  }
  if (flags_ptr) {
    *flags_ptr = 0;
  }
  if (overlapped) {
    CompleteReceive(overlapped, from_ptr, from_len, overlapped->event_handle, result);
  } else {
    StoreFrom(from_ptr, from_len, result);
  }
  return 0;
}

/**
 * Cancels the pending overlapped receive of a socket, which then reports WSAECANCELLED.
 *
 * @param socket_handle The socket to cancel the receive on.
 * @return 0, or -1 with the last error set for a handle that is not a socket.
 */
u32 NetDll_WSACancelOverlappedIO_entry([[maybe_unused]] u32 caller, u32 socket_handle) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }
  socket->CancelReceive();
  return 0;
}

/**
 * Sends the buffers as one datagram.
 *
 * For a VDP socket, buffer 0 holds the title data length and buffer 1 the unencrypted title data.
 *
 * @param socket_handle The socket to send on.
 * @param buffers The buffers to send.
 * @param num_bytes_sent Receives the byte count.
 * @param flags The flags passed to the socket send.
 * @param to_ptr The destination address.
 * @param to_len The size of the destination address.
 * @param overlapped Optional overlapped block that receives the result, and whose event is set.
 * @param completion_routine Ignored.
 * @return 0 on success, -1 with the last error set on failure.
 */
u32 NetDll_WSASendTo_entry([[maybe_unused]] u32 caller, u32 socket_handle,
                           GuestPtrT<XWSABUF> buffers, u32 num_buffers, MappedU32 num_bytes_sent,
                           u32 flags, GuestPtrT<XSOCKADDR_IN> to_ptr, u32 to_len,
                           GuestPtrT<XWSAOVERLAPPED> overlapped,
                           [[maybe_unused]] MappedVoid completion_routine) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  // The socket layer takes one buffer, so combine the guest buffers.
  std::vector<u8> combined_buffer_mem;
  u32 combined_buffer_size = 0;
  u32 combined_buffer_offset = 0;
  for (u32 i = 0; i < num_buffers; i++) {
    combined_buffer_size += buffers[i].len;
    combined_buffer_mem.resize(combined_buffer_size);
    u8* combined_buffer = combined_buffer_mem.data();

    std::memcpy(combined_buffer + combined_buffer_offset,
                CurrentTitle().membase.TranslateVirtual(buffers[i].buf_ptr), buffers[i].len);
    combined_buffer_offset += buffers[i].len;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  const int sent =
      socket->SendTo(combined_buffer_mem.data(), combined_buffer_size, flags, &native_to, to_len);
  const u32 error = sent == -1 ? CallError(*socket) : 0;
  const u32 bytes = sent == -1 ? 0 : static_cast<u32>(sent);
  if (num_bytes_sent) {
    *num_bytes_sent = bytes;
  }
  if (overlapped) {
    overlapped->internal_high = bytes;
    CurrentTitle().overlapped_dispatcher.Publish([&] {
      overlapped->internal.Store(error, std::memory_order_release);
      if (overlapped->event_handle) {
        SetGuestEvent(overlapped->event_handle);
      }
    });
  }
  if (sent == -1) {
    CurrentThread().SetLastError(error);
    return -1;
  }
  return 0;
}

/**
 * Reports the result of an overlapped operation.
 *
 * @param socket_handle Ignored.
 * @param overlapped The overlapped block of the operation.
 * @param bytes_transferred Receives the byte count.
 * @param wait Nonzero to wait on the event of a pending operation until it completes.
 * @param flags_ptr Receives 0.
 * @return 1 when the operation succeeded, 0 with its error set as the last error otherwise.
 */
u32 NetDll_WSAGetOverlappedResult_entry([[maybe_unused]] u32 caller,
                                        [[maybe_unused]] u32 socket_handle,
                                        GuestPtrT<XWSAOVERLAPPED> overlapped,
                                        MappedU32 bytes_transferred, u32 wait,
                                        MappedU32 flags_ptr) {
  auto load_status = [&overlapped] {
    return CurrentTitle().overlapped_dispatcher.Observe(
        [&] { return overlapped->internal.Load(std::memory_order_acquire); });
  };
  u32 status = load_status();
  while (status == kWSAIOIncomplete) {
    if (!wait || !overlapped->event_handle ||
        kernel::XFAILED(CurrentTitle().threads.GetObjectWaiter().WaitGuestObject(
            overlapped->event_handle, 0, 1, 0, nullptr))) {
      CurrentThread().SetLastError(kWSAIOIncomplete);
      return 0;
    }
    status = load_status();
  }
  if (bytes_transferred) {
    *bytes_transferred = overlapped->internal_high;
  }
  if (flags_ptr) {
    *flags_ptr = 0;
  }
  if (status) {
    CurrentThread().SetLastError(status);
    return 0;
  }
  return 1;
}

u32 NetDll_WSAWaitForMultipleEvents_entry(u32 num_events, MappedU32 events, u32 wait_all,
                                          u32 timeout, u32 alertable) {
  if (num_events > 64) {
    // ERROR_INVALID_PARAMETER
    CurrentThread().SetLastError(87);
    return ~0u;
  }

  u64 timeout_wait = static_cast<u64>(-static_cast<i64>(timeout) * 10000);
  be_u32* guest_handles = events;
  const std::vector<kernel::X_HANDLE> handles(guest_handles, guest_handles + num_events);

  kernel::X_STATUS result = 0;
  do {
    result = CurrentTitle().threads.GetObjectWaiter().WaitGuestObjects(
        handles, wait_all, 6, 1, alertable, timeout != ~u32{0} ? &timeout_wait : nullptr);
  } while (result == kernel::X_STATUS_ALERTED);

  if (kernel::XFAILED(result)) {
    u32 error = kernel::xboxkrnl::RtlNtStatusToDosError(result);
    CurrentThread().SetLastError(error);
    return ~0u;
  }
  return result;
}

u32 NetDll_WSACreateEvent_entry() {
  auto added = CurrentTitle().objects.AddEvent(true, false);
  if (!added) {
    return 0;
  }
  return *added;
}

u32 NetDll_WSACloseEvent_entry(u32 event_handle) {
  kernel::X_STATUS result = kernel::ToXStatus(CurrentTitle().objects.Close(event_handle));
  if (kernel::XFAILED(result)) {
    u32 error = kernel::xboxkrnl::RtlNtStatusToDosError(result);
    CurrentThread().SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSAResetEvent_entry(u32 event_handle) {
  kernel::X_STATUS result = kernel::X_STATUS_SUCCESS;
  if (auto event = CurrentTitle().objects.Get<kernel::IGuestEvent>(event_handle)) {
    event->Reset();
  } else {
    result = kernel::X_STATUS_INVALID_HANDLE;
  }
  if (kernel::XFAILED(result)) {
    u32 error = kernel::xboxkrnl::RtlNtStatusToDosError(result);
    CurrentThread().SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSASetEvent_entry(u32 event_handle) {
  kernel::X_STATUS result = SetGuestEvent(event_handle);
  if (kernel::XFAILED(result)) {
    u32 error = kernel::xboxkrnl::RtlNtStatusToDosError(result);
    CurrentThread().SetLastError(error);
    return 0;
  }
  return 1;
}

struct XnAddrStatus {
  static const u32 kXNetGetXNAddrPending = 0x00000000;
  /** The network stack is uninitialized or no debugger was found. */
  static const u32 kXNetGetXNAddrNone = 0x00000001;
  /** The host has an Ethernet address and no IP address. */
  static const u32 kXNetGetXNAddrEthernet = 0x00000002;
  static const u32 kXNetGetXNAddrStatic = 0x00000004;
  static const u32 kXNetGetXNAddrDHCP = 0x00000008;
  static const u32 kXNetGetXNAddrPPPOE = 0x00000010;
  static const u32 kXNetGetXNAddrGateway = 0x00000020;
  static const u32 kXNetGetXNAddrDNS = 0x00000040;
  static const u32 kXNetGetXNAddrOnline = 0x00000080;
  static const u32 kXNetGetXNAddrTroubleshoot = 0x00008000;
};

u32 NetDll_XNetGetTitleXnAddr_entry([[maybe_unused]] u32 caller, GuestPtrT<XNADDR> addr_ptr) {
  if (auto* net = OnlineNet()) {
    // Signed in to Xbox Live: an address of the virtual network, online.
    net->GetTitleXnAddr(addr_ptr.GetHostPtr());
    return XnAddrStatus::kXNetGetXNAddrDHCP | XnAddrStatus::kXNetGetXNAddrGateway |
           XnAddrStatus::kXNetGetXNAddrDNS | XnAddrStatus::kXNetGetXNAddrOnline;
  }
  addr_ptr->ina = INADDR_LOOPBACK;
  addr_ptr->inaOnline = 0;
  addr_ptr->wPortOnline = 0;

  // A zero abEnet makes titles that derive random numbers from it fail.
  std::memset(addr_ptr->abEnet, 0xCC, 6);

  std::memset(addr_ptr->abOnline, 0, 20);

  return XnAddrStatus::kXNetGetXNAddrStatic;
}

u32 NetDll_XNetGetDebugXnAddr_entry([[maybe_unused]] u32 caller, GuestPtrT<XNADDR> addr_ptr) {
  addr_ptr.Zero();

  return XnAddrStatus::kXNetGetXNAddrNone;
}

u32 NetDll_XNetXnAddrToMachineId_entry([[maybe_unused]] u32 caller,
                                       [[maybe_unused]] GuestPtrT<XNADDR> addr_ptr,
                                       [[maybe_unused]] MappedU32 id_ptr) {
  // Non zero means the title is not signed in to Live.
  return 1;
}

void NetDll_XNetInAddrToString_entry([[maybe_unused]] u32 caller, u32 in_addr,
                                     MappedString string_out, u32 string_size) {
  if (OnlineNet()) {
    rex::string::CopyTruncating(string_out,
                                std::format("{}.{}.{}.{}", in_addr >> 24, (in_addr >> 16) & 0xFF,
                                            (in_addr >> 8) & 0xFF, in_addr & 0xFF),
                                string_size);
    return;
  }
  rex::string::CopyTruncating(string_out, "666.666.666.666", string_size);
}

u32 NetDll_XNetXnAddrToInAddr_entry([[maybe_unused]] u32 caller, GuestPtrT<XNADDR> xn_addr,
                                    MappedVoid xid, MappedVoid in_addr) {
  if (!xn_addr || !in_addr) {
    return 1;
  }
  if (auto* net = OnlineNet()) {
    // A peer's XNADDR (or the title's own) becomes its virtual IN_ADDR here.
    u32 ina = 0;
    const u32 result = net->XnAddrToInAddr(
        *xn_addr.GetHostPtr(), xid ? static_cast<const u8*>(xid.GetHostPtr()) : nullptr, &ina);
    if (result == 0) {
      memory::store<be_u32>(in_addr.GetHostPtr(), ina);
    }
    return result;
  }
  u32 addr = 0;
  std::memcpy(&addr, &xn_addr->inaOnline, sizeof(addr));
  if (!addr) {
    std::memcpy(&addr, &xn_addr->ina, sizeof(addr));
  }
  std::memcpy(in_addr.GetHostPtr(), &addr, sizeof(addr));
  return addr ? 0 : 1;
}

/** The reverse of XNetXnAddrToInAddr. The IN_ADDR comes by value. */
u32 NetDll_XNetInAddrToXnAddr_entry([[maybe_unused]] u32 caller, u32 in_addr,
                                    GuestPtrT<XNADDR> xn_addr, MappedVoid xid) {
  if (auto* net = OnlineNet(); net && xn_addr) {
    // The peer and the session of the security association.
    return net->InAddrToXnAddr(in_addr, xn_addr.GetHostPtr(),
                               xid ? static_cast<u8*>(xid.GetHostPtr()) : nullptr);
  }
  return 1;
}

// Online play's XNet calls below were stubs, which leave r3 as the caller's first argument:
// without online play they still do.

u32 NetDll_XNetUnregisterInAddr_entry(u32 caller, u32 in_addr) {
  if (auto* net = OnlineNet()) {
    return net->UnregisterInAddr(in_addr);
  }
  REX_XAM_STUB("NetDll_XNetUnregisterInAddr");
  return caller;
}

u32 NetDll_XNetConnect_entry(u32 caller, u32 in_addr) {
  if (auto* net = OnlineNet()) {
    return net->Connect(in_addr);
  }
  REX_XAM_STUB("NetDll_XNetConnect");
  return caller;
}

u32 NetDll_XNetGetConnectStatus_entry(u32 caller, u32 in_addr) {
  if (auto* net = OnlineNet()) {
    return net->GetConnectStatus(in_addr);
  }
  REX_XAM_STUB("NetDll_XNetGetConnectStatus");
  return caller;
}

u32 NetDll_XNetCreateKey_entry(u32 caller, MappedVoid xnkid, MappedVoid xnkey) {
  if (OnlineNet() && xnkid && xnkey) {
    // A peer session's key ID (XNET_XNKID_ONLINE_PEER in its first byte's high nibble) and key.
    std::random_device random;
    auto* kid = static_cast<u8*>(xnkid.GetHostPtr());
    auto* key = static_cast<u8*>(xnkey.GetHostPtr());
    for (size_t i = 0; i < online::kXnKidSize; ++i) {
      kid[i] = static_cast<u8>(random());
    }
    kid[0] = static_cast<u8>((kid[0] & 0x0F) | 0x80);
    for (size_t i = 0; i < online::kXnKeySize; ++i) {
      key[i] = static_cast<u8>(random());
    }
    return 0;
  }
  REX_XAM_STUB("NetDll_XNetCreateKey");
  return caller;
}

u32 NetDll_XNetRegisterKey_entry(u32 caller, MappedVoid xnkid, MappedVoid xnkey) {
  if (auto* net = OnlineNet(); net && xnkid) {
    return net->RegisterKey(static_cast<const u8*>(xnkid.GetHostPtr()),
                            xnkey ? static_cast<const u8*>(xnkey.GetHostPtr()) : nullptr);
  }
  REX_XAM_STUB("NetDll_XNetRegisterKey");
  return caller;
}

u32 NetDll_XNetUnregisterKey_entry(u32 caller, MappedVoid xnkid) {
  if (auto* net = OnlineNet(); net && xnkid) {
    return net->UnregisterKey(static_cast<const u8*>(xnkid.GetHostPtr()));
  }
  REX_XAM_STUB("NetDll_XNetUnregisterKey");
  return caller;
}

u32 NetDll_XNetSetSystemLinkPort_entry([[maybe_unused]] u32 caller, [[maybe_unused]] u32 port) {
  return 1;
}

struct XEthernetStatus {
  static const u32 kXNetEthernetLinkActive = 0x01;
  static const u32 kXNetEthernetLink100Mbps = 0x02;
  static const u32 kXNetEthernetLink10Mbps = 0x04;
  static const u32 kXNetEthernetLinkFullDuplex = 0x08;
  static const u32 kXNetEthernetLinkHalfDuplex = 0x10;
};

u32 NetDll_XNetGetEthernetLinkStatus_entry([[maybe_unused]] u32 caller) {
  // Online play: a cable in (a title may drop its online match without one: Guitar Hero:
  // Metallica checks it every frame of a client or server match). Offline: none.
  if (CurrentXAM().GetUserProfile().IsOnline()) {
    return XEthernetStatus::kXNetEthernetLinkActive | XEthernetStatus::kXNetEthernetLink100Mbps |
           XEthernetStatus::kXNetEthernetLinkFullDuplex;
  }
  return 0;
}

u32 NetDll_XNetDnsLookup_entry([[maybe_unused]] u32 caller, [[maybe_unused]] MappedString host,
                               u32 event_handle, MappedU32 pdns) {
  if (pdns) {
    auto dns_guest = CurrentTitle().heap.SystemHeapAlloc(sizeof(XNDNS));
    auto dns = CurrentTitle().membase.TranslateVirtual<XNDNS*>(dns_guest);
    // A non zero status is an error.
    dns->status = 1;
    *pdns = dns_guest;
  }
  if (event_handle) {
    auto ev = CurrentTitle().objects.Get<kernel::IGuestEvent>(event_handle);
    REX_ASSERT(static_cast<bool>(ev));
    if (ev) {
      ev->Set();
    }
  }
  return 0;
}

u32 NetDll_XNetDnsRelease_entry([[maybe_unused]] u32 caller, GuestPtrT<XNDNS> dns) {
  REX_XAM_REQUIRE_NONNULL(dns);
  CurrentTitle().heap.SystemHeapFree(dns.GetGuestAddress());
  return 0;
}

u32 NetDll_XNetQosServiceLookup_entry([[maybe_unused]] u32 caller, [[maybe_unused]] u32 flags,
                                      u32 event_handle, MappedU32 pqos) {
  // Titles read pqos even after a failure, so always set it.
  if (pqos) {
    auto qos_guest = CurrentTitle().heap.SystemHeapAlloc(sizeof(XNQOS));
    auto qos = CurrentTitle().membase.TranslateVirtual<XNQOS*>(qos_guest);
    qos->count = qos->count_pending = 0;
    *pqos = qos_guest;
  }
  if (event_handle) {
    auto ev = CurrentTitle().objects.Get<kernel::IGuestEvent>(event_handle);
    REX_ASSERT(static_cast<bool>(ev));
    if (ev) {
      ev->Set();
    }
  }
  return 0;
}

namespace {

/**
 * An XNQOS of XNetQosLookup (online play) that the virtual network's thread fills: freed by
 * XNetQosRelease, or when its last target is done if it was released before.
 */
struct QosLookupMemory {
  std::mutex mutex;
  const XAMTitle* title = nullptr;
  u32 qos = 0;
  u32 event_handle = 0;
  std::vector<u32> data_blocks;
  size_t pending = 0;
  bool released = false;
};

void FreeQosLookupMemory(QosLookupMemory& lookup) {
  for (const u32 block : lookup.data_blocks) {
    lookup.title->heap.SystemHeapFree(block);
  }
  lookup.data_blocks.clear();
  lookup.title->heap.SystemHeapFree(lookup.qos);
}

void SetTitleEvent(const XAMTitle& title, u32 event_handle) {
  if (event_handle) {
    if (auto event = title.objects.Get<kernel::IGuestEvent>(event_handle)) {
      event->Set();
    }
  }
}

/** Writes a QoS target's result into the XNQOS and reports it done. Network thread. */
void CompleteQosTarget(QosLookupMemory& lookup, size_t index, const online::QosResult& result) {
  std::lock_guard lock(lookup.mutex);
  const XAMTitle& title = *lookup.title;
  if (!lookup.released) {
    auto* qos = title.membase.TranslateVirtual<XNQOS*>(lookup.qos);
    XNQOSINFO& info = qos->info[index];
    info.xmit_count = result.probes_xmit;
    info.recv_count = result.probes_recv;
    info.rtt_min_in_msecs = result.rtt_min_ms;
    info.rtt_med_in_msecs = result.rtt_med_ms;
    info.up_bits_per_sec = result.up_bits_per_sec;
    info.down_bits_per_sec = result.down_bits_per_sec;
    if (!result.data.empty()) {
      const u32 block = title.heap.SystemHeapAlloc(static_cast<u32>(result.data.size()));
      if (block) {
        std::memcpy(title.membase.TranslateVirtual(block), result.data.data(), result.data.size());
        lookup.data_blocks.push_back(block);
        info.data_ptr = block;
        info.data_len = static_cast<u16>(result.data.size());
      }
    }
    // The flags last: the title reads a target as done when they say so.
    std::atomic_thread_fence(std::memory_order_release);
    info.flags = result.flags;
    qos->count_pending = static_cast<u32>(qos->count_pending) - 1;
  }
  if (--lookup.pending == 0) {
    if (lookup.released) {
      FreeQosLookupMemory(lookup);
    } else {
      SetTitleEvent(title, lookup.event_handle);
    }
  }
}

}  // namespace

/**
 * Probes peers' addresses for a QoS lookup (online play): the virtual network fills the XNQOS on
 * its thread as each target answers or times out, and sets the event when all are done. Title
 * servers (IN_ADDRs with service IDs) are not online: complete, never contacted.
 */
u32 NetDll_XNetQosLookup_entry(u32 caller, u32 count, MappedU32 xnaddrs, MappedU32 xnkids,
                               [[maybe_unused]] MappedU32 xnkeys, u32 ina_count,
                               [[maybe_unused]] MappedU32 inas,
                               [[maybe_unused]] MappedU32 service_ids, u32 probes,
                               [[maybe_unused]] u32 bits_per_sec, [[maybe_unused]] u32 flags,
                               u32 event_handle, MappedU32 qos_out) {
  auto* net = OnlineNet();
  if (!net) {
    REX_XAM_STUB("NetDll_XNetQosLookup");
    return caller;
  }
  if (!qos_out) {
    return kernel::X_ERROR_INVALID_PARAMETER;
  }
  const XAMTitle& title = CurrentTitle();
  const u32 total = count + ina_count;
  const u32 size =
      static_cast<u32>(offsetof(XNQOS, info) + sizeof(XNQOSINFO) * std::max<u32>(total, 1));
  const u32 qos_guest = title.heap.SystemHeapAlloc(size);
  if (!qos_guest) {
    return kernel::X_ERROR_NOT_ENOUGH_MEMORY;
  }
  auto* qos = title.membase.TranslateVirtual<XNQOS*>(qos_guest);
  std::memset(qos, 0, size);
  qos->count = total;
  qos->count_pending = count;
  for (u32 i = count; i < total; ++i) {
    qos->info[i].flags = online::kQosComplete;
  }
  *qos_out = qos_guest;

  auto lookup = std::make_shared<QosLookupMemory>();
  lookup->title = &title;
  lookup->qos = qos_guest;
  lookup->event_handle = event_handle;
  lookup->pending = count;
  CurrentXAM().KeepNetBlock(qos_guest, lookup);
  if (!count) {
    SetTitleEvent(title, event_handle);
    return 0;
  }
  std::vector<std::pair<XNADDR, std::array<u8, online::kXnKidSize>>> targets(count);
  for (u32 i = 0; i < count; ++i) {
    const u32 addr = xnaddrs ? static_cast<u32>(xnaddrs.GetHostPtr()[i]) : 0;
    const u32 kid = xnkids ? static_cast<u32>(xnkids.GetHostPtr()[i]) : 0;
    if (addr) {
      targets[i].first = *title.membase.TranslateVirtual<const XNADDR*>(addr);
    } else {
      std::memset(&targets[i].first, 0, sizeof(XNADDR));
    }
    if (kid) {
      std::memcpy(targets[i].second.data(), title.membase.TranslateVirtual<const u8*>(kid),
                  online::kXnKidSize);
    }
  }
  REXXAM_DEBUG("XNetQosLookup({} targets, {} probes) -> {:08X}", count, probes, qos_guest);
  net->QosLookup(targets, probes, [lookup](size_t index, const online::QosResult& result) {
    CompleteQosTarget(*lookup, index, result);
  });
  return 0;
}

u32 NetDll_XNetQosRelease_entry([[maybe_unused]] u32 caller, GuestPtrT<XNQOS> qos) {
  REX_XAM_REQUIRE_NONNULL(qos);
  // A lookup's results (online play): freed now, or by the network's thread once it is done.
  if (auto kept = CurrentXAM().TakeNetBlock(qos.GetGuestAddress())) {
    auto lookup = std::static_pointer_cast<QosLookupMemory>(kept);
    std::lock_guard lock(lookup->mutex);
    lookup->released = true;
    if (lookup->pending == 0) {
      FreeQosLookupMemory(*lookup);
    }
    return 0;
  }
  CurrentTitle().heap.SystemHeapFree(qos.GetGuestAddress());
  return 0;
}

u32 NetDll_XNetQosListen_entry([[maybe_unused]] u32 caller, MappedVoid id, MappedVoid data,
                               u32 data_size, [[maybe_unused]] u32 r7, u32 flags) {
  if (auto* net = OnlineNet(); net && id) {
    // Online play: a peer's probes for the session get the data given.
    return net->QosListen(static_cast<const u8*>(id.GetHostPtr()),
                          data ? static_cast<const u8*>(data.GetHostPtr()) : nullptr, data_size,
                          flags);
  }
  return kernel::X_ERROR_FUNCTION_FAILED;
}

u32 NetDll_inet_addr_entry(MappedString addr_ptr) {
  if (!addr_ptr) {
    return -1;
  }

  u32 addr = inet_addr(addr_ptr);
  // An empty string returns 0 instead of -1.
  if (addr == INADDR_NONE && addr_ptr.GetValue().empty()) {
    return 0;
  }

  return std::byteswap(addr);
}

u32 NetDll_socket_entry([[maybe_unused]] u32 caller, u32 af, u32 type, u32 protocol) {
  if (af > 0xFF) {
    // WSAEAFNOSUPPORT
    CurrentThread().SetLastError(0x273F);
    return -1;
  }
  if (type > 0xFF) {
    // WSAESOCKTNOSUPPORT
    CurrentThread().SetLastError(0x273C);
    return -1;
  }
  if (protocol > 0xFF) {
    // WSAEPROTONOSUPPORT
    CurrentThread().SetLastError(0x273B);
    return -1;
  }
  auto& table = CurrentTitle().objects;
  auto added = table.Emplace<SocketObject>(kernel::AddOptions{}, SocketAddressFamily(af),
                                           SocketType(type), SocketProtocol(protocol));
  if (!added) {
    CurrentThread().SetLastError(kernel::xboxkrnl::RtlNtStatusToDosError(kernel::ToXStatus(added)));
    return -1;
  }
  // Online play: a datagram socket (VDP or UDP) is a virtual one, its datagrams carried between
  // the players' titles; no real port is taken. Without online play a VDP socket (the protocol of
  // Xbox Live and system link) has nobody to reach: virtual with no network, as on a console
  // without one. Guitar Hero: Warriors of Rock's network layer (bdNet) binds one on VDP port 1000
  // at every start; as a real UDP socket it opened port 1000 on the PC (and the firewall's
  // question) for nothing. UDP and TCP sockets stay real.
  const bool datagram = SocketType(type) == kXSockDgram;
  online::VirtualNet* net = datagram ? OnlineNet() : nullptr;
  const bool offline_vdp = datagram && !net && SocketProtocol(protocol) == kXIPProtoVDP;
  kernel::X_STATUS initialized = kernel::X_STATUS_SUCCESS;
  {
    auto created = table.Get<SocketObject>(*added);
    initialized = net || offline_vdp ? created->InitializeVirtual(net) : created->Initialize();
  }
  if (kernel::XFAILED(initialized)) {
    const u32 error = rex::platform::GetSocketError();
    kernel::CloseOwned(table, *added);
    CurrentThread().SetLastError(error);
    return -1;
  }

  return SocketObject::GuestNumber(*added);
}

u32 NetDll_closesocket_entry([[maybe_unused]] u32 caller, u32 socket_handle) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  socket->CancelReceive();
  if (!socket->Cancel() || !CurrentTitle().objects.Close(SocketObject::HandleFor(socket_handle))) {
    CurrentThread().SetLastError(kWSAENOTSOCK);
    return -1;
  }
  return 0;
}

i32 NetDll_shutdown_entry([[maybe_unused]] u32 caller, u32 socket_handle, i32 how) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  auto ret = socket->Shutdown(how);
  if (ret == -1) {
    SetCallError(*socket);
  }
  return ret;
}

u32 NetDll_setsockopt_entry([[maybe_unused]] u32 caller, u32 socket_handle, u32 level, u32 optname,
                            MappedVoid optval_ptr, u32 optlen) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  kernel::X_STATUS status = socket->SetOption(level, optname, optval_ptr, optlen);
  if (kernel::XFAILED(status)) {
    CurrentThread().SetLastError(OptionError(*socket, status));
    return -1;
  }
  return 0;
}

u32 NetDll_getsockopt_entry([[maybe_unused]] u32 caller, u32 socket_handle, u32 level, u32 optname,
                            MappedVoid optval_ptr, MappedU32 optlen_ptr) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }
  if (!optval_ptr || !optlen_ptr) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  u32 optlen = *optlen_ptr;
  kernel::X_STATUS status = socket->GetOption(level, optname, optval_ptr, &optlen);
  if (kernel::XFAILED(status)) {
    CurrentThread().SetLastError(OptionError(*socket, status));
    return -1;
  }
  *optlen_ptr = optlen;
  return 0;
}

u32 NetDll_ioctlsocket_entry([[maybe_unused]] u32 caller, u32 socket_handle, u32 cmd,
                             MappedVoid arg_ptr) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  kernel::X_STATUS status = socket->IOControl(cmd, arg_ptr);
  if (kernel::XFAILED(status)) {
    SetCallError(*socket);
    return -1;
  }

  return 0;
}

u32 NetDll_bind_entry([[maybe_unused]] u32 caller, u32 socket_handle, GuestPtrT<XSOCKADDR_IN> name,
                      u32 namelen) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  N_XSOCKADDR_IN native_name(name);
  // Without online play a title's network code (Rock Band's binds a UDP socket at the song list)
  // has nobody to reach but itself, and the title's address is the loopback
  // (XNetGetTitleXnAddr): a native socket bound to every network would be a port open on the PC,
  // and Windows' firewall asks the player for each new executable. Bound to the loopback it
  // answers the title as before. Online play is told by the profile, without making the network.
  const XAMSettings& settings = GetXAMSettings();
  if (!socket->IsVirtual() && native_name.sin_family == kXAFInet && native_name.sin_addr == 0 &&
      IsValidNameLength(namelen) && !CurrentXAM().GetUserProfile().IsOnline() &&
      settings.net_loopback_without_online && settings.net_loopback_without_online->Get()) {
    native_name.sin_addr = kLoopbackAddress;
    REXXAM_INFO(
        "NetDll_bind: bound to the loopback, port {} (no online play, "
        "kernel.net_loopback_without_online)",
        static_cast<u16>(native_name.sin_port));
  }

  kernel::X_STATUS status = socket->Bind(&native_name, namelen);
  // A host can refuse a port below 1024 to a process without privileges: Linux does for every
  // address, macOS for a specific address but not for any address. Only then the port moves up.
  const u32 port = native_name.sin_port;
  if (kernel::XFAILED(status) && port > 0 && port < 1024 && IsValidNameLength(namelen) &&
      CallError(*socket) == kWSAEACCES) {
    native_name.sin_port = static_cast<u16>(port + 10000);
    REXXAM_WARN("NetDll_bind: the host refused privileged port {}, remapping to port {}", port,
                port + 10000);
    status = socket->Bind(&native_name, namelen);
  }
  if (kernel::XFAILED(status)) {
    CurrentThread().SetLastError(IsValidNameLength(namelen) ? CallError(*socket) : kWSAEFAULT);
    return -1;
  }

  return 0;
}

u32 NetDll_getsockname_entry([[maybe_unused]] u32 caller, u32 socket_handle,
                             GuestPtrT<XSOCKADDR> name_ptr, MappedU32 namelen_ptr) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }
  if (!name_ptr || !namelen_ptr || *namelen_ptr < sizeof(XSOCKADDR_IN)) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  N_XSOCKADDR native_name;
  kernel::X_STATUS status = socket->GetName(&native_name);
  if (kernel::XFAILED(status)) {
    CurrentThread().SetLastError(
        status == kernel::X_STATUS_INVALID_PARAMETER_1 ? kWSAEINVAL : CallError(*socket));
    return -1;
  }
  name_ptr->address_family = native_name.address_family;
  std::memcpy(name_ptr->sa_data, native_name.sa_data, sizeof(native_name.sa_data));
  *namelen_ptr = sizeof(XSOCKADDR_IN);
  return 0;
}

u32 NetDll_connect_entry([[maybe_unused]] u32 caller, u32 socket_handle, GuestPtrT<XSOCKADDR> name,
                         u32 namelen) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  N_XSOCKADDR native_name(name);
  kernel::X_STATUS status = socket->Connect(&native_name, namelen);
  if (kernel::XFAILED(status)) {
    CurrentThread().SetLastError(IsValidNameLength(namelen) ? CallError(*socket) : kWSAEFAULT);
    return -1;
  }

  return 0;
}

u32 NetDll_listen_entry([[maybe_unused]] u32 caller, u32 socket_handle, i32 backlog) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  kernel::X_STATUS status = socket->Listen(backlog);
  if (kernel::XFAILED(status)) {
    SetCallError(*socket);
    return -1;
  }

  return 0;
}

u32 NetDll_accept_entry([[maybe_unused]] u32 caller, u32 socket_handle,
                        GuestPtrT<XSOCKADDR> addr_ptr, MappedU32 addrlen_ptr) {
  // The address is optional, and one asked for needs room for a whole sockaddr.
  if (addr_ptr && (!addrlen_ptr || *addrlen_ptr < sizeof(XSOCKADDR))) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  N_XSOCKADDR native_addr{};
  int native_len = sizeof(N_XSOCKADDR);
  kernel::X_HANDLE new_socket = socket->Accept(&native_addr, &native_len);
  if (new_socket == kernel::kXInvalidHandleValue) {
    SetCallError(*socket);
    return -1;
  }
  if (addr_ptr) {
    addr_ptr->address_family = native_addr.address_family;
    std::memcpy(addr_ptr->sa_data, native_addr.sa_data,
                static_cast<size_t>(
                    std::clamp(native_len - 2, 0, static_cast<int>(sizeof(native_addr.sa_data)))));
    *addrlen_ptr = native_len;
  }
  return SocketObject::GuestNumber(new_socket);
}

struct x_fd_set {
  be_u32 fd_count;
};

std::span<be_u32> GetEntries(GuestPtrT<x_fd_set> set) {
  return {
      CurrentTitle().membase.TranslateVirtual<be_u32*>(set.GetGuestAddress() + sizeof(x_fd_set)),
      set->fd_count};
}

struct HostSet {
  std::vector<kernel::Pinned<SocketObject>> sockets;

  bool Load(GuestPtrT<x_fd_set> guest_set) {
    if (!guest_set) {
      return true;
    }
    for (const u32 socket_handle : GetEntries(guest_set)) {
      auto socket =
          CurrentTitle().objects.Get<SocketObject>(SocketObject::HandleFor(socket_handle));
      if (!socket || socket->closed) {
        return false;
      }
      sockets.push_back(std::move(socket));
    }
    return true;
  }

  void Watch(std::vector<rex::platform::SocketWait>& waits,
             std::vector<const SocketObject*>& owners, rex::platform::SocketReady ready) const {
    for (const kernel::Pinned<SocketObject>& socket : sockets) {
      waits.push_back(socket->GetWait(ready));
      owners.push_back(&*socket);
    }
  }

  void Store(GuestPtrT<x_fd_set> guest_set,
             std::span<const rex::platform::SocketReady> ready) const {
    if (!guest_set) {
      return;
    }
    const std::span<be_u32> entries = GetEntries(guest_set);
    u32 count = 0;
    for (size_t i = 0; i < sockets.size(); ++i) {
      if (ready[i] != rex::platform::SocketReady::kNone) {
        entries[count++] = SocketObject::GuestNumber(sockets[i].GetHandle());
      }
    }
    guest_set->fd_count = count;
  }
};

/**
 * Reports the readiness of each socket of a select without waiting: native sockets through the
 * host, virtual ones (online play) from their own state.
 *
 * @return The count of ready sockets, or -1 with GetSocketError set.
 */
int PollSocketSet(std::span<const SocketObject* const> owners,
                  std::span<const rex::platform::SocketWait> waits,
                  std::span<rex::platform::SocketReady> ready) {
  std::vector<rex::platform::SocketWait> native;
  std::vector<size_t> native_index;
  int count = 0;
  for (size_t i = 0; i < waits.size(); ++i) {
    if (owners[i]->IsVirtual()) {
      ready[i] = owners[i]->PollVirtual(waits[i].ready);
      count += ready[i] != rex::platform::SocketReady::kNone ? 1 : 0;
    } else {
      native.push_back(waits[i]);
      native_index.push_back(i);
    }
  }
  if (native.empty()) {
    return count;
  }
  std::vector<rex::platform::SocketReady> native_ready(native.size());
  const int polled = rex::platform::PollSockets(native, native_ready);
  if (polled == -1) {
    return -1;
  }
  for (size_t k = 0; k < native.size(); ++k) {
    ready[native_index[k]] = native_ready[k];
  }
  return count + polled;
}

i32 NetDll_select_entry([[maybe_unused]] i32 caller, [[maybe_unused]] i32 nfds,
                        GuestPtrT<x_fd_set> readfds, GuestPtrT<x_fd_set> writefds,
                        GuestPtrT<x_fd_set> exceptfds, MappedVoid timeout_ptr) {
  HostSet host_readfds;
  HostSet host_writefds;
  HostSet host_exceptfds;
  if (!host_readfds.Load(readfds) || !host_writefds.Load(writefds) ||
      !host_exceptfds.Load(exceptfds)) {
    CurrentThread().SetLastError(kWSAENOTSOCK);
    return -1;
  }
  std::vector<rex::platform::SocketWait> waits;
  std::vector<const SocketObject*> owners;
  host_readfds.Watch(waits, owners, rex::platform::SocketReady::kRead);
  host_writefds.Watch(waits, owners, rex::platform::SocketReady::kWrite);
  host_exceptfds.Watch(waits, owners, rex::platform::SocketReady::kExcept);
  if (waits.empty()) {
    CurrentThread().SetLastError(kWSAEINVAL);
    return -1;
  }

  auto wait_time = std::chrono::milliseconds::max();
  if (timeout_ptr) {
    i32 timeout_sec = static_cast<i32>(timeout_ptr.AsArray<i32>()[0]);
    i32 timeout_usec = static_cast<i32>(timeout_ptr.AsArray<i32>()[1]);
    Clock::ScaleGuestDurationTimeval(&timeout_sec, &timeout_usec);
    wait_time = std::chrono::ceil<std::chrono::milliseconds>(
        std::chrono::seconds(timeout_sec) + std::chrono::microseconds(timeout_usec));
  }

  auto closed = [&] {
    bool any = false;
    for (const HostSet* set : {&host_readfds, &host_writefds, &host_exceptfds}) {
      for (const kernel::Pinned<SocketObject>& socket : set->sockets) {
        if (socket->closed) {
          if (socket->event) {
            socket->event->Set();
          }
          any = true;
        }
      }
    }
    if (any) {
      CurrentThread().SetLastError(kWSAEINTR);
    }
    return any;
  };

  std::vector<rex::platform::SocketReady> ready(waits.size());
  using clock = std::chrono::steady_clock;
  const bool infinite = wait_time == std::chrono::milliseconds::max();
  const auto deadline = infinite ? clock::time_point::max() : clock::now() + wait_time;
  int ret = 0;
  while (true) {
    ret = PollSocketSet(owners, waits, ready);
    if (ret == -1) {
      CurrentThread().SetLastError(rex::platform::GetSocketError());
      return -1;
    }
    if (ret != 0 || (!infinite && clock::now() >= deadline)) {
      break;
    }
    if (closed()) {
      return -1;
    }
    const auto left = infinite
                          ? std::chrono::milliseconds::max()
                          : std::chrono::ceil<std::chrono::milliseconds>(deadline - clock::now());
    if (CurrentTitle().threads.GetObjectWaiter().WaitHostSockets(waits, left) ==
        rex::platform::WaitResult::kFailed) {
      CurrentThread().SetLastError(rex::platform::GetSocketError());
      return -1;
    }
    if (closed()) {
      return -1;
    }
  }

  std::span<const rex::platform::SocketReady> results = ready;
  for (auto [set, guest_set] :
       {std::pair{&host_readfds, readfds}, std::pair{&host_writefds, writefds},
        std::pair{&host_exceptfds, exceptfds}}) {
    set->Store(guest_set, results.first(set->sockets.size()));
    results = results.subspan(set->sockets.size());
  }
  return ret;
}

u32 NetDll_recv_entry([[maybe_unused]] u32 caller, u32 socket_handle, MappedVoid buf_ptr,
                      u32 buf_len, u32 flags) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  if (buf_len > kMaxSocketLength) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  const int ret = socket->Recv(buf_ptr, buf_len, flags);
  if (ret == -1) {
    SetCallError(*socket);
  }
  return ret;
}

u32 NetDll_recvfrom_entry([[maybe_unused]] u32 caller, u32 socket_handle, MappedVoid buf_ptr,
                          u32 buf_len, u32 flags, GuestPtrT<XSOCKADDR_IN> from_ptr,
                          MappedU32 fromlen_ptr) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  if (buf_len > kMaxSocketLength) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  N_XSOCKADDR_IN native_from;
  if (from_ptr) {
    native_from = *from_ptr;
  }
  u32 native_fromlen = fromlen_ptr ? fromlen_ptr.GetValue() : 0;
  int ret =
      socket->RecvFrom(buf_ptr, buf_len, flags, &native_from, fromlen_ptr ? &native_fromlen : 0);

  if (from_ptr) {
    from_ptr->sin_family = native_from.sin_family;
    from_ptr->sin_port = native_from.sin_port;
    from_ptr->sin_addr = native_from.sin_addr;
    std::memset(from_ptr->x_sin_zero, 0, sizeof(from_ptr->x_sin_zero));
  }
  if (fromlen_ptr) {
    *fromlen_ptr = native_fromlen;
  }

  if (ret == -1) {
    SetCallError(*socket);
  }

  return ret;
}

u32 NetDll_send_entry([[maybe_unused]] u32 caller, u32 socket_handle, MappedVoid buf_ptr,
                      u32 buf_len, u32 flags) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  if (buf_len > kMaxSocketLength) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  const int ret = socket->Send(buf_ptr, buf_len, flags);
  if (ret == -1) {
    SetCallError(*socket);
  }
  return ret;
}

u32 NetDll_sendto_entry([[maybe_unused]] u32 caller, u32 socket_handle, MappedVoid buf_ptr,
                        u32 buf_len, u32 flags, GuestPtrT<XSOCKADDR_IN> to_ptr, u32 to_len) {
  auto socket = GetSocket(socket_handle);
  if (!socket) {
    return -1;
  }

  if (buf_len > kMaxSocketLength) {
    CurrentThread().SetLastError(kWSAEFAULT);
    return -1;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  const int ret = socket->SendTo(buf_ptr, buf_len, flags, &native_to, to_len);
  if (ret == -1) {
    SetCallError(*socket);
  }
  return ret;
}

u32 NetDll___WSAFDIsSet_entry(u32 socket_handle, GuestPtrT<x_fd_set> fd_set) {
  return std::ranges::any_of(GetEntries(fd_set),
                             [socket_handle](u32 entry) { return entry == socket_handle; })
             ? 1
             : 0;
}

void NetDll_WSASetLastError_entry(u32 error_code) {
  CurrentThread().SetLastError(error_code);
}

}  // namespace xam
}  // namespace rex

REX_XAM_BODY(__imp__NetDll_XNetStartup, rex::xam::NetDll_XNetStartup_entry)
REX_XAM_BODY(__imp__NetDll_XNetCleanup, rex::xam::NetDll_XNetCleanup_entry)
REX_XAM_BODY(__imp__NetDll_XNetGetOpt, rex::xam::NetDll_XNetGetOpt_entry)
REX_XAM_BODY(__imp__NetDll_XNetRandom, rex::xam::NetDll_XNetRandom_entry)
REX_XAM_BODY(__imp__NetDll_WSAStartup, rex::xam::NetDll_WSAStartup_entry)
REX_XAM_BODY(__imp__NetDll_WSACleanup, rex::xam::NetDll_WSACleanup_entry)
REX_XAM_BODY(__imp__NetDll_WSAGetLastError, rex::xam::NetDll_WSAGetLastError_entry)
REX_XAM_BODY(__imp__NetDll_WSARecvFrom, rex::xam::NetDll_WSARecvFrom_entry)
REX_XAM_BODY(__imp__NetDll_WSASendTo, rex::xam::NetDll_WSASendTo_entry)
REX_XAM_BODY(__imp__NetDll_WSAGetOverlappedResult, rex::xam::NetDll_WSAGetOverlappedResult_entry)
REX_XAM_BODY(__imp__NetDll_WSAWaitForMultipleEvents,
             rex::xam::NetDll_WSAWaitForMultipleEvents_entry)
REX_XAM_BODY(__imp__NetDll_WSACreateEvent, rex::xam::NetDll_WSACreateEvent_entry)
REX_XAM_BODY(__imp__NetDll_WSACloseEvent, rex::xam::NetDll_WSACloseEvent_entry)
REX_XAM_BODY(__imp__NetDll_WSAResetEvent, rex::xam::NetDll_WSAResetEvent_entry)
REX_XAM_BODY(__imp__NetDll_WSASetEvent, rex::xam::NetDll_WSASetEvent_entry)
REX_XAM_BODY(__imp__NetDll_XNetGetTitleXnAddr, rex::xam::NetDll_XNetGetTitleXnAddr_entry)
REX_XAM_BODY(__imp__NetDll_XNetGetDebugXnAddr, rex::xam::NetDll_XNetGetDebugXnAddr_entry)
REX_XAM_BODY(__imp__NetDll_XNetXnAddrToMachineId, rex::xam::NetDll_XNetXnAddrToMachineId_entry)
REX_XAM_BODY(__imp__NetDll_XNetInAddrToString, rex::xam::NetDll_XNetInAddrToString_entry)
REX_XAM_BODY(__imp__NetDll_XNetXnAddrToInAddr, rex::xam::NetDll_XNetXnAddrToInAddr_entry)
REX_XAM_BODY(__imp__NetDll_XNetInAddrToXnAddr, rex::xam::NetDll_XNetInAddrToXnAddr_entry)
REX_XAM_BODY(__imp__NetDll_XNetSetSystemLinkPort, rex::xam::NetDll_XNetSetSystemLinkPort_entry)
REX_XAM_BODY(__imp__NetDll_XNetGetEthernetLinkStatus,
             rex::xam::NetDll_XNetGetEthernetLinkStatus_entry)
REX_XAM_BODY(__imp__NetDll_XNetDnsLookup, rex::xam::NetDll_XNetDnsLookup_entry)
REX_XAM_BODY(__imp__NetDll_XNetDnsRelease, rex::xam::NetDll_XNetDnsRelease_entry)
REX_XAM_BODY(__imp__NetDll_XNetQosServiceLookup, rex::xam::NetDll_XNetQosServiceLookup_entry)
REX_XAM_BODY(__imp__NetDll_XNetQosRelease, rex::xam::NetDll_XNetQosRelease_entry)
REX_XAM_BODY(__imp__NetDll_XNetQosListen, rex::xam::NetDll_XNetQosListen_entry)
REX_XAM_BODY(__imp__NetDll_XNetQosLookup, rex::xam::NetDll_XNetQosLookup_entry)
REX_XAM_BODY(__imp__NetDll_XNetUnregisterInAddr, rex::xam::NetDll_XNetUnregisterInAddr_entry)
REX_XAM_BODY(__imp__NetDll_XNetConnect, rex::xam::NetDll_XNetConnect_entry)
REX_XAM_BODY(__imp__NetDll_XNetGetConnectStatus, rex::xam::NetDll_XNetGetConnectStatus_entry)
REX_XAM_BODY(__imp__NetDll_XNetCreateKey, rex::xam::NetDll_XNetCreateKey_entry)
REX_XAM_BODY(__imp__NetDll_XNetRegisterKey, rex::xam::NetDll_XNetRegisterKey_entry)
REX_XAM_BODY(__imp__NetDll_XNetUnregisterKey, rex::xam::NetDll_XNetUnregisterKey_entry)
REX_XAM_BODY(__imp__NetDll_inet_addr, rex::xam::NetDll_inet_addr_entry)
REX_XAM_BODY(__imp__NetDll_socket, rex::xam::NetDll_socket_entry)
REX_XAM_BODY(__imp__NetDll_closesocket, rex::xam::NetDll_closesocket_entry)
REX_XAM_BODY(__imp__NetDll_shutdown, rex::xam::NetDll_shutdown_entry)
REX_XAM_BODY(__imp__NetDll_setsockopt, rex::xam::NetDll_setsockopt_entry)
REX_XAM_BODY(__imp__NetDll_ioctlsocket, rex::xam::NetDll_ioctlsocket_entry)
REX_XAM_BODY(__imp__NetDll_bind, rex::xam::NetDll_bind_entry)
REX_XAM_BODY(__imp__NetDll_connect, rex::xam::NetDll_connect_entry)
REX_XAM_BODY(__imp__NetDll_getsockname, rex::xam::NetDll_getsockname_entry)
REX_XAM_BODY(__imp__NetDll_getsockopt, rex::xam::NetDll_getsockopt_entry)
REX_XAM_BODY(__imp__NetDll_listen, rex::xam::NetDll_listen_entry)
REX_XAM_BODY(__imp__NetDll_accept, rex::xam::NetDll_accept_entry)
REX_XAM_BODY(__imp__NetDll_select, rex::xam::NetDll_select_entry)
REX_XAM_BODY(__imp__NetDll_recv, rex::xam::NetDll_recv_entry)
REX_XAM_BODY(__imp__NetDll_recvfrom, rex::xam::NetDll_recvfrom_entry)
REX_XAM_BODY(__imp__NetDll_send, rex::xam::NetDll_send_entry)
REX_XAM_BODY(__imp__NetDll_sendto, rex::xam::NetDll_sendto_entry)
REX_XAM_BODY(__imp__NetDll___WSAFDIsSet, rex::xam::NetDll___WSAFDIsSet_entry)
REX_XAM_BODY(__imp__NetDll_WSASetLastError, rex::xam::NetDll_WSASetLastError_entry)

REX_XAM_BODY(__imp__NetDll_WSACancelOverlappedIO, rex::xam::NetDll_WSACancelOverlappedIO_entry)
