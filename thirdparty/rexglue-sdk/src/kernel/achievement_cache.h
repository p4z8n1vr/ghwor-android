/**
 * @file        kernel/achievement_cache.h
 * @brief       The title's achievements as files a launcher can read without its executable
 *              (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <filesystem>
#include <vector>

#include <rex/filesystem/xdbf.h>
#include <rex/kernel/types/content.h>
#include <rex/title.h>
#include <rex/types.h>

namespace rex::kernel {

/**
 * Writes a title's achievements for launchers. They live in its executable (the XDBF in the XEX,
 * compressed and often encrypted), which a launcher should not have to read. Written next to the
 * unlocks (<dir>/<TITLEID>.toml), rewriting only what changed, each file through a temporary one:
 * - <dir>/<TITLEID>.info.toml: the title, its languages, and per achievement its id, gamerscore,
 *   flags, image id, icon, and label, description and unachieved description in every language the
 *   XDBF has (keys en, ja, de, fr, es, it, ko, zh-Hant, pt, zh-Hans, pl, ru). Texts that
 *   achievements.toml gave replace the XDBF's in the language they were loaded in;
 * - <dir>/<TITLEID>/<image_id>.png: the icons, the XDBF's images as they are;
 * - <dir>/<TITLEID>/title.png: the title's own icon, the XDBF's image 0x8000 (the dashboard's).
 * TitleApp's --achievements_cache_only writes them and quits, for a launcher that has just
 * installed the game.
 *
 * @param db The executable's XDBF.
 * @param title_id The title ID.
 * @param loaded_language The language the achievements were loaded in.
 * @param achievements The achievements as loaded, achievements.toml applied.
 * @param dir The folder of the unlocks.
 */
void WriteAchievementCache(const rex::filesystem::IXDBFTitleData& db, u32 title_id,
                           XLanguage loaded_language, const std::vector<Achievement>& achievements,
                           const std::filesystem::path& dir);

}  // namespace rex::kernel
