#include "xam/xam_state.h"

#include <atomic>
#include <filesystem>
#include <system_error>

#include <rex/assert.h>
#include <rex/module.h>
#include <rex/platform/file.h>
#include <rex/logging/log_category.h>
#include <rex/string/text.h>
#include <rex/ui/ui_system.h>
#include <rex/xam/title_lifecycle.h>
#include <rex/kernel/object/notification_broadcaster.h>

#include "xam/app/xam_apps.h"
#include "xam/categories.h"
#include "xam/online/session_service.h"
#include "xam/online/steam_bridge.h"
#include "xam/online/upnp.h"
#include "xam/online/virtual_net.h"
#include "xam/xam_module.h"

namespace rex::xam {

namespace {

constexpr u32 kXNotificationSystemInputDevicesChanged = 0x00000012;
/** XN_LIVE_INVITE_ACCEPTED. */
constexpr u32 kXNotificationLiveInviteAccepted = 0x02000002;
/** XN_FRIENDS_PRESENCE_CHANGED: a friend came online or went, joined or left a party. */
constexpr u32 kXNotificationFriendsPresenceChanged = 0x04000001;

std::atomic<XAMState*> g_current{nullptr};

template <typename T>
T& Require() {
  T* found = REX_INTERFACE(T);
  REX_ASSERT(found != nullptr);
  return *found;
}

}  // namespace

XAMState* FindCurrentXAM() {
  return g_current.load(std::memory_order_acquire);
}

XAMState& CurrentXAM() {
  XAMState* state = FindCurrentXAM();
  REX_ASSERT(state != nullptr);
  return *state;
}

const XAMTitle& CurrentTitle() {
  return CurrentXAM().GetTitle();
}

XAMTitle::XAMTitle(const XAMKernelInterfaces& title)
    : XAMKernelInterfaces(title),
      objects(Require<kernel::IObjectTable>()),
      threads(Require<kernel::IThreadRegistry>()),
      modules(Require<kernel::IModuleRegistry>()),
      notifier(Require<kernel::INotificationBroadcaster>()),
      overlapped_dispatcher(Require<kernel::IOverlappedDispatcher>()) {}

XAMState::XAMState(const XAMKernelInterfaces& title) : title_(title) {
  app_manager_ = std::make_unique<rex::xam::AppManager>();
  user_profile_ = std::make_unique<rex::xam::UserProfile>();
  // A launcher's profile (kernel.profile_root, kernel.profile_name): its name, and its folder for
  // its saves and settings. Every profile keeps the one XUID, so a save bound to its owner loads in
  // any profile.
  std::filesystem::path profile_root;
  const XAMSettings& settings = GetXAMSettings();
  if (settings.profile_name) {
    user_profile_->SetName(settings.profile_name->Get());
    profile_root = settings.profile_root->Get();
    if (!profile_root.empty()) {
      std::error_code ec;
      profile_root = std::filesystem::absolute(profile_root, ec);
      REXXAM_INFO("Profile \"{}\", folder {}", user_profile_->GetName(),
                  rex::string::PathToUTF8(profile_root));
    }
  }
  // Online play (kernel.online_play): the profile signed in to Xbox Live, its online XUID kept in
  // its folder, or in the user data folder without a profile.
  if (settings.online_play && settings.online_play->Get()) {
    user_profile_->SignInOnline(!profile_root.empty() ? profile_root : title_.user_data_root,
                                settings.online_xuid->Get());
  }
  content_manager_ =
      std::make_unique<ContentManager>(title_, *user_profile_, std::move(profile_root));
  user_profile_->SetContentManager(*content_manager_,
                                   [this] { return content_manager_->GetTitleID(); });
  achievement_manager_ = std::make_unique<AchievementManager>();
  app_manager_->RegisterApp(std::make_unique<apps::XMPApp>(title_));
  app_manager_->RegisterApp(std::make_unique<apps::XGIApp>(title_, *achievement_manager_));
  app_manager_->RegisterApp(std::make_unique<apps::XLiveBaseApp>(title_));
  app_manager_->RegisterApp(std::make_unique<apps::XAMApp>(title_, *content_manager_));
  g_current.store(this, std::memory_order_release);
}

XAMState::~XAMState() {
  StopOnline();
  XAMState* self = this;
  g_current.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
  std::lock_guard lock(heap_mutex_);
  for (const auto& block : heap_blocks_) {
    title_.heap.SystemHeapFree(block.first);
  }
  heap_blocks_.clear();
}

u32 XAMState::GetTitleID() const {
  return content_manager_->GetTitleID();
}

std::unique_ptr<rex::filesystem::IXDBFTitleData> XAMState::OpenTitleXDBF() const {
  return content_manager_->GetTitleXDBF();
}

void XAMState::ReleaseApps() {
  app_manager_.reset();
}

void XAMState::KeepNetBlock(u32 address, std::shared_ptr<void> state) {
  std::lock_guard lock(net_blocks_mutex_);
  net_blocks_.insert_or_assign(address, std::move(state));
}

std::shared_ptr<void> XAMState::TakeNetBlock(u32 address) {
  std::lock_guard lock(net_blocks_mutex_);
  const auto it = net_blocks_.find(address);
  if (it == net_blocks_.end()) {
    return nullptr;
  }
  std::shared_ptr<void> state = std::move(it->second);
  net_blocks_.erase(it);
  return state;
}

online::VirtualNet* XAMState::GetOnlineNet() {
  std::lock_guard lock(online_mutex_);
  if (online_started_) {
    return online_net_.get();
  }
  online_started_ = true;
  if (!user_profile_->IsOnline()) {
    return nullptr;
  }
  const XAMSettings& settings = GetXAMSettings();
  const u32 port = settings.online_port ? settings.online_port->Get() : 3074;
  const std::string host = settings.online_host ? settings.online_host->Get() : std::string();
  online::Endpoint hub;
  if (!host.empty()) {
    hub = online::Endpoint::Parse(host);
    if (!hub.IsValid()) {
      REXXAM_ERROR("Online play: kernel.online_host \"{}\" is not address:port, this title hosts",
                   host);
    }
  }
  u16 bound_port = 0;
  std::unique_ptr<online::Transport> transport =
      online::CreateUdpTransport(static_cast<u16>(port), &bound_port);
  if (!transport) {
    REXXAM_ERROR("Online play: UDP port {} is taken (another title?), online play is off", port);
    return nullptr;
  }
  // Online play through Steam (kernel.online_steam): Steam's frames go through the helper
  // process, the UDP socket keeps the direct players. The network owns the bridge.
  online::SteamBridge* steam = nullptr;
  if (settings.online_steam && settings.online_steam->Get()) {
    auto bridge = std::make_unique<online::SteamBridge>(std::move(transport), bound_port);
    steam = bridge.get();
    transport = std::move(bridge);
  }
  online_net_ = std::make_unique<online::VirtualNet>(user_profile_->GetOnlineXUID(), GetTitleID(),
                                                     std::move(transport));
  StartOnlineLocked(hub, steam);
  // The host's port forwarded by its router while the title runs, for its friends over the
  // internet.
  if (!hub.IsValid() && settings.online_upnp && settings.online_upnp->Get()) {
    online_upnp_ = std::make_unique<online::upnp::PortMapping>(
        bound_port, rex::platform::GetExecutablePath().stem().string() + " online play");
  }
  REXXAM_INFO("Online play: UDP port {}, {}; this title is {}.{}.{}.{} to its friends", bound_port,
              hub.IsValid() ? "joining " + hub.ToString() : std::string("hosting"),
              online_net_->GetSelfInAddr() >> 24, (online_net_->GetSelfInAddr() >> 16) & 0xFF,
              (online_net_->GetSelfInAddr() >> 8) & 0xFF, online_net_->GetSelfInAddr() & 0xFF);
  return online_net_.get();
}

online::SessionService* XAMState::GetOnlineSessions() {
  GetOnlineNet();
  std::lock_guard lock(online_mutex_);
  return online_sessions_.get();
}

void XAMState::SetOnlineNet(std::unique_ptr<online::VirtualNet> net) {
  std::lock_guard lock(online_mutex_);
  online_started_ = true;
  online_net_ = std::move(net);
  StartOnlineLocked({});
}

void XAMState::StartOnlineLocked(const online::Endpoint& hub, online::SteamBridge* steam) {
  online_net_->SetSelfName(user_profile_->GetName());
  // An invite accepted: XN_LIVE_INVITE_ACCEPTED for the user, as the console's guide sends it.
  kernel::INotificationBroadcaster& notifier = title_.notifier;
  online_sessions_ = std::make_unique<online::SessionService>(
      *online_net_, user_profile_->GetOnlineXUID(), user_profile_->GetName(),
      [&notifier](u32 user_index) {
        notifier.BroadcastNotification(kXNotificationLiveInviteAccepted, user_index);
      });
  // The friends list changed (a friend connected or left, hosts or left a party): the
  // notification for the profile's user, as the console sends it.
  online_sessions_->SetFriendsChanged(
      [&notifier] { notifier.BroadcastNotification(kXNotificationFriendsPresenceChanged, 0); });
  // A friend's invite asks the player through the UI's invite prompt; without a UI it is ignored.
  online_sessions_->SetInvitePrompt(
      [this](const std::string& inviter, std::function<void(bool)> answer) {
        if (rex::ui::IUISystem* ui = GetUI()) {
          ui->ShowInvitePrompt(inviter, std::move(answer));
        } else {
          answer(false);
        }
      });
  online_sessions_->SetInviteGate(invite_gate_);
  online_sessions_->SetTitleData(title_data_);
  // The Steam friends and invites, before the network's thread polls the bridge.
  if (steam) {
    steam->Attach(online_net_.get(), online_sessions_.get());
  }
  online_net_->Start(hub);
  if (steam) {
    steam->Start(GetTitleID(), online::VirtualNet::kProtocolVersion, user_profile_->GetOnlineXUID(),
                 user_profile_->GetName());
  }
}

void XAMState::SetInviteGate(std::function<bool()> gate) {
  std::lock_guard lock(online_mutex_);
  invite_gate_ = gate;
  if (online_sessions_) {
    online_sessions_->SetInviteGate(std::move(gate));
  }
}

void XAMState::SetTitleData(std::shared_ptr<const std::vector<u8>> data) {
  std::lock_guard lock(online_mutex_);
  title_data_ = data;
  if (online_sessions_) {
    online_sessions_->SetTitleData(std::move(data));
  }
}

std::vector<IXAMOnline::TitlePeer> XAMState::GetTitlePeers() {
  std::vector<IXAMOnline::TitlePeer> result;
  std::lock_guard lock(online_mutex_);
  if (online_sessions_) {
    for (online::SessionService::TitlePeer& peer : online_sessions_->GetTitlePeers()) {
      result.push_back({peer.xuid, peer.connected, peer.in_session, std::move(peer.data)});
    }
  }
  return result;
}

void XAMState::StopOnline() {
  online::VirtualNet* net = nullptr;
  online::upnp::PortMapping* upnp = nullptr;
  {
    // None made after the title ends.
    std::lock_guard lock(online_mutex_);
    online_started_ = true;
    net = online_net_.get();
    upnp = online_upnp_.get();
  }
  // Outside the lock: the network's thread is joined, and the network lives until the state.
  if (net) {
    net->Stop();
  }
  if (upnp) {
    upnp->Release();
  }
}

u32 XAMState::AllocHeap(u32 size) {
  const u32 address = title_.heap.SystemHeapAlloc(size);
  if (address) {
    std::lock_guard lock(heap_mutex_);
    heap_blocks_.insert_or_assign(address, size);
  }
  return address;
}

bool XAMState::FreeHeap(u32 address) {
  {
    std::lock_guard lock(heap_mutex_);
    if (heap_blocks_.erase(address) == 0) {
      return false;
    }
  }
  title_.heap.SystemHeapFree(address);
  return true;
}

void XAMState::AttachInput(rex::hid::IInputSystem* input) {
  kernel::INotificationBroadcaster& notifier = title_.notifier;
  input_ = input;
  if (input_) {
    pad_watch_ = input_->OnConnectionChange([&notifier](u32, bool) {
      notifier.BroadcastNotification(kXNotificationSystemInputDevicesChanged, 0);
    });
  } else {
    REXHID_INFO("no input system is attached, the title sees no pads");
  }
}

void XAMState::DetachInput() {
  pad_watch_ = {};
  input_ = nullptr;
}

}  // namespace rex::xam
