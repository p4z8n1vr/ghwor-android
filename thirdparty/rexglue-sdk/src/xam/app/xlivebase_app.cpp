/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include "xam/app/xam_apps.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include "xam/categories.h"
#include "xam/enumerator_object.h"
#include <rex/platform/thread.h>
#include <rex/xam/title_lifecycle.h>
#include "xam/online/session_service.h"
#include "xam/online/virtual_net.h"
#include "xam/stub_log.h"
#include "xam/xam_state.h"

namespace rex {
namespace xam {

using namespace rex::kernel;
namespace apps {
using namespace rex::kernel;

XLiveBaseApp::XLiveBaseApp(const XAMKernelInterfaces& title) : rex::xam::XAMApplet(title, 0xFC) {}

kernel::X_HRESULT XLiveBaseApp::DispatchMessageSync(u32 message, u32 buffer_ptr,
                                                    u32 buffer_length) {
  auto buffer = membase_.TranslateVirtual(buffer_ptr);
  switch (message) {
    case 0x00058004: {
      REX_ASSERT(!buffer_length || buffer_length == 4);
      REXXAM_DEBUG("XLiveBaseGetLogonId({:08X})", buffer_ptr);
      memory::store<be_u32>(buffer + 0, 1);
      return kernel::X_E_SUCCESS;
    }
    case 0x00058006: {
      REX_ASSERT(!buffer_length || buffer_length == 4);
      REXXAM_DEBUG("XLiveBaseGetNatType({:08X})", buffer_ptr);
      // XONLINE_NAT_OPEN
      memory::store<be_u32>(buffer + 0, 1);
      return kernel::X_E_SUCCESS;
    }
    case 0x00058007: {
      // The buffer holds dwServiceId and a pServiceInfo pointer to XONLINE_SERVICE_INFO.
      REXXAM_DEBUG("CXLiveLogon::GetServiceInfo({:08X}, {:08X})", buffer_ptr, buffer_length);
      // XONLINE_E_LOGON_NO_NETWORK_CONNECTION
      return 0x80151802;
    }
    case 0x00058020: {
      // XFriendsCreateEnumerator through XMsgInProcessCall's argument list (16 bytes each, the
      // value big endian at +8): pointers to the user index, the first friend and the count, then
      // the buffer size and the handle to return. Online play: the peers connected now, each an
      // XONLINE_FRIEND online and playing this title, joinable with the party it hosts.
      auto* sessions = CurrentXAM().GetOnlineSessions();
      if (!sessions || !buffer_length) {
        REX_XAM_STUB("CXLiveFriends::Enumerate({:08X}, {:08X})", buffer_ptr, buffer_length);
        return kernel::X_E_FAIL;
      }
      const u8* args = membase_.TranslateVirtual<const u8*>(buffer_length);
      auto arg = [args](int i) {
        return static_cast<u32>(memory::load_and_swap<u64>(args + 16 * i + 8));
      };
      // A small value is the value itself, else a pointer to it.
      auto deref = [this](u32 ptr) {
        return ptr < 0x10000 ? ptr : memory::load_and_swap<u32>(membase_.TranslateVirtual(ptr));
      };
      const u32 user_index = deref(arg(0));
      const u32 start = deref(arg(1));
      const u32 count = std::max<u32>(deref(arg(2)), 1);
      const u32 buffer_size_ptr = arg(3);
      const u32 handle_ptr = arg(4);
      constexpr u32 kFriendSize = 196;  // XONLINE_FRIEND
      StaticItemList items(count, kFriendSize);
      const auto friends = sessions->GetFriends();
      // The title every peer of the network plays.
      const u32 title_id = CurrentXAM().GetOnlineNet()->GetTitleID();
      for (size_t i = start; i < friends.size(); ++i) {
        const auto& f = friends[i];
        u8* item = items.Append();
        memory::store_and_swap<u64>(item + 0, f.xuid);
        std::memcpy(item + 8, f.name.data(), std::min<size_t>(f.name.size(), 15));
        // XONLINE_FRIENDSTATE: online, playing, joinable (with a party open).
        const u32 state = 0x1 | 0x2 | (f.has_party ? 0x10 : 0);
        memory::store_and_swap<u32>(item + 24, state);
        if (f.has_party) {
          std::memcpy(item + 28, f.party.xnkid.data(), online::kXnKidSize);
        }
        memory::store_and_swap<u32>(item + 36, title_id);
      }
      const size_t listed = items.GetItemCount();
      kernel::X_HANDLE handle = kernel::kXInvalidHandleValue;
      const auto created = CreateEnumerator(
          &handle, EnumeratorInit{user_index, 0xFC, 0x58020, 0x58021, 0},
          EnumeratorObject(
              count, kFriendSize,
              [items = std::move(items)](u32, u8* buffer_data, u32* written_count) mutable {
                return items.Write(buffer_data, written_count);
              }));
      if (kernel::XFAILED(created)) {
        return kernel::X_E_FAIL;
      }
      if (buffer_size_ptr) {
        memory::store_and_swap<u32>(membase_.TranslateVirtual(buffer_size_ptr),
                                    count * kFriendSize);
      }
      if (handle_ptr) {
        memory::store_and_swap<u32>(membase_.TranslateVirtual(handle_ptr), handle);
      }
      REXXAM_INFO("XFriendsCreateEnumerator({}): {} friend(s) connected", user_index, listed);
      return kernel::X_E_SUCCESS;
    }
    case 0x00058023: {
      // XInviteGetAcceptedInfo through XMsgInProcessCall: the second argument is the call's
      // argument list (16 bytes each, the value big endian at +8): a pointer to the user index,
      // then the XINVITE_INFO to fill (Guitar Hero: Metallica's sub_8254E648). Online play: the
      // invite last accepted.
      auto* sessions = CurrentXAM().GetOnlineSessions();
      const auto invite = sessions ? sessions->GetAcceptedInvite() : std::nullopt;
      if (!invite || !buffer_length) {
        REX_XAM_STUB("CXLiveMessaging::XMessageGameInviteGetAcceptedInfo({:08X}, {:08X})",
                     buffer_ptr, buffer_length);
        return kernel::X_E_FAIL;
      }
      const u8* args = membase_.TranslateVirtual<const u8*>(buffer_length);
      const u32 user_arg = static_cast<u32>(memory::load_and_swap<u64>(args + 8));
      const u32 user_index =
          user_arg < 4 ? user_arg : memory::load_and_swap<u32>(membase_.TranslateVirtual(user_arg));
      const u32 info_ptr = static_cast<u32>(memory::load_and_swap<u64>(args + 24));
      if (!info_ptr || user_index != invite->user_index) {
        REXXAM_WARN("XInviteGetAcceptedInfo: user {} (the invite is user {}'s), info {:08X}",
                    user_index, invite->user_index, info_ptr);
        return kernel::X_E_FAIL;
      }
      // XINVITE_INFO: the invitee, the inviter, the title, the host's XSESSION_INFO, from a
      // title invite.
      u8* info = membase_.TranslateVirtual<u8*>(info_ptr);
      std::memset(info, 0, 84);
      memory::store_and_swap<u64>(info + 0, invite->invitee);
      memory::store_and_swap<u64>(info + 8, invite->inviter);
      memory::store_and_swap<u32>(info + 16, CurrentXAM().GetOnlineNet()->GetTitleID());
      std::memcpy(info + 20, invite->info.xnkid.data(), online::kXnKidSize);
      std::memcpy(info + 28, &invite->info.host, sizeof(online::XNADDR));
      std::memcpy(info + 64, invite->info.xnkey.data(), online::kXnKeySize);
      memory::store_and_swap<u32>(info + 80, 1);
      REXXAM_INFO("XInviteGetAcceptedInfo({}): the invite from {:016X}", user_index,
                  invite->inviter);
      return kernel::X_E_SUCCESS;
    }
    case 0x00050002: {
      // An XLive web request (XRL): the buffer holds the request object, whose +0 is the method's
      // ID and +24 / +28 the serialized arguments and their size. Online play answers method 1411
      // (0x583), the title invite (Guitar Hero: Metallica's friends list, sub_8254E778): {user
      // index, count, the invitees' XUIDs, the text's size, the text in UTF-16}: each invitee
      // connected now gets an invite to this title's party.
      auto* sessions = CurrentXAM().GetOnlineSessions();
      const u32 request =
          buffer_ptr ? memory::load_and_swap<u32>(membase_.TranslateVirtual(buffer_ptr)) : 0;
      if (!sessions || !request) {
        break;
      }
      const u8* req = membase_.TranslateVirtual<const u8*>(request);
      const u32 method = memory::load_and_swap<u32>(req + 0);
      if (method != 0x583) {
        REXXAM_DEBUG("XLive request, method {} ({:#x}): unanswered", method, method);
        break;
      }
      const u32 body_ptr = memory::load_and_swap<u32>(req + 24);
      const u32 body_size = memory::load_and_swap<u32>(req + 28);
      if (!body_ptr || body_size < 8) {
        return kernel::X_E_FAIL;
      }
      const u8* body = membase_.TranslateVirtual<const u8*>(body_ptr);
      const u32 count = memory::load_and_swap<u32>(body + 4);
      u32 sent = 0;
      for (u32 i = 0; i < count && 8 + 8 * (i + 1) <= body_size; ++i) {
        const u64 xuid = memory::load_and_swap<u64>(body + 8 + 8 * i);
        sent += sessions->SendInvite(xuid) ? 1 : 0;
      }
      REXXAM_INFO("XInviteSend: {} of {} invitee(s) reached", sent, count);
      return sent ? kernel::X_E_SUCCESS : kernel::X_E_FAIL;
    }
    case 0x0005800E: {
      // XUserMuteListQuery: {user index, XUID at +8, the answer at +16}; nobody is muted. A title
      // asks it for every remote talker each frame (Guitar Hero: Metallica's sub_8254FF00).
      if (buffer_ptr) {
        memory::store_and_swap<u32>(membase_.TranslateVirtual<u8*>(buffer_ptr) + 16, 0);
      }
      return kernel::X_E_SUCCESS;
    }
    case 0x00058046: {
      REX_XAM_STUB("XLiveBaseUnk58046({:08X}, {:08X})", buffer_ptr, buffer_length);
      return kernel::X_E_SUCCESS;
    }
    case 0x00058037: {
      REXXAM_DEBUG("XPresenceInitialize({:08X}, {:08X})", buffer_ptr, buffer_length);
      return kernel::X_E_SUCCESS;
    }
    default:
      break;
  }
  REXXAM_FAIL(kernel::X_E_FAIL,
              "Unimplemented XLIVEBASE message app={:08X}, msg={:08X}, arg1={:08X}, "
              "arg2={:08X}",
              GetAppID(), message, buffer_ptr, buffer_length);
}

}  // namespace apps

}  // namespace xam
}  // namespace rex
