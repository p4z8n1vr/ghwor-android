/**
 * @file        xam/xam_state.h
 * @brief       What the XAM services own for one running title
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/hid/input_system.h>
#include <rex/kernel/types/content.h>
#include <rex/kernel/title_runtime.h>
#include <rex/xam/app_manager.h>
#include <rex/xam/online.h>
#include <rex/xam/title_lifecycle.h>
#include "xam/xam_title.h"
#include <rex/xam/user_profile.h>
#include <rex/kernel/heap.h>
#include <rex/types.h>
#include <rex/utility.h>

#include "xam/achievement_manager.h"
#include "xam/content_manager.h"

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace rex::xam {

namespace online {
struct Endpoint;
class SessionService;
class SteamBridge;
class VirtualNet;
namespace upnp {
class PortMapping;
}  // namespace upnp
}  // namespace online

/** The launch request state that the XAM loader exports keep. */
struct XAMLoaderState {
  bool launch_data_present = false; /**< True once the title stored launch data. */
  std::vector<u8> launch_data;
  u32 launch_flags = 0;
  std::string launch_path; /**< `game:\default.xex` when the title passed no path. */
};

class XAMState;

/** Returns the state of the attached title, null while no title is attached. */
XAMState* FindCurrentXAM();

/** Returns the state of the attached title, which must exist. */
XAMState& CurrentXAM();

/** Returns the kernel interfaces of the attached title, which must exist. */
const XAMTitle& CurrentTitle();

/**
 * The content, profile, achievement and app managers, the XAM heap and the input connection of
 * one running title.
 */
class XAMState : public rex::NonCopyable {
 public:
  /**
   * Creates the managers and registers the apps.
   *
   * @param title The kernel interfaces of the title. Each outlives this object.
   */
  explicit XAMState(const XAMKernelInterfaces& title);

  /** Frees every live XAM heap block. */
  ~XAMState();

  ContentManager& GetContentManager() { return *content_manager_; }

  AchievementManager& GetAchievementManager() { return *achievement_manager_; }

  rex::xam::UserProfile& GetUserProfile() { return *user_profile_; }

  rex::xam::AppManager& GetAppManager() { return *app_manager_; }

  /** Returns the title ID of the executable, 0 when the executable has no execution info. */
  u32 GetTitleID() const;

  /**
   * Returns the XDBF data of the executable, which reports invalid when the executable has no XDBF
   * section.
   */
  std::unique_ptr<rex::filesystem::IXDBFTitleData> OpenTitleXDBF() const;

  /** Destroys the app manager, which stops the registered apps. */
  void ReleaseApps();

  /**
   * Returns the virtual network of online play (kernel.online_play), made on first use from
   * kernel.online_port and kernel.online_host, through Steam's helper with kernel.online_steam.
   * Any thread.
   *
   * @return The network, null while the profile is offline or when its port cannot be opened.
   */
  online::VirtualNet* GetOnlineNet();

  /**
   * Returns Xbox Live's sessions between friends over the virtual network (online play), made
   * with it. Any thread.
   *
   * @return The sessions, null without the network.
   */
  online::SessionService* GetOnlineSessions();

  /**
   * Gives the title a network of its caller's making instead of the one GetOnlineNet makes (a
   * test's, on the loopback), and its sessions. Before the first GetOnlineNet.
   *
   * @param net The network, not started: it starts here, as a host.
   */
  void SetOnlineNet(std::unique_ptr<online::VirtualNet> net);

  /**
   * Sets when the title may be told of an accepted invite (IXAMOnline::SetInviteGate), for the
   * sessions made now or later. Any thread.
   *
   * @param gate The test, or an empty function for at once.
   */
  void SetInviteGate(std::function<bool()> gate);

  /** The app's block of data for the peers, and the peers' (IXAMOnline). */
  void SetTitleData(std::shared_ptr<const std::vector<u8>> data);
  std::vector<IXAMOnline::TitlePeer> GetTitlePeers();

  /**
   * Stops the virtual network: the title ends, and nothing it reaches (the title's objects, the
   * notifications) is touched from the network's thread afterwards. The router's forwarding of
   * the host's port is removed now, bounded by the router's answer.
   */
  void StopOnline();

  /**
   * Allocates a block from the XAM heap, which XamAlloc hands out for the system heap flag.
   *
   * @param size The size in bytes.
   * @return The guest address, 0 when the heap has no room.
   */
  u32 AllocHeap(u32 size);

  /**
   * Frees a block from AllocHeap.
   *
   * @return False when the address is not a live XAM heap block.
   */
  bool FreeHeap(u32 address);

  /**
   * Connects the input system the XamInput exports read and watches its pads. Null leaves the
   * title with no pads.
   */
  void AttachInput(rex::hid::IInputSystem* input);

  /** Stops watching the pads and forgets the input system. */
  void DetachInput();

  rex::hid::IInputSystem* GetInput() const { return input_; }

  u32 GetOnlineSchemaAddress() const { return online_schema_address_; }

  void SetOnlineSchemaAddress(u32 address) { online_schema_address_ = address; }

  /** Returns the XNetStartup parameter bytes, all 0 until the title sets them. */
  std::array<u8, 13>& GetNetStartupParams() { return net_startup_params_; }

  /**
   * Keeps a host object for a guest block of the XNet exports until TakeNetBlock (XNetQosLookup's
   * results, which the virtual network's thread fills). Any thread.
   */
  void KeepNetBlock(u32 address, std::shared_ptr<void> state);

  /** Takes the host object kept for a guest block, null when none is. Any thread. */
  std::shared_ptr<void> TakeNetBlock(u32 address);

  void IncrementShownPrompts() { ++shown_prompts_; }

  void DecrementShownPrompts() { --shown_prompts_; }

  int GetShownPrompts() const { return shown_prompts_; }

  void SetUI(rex::ui::IUISystem* ui) { ui_.store(ui, std::memory_order_release); }

  /** Returns the UI system, null for none. Any thread (the online network's asks for invites). */
  rex::ui::IUISystem* GetUI() const { return ui_.load(std::memory_order_acquire); }

  void SetVideoMode(const VideoMode& mode) { video_mode_ = mode; }

  const VideoMode& GetVideoMode() const { return video_mode_; }

  void SetUserLanguage(rex::kernel::XLanguage language) { user_language_ = language; }

  rex::kernel::XLanguage GetUserLanguage() const { return user_language_; }

  const XAMTitle& GetTitle() const { return title_; }

  XAMLoaderState& GetLoaderState() { return loader_state_; }

  /**
   * Counts XamInputGetState calls so the log can stop after the first few.
   *
   * @return The number of calls counted, this one included.
   */
  int CountInputStateCall() { return ++input_state_calls_; }

  /** Returns true while a disc swap that XamSwapDisc started has not ended. */
  bool IsDiscSwapInProgress() const {
    std::lock_guard lock(disc_swap_mutex_);
    return disc_swap_in_progress_;
  }

  /**
   * Marks a disc swap as in progress.
   *
   * @param completion_event Guest address of the event the swap sets when it ends.
   * @return False when a swap was already in progress.
   */
  bool BeginDiscSwap(u32 completion_event) {
    std::lock_guard lock(disc_swap_mutex_);
    if (disc_swap_in_progress_) {
      return false;
    }
    disc_swap_in_progress_ = true;
    disc_swap_event_ = completion_event;
    return true;
  }

  /**
   * Ends the disc swap in progress.
   *
   * @return The completion event of the swap, empty when no swap was in progress.
   */
  std::optional<u32> EndDiscSwap() {
    std::lock_guard lock(disc_swap_mutex_);
    if (!disc_swap_in_progress_) {
      return std::nullopt;
    }
    disc_swap_in_progress_ = false;
    return std::exchange(disc_swap_event_, 0);
  }

 private:
  /**
   * Makes the sessions of the network just made and starts it, with its Steam bridge when the
   * network's transport is one (kernel.online_steam). Under online_mutex_.
   */
  void StartOnlineLocked(const online::Endpoint& hub, online::SteamBridge* steam = nullptr);

  XAMTitle title_;
  std::unique_ptr<rex::xam::AppManager> app_manager_;
  std::unique_ptr<rex::xam::UserProfile> user_profile_;
  std::unique_ptr<ContentManager> content_manager_;
  std::unique_ptr<AchievementManager> achievement_manager_;
  std::mutex heap_mutex_;
  std::unordered_map<u32, u32> heap_blocks_;
  rex::hid::IInputSystem* input_ = nullptr;
  u32 online_schema_address_ = 0;
  std::atomic<rex::ui::IUISystem*> ui_{nullptr};
  VideoMode video_mode_;
  rex::kernel::XLanguage user_language_ = rex::kernel::XLanguage::kEnglish;
  XAMLoaderState loader_state_;
  std::array<u8, 13> net_startup_params_{};
  std::atomic<int> shown_prompts_{0};
  std::atomic<int> input_state_calls_{0};
  mutable std::mutex disc_swap_mutex_;
  bool disc_swap_in_progress_ = false;
  u32 disc_swap_event_ = 0;
  ScopeGuard pad_watch_;
  std::mutex net_blocks_mutex_;
  std::unordered_map<u32, std::shared_ptr<void>> net_blocks_;
  std::mutex online_mutex_;
  bool online_started_ = false;
  std::function<bool()> invite_gate_;
  std::shared_ptr<const std::vector<u8>> title_data_;
  /**
   * The network outlives its sessions, which unhook from it when destroyed; its thread, which
   * calls them, is stopped before either goes (StopOnline in the destructor).
   */
  std::unique_ptr<online::VirtualNet> online_net_;
  std::unique_ptr<online::SessionService> online_sessions_;
  /** The host's port forwarded by its router (kernel.online_upnp), released when the title ends. */
  std::unique_ptr<online::upnp::PortMapping> online_upnp_;
};

}  // namespace rex::xam
