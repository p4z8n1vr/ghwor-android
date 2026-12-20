/**
 * @file        ui/overlay/achievement_toast.h
 * @brief       Unlock toast at the top of the screen that dismisses itself, a card in DialogStyle.
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <rex/platform.h>
#include <rex/types.h>
#include "ui/overlay/achievement_notification.h"
#include "ui/overlay/achievement_icon_cache.h"

namespace rex::ui {

/**
 * A card at the top center of the screen in the overlays' language: the achievement's icon,
 * "ACHIEVEMENT UNLOCKED", the name, the description (two lines at most), the gamerscore in a pill,
 * and a bar for the time left. It slides down from above the screen, stays 6 s and fades out, one
 * toast after another, on the foreground draw list.
 */
class AchievementToastDialog : public AchievementNotificationDialog {
 public:
  explicit AchievementToastDialog(const ModuleOverlayContext& context);
  ~AchievementToastDialog() override;

  /** Queues a toast. Safe to call from any thread. */
  void Push(const Achievement& achievement) override;

  /** Only while a toast is queued or showing: it slides and fades. */
  bool NeedsContinuousPaint() const override;

  bool Draw(ImGuiIO& io) override;

 private:
  static constexpr f32 kDisplaySeconds = 6.0f;
  static constexpr f32 kEnterSeconds = 0.4f;
  static constexpr f32 kExitSeconds = 0.45f;

  struct PendingToast {
    Achievement achievement;
    std::chrono::steady_clock::time_point arrived;
    // NOLINTNEXTLINE(readability-redundant-member-init) designated initializers omit this field
    std::optional<std::chrono::steady_clock::time_point> visible_since = {};
    bool localized = false; /**< The texts are in the overlays' language. */
  };

  IAchievementRegistry* registry_ = nullptr;
  mutable std::mutex mutex_;
  std::deque<PendingToast> queue_;
  AchievementIconCache icon_cache_;
};

}  // namespace rex::ui
