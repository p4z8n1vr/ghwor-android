#include "xam/xam_title_lifecycle.h"

#include "xam/socket_object.h"
#include "xam/xam_state.h"
#include <rex/filesystem/xdbf.h>
#include <rex/xam/content_manager.h>
#include <rex/xam/achievement_manager.h>
#include <rex/xam/title_lifecycle.h>

namespace rex::xam {

XAMTitleLifecycle::XAMTitleLifecycle() = default;

XAMTitleLifecycle::~XAMTitleLifecycle() = default;

Result<void> XAMTitleLifecycle::AttachTitle(const XAMKernelInterfaces& title) {
  auto state = std::make_unique<XAMState>(title);
  std::lock_guard lock(state_mutex_);
  state->SetInviteGate(invite_gate_);
  state->SetTitleData(title_data_);
  state_ = std::move(state);
  return {};
}

void XAMTitleLifecycle::AttachSystems(rex::ui::IUISystem* ui, rex::hid::IInputSystem* input,
                                      const VideoMode& video_mode) {
  state_->AttachInput(input);
  state_->SetVideoMode(video_mode);
  state_->SetUI(ui);
}

void XAMTitleLifecycle::SetTitleLanguage(rex::kernel::XLanguage language) {
  state_->SetUserLanguage(language);
}

void XAMTitleLifecycle::DetachSystems() {
  if (state_) {
    state_->DetachInput();
    state_->SetUI(nullptr);
  }
}

void XAMTitleLifecycle::ShutdownSockets() {
  if (state_) {
    ::rex::xam::ShutdownSockets(state_->GetTitle().objects);
    // Online play's network stops with the title's sockets: its thread reaches the title's
    // objects (a QoS lookup's event), which go away next.
    state_->StopOnline();
  }
}

void XAMTitleLifecycle::DestroyApps() {
  if (state_) {
    state_->ReleaseApps();
  }
}

void XAMTitleLifecycle::DetachTitle() {
  std::unique_ptr<XAMState> state;
  {
    std::lock_guard lock(state_mutex_);
    state = std::move(state_);
  }
  // Destroyed outside the lock: its network's thread is joined, and asks the gate.
  state.reset();
}

IContentManager& XAMTitleLifecycle::GetContentManager() {
  return state_->GetContentManager();
}

IAchievementManager& XAMTitleLifecycle::GetAchievementManager() {
  return state_->GetAchievementManager();
}

u32 XAMTitleLifecycle::GetTitleID() const {
  return state_->GetTitleID();
}

std::unique_ptr<filesystem::IXDBFTitleData> XAMTitleLifecycle::GetTitleXDBF() const {
  return state_->OpenTitleXDBF();
}

void XAMTitleLifecycle::SetInviteGate(MoveOnlyFunction<bool()> gate) {
  // Shared by every title's sessions, which copy it to ask it outside their locks.
  std::function<bool()> shared;
  if (gate) {
    auto held = std::make_shared<MoveOnlyFunction<bool()>>(std::move(gate));
    shared = [held] { return (*held)(); };
  }
  std::lock_guard lock(state_mutex_);
  invite_gate_ = shared;
  if (state_) {
    state_->SetInviteGate(std::move(shared));
  }
}

void XAMTitleLifecycle::SetTitleData(std::vector<u8> data) {
  std::shared_ptr<const std::vector<u8>> block;
  if (!data.empty()) {
    block = std::make_shared<const std::vector<u8>>(std::move(data));
  }
  std::lock_guard lock(state_mutex_);
  title_data_ = block;
  if (state_) {
    state_->SetTitleData(std::move(block));
  }
}

std::vector<IXAMOnline::TitlePeer> XAMTitleLifecycle::GetTitlePeers() {
  std::lock_guard lock(state_mutex_);
  return state_ ? state_->GetTitlePeers() : std::vector<TitlePeer>();
}

}  // namespace rex::xam
