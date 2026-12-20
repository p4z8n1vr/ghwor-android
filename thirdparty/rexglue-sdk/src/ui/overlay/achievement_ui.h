/**
 * @file        ui/overlay/achievement_ui.h
 * @brief       Texts of the achievement toast and list in the overlays' language (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/title.h>
#include <rex/types.h>

namespace rex::ui {

struct AchievementTexts {
  const char* unlocked_header; /**< The toast's "ACHIEVEMENT UNLOCKED", uppercase. */
  const char* title;           /**< "Achievements". */
  const char* unlocked;        /**< "Unlocked". */
  const char* locked;          /**< "Locked". */
  const char* secret;          /**< A secret achievement's name while locked. */
  const char* secret_hint;     /**< And its description. */
  const char* close_hint;      /**< "{} to close", the key in place of {}. */
  const char* no_title;        /**< The list without a title running. */
};

/**
 * The texts for an XLanguage (IUISystem::GetOverlayLanguage): English, Japanese, German, French,
 * Spanish, Italian and Portuguese; the others get English.
 */
const AchievementTexts& AchievementTextsFor(u32 language);

/**
 * A secret achievement is hidden until unlocked: the SPA's "show unachieved" flag, 0x8, is clear.
 */
inline bool IsSecretAchievement(const Achievement& achievement) {
  return (achievement.flags & 0x8) == 0;
}

}  // namespace rex::ui
