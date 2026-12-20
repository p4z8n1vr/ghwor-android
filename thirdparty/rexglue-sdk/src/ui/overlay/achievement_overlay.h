/**
 * @file        ui/overlay/achievement_overlay.h
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <optional>
#include <vector>

#include <rex/types.h>
#include <rex/platform.h>
#include <rex/title.h>
#include <rex/ui/ui_system.h>

#include "ui/overlay/achievement_icon_cache.h"

namespace rex::ui {

struct ModuleOverlayContext;

/**
 * The achievement list (F7): a card at the center of the screen in DialogStyle and the overlays'
 * language, the game dimmed behind it. The title, the key that closes it, "13 / 30", the
 * gamerscore and the progress, then each achievement with its icon (dimmed while locked), name,
 * description (the unachieved one while locked), gamerscore and unlock date, or "Locked"; a secret
 * achievement shows as secret until unlocked.
 */
class AchievementsOverlayDialog : public DialogBase {
 public:
  explicit AchievementsOverlayDialog(const ModuleOverlayContext& context);
  ~AchievementsOverlayDialog() override;

  /**
   * Drawn with the title's frames: the list changes only when an achievement unlocks (painting
   * continuously repaints at the host's refresh rate while it is open).
   */
  bool NeedsContinuousPaint() const override { return false; }

  bool Draw(ImGuiIO& io) override;

 private:
  ImTextureData* GetIcon(const Achievement& achievement);

  const ModuleOverlayContext& context_;
  std::optional<AchievementIconCache> icon_cache_;
  /** The achievements' texts in the overlays' language, made again when it or the list changes. */
  std::vector<Achievement> localized_;
  u32 localized_language_ = 0;
};

}  // namespace rex::ui
