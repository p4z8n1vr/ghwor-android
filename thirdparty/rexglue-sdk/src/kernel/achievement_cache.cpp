/**
 * @file        kernel/achievement_cache.cpp
 * @brief       The title's achievements as files for launchers (see kernel/achievement_cache.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "kernel/achievement_cache.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/string/text.h>

namespace rex::kernel {
namespace {

using rex::filesystem::XDBFAchievementTableEntry;
using rex::filesystem::XDBFSection;

/** The XLanguages a launcher knows (1-12), each the key of its texts in the cache. */
constexpr const char* kLanguageKeys[] = {"",   "en",      "ja", "de",      "fr", "es", "it",
                                         "ko", "zh-Hant", "pt", "zh-Hans", "pl", "ru"};
constexpr u32 kLanguageCount = static_cast<u32>(std::size(kLanguageKeys));

std::string Quote(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out += '"';
  for (const char c : text) {
    const auto ch = static_cast<unsigned char>(c);
    if (c == '"') {
      out += "\\\"";
    } else if (c == '\\') {
      out += "\\\\";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (ch < 0x20 || ch == 0x7F) {
      out += std::format("\\u{:04X}", static_cast<u32>(ch));
    } else {
      out += c;
    }
  }
  out += '"';
  return out;
}

bool SameContent(const std::filesystem::path& path, const void* data, size_t size) {
  std::error_code ec;
  if (std::filesystem::file_size(path, ec) != size || ec) {
    return false;
  }
  std::ifstream file(path, std::ios::binary);
  const std::string existing((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  return existing.size() == size &&
         std::equal(existing.begin(), existing.end(), static_cast<const char*>(data));
}

/** Written as a temporary file and renamed, so that a launcher never reads half a file. */
bool WriteIfChanged(const std::filesystem::path& path, const void* data, size_t size) {
  if (SameContent(path, data, size)) {
    return true;
  }
  std::filesystem::path temporary = path;
  temporary += ".tmp";
  {
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (!file || !file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size))) {
      REXSYS_WARN("Achievement cache: cannot write {}", rex::string::PathToUTF8(temporary));
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::rename(temporary, path, ec);
  if (ec) {
    REXSYS_WARN("Achievement cache: cannot replace {}: {}", rex::string::PathToUTF8(path),
                ec.message());
    std::filesystem::remove(temporary, ec);
    return false;
  }
  return true;
}

}  // namespace

void WriteAchievementCache(const rex::filesystem::IXDBFTitleData& db, u32 title_id,
                           XLanguage loaded_language, const std::vector<Achievement>& achievements,
                           const std::filesystem::path& dir) {
  if (!db.IsValid() || dir.empty() || title_id == 0) {
    return;
  }
  std::error_code ec;
  const std::string title_hex = std::format("{:08X}", title_id);
  const std::filesystem::path icon_dir = dir / title_hex;
  std::filesystem::create_directories(icon_dir, ec);
  if (ec) {
    REXSYS_WARN("Achievement cache: cannot create {}: {}", rex::string::PathToUTF8(icon_dir),
                ec.message());
    return;
  }

  // The languages the XDBF has: those it has the title's name in, as GetSupportedLanguage.
  std::vector<XLanguage> languages;
  for (u32 l = 1; l < kLanguageCount; ++l) {
    if (!db.GetTitle(static_cast<XLanguage>(l)).empty()) {
      languages.push_back(static_cast<XLanguage>(l));
    }
  }
  const XLanguage default_language = db.GetDefaultLanguage();
  if (std::ranges::find(languages, default_language) == languages.end() &&
      static_cast<u32>(default_language) > 0 &&
      static_cast<u32>(default_language) < kLanguageCount) {
    languages.insert(languages.begin(), default_language);
  }
  const XLanguage loaded = db.GetSupportedLanguage(loaded_language);
  const auto key = [](XLanguage language) {
    const auto index = static_cast<u32>(language);
    return index < kLanguageCount ? kLanguageKeys[index] : "";
  };

  // The title's own icon: the XDBF's image 0x8000, the one the console's dashboard shows.
  if (const auto title_icon = db.GetIcon(); title_icon && title_icon.size > 0) {
    WriteIfChanged(icon_dir / "title.png", title_icon.buffer, title_icon.size);
  }

  std::string content = std::format(
      "# The achievements of title {0}, for launchers: written by the ReXGlue runtime when it "
      "loads\n"
      "# them, if they changed. The unlocks are in {0}.toml, the icons in the folder {0}.\n\n",
      title_hex);
  content += std::format("title_id = \"{}\"\n", title_hex);
  content += std::format("title = {}\n", Quote(db.GetTitle()));
  content += std::format("default_language = \"{}\"\n", key(default_language));
  content += "languages = [";
  for (size_t i = 0; i < languages.size(); ++i) {
    content += std::format("{}\"{}\"", i ? ", " : "", key(languages[i]));
  }
  content += "]\n";

  const std::vector<XDBFAchievementTableEntry> entries = db.GetAchievements();
  std::vector<u32> icons_written;
  for (const Achievement& achievement : achievements) {
    const auto entry = std::ranges::find_if(entries, [&](const XDBFAchievementTableEntry& e) {
      return static_cast<u32>(e.id) == achievement.id;
    });

    // The icon: the XDBF's image, as it is.
    std::string icon;
    if (achievement.image_id != 0) {
      bool written = std::ranges::find(icons_written, achievement.image_id) != icons_written.end();
      if (!written) {
        const auto block = db.GetEntry(XDBFSection::kImage, achievement.image_id);
        if (block && block.size > 0 &&
            WriteIfChanged(icon_dir / std::format("{}.png", achievement.image_id), block.buffer,
                           block.size)) {
          icons_written.push_back(achievement.image_id);
          written = true;
        }
      }
      if (written) {
        icon = std::format("{}/{}.png", title_hex, achievement.image_id);
      }
    }

    content += "\n[[achievements]]\n";
    content += std::format("id = {}\n", achievement.id);
    content += std::format("gamerscore = {}\n", achievement.gamerscore);
    content += std::format("flags = {}\n", achievement.flags);
    content += std::format("image_id = {}\n", achievement.image_id);
    if (!icon.empty()) {
      content += std::format("icon = \"{}\"\n", icon);
    }

    // The texts per language. The loaded language's come from the achievement as loaded when
    // achievements.toml gave them, or when the achievement is not in the XDBF at all.
    struct Texts {
      std::string label;
      std::string description;
      std::string unachieved;
    };
    const auto texts_in = [&](XLanguage language) -> Texts {
      bool from_xdbf = entry != entries.end();
      if (from_xdbf && language == loaded) {
        from_xdbf = db.GetStringTableEntry(loaded, entry->label_id) == achievement.label;
      }
      if (!from_xdbf) {
        return {achievement.label, achievement.description, achievement.unachieved_description};
      }
      return {db.GetStringTableEntry(language, entry->label_id),
              db.GetStringTableEntry(language, entry->description_id),
              db.GetStringTableEntry(language, entry->unachieved_id)};
    };
    std::vector<std::pair<XLanguage, Texts>> per_language;
    for (const XLanguage language : languages) {
      if (entry == entries.end() && language != loaded) {
        continue;
      }
      per_language.emplace_back(language, texts_in(language));
    }
    if (per_language.empty()) {
      per_language.emplace_back(loaded, texts_in(loaded));
    }
    constexpr const char* kTables[] = {"label", "description", "unachieved_description"};
    for (int field = 0; field < 3; ++field) {
      content += std::format("[achievements.{}]\n", kTables[field]);
      for (const auto& [language, texts] : per_language) {
        const std::string& text = field == 0   ? texts.label
                                  : field == 1 ? texts.description
                                               : texts.unachieved;
        content += std::format("{} = {}\n", key(language), Quote(text));
      }
    }
  }

  const std::filesystem::path info_path = dir / (title_hex + ".info.toml");
  if (!SameContent(info_path, content.data(), content.size()) &&
      WriteIfChanged(info_path, content.data(), content.size())) {
    REXSYS_INFO("Achievement cache: {} achievements, {} icons, {} languages in {}",
                achievements.size(), icons_written.size(), languages.size(),
                rex::string::PathToUTF8(dir));
  }
}

}  // namespace rex::kernel
