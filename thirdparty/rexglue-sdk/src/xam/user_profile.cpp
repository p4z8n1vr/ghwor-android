/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <sstream>

#include <format>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>
#include <rex/string/text.h>
#include <rex/xam/content_manager.h>
#include <rex/xam/user_profile.h>

namespace rex::xam {

namespace {

/** Online XUIDs on Xbox Live begin with 0009: the rest of a profile's is random. */
constexpr u64 kOnlineXUIDPrefix = 0x0009000000000000ull;
constexpr u64 kOnlineXUIDPrefixMask = 0xFFFF000000000000ull;

/** The file in a profile's folder that keeps its online XUID. */
constexpr std::string_view kOnlineXUIDFile = "online_xuid.txt";

/** An online XUID written as 16 hexadecimal digits, spaces around ignored, else 0. */
u64 ParseOnlineXUID(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  if (text.size() != 16 || text.find_first_not_of("0123456789abcdefABCDEF") != text.npos) {
    return 0;
  }
  u64 xuid = 0;
  for (const char c : text) {
    const u64 digit =
        c <= '9' ? static_cast<u64>(c - '0') : static_cast<u64>((c | 0x20) - 'a' + 10);
    xuid = (xuid << 4) | digit;
  }
  return (xuid & kOnlineXUIDPrefixMask) == kOnlineXUIDPrefix && xuid != kOnlineXUIDPrefix ? xuid
                                                                                          : 0;
}

/**
 * A profile name for the title: ASCII, at most 15 characters. Latin letters with accents (U+00C0
 * to U+017F) lose them; other characters are left out.
 */
std::string GamerName(std::string_view utf8) {
  // U+00C0 to U+017F without their accents, 32 a line; '?' where it takes two letters (kTwo) or
  // none (the signs x and /).
  static constexpr char kFolded[] =
      "AAAAAA?CEEEEIIIIDNOOOOO?OUUUUY??"
      "aaaaaa?ceeeeiiiidnooooo?ouuuuy?y"
      "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGg"
      "GgGgHhHhIiIiIiIiIi??JjKkkLlLlLlL"
      "lLlNnNnNnnNnOoOoOo??RrRrRrSsSsSs"
      "SsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
  static_assert(sizeof(kFolded) - 1 == 0x180 - 0xC0);
  static constexpr std::pair<u32, const char*> kTwo[] = {
      {0xC6, "AE"},  {0xDE, "Th"},  {0xDF, "ss"},  {0xE6, "ae"}, {0xFE, "th"},
      {0x132, "IJ"}, {0x133, "ij"}, {0x152, "OE"}, {0x153, "oe"}};
  std::string name;
  for (size_t i = 0; i < utf8.size();) {
    // The next character's code point.
    u32 c = static_cast<u8>(utf8[i]);
    const size_t length = c < 0x80           ? 1
                          : (c >> 5) == 0x6  ? 2
                          : (c >> 4) == 0xE  ? 3
                          : (c >> 3) == 0x1E ? 4
                                             : 1;
    if (length > 1) {
      c &= 0x7Fu >> length;
      for (size_t k = 1; k < length && i + k < utf8.size(); ++k) {
        c = (c << 6) | (static_cast<u8>(utf8[i + k]) & 0x3Fu);
      }
    }
    i += length;
    if (c >= 0x20 && c < 0x7F) {
      name += static_cast<char>(c);
    } else if (c >= 0xC0 && c < 0x180 && kFolded[c - 0xC0] != '?') {
      name += kFolded[c - 0xC0];
    } else {
      for (const auto& [code, letters] : kTwo) {
        if (code == c) {
          name += letters;
        }
      }
    }
  }
  while (!name.empty() && name.front() == ' ') {
    name.erase(name.begin());
  }
  name = name.substr(0, 15);
  while (!name.empty() && name.back() == ' ') {
    name.pop_back();
  }
  return name;
}

}  // namespace

void UserProfile::SetName(std::string_view utf8) {
  std::string name = GamerName(utf8);
  name_ = name.empty() ? "User" : std::move(name);
}

void UserProfile::SignInOnline(const std::filesystem::path& folder, std::string_view chosen_xuid) {
  u64 xuid = 0;
  if (!chosen_xuid.empty()) {
    xuid = ParseOnlineXUID(chosen_xuid);
    if (!xuid) {
      REXSYS_WARN(
          "Online play: kernel.online_xuid \"{}\" is not an online XUID (16 hexadecimal digits "
          "beginning 0009), the profile's is used",
          chosen_xuid);
    }
  }
  const std::filesystem::path file =
      folder.empty() ? std::filesystem::path() : folder / kOnlineXUIDFile;
  if (!xuid && !file.empty()) {
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
      if (auto bytes = rex::platform::ReadHostFile(file)) {
        const std::string text(bytes->begin(), bytes->end());
        xuid = ParseOnlineXUID(text.substr(0, text.find('\n')));
      }
      if (!xuid) {
        REXSYS_WARN("Online play: {} does not hold an online XUID, a new one is made",
                    rex::string::PathToUTF8(file));
      }
    }
  }
  if (!xuid) {
    // 48 random bits under the 0009 prefix: two friends' profiles never share one in practice.
    std::random_device random;
    do {
      xuid =
          kOnlineXUIDPrefix |
          (((static_cast<u64>(random()) << 16) ^ static_cast<u64>(random())) & 0xFFFFFFFFFFFFull);
    } while (xuid == kOnlineXUIDPrefix);
    if (file.empty()) {
      REXSYS_WARN("Online play: no profile folder, the online XUID {:016X} lasts this session only",
                  xuid);
    } else if (auto written = rex::platform::WriteHostFile(file, std::format("{:016X}\n", xuid));
               !written) {
      REXSYS_WARN(
          "Online play: {} is not written ({}), the online XUID {:016X} lasts this session "
          "only",
          rex::string::PathToUTF8(file), written.error().message, xuid);
    }
  }
  online_xuid_ = xuid;
  REXSYS_INFO("Online play: \"{}\" signed in to Xbox Live, online XUID {:016X}", name_, xuid);
}

UserProfile::UserProfile() {
  // A title rejects any XUID with bits 54 or 55 set (mask 0x00C0000000000000).
  xuid_ = 0xB13EBABEBABEBABE;
  name_ = "User";

  // XPROFILE_GAMER_YAXIS_INVERSION
  AddSetting(std::make_unique<Int32Setting>(0x10040002, 0));
  // XPROFILE_OPTION_CONTROLLER_VIBRATION
  AddSetting(std::make_unique<Int32Setting>(0x10040003, 3));
  // XPROFILE_GAMERCARD_ZONE
  AddSetting(std::make_unique<Int32Setting>(0x10040004, 0));
  // XPROFILE_GAMERCARD_REGION
  AddSetting(std::make_unique<Int32Setting>(0x10040005, 0));
  // XPROFILE_GAMERCARD_CRED
  AddSetting(std::make_unique<Int32Setting>(0x10040006, 0xFA));
  // XPROFILE_GAMERCARD_REP
  AddSetting(std::make_unique<FloatSetting>(0x5004000B, 0.0f));
  // XPROFILE_OPTION_VOICE_MUTED
  AddSetting(std::make_unique<Int32Setting>(0x1004000C, 0));
  // XPROFILE_OPTION_VOICE_THRU_SPEAKERS
  AddSetting(std::make_unique<Int32Setting>(0x1004000D, 0));
  // XPROFILE_OPTION_VOICE_VOLUME
  AddSetting(std::make_unique<Int32Setting>(0x1004000E, 0x64));
  // XPROFILE_GAMERCARD_MOTTO
  AddSetting(std::make_unique<UnicodeSetting>(0x402C0011, u""));
  // XPROFILE_GAMERCARD_TITLES_PLAYED
  AddSetting(std::make_unique<Int32Setting>(0x10040012, 1));
  // XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040013, 0));
  // XPROFILE_GAMER_DIFFICULTY
  AddSetting(std::make_unique<Int32Setting>(0x10040015, 0));
  // XPROFILE_GAMER_CONTROL_SENSITIVITY
  AddSetting(std::make_unique<Int32Setting>(0x10040018, 0));
  // Preferred color 1
  AddSetting(std::make_unique<Int32Setting>(0x1004001D, 0xFFFF0000u));
  // Preferred color 2
  AddSetting(std::make_unique<Int32Setting>(0x1004001E, 0xFF00FF00u));
  // XPROFILE_GAMER_ACTION_AUTO_AIM
  AddSetting(std::make_unique<Int32Setting>(0x10040022, 1));
  // XPROFILE_GAMER_ACTION_AUTO_CENTER
  AddSetting(std::make_unique<Int32Setting>(0x10040023, 0));
  // XPROFILE_GAMER_ACTION_MOVEMENT_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040024, 0));
  // XPROFILE_GAMER_RACE_TRANSMISSION
  AddSetting(std::make_unique<Int32Setting>(0x10040026, 0));
  // XPROFILE_GAMER_RACE_CAMERA_LOCATION
  AddSetting(std::make_unique<Int32Setting>(0x10040027, 0));
  // XPROFILE_GAMER_RACE_BRAKE_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040028, 0));
  // XPROFILE_GAMER_RACE_ACCELERATOR_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040029, 0));
  // XPROFILE_GAMERCARD_TITLE_CRED_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040038, 0));
  // XPROFILE_GAMERCARD_TITLE_ACHIEVEMENTS_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040039, 0));

  // XPROFILE_GAMERCARD_PICTURE_KEY
  AddSetting(std::make_unique<UnicodeSetting>(0x4064000F, u"gamercard_picture_key"));

  // XPROFILE_TITLE_SPECIFIC1
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFF));
  // XPROFILE_TITLE_SPECIFIC2
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFE));
  // XPROFILE_TITLE_SPECIFIC3
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFD));
}

void UserProfile::AddSetting(std::unique_ptr<Setting> setting) {
  Setting* previous_setting = setting.get();
  std::swap(settings_[setting->setting_id], previous_setting);

  if (setting->is_set && setting->IsTitleSpecific()) {
    SaveSetting(setting.get());
  }

  if (previous_setting) {
    for (auto vec_it = setting_list_.begin(); vec_it != setting_list_.end(); ++vec_it) {
      if (vec_it->get() == previous_setting) {
        vec_it->swap(setting);
        break;
      }
    }
  } else {
    setting_list_.push_back(std::move(setting));
  }
}

UserProfile::Setting* UserProfile::GetSetting(u32 setting_id) {
  const auto& it = settings_.find(setting_id);
  if (it == settings_.end()) {
    return nullptr;
  }
  UserProfile::Setting* setting = it->second;
  if (setting->IsTitleSpecific()) {
    if (title_id_() != setting->loaded_title_id) {
      LoadSetting(setting);
    }
  }
  return setting;
}

void UserProfile::LoadSetting(UserProfile::Setting* setting) {
  if (setting->IsTitleSpecific()) {
    auto content_dir = content_->ResolveGameUserContentPath();
    auto setting_id = std::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    if (auto serialized_data = rex::platform::ReadHostFile(file_path)) {
      setting->Deserialize(*serialized_data);
      setting->loaded_title_id = title_id_();
    }
  } else {
    REXSYS_WARN("Attempting to load unsupported profile setting from disk");
  }
}

void UserProfile::SaveSetting(UserProfile::Setting* setting) {
  if (setting->IsTitleSpecific()) {
    auto serialized_setting = setting->Serialize();
    auto content_dir = content_->ResolveGameUserContentPath();
    std::error_code ec;
    std::filesystem::create_directories(content_dir, ec);
    if (ec) {
      REXSYS_WARN("profile setting is not saved, {}", ec.message());
      return;
    }
    auto setting_id = std::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    if (auto written = rex::platform::WriteHostFile(file_path, serialized_setting); !written) {
      REXSYS_WARN("profile setting is not saved, {}", written.error().message);
    }
  } else {
    REXSYS_WARN("Attempting to save unsupported profile setting to disk");
  }
}

}  // namespace rex::xam
