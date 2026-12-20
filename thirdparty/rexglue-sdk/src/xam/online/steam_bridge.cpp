/**
 * @file        xam/online/steam_bridge.cpp
 * @brief       Online play through Steam: the title's side of its Steam helper (steam_bridge.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 */

#include "xam/online/steam_bridge.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <random>

#include <rex/platform.h>

#include "xam/categories.h"
#include "xam/online/session_service.h"
#include "xam/online/steam_link.h"

#if REX_PLATFORM_WIN32
#include <Windows.h>
#endif

namespace rex::xam::online {

namespace {

using namespace steam_link;

i64 NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

constexpr u32 kLoopback = 0x7F000001;

/** Starts rexsteam.exe from the executable's folder, for the title's port and token. */
bool LaunchRexsteam(u16 port, u64 token) {
#if REX_PLATFORM_WIN32
  wchar_t path[MAX_PATH * 4] = {};
  const DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
  std::wstring folder(path, n);
  folder = folder.substr(0, folder.find_last_of(L"\\/") + 1);
  const std::wstring exe = folder + L"rexsteam.exe";
  const std::string token_text = std::format("{:016X}", token);
  std::wstring command = L"\"" + exe + L"\" --port " + std::to_wstring(port) + L" --token " +
                         std::wstring(token_text.begin(), token_text.end()) + L" --parent " +
                         std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, folder.c_str(), &startup, &process)) {
    REXXAM_ERROR("Online play: rexsteam.exe could not start (error {}), Steam is off",
                 GetLastError());
    return false;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
#else
  (void)port;
  (void)token;
  REXXAM_ERROR("Online play: Steam is not supported on this platform yet");
  return false;
#endif
}

}  // namespace

SteamBridge::SteamBridge(std::unique_ptr<Transport> inner, u16 port)
    : inner_(std::move(inner)), port_(port) {
  std::random_device random;
  token_ = (static_cast<u64>(random()) << 32) | random();
}

SteamBridge::~SteamBridge() {
  std::lock_guard lock(mutex_);
  if (helper_.IsValid()) {
    const Writer w(Message::kBye);
    inner_->SendTo(helper_, w.out.data(), w.out.size());
  }
}

void SteamBridge::Attach(VirtualNet* net, SessionService* sessions) {
  net_ = net;
  sessions_ = sessions;
  SessionService::ExternalFriends external;
  external.list = [this] {
    std::vector<online::Friend> list;
    for (const Friend& f : GetFriends()) {
      online::Friend entry;
      entry.xuid = f.xuid;
      entry.name = f.name.empty() ? f.persona : f.name;
      list.push_back(std::move(entry));
    }
    return list;
  };
  external.invite = [this](u64 xuid, const std::vector<u8>& invite) {
    return Invite(xuid, invite);
  };
  sessions_->SetExternalFriends(std::move(external));
}

bool SteamBridge::Start(u32 title, u32 protocol, u64 xuid, const std::string& name,
                        Launcher launcher) {
  {
    std::lock_guard lock(mutex_);
    title_ = title;
    protocol_ = protocol;
    xuid_ = xuid;
    name_ = name;
  }
  const bool started = launcher ? launcher(port_, token_) : LaunchRexsteam(port_, token_);
  std::lock_guard lock(mutex_);
  started_ = started;
  return started;
}

void SteamBridge::SendHelper(const std::vector<u8>& message) {
  if (helper_.IsValid()) {
    inner_->SendTo(helper_, message.data(), message.size());
  }
}

void SteamBridge::SendHello() {
  Writer w(Message::kHello);
  w.U32(kVersion);
  w.U64(token_);
  w.U32(title_);
  w.U32(protocol_);
  w.U64(xuid_);
  w.Str(name_);
  SendHelper(w.out);
  next_hello_ms_ = NowMs() + 1000;
}

void SteamBridge::SendTo(const Endpoint& to, const u8* data, size_t size) {
  if (!to.IsSteam()) {
    inner_->SendTo(to, data, size);
    return;
  }
  std::lock_guard lock(mutex_);
  if (!ready_) {
    return;
  }
  Writer w(Message::kSend);
  w.U64(to.GetSteamID());
  w.Bytes(data, size);
  SendHelper(w.out);
}

void SteamBridge::Poll(u32 timeout_ms, const Receive& receive) {
  inner_->Poll(timeout_ms, [&](const Endpoint& from, const u8* data, size_t size) {
    if (from.GetIPv4() == kLoopback && !from.IsSteam() && Reader::TypeOf(data, size) != 0) {
      OnHelper(data, size, from, receive);
    } else {
      receive(from, data, size);
    }
  });
  std::lock_guard lock(mutex_);
  if (started_ && helper_.IsValid() && !ready_ && !failed_ && NowMs() >= next_hello_ms_) {
    SendHello();
  }
}

void SteamBridge::OnHelper(const u8* data, size_t size, const Endpoint& from,
                           const Receive& receive) {
  Reader r{data, size};
  const auto type = static_cast<Message>(Reader::TypeOf(data, size));
  if (r.U64() != token_ || !r.ok) {
    return;
  }
  std::unique_lock lock(mutex_);
  if (!helper_.IsValid()) {
    if (type != Message::kAnnounce) {
      return;
    }
    helper_ = from;
  } else if (!(from == helper_)) {
    return;
  }
  switch (type) {
    case Message::kAnnounce:
      if (!ready_ && !failed_) {
        SendHello();
      }
      break;
    case Message::kStatus: {
      const auto status = static_cast<Status>(r.U8());
      const u64 self = r.U64();
      const std::string persona = r.Str();
      const std::string error = r.Str();
      if (!r.ok || ready_ || failed_) {
        break;
      }
      if (status == Status::kReady) {
        ready_ = true;
        self_steam_id_ = self;
        REXXAM_INFO("Online play: Steam is on, as \"{}\" ({})", persona, self);
      } else {
        failed_ = true;
        REXXAM_WARN("Online play: Steam is off: {}", error);
      }
      break;
    }
    case Message::kReceive: {
      const u64 steam_id = r.U64();
      size_t n = 0;
      const u8* frame = r.Rest(&n);
      if (r.ok && n) {
        lock.unlock();
        receive(Endpoint::Steam(steam_id), frame, n);
      }
      break;
    }
    case Message::kLobby: {
      const u64 lobby = r.U64();
      const u64 owner = r.U64();
      if (!r.ok) {
        break;
      }
      lobby_ = lobby;
      const u64 hub = (owner && owner != self_steam_id_) ? owner : 0;
      REXXAM_INFO(
          "Online play: in Steam lobby {} ({})", lobby,
          hub ? std::format("its owner {} is the host", owner) : std::string("this title's own"));
      if (hub == hub_owner_) {
        break;
      }
      hub_owner_ = hub;
      lock.unlock();
      if (net_) {
        net_->SetHub(hub ? Endpoint::Steam(hub) : Endpoint{});
      }
      break;
    }
    case Message::kFriends: {
      const u16 count = r.U16();
      std::vector<Friend> list;
      for (u16 i = 0; i < count && r.ok; ++i) {
        Friend f;
        f.steam_id = r.U64();
        f.xuid = r.U64();
        f.name = r.Str();
        f.persona = r.Str();
        f.lobby = r.U64();
        if (r.ok) {
          list.push_back(std::move(f));
        }
      }
      if (!r.ok) {
        break;
      }
      if (list.size() != friends_.size()) {
        REXXAM_INFO("Online play: {} Steam friend(s) in this title", list.size());
      }
      friends_ = std::move(list);
      break;
    }
    case Message::kInvited: {
      const u64 steam_id = r.U64();
      const u64 lobby = r.U64();
      size_t n = 0;
      const u8* invite = r.Rest(&n);
      if (!r.ok || !n || !sessions_) {
        break;
      }
      const std::vector<u8> copy(invite, invite + n);
      lock.unlock();
      REXXAM_INFO("Online play: an invite from Steam user {} (lobby {})", steam_id, lobby);
      sessions_->OnExternalInvite(copy.data(), copy.size(), [this, lobby] { JoinLobby(lobby); });
      break;
    }
    case Message::kLog: {
      const u8 level = r.U8();
      const std::string text = r.Str();
      if (!r.ok) {
        break;
      }
      if (level >= 2) {
        REXXAM_ERROR("Steam: {}", text);
      } else if (level == 1) {
        REXXAM_WARN("Steam: {}", text);
      } else {
        REXXAM_INFO("Steam: {}", text);
      }
      break;
    }
    default:
      break;
  }
}

bool SteamBridge::IsReady() const {
  std::lock_guard lock(mutex_);
  return ready_;
}

u64 SteamBridge::GetSelfSteamID() const {
  std::lock_guard lock(mutex_);
  return self_steam_id_;
}

std::vector<SteamBridge::Friend> SteamBridge::GetFriends() const {
  std::lock_guard lock(mutex_);
  return friends_;
}

bool SteamBridge::Invite(u64 xuid, const std::vector<u8>& invite) {
  std::lock_guard lock(mutex_);
  if (!ready_) {
    return false;
  }
  const auto it = std::ranges::find(friends_, xuid, &Friend::xuid);
  if (it == friends_.end()) {
    return false;
  }
  Writer w(Message::kInvite);
  w.U64(it->steam_id);
  w.Bytes(invite.data(), invite.size());
  SendHelper(w.out);
  return true;
}

void SteamBridge::JoinLobby(u64 lobby) {
  std::lock_guard lock(mutex_);
  if (!ready_ || lobby == lobby_) {
    return;
  }
  Writer w(Message::kJoinLobby);
  w.U64(lobby);
  SendHelper(w.out);
}

}  // namespace rex::xam::online
