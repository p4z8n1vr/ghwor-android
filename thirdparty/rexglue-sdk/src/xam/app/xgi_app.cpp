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
#include <array>
#include <cstring>
#include <utility>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include "xam/categories.h"
#include <rex/kernel/heap.h>
#include <rex/platform/thread.h>
#include <rex/xam/achievement_manager.h>
#include <rex/xam/app_manager.h>
#include <rex/xam/title_lifecycle.h>
#include "xam/online/session_service.h"
#include "xam/stub_log.h"
#include "xam/xam_state.h"

namespace rex {
namespace xam {

using namespace rex::kernel;
namespace apps {
using namespace rex::kernel;

namespace {

using online::AdvertisedSession;
using online::SessionInfo;
using online::SessionService;

/**
 * The guest's layouts: XSESSION_INFO is XNKID, the host's XNADDR, XNKEY (60 bytes);
 * XSESSION_SEARCHRESULT (92 bytes), XUSER_CONTEXT (8), XUSER_PROPERTY (24),
 * XSESSION_LOCAL_DETAILS (128), XSESSION_MEMBER (16).
 */
constexpr u32 kSearchResultSize = 92;
constexpr u32 kContextSize = 8;
constexpr u32 kPropertySize = 24;
constexpr u32 kLocalDetailsSize = 128;
constexpr u32 kMemberSize = 16;
/** XSESSION_STATE. */
constexpr u32 kStateLobby = 0;
constexpr u32 kStateInGame = 2;

void ReadSessionInfo(const u8* p, SessionInfo* info) {
  std::memcpy(info->xnkid.data(), p, online::kXnKidSize);
  std::memcpy(&info->host, p + 8, sizeof(online::XNADDR));
  std::memcpy(info->xnkey.data(), p + 44, online::kXnKeySize);
}

void WriteSessionInfo(u8* p, const SessionInfo& info) {
  std::memcpy(p, info.xnkid.data(), online::kXnKidSize);
  std::memcpy(p + 8, &info.host, sizeof(online::XNADDR));
  std::memcpy(p + 44, info.xnkey.data(), online::kXnKeySize);
}

/**
 * Writes XSESSION_SEARCHRESULT_HEADER and the results, their properties, contexts and values
 * after them, as many as fit in the buffer.
 *
 * @return The results written.
 */
u32 WriteSearchResults(const rex::memory::GuestMembase& membase, u32 results_ptr, u32 buffer_size,
                       const std::vector<AdvertisedSession>& sessions) {
  u8* base = membase.TranslateVirtual<u8*>(results_ptr);
  u32 count = 0;
  // The results first, then the variable data.
  u32 data_at = 8 + kSearchResultSize * static_cast<u32>(sessions.size());
  for (const AdvertisedSession& session : sessions) {
    u32 needed = static_cast<u32>(session.contexts.size()) * kContextSize +
                 static_cast<u32>(session.properties.size()) * kPropertySize;
    for (const auto& property : session.properties) {
      needed += static_cast<u32>(property.value.size() + 3) & ~3u;
    }
    if (data_at + needed > buffer_size) {
      break;
    }
    u8* result = base + 8 + kSearchResultSize * count;
    std::memset(result, 0, kSearchResultSize);
    WriteSessionInfo(result, session.info);
    const u32 open_public =
        session.max_public > session.filled_public ? session.max_public - session.filled_public : 0;
    const u32 open_private = session.max_private > session.filled_private
                                 ? session.max_private - session.filled_private
                                 : 0;
    memory::store_and_swap<u32>(result + 60, open_public);
    memory::store_and_swap<u32>(result + 64, open_private);
    memory::store_and_swap<u32>(result + 68, session.filled_public);
    memory::store_and_swap<u32>(result + 72, session.filled_private);
    memory::store_and_swap<u32>(result + 76, static_cast<u32>(session.properties.size()));
    memory::store_and_swap<u32>(result + 80, static_cast<u32>(session.contexts.size()));
    const u32 properties_at = data_at;
    const u32 contexts_at =
        properties_at + static_cast<u32>(session.properties.size()) * kPropertySize;
    u32 values_at = contexts_at + static_cast<u32>(session.contexts.size()) * kContextSize;
    memory::store_and_swap<u32>(result + 84, results_ptr + properties_at);
    memory::store_and_swap<u32>(result + 88, results_ptr + contexts_at);
    for (size_t i = 0; i < session.contexts.size(); ++i) {
      u8* context = base + contexts_at + kContextSize * i;
      memory::store_and_swap<u32>(context, session.contexts[i].first);
      memory::store_and_swap<u32>(context + 4, session.contexts[i].second);
    }
    for (size_t i = 0; i < session.properties.size(); ++i) {
      const auto& value = session.properties[i].value;
      u8* property = base + properties_at + kPropertySize * i;
      std::memset(property, 0, kPropertySize);
      const u32 id = session.properties[i].id;
      memory::store_and_swap<u32>(property, id);
      // XUSER_DATA: its type (the id's high nibble), then the value at +8.
      const u8 type = static_cast<u8>(id >> 28);
      property[8] = type;
      if (type == 4 || type == 6) {
        // A string or binary: its size and a pointer to it.
        std::memcpy(base + values_at, value.data(), value.size());
        memory::store_and_swap<u32>(property + 16, static_cast<u32>(value.size()));
        memory::store_and_swap<u32>(property + 20, results_ptr + values_at);
        values_at += static_cast<u32>(value.size() + 3) & ~3u;
      } else {
        // Big endian as the guest gave it (4 or 8 bytes).
        std::memcpy(property + 16, value.data(), std::min<size_t>(value.size(), 8));
      }
    }
    data_at = values_at;
    ++count;
  }
  memory::store_and_swap<u32>(base + 0, count);
  memory::store_and_swap<u32>(base + 4, count ? results_ptr + 8 : 0);
  return count;
}

std::vector<bool> ReadBools(const rex::memory::GuestMembase& membase, u32 ptr, u32 count) {
  std::vector<bool> values(count, false);
  if (ptr) {
    for (u32 i = 0; i < count; ++i) {
      values[i] = memory::load_and_swap<u32>(membase.TranslateVirtual(ptr + 4 * i)) != 0;
    }
  }
  return values;
}

}  // namespace

XGIApp::XGIApp(const XAMKernelInterfaces& title, rex::xam::IAchievementManager& achievements)
    : rex::xam::XAMApplet(title, 0xFB), achievements_(achievements) {}

bool XGIApp::DispatchOnline(u32 message, u32 buffer_ptr, kernel::X_HRESULT* result) {
  SessionService* sessions = CurrentXAM().GetOnlineSessions();
  if (!sessions || !buffer_ptr) {
    return false;
  }
  u8* buffer = membase_.TranslateVirtual<u8*>(buffer_ptr);
  auto u32_at = [buffer](u32 offset) { return memory::load_and_swap<u32>(buffer + offset); };
  *result = kernel::X_E_SUCCESS;
  switch (message) {
    case 0x000B0006: {  // XUserSetContextEx
      sessions->SetContext(u32_at(0), u32_at(16), u32_at(20));
      return false;  // Logged by DispatchMessageSync.
    }
    case 0x000B0007: {  // XUserSetPropertyEx
      const u32 size = u32_at(20);
      const u32 value_ptr = u32_at(24);
      std::vector<u8> value;
      if (value_ptr && size) {
        const u8* p = membase_.TranslateVirtual<const u8*>(value_ptr);
        value.assign(p, p + size);
      }
      sessions->SetProperty(u32_at(0), u32_at(16), value);
      return false;
    }
    case 0x000B0010: {  // XSessionCreate
      const u32 obj = u32_at(0);
      const u32 flags = u32_at(4);
      const u32 info_ptr = u32_at(20);
      const u32 nonce_ptr = u32_at(24);
      SessionInfo info;
      if (info_ptr) {
        ReadSessionInfo(membase_.TranslateVirtual<const u8*>(info_ptr), &info);
      }
      u64 nonce = 0;
      sessions->Create(obj, flags, u32_at(16), u32_at(8), u32_at(12), &info, &nonce);
      if (info_ptr) {
        WriteSessionInfo(membase_.TranslateVirtual<u8*>(info_ptr), info);
      }
      if (nonce_ptr) {
        memory::store_and_swap<u64>(membase_.TranslateVirtual(nonce_ptr), nonce);
      }
      return true;
    }
    case 0x000B0011: {  // XSessionDelete
      sessions->Delete(u32_at(0));
      return true;
    }
    case 0x000B0012:    // XSessionJoinLocal, XSessionJoinRemote
    case 0x000B0013: {  // XSessionLeaveLocal, XSessionLeaveRemote
      const u32 obj = u32_at(0);
      const u32 count = u32_at(4);
      const u32 xuids_ptr = u32_at(8);
      const u32 indices_ptr = u32_at(12);
      const u32 private_ptr = message == 0x000B0012 ? u32_at(16) : 0;
      const std::vector<bool> is_private = ReadBools(membase_, private_ptr, count);
      if (xuids_ptr) {
        std::vector<u64> xuids(count);
        for (u32 i = 0; i < count; ++i) {
          xuids[i] = memory::load_and_swap<u64>(membase_.TranslateVirtual(xuids_ptr + 8 * i));
        }
        if (message == 0x000B0012) {
          sessions->JoinRemote(obj, xuids, is_private);
        } else {
          sessions->LeaveRemote(obj, xuids);
        }
      } else if (indices_ptr) {
        std::vector<u32> indices(count);
        for (u32 i = 0; i < count; ++i) {
          indices[i] = memory::load_and_swap<u32>(membase_.TranslateVirtual(indices_ptr + 4 * i));
        }
        if (message == 0x000B0012) {
          sessions->JoinLocal(obj, indices, is_private);
        } else {
          sessions->LeaveLocal(obj, indices);
        }
      }
      return true;
    }
    case 0x000B0014: {  // XSessionStart
      sessions->Start(u32_at(0));
      return true;
    }
    case 0x000B0015: {  // XSessionEnd
      sessions->End(u32_at(0));
      return true;
    }
    case 0x000B0018: {  // XSessionModify
      sessions->Modify(u32_at(0), u32_at(4), u32_at(8), u32_at(12));
      return true;
    }
    case 0x000B001B: {  // XSessionSearchByID: the user, the XNKID, the buffer's size, the results
      std::array<u8, online::kXnKidSize> xnkid{};
      std::memcpy(xnkid.data(), buffer + 4, online::kXnKidSize);
      const u32 buffer_size = u32_at(12);
      const u32 results_ptr = u32_at(16);
      std::vector<AdvertisedSession> found;
      if (auto session = sessions->FindById(xnkid)) {
        found.push_back(*session);
      }
      const u32 count =
          results_ptr ? WriteSearchResults(membase_, results_ptr, buffer_size, found) : 0;
      REXXAM_INFO("XSessionSearchByID: {} found", count);
      return true;
    }
    case 0x000B001A: {  // XSessionArbitrationRegister: no arbitration, nobody registered
      const u32 results_size = u32_at(20);
      const u32 results_ptr = u32_at(24);
      if (results_ptr && results_size >= 8) {
        std::memset(membase_.TranslateVirtual<u8*>(results_ptr), 0, 8);
      }
      return true;
    }
    case 0x000B001C: {  // XSessionSearchEx
      const u32 num_results = u32_at(8);
      const u16 num_ctx = memory::load_and_swap<u16>(buffer + 14);
      const u32 ctx_ptr = u32_at(20);
      const u32 buffer_size = u32_at(24);
      const u32 results_ptr = u32_at(28);
      std::vector<std::pair<u32, u32>> contexts;
      for (u32 i = 0; ctx_ptr && i < num_ctx; ++i) {
        const u8* context = membase_.TranslateVirtual<const u8*>(ctx_ptr + kContextSize * i);
        contexts.push_back(
            {memory::load_and_swap<u32>(context), memory::load_and_swap<u32>(context + 4)});
      }
      const std::vector<AdvertisedSession> found = sessions->Search(contexts, num_results);
      const u32 count =
          results_ptr ? WriteSearchResults(membase_, results_ptr, buffer_size, found) : 0;
      REXXAM_INFO("XSessionSearchEx: {} found", count);
      return true;
    }
    case 0x000B001D: {  // XSessionGetDetails
      const u32 obj = u32_at(0);
      const u32 details_size = u32_at(4);
      const u32 details_ptr = u32_at(8);
      const auto session = sessions->GetDetails(obj);
      if (!session || !details_ptr) {
        return false;
      }
      u8* details = membase_.TranslateVirtual<u8*>(details_ptr);
      std::memset(details, 0, std::min(details_size, kLocalDetailsSize));
      const u32 members = static_cast<u32>(session->members.size());
      const u32 returned =
          details_size >= kLocalDetailsSize
              ? std::min<u32>(members, (details_size - kLocalDetailsSize) / kMemberSize)
              : 0;
      u32 filled_public = 0;
      u32 filled_private = 0;
      for (const auto& member : session->members) {
        ++(member.is_private ? filled_private : filled_public);
      }
      memory::store_and_swap<u32>(details + 0, session->host ? session->user_index : 0xFE);
      memory::store_and_swap<u32>(details + 12, session->flags);
      memory::store_and_swap<u32>(details + 16, session->max_public);
      memory::store_and_swap<u32>(details + 20, session->max_private);
      memory::store_and_swap<u32>(details + 24, session->max_public > filled_public
                                                    ? session->max_public - filled_public
                                                    : 0);
      memory::store_and_swap<u32>(details + 28, session->max_private > filled_private
                                                    ? session->max_private - filled_private
                                                    : 0);
      memory::store_and_swap<u32>(details + 32, members);
      memory::store_and_swap<u32>(details + 36, returned);
      memory::store_and_swap<u32>(details + 40, session->started ? kStateInGame : kStateLobby);
      memory::store_and_swap<u64>(details + 48, session->nonce);
      WriteSessionInfo(details + 56, session->info);
      memory::store_and_swap<u32>(details + 124, returned ? details_ptr + kLocalDetailsSize : 0);
      for (u32 i = 0; i < returned; ++i) {
        u8* member = details + kLocalDetailsSize + kMemberSize * i;
        memory::store_and_swap<u64>(member, session->members[i].xuid);
        memory::store_and_swap<u32>(member + 8, session->members[i].user_index);
        memory::store_and_swap<u32>(member + 12, session->members[i].is_private ? 1 : 0);
      }
      return true;
    }
    default:
      return false;
  }
}

kernel::X_HRESULT XGIApp::DispatchMessageSync(u32 message, u32 buffer_ptr, u32 buffer_length) {
  // Online play: the session messages first; the rest as without it.
  if (kernel::X_HRESULT online_result; DispatchOnline(message, buffer_ptr, &online_result)) {
    return online_result;
  }
  switch (message) {
    case 0x000B0006: {
      REX_ASSERT(!buffer_length || buffer_length == 24);
      struct {
        be_u32 user_index;
        u8 pad_04[12];
        be_u32 context_id;
        be_u32 context_value;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 24);
      u32 user_index = args->user_index;
      u32 context_id = args->context_id;
      u32 context_value = args->context_value;
      REXXAM_DEBUG("XGIUserSetContextEx({:08X}, {:08X}, {:08X})", user_index, context_id,
                   context_value);
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0007: {
      struct {
        be_u32 user_index;
        u8 pad_04[12];
        be_u32 property_id;
        be_u32 value_size;
        be_u32 value_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 28);
      u32 user_index = args->user_index;
      u32 property_id = args->property_id;
      u32 value_size = args->value_size;
      u32 value_ptr = args->value_ptr;
      REXXAM_DEBUG("XGIUserSetPropertyEx({:08X}, {:08X}, {}, {:08X})", user_index, property_id,
                   value_size, value_ptr);
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0008: {
      struct {
        be_u32 count;
        be_u32 achievements_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 8);
      u32 raw0 = buffer_length >= 4 ? u32{args->count} : 0;
      u32 raw4 = buffer_length >= 8 ? u32{args->achievements_ptr} : 0;
      REXXAM_DEBUG("XGIUserWriteAchievements called: buf_len={} raw[0]={:08X} raw[4]={:08X}",
                   buffer_length, raw0, raw4);

      REX_ASSERT(!buffer_length || buffer_length == 8);
      u32 achievement_count = raw0;
      u32 achievements_ptr = raw4;

      struct Entry {
        be_u32 user_index;
        be_u32 id;
      };
      REX_STATIC_ASSERT_SIZE(Entry, 8);
      static_assert(offsetof(Entry, id) == 4);
      constexpr u32 kMaxAchievements = 1000;

      if (achievements_ptr && achievement_count > 0) {
        if (achievement_count > kMaxAchievements) {
          REXXAM_WARN("XGIUserWriteAchievements: count={} unreasonable, ignoring",
                      achievement_count);
          return kernel::X_E_FAIL;
        }
        u32 span_end = achievements_ptr + achievement_count * sizeof(Entry) - 1;
        if (!title_.heap.IsAddressMapped(achievements_ptr) ||
            !title_.heap.IsAddressMapped(span_end)) {
          REXXAM_WARN("XGIUserWriteAchievements: ptr {:08X} OOB", achievements_ptr);
          return kernel::X_E_FAIL;
        }
        const auto* entries = membase_.TranslateVirtual<const Entry*>(achievements_ptr);
        for (u32 i = 0; i < achievement_count; ++i) {
          u32 id = entries[i].id;
          REXXAM_DEBUG("XGIUserWriteAchievements: id={} ({})", id, i);
          (void)achievements_.UnlockAchievement(id, rex::xam::AchievementNotification::kShow);
        }
      } else {
        REXXAM_DEBUG("XGIUserWriteAchievements: skipped (count={} ptr={:08X})", achievement_count,
                     achievements_ptr);
      }
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0010: {
      REX_ASSERT(!buffer_length || buffer_length == 28);
      struct {
        be_u32 session_ptr;
        be_u32 flags;
        be_u32 num_slots_public;
        be_u32 num_slots_private;
        be_u32 user_xuid;
        be_u32 session_info_ptr;
        be_u32 nonce_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 28);
      u32 session_ptr = args->session_ptr;
      u32 flags = args->flags;
      u32 num_slots_public = args->num_slots_public;
      u32 num_slots_private = args->num_slots_private;
      u32 user_xuid = args->user_xuid;
      u32 session_info_ptr = args->session_info_ptr;
      u32 nonce_ptr = args->nonce_ptr;

      REXXAM_DEBUG(
          "XGISessionCreate({:08X}, {:08X}, {}, {}, {:08X}, {:08X}, "
          "{:08X})",
          session_ptr, flags, num_slots_public, num_slots_private, user_xuid, session_info_ptr,
          nonce_ptr);
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0011: {
      REX_ASSERT(!buffer_length || buffer_length == 16);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u32 flags;
        be_u64 session_nonce;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 16);
      u32 obj_ptr = args->obj_ptr;
      u32 flags = args->flags;
      u64 session_nonce = args->session_nonce;

      REXXAM_DEBUG("XGISessionDelete({:08X}, {:08X}, {:016X})", obj_ptr, flags, session_nonce);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0012: {
      REX_ASSERT(!buffer_length || buffer_length == 20);
      struct {
        be_u32 session_ptr;
        be_u32 user_count;
        be_u32 xuid_array_ptr;
        be_u32 user_index_array;
        be_u32 private_slots_array;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 20);
      u32 session_ptr = args->session_ptr;
      u32 user_count = args->user_count;
      u32 xuid_array_ptr = args->xuid_array_ptr;
      u32 user_index_array = args->user_index_array;
      u32 private_slots_array = args->private_slots_array;
      bool is_local = xuid_array_ptr == 0;

      REXXAM_DEBUG("{}({:08X}, {}, {}, {:08X}, {:08X})",
                   is_local ? "XGISessionJoinLocal" : "XGISessionJoinRemote", session_ptr,
                   user_count, xuid_array_ptr, user_index_array, private_slots_array);
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0014: {
      REX_ASSERT(!buffer_length || buffer_length == 16);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u32 flags;
        be_u64 session_nonce;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 16);
      u32 obj_ptr = args->obj_ptr;
      u32 flags = args->flags;
      u64 session_nonce = args->session_nonce;

      REXXAM_DEBUG("XSessionStart({:08X}, {:08X}, {:016X})", obj_ptr, flags, session_nonce);

      return kernel::X_STATUS_SUCCESS;
    }
    case 0x000B0015: {
      REX_ASSERT(!buffer_length || buffer_length == 16);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u32 flags;
        be_u64 session_nonce;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 16);
      u32 obj_ptr = args->obj_ptr;
      u32 flags = args->flags;
      u64 session_nonce = args->session_nonce;

      REXXAM_DEBUG("XSessionEnd({:08X}, {:08X}, {:016X})", obj_ptr, flags, session_nonce);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0016: {
      REX_ASSERT(!buffer_length || buffer_length == 32);

      struct {
        be_u32 proc_index;
        be_u32 user_index;
        be_u32 num_results;
        be_u16 num_props;
        be_u16 num_ctx;
        be_u32 props_ptr;
        be_u32 ctx_ptr;
        be_u32 results_buffer_size;
        be_u32 search_results_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 32);
      u32 proc_index = args->proc_index;
      u32 user_index = args->user_index;
      u32 num_results = args->num_results;
      u16 num_props = args->num_props;
      u16 num_ctx = args->num_ctx;
      u32 props_ptr = args->props_ptr;
      u32 ctx_ptr = args->ctx_ptr;
      u32 results_buffer_size = args->results_buffer_size;
      u32 search_results_ptr = args->search_results_ptr;

      REXXAM_DEBUG("XSessionSearch({}, {}, {}, {}, {}, {:08X}, {:08X}, {}, {:08X})", proc_index,
                   user_index, num_results, num_props, num_ctx, props_ptr, ctx_ptr,
                   results_buffer_size, search_results_ptr);
      return kernel::X_E_SUCCESS;
    }
    case 0x000B0018: {
      REX_ASSERT(!buffer_length || buffer_length == 16);

      struct {
        be_u32 obj_ptr;
        be_u32 flags;
        be_u32 max_public_slots;
        be_u16 max_private_slots;
        u8 pad_0e[2];
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 16);
      u32 obj_ptr = args->obj_ptr;
      u32 flags = args->flags;
      u32 max_public_slots = args->max_public_slots;
      u16 max_private_slots = args->max_private_slots;

      REXXAM_DEBUG("XSessionModify({:08X}, {:08X}, {:08X}, {:08X})", obj_ptr, flags,
                   max_public_slots, max_private_slots);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001C: {
      REX_ASSERT(!buffer_length || buffer_length == 36);

      struct {
        be_u32 proc_index;
        be_u32 user_index;
        be_u32 num_results;
        be_u16 num_props;
        be_u16 num_ctx;
        be_u32 props_ptr;
        be_u32 ctx_ptr;
        be_u32 results_buffer_size;
        be_u32 search_results_ptr;
        be_u32 num_users;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 36);
      u32 proc_index = args->proc_index;
      u32 user_index = args->user_index;
      u32 num_results = args->num_results;
      u16 num_props = args->num_props;
      u16 num_ctx = args->num_ctx;
      u32 props_ptr = args->props_ptr;
      u32 ctx_ptr = args->ctx_ptr;
      u32 results_buffer_size = args->results_buffer_size;
      u32 search_results_ptr = args->search_results_ptr;
      u32 num_users = args->num_users;

      REXXAM_DEBUG("XSessionSearchEx({}, {}, {}, {}, {}, {:08X}, {:08X}, {}, {:08X}, {})",
                   proc_index, user_index, num_results, num_props, num_ctx, props_ptr, ctx_ptr,
                   results_buffer_size, search_results_ptr, num_users);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001D: {
      REX_ASSERT(!buffer_length || buffer_length == 24);

      struct {
        be_u32 obj_ptr;
        be_u32 details_buffer_size;
        be_u32 session_details_ptr;
        be_u32 reserved1;
        be_u32 reserved2;
        be_u32 reserved3;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 24);
      u32 obj_ptr = args->obj_ptr;
      u32 details_buffer_size = args->details_buffer_size;
      u32 session_details_ptr = args->session_details_ptr;
      u32 reserved1 = args->reserved1;
      u32 reserved2 = args->reserved2;
      u32 reserved3 = args->reserved3;

      REXXAM_DEBUG("XSessionGetDetails({:08X}, {}, {:08X}, {}, {}, {})", obj_ptr,
                   details_buffer_size, session_details_ptr, reserved1, reserved2, reserved3);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001E: {
      REX_ASSERT(!buffer_length || buffer_length == 24);

      struct {
        be_u32 obj_ptr;
        be_u32 session_info_ptr;
        be_u32 user_index;
        be_u32 reserved1;
        be_u32 reserved2;
        be_u32 reserved3;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 24);
      u32 obj_ptr = args->obj_ptr;
      u32 session_info_ptr = args->session_info_ptr;
      u32 user_index = args->user_index;
      u32 reserved1 = args->reserved1;
      u32 reserved2 = args->reserved2;
      u32 reserved3 = args->reserved3;

      REXXAM_DEBUG("XSessionMigrateHost({:08X}, {:08X}, {}, {}, {}, {})", obj_ptr, session_info_ptr,
                   user_index, reserved1, reserved2, reserved3);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0019: {
      REX_ASSERT(!buffer_length || buffer_length == 8);

      struct {
        be_u32 user_index;
        be_u32 session_info_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 8);
      u32 user_index = args->user_index;
      u32 session_info_ptr = args->session_info_ptr;

      REX_XAM_STUB("XSessionGetInvitationData({}, {:08X})", user_index, session_info_ptr);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001A: {
      REX_ASSERT(!buffer_length || buffer_length == 28);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u32 flags;
        be_u64 session_nonce;
        be_u32 session_duration_sec;
        be_u32 results_buffer_size;
        be_u32 results_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 28);
      u32 obj_ptr = args->obj_ptr;
      u32 flags = args->flags;
      u64 session_nonce = args->session_nonce;
      u32 session_duration_sec = args->session_duration_sec;
      u32 results_buffer_size = args->results_buffer_size;
      u32 results_ptr = args->results_ptr;

      REXXAM_DEBUG("XSessionArbitrationRegister({:08X}, {:08X}, {:016X}, {:08X}, {:08X}, {:08X})",
                   obj_ptr, flags, session_nonce, session_duration_sec, results_buffer_size,
                   results_ptr);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001B: {
      REX_ASSERT(!buffer_length || buffer_length == 32);

      struct {
        be_u32 user_index;
        be_u32 num_session_ids;
        be_u32 session_ids_ptr;
        be_u32 results_buffer_size;
        be_u32 search_results_ptr;
        be_u32 reserved1;
        be_u32 reserved2;
        be_u32 reserved3;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 32);
      u32 user_index = args->user_index;
      u32 num_session_ids = args->num_session_ids;
      u32 session_ids_ptr = args->session_ids_ptr;
      u32 results_buffer_size = args->results_buffer_size;
      u32 search_results_ptr = args->search_results_ptr;
      u32 reserved1 = args->reserved1;
      u32 reserved2 = args->reserved2;
      u32 reserved3 = args->reserved3;

      REXXAM_DEBUG("XSessionSearchByID({}, {:08X}, {:08X}, {:08X}, {:08X}, {}, {}, {})", user_index,
                   num_session_ids, session_ids_ptr, results_buffer_size, search_results_ptr,
                   reserved1, reserved2, reserved3);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B001F: {
      REX_ASSERT(!buffer_length || buffer_length == 24);

      struct {
        be_u32 obj_ptr;
        be_u32 array_count;
        be_u32 xuid_array_ptr;
        be_u32 reserved1;
        be_u32 reserved2;
        be_u32 reserved3;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 24);
      u32 obj_ptr = args->obj_ptr;
      u32 array_count = args->array_count;
      u32 xuid_array_ptr = args->xuid_array_ptr;
      u32 reserved1 = args->reserved1;
      u32 reserved2 = args->reserved2;
      u32 reserved3 = args->reserved3;

      REXXAM_DEBUG("XSessionModifySkill({:08X}, {}, {:08X}, {}, {}, {})", obj_ptr, array_count,
                   xuid_array_ptr, reserved1, reserved2, reserved3);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0020: {
      REX_ASSERT(!buffer_length || buffer_length == 8);

      struct {
        be_u32 user_index;
        be_u32 view_id;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 8);
      u32 user_index = args->user_index;
      u32 view_id = args->view_id;

      REXXAM_DEBUG("XUserResetStatsView({:08X}, {})", user_index, view_id);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0021: {
      REX_ASSERT(!buffer_length || buffer_length == 28);

      struct {
        be_u32 title_id;
        be_u32 xuids_count;
        be_u32 xuids_ptr;
        be_u32 specs_count;
        be_u32 specs_ptr;
        be_u32 results_size;
        be_u32 results_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 28);
      u32 title_id = args->title_id;
      u32 xuids_count = args->xuids_count;
      u32 xuids_ptr = args->xuids_ptr;
      u32 specs_count = args->specs_count;
      u32 specs_ptr = args->specs_ptr;
      u32 results_size = args->results_size;
      u32 results_ptr = args->results_ptr;

      REXXAM_DEBUG("XUserReadStats({}, {}, {:08X}, {}, {:08X}, {}, {:08X})", title_id, xuids_count,
                   xuids_ptr, specs_count, specs_ptr, results_size, results_ptr);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0025: {
      REX_ASSERT(!buffer_length || buffer_length == 20);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u64 xuid;
        be_u32 num_views;
        be_u32 views_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 20);
      u32 obj_ptr = args->obj_ptr;
      u64 xuid = args->xuid;
      u32 num_views = args->num_views;
      u32 views_ptr = args->views_ptr;

      REXXAM_DEBUG("XSessionWriteStats({:08X}, {:016X}, {:08X}, {:08X})", obj_ptr, xuid, num_views,
                   views_ptr);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0026: {
      REX_ASSERT(!buffer_length || buffer_length == 20);

#pragma pack(push, 4)
      struct {
        be_u32 obj_ptr;
        be_u64 xuid;
        be_u32 num_views;
        be_u32 views_ptr;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
#pragma pack(pop)
      REX_STATIC_ASSERT_SIZE(decltype(*args), 20);
      u32 obj_ptr = args->obj_ptr;
      u64 xuid = args->xuid;
      u32 num_views = args->num_views;
      u32 views_ptr = args->views_ptr;

      REXXAM_DEBUG("XSessionFlushStats({:08X}, {:016X}, {:08X}, {:08X})", obj_ptr, xuid, num_views,
                   views_ptr);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0036: {
      // The message carries no buffer.
      REX_XAM_STUB("XInvalidateGamerTileCache");
      return kernel::X_E_FAIL;
    }
    case 0x000B003D: {
      REX_ASSERT(!buffer_length || buffer_length == 16);

      struct {
        be_u32 user_index;
        be_u32 anid_buffer_size;
        be_u32 anid_buffer_ptr;
        be_u32 block;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 16);
      u32 user_index = args->user_index;
      u32 anid_buffer_size = args->anid_buffer_size;
      u32 anid_buffer_ptr = args->anid_buffer_ptr;
      u32 block = args->block;

      REXXAM_DEBUG("XUserGetANID({:08X}, {:08X}, {:08X}, {:08X})", user_index, anid_buffer_size,
                   anid_buffer_ptr, block);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0041: {
      REX_ASSERT(!buffer_length || buffer_length == 32);
      struct {
        be_u32 user_index;
        u8 pad_04[12];
        be_u32 context_ptr;
        u8 pad_14[12];
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 32);
      struct Context {
        be_u32 id;
        be_u32 value;
      };
      REX_STATIC_ASSERT_SIZE(Context, 8);
      u32 user_index = args->user_index;
      u32 context_ptr = args->context_ptr;
      auto* context = context_ptr ? membase_.TranslateVirtual<Context*>(context_ptr) : nullptr;
      u32 context_id = context ? u32{context->id} : 0;
      REXXAM_DEBUG("XGIUserGetContext({:08X}, {:08X}, {:08X}))", user_index, context_ptr,
                   context_id);
      u32 value = 0;
      if (context) {
        context->value = value;
      }
      return kernel::X_E_FAIL;
    }
    case 0x000B0060: {
      REX_ASSERT(!buffer_length || buffer_length == 32);

      struct {
        be_u32 user_index;
        be_u32 num_session_ids;
        be_u32 session_ids_ptr;
        be_u32 results_buffer_size;
        be_u32 search_results_ptr;
        be_u32 reserved1;
        be_u32 reserved2;
        be_u32 reserved3;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 32);
      u32 user_index = args->user_index;
      u32 num_session_ids = args->num_session_ids;
      u32 session_ids_ptr = args->session_ids_ptr;
      u32 results_buffer_size = args->results_buffer_size;
      u32 search_results_ptr = args->search_results_ptr;
      u32 reserved1 = args->reserved1;
      u32 reserved2 = args->reserved2;
      u32 reserved3 = args->reserved3;

      REXXAM_DEBUG("XSessionSearchByIds({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {}, {}, {})",
                   user_index, num_session_ids, session_ids_ptr, results_buffer_size,
                   search_results_ptr, reserved1, reserved2, reserved3);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0065: {
      REX_ASSERT(!buffer_length || buffer_length == 52);

      struct {
        be_u32 proc_index;
        be_u32 user_index;
        be_u32 num_results;
        be_u16 num_weighted_properties;
        be_u16 num_weighted_contexts;
        be_u32 weighted_search_properties_ptr;
        be_u32 weighted_search_contexts_ptr;
        be_u16 num_props;
        be_u16 num_ctx;
        be_u32 non_weighted_search_properties_ptr;
        be_u32 non_weighted_search_contexts_ptr;
        be_u32 results_buffer_size;
        be_u32 search_results_ptr;
        be_u32 num_users;
        be_u32 weighted_search;
      }* args = membase_.TranslateVirtual<decltype(args)>(buffer_ptr);
      REX_STATIC_ASSERT_SIZE(decltype(*args), 52);
      u32 proc_index = args->proc_index;
      u32 user_index = args->user_index;
      u32 num_results = args->num_results;
      u16 num_weighted_properties = args->num_weighted_properties;
      u16 num_weighted_contexts = args->num_weighted_contexts;
      u32 weighted_search_properties_ptr = args->weighted_search_properties_ptr;
      u32 weighted_search_contexts_ptr = args->weighted_search_contexts_ptr;
      u16 num_props = args->num_props;
      u16 num_ctx = args->num_ctx;
      u32 non_weighted_search_properties_ptr = args->non_weighted_search_properties_ptr;
      u32 non_weighted_search_contexts_ptr = args->non_weighted_search_contexts_ptr;
      u32 results_buffer_size = args->results_buffer_size;
      u32 search_results_ptr = args->search_results_ptr;
      u32 num_users = args->num_users;
      u32 weighted_search = args->weighted_search;

      REXXAM_DEBUG(
          "XSessionSearchWeighted({:08X}, {:08X}, {:08X}, {}, {}, {:08X}, {:08X}, {}, {}, {:08X}, "
          "{:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
          proc_index, user_index, num_results, num_weighted_properties, num_weighted_contexts,
          weighted_search_properties_ptr, weighted_search_contexts_ptr, num_props, num_ctx,
          non_weighted_search_properties_ptr, non_weighted_search_contexts_ptr, results_buffer_size,
          search_results_ptr, num_users, weighted_search);

      return kernel::X_E_SUCCESS;
    }
    case 0x000B0071: {
      REX_XAM_STUB("XGI 0x000B0071");
      return kernel::X_E_SUCCESS;
    }
    default:
      break;
  }
  REXXAM_FAIL(kernel::X_E_FAIL,
              "Unimplemented XGI message app={:08X}, msg={:08X}, arg1={:08X}, "
              "arg2={:08X}",
              GetAppID(), message, buffer_ptr, buffer_length);
}

}  // namespace apps

}  // namespace xam
}  // namespace rex
