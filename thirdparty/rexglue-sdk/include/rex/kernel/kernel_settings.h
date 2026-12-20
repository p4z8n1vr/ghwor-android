/**
 * @file        kernel/kernel_settings.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <filesystem>
#include <string>

#include <rex/platform.h>
#include <rex/setting.h>
#include <rex/types.h>

namespace rex::kernel {

class REX_KERNEL_API KernelSettings final : public SettingOwner {
 public:
  REX_SETTING(bool, headless, false, "System dialogs answer at once without showing");
  REX_SETTING(u32, user_language, 1, "XLanguage ID, 0 follows the host language", kLockedInGame);
  REX_SETTING(u32, user_country, 103, "Console country code", kLockedInGame);
  REX_SETTING(u32, license_mask, 0, "Content license mask", kLockedInGame);
  REX_SETTING(std::string, command_line, "", "Arguments the title sees after default.xex",
              kLockedInGame);
  REX_SETTING(bool, signin_ui_cancel, false,
              "XamShowSigninUI acts as the system's sign-in UI closed without signing anyone in "
              "(XN_SYS_UI on, then off), as when the player cancels it on the console, instead of "
              "reporting a sign-in change of user 0");
  REX_SETTING(bool, signin_guests, false,
              "Users 1-3 with a controller are signed in as guests of the profile (user 0), as on "
              "the console: named after it (\"Name (1)\"), with default settings that are not "
              "saved and no saves of their own");
  REX_SETTING(std::filesystem::path, profile_root, "",
              "The signed-in profile's folder: its saves, its settings in each title and its "
              "achievement unlocks. Empty: the user data folder",
              kLockedInGame);
  REX_SETTING(
      std::string, profile_name, "",
      "The signed-in profile's name (UTF-8); the title gets it in ASCII, accents folded, at "
      "most 15 characters. Empty: User",
      kLockedInGame);
  REX_SETTING(std::string, debug_text_encoding, "utf8",
              "Encoding of narrow debug text of the title", Allowed("utf8", "shift_jis"));
  REX_SETTING(bool, online_play, false,
              "Online play between friends (experimental): the profile is signed in to Xbox Live "
              "with an online XUID of its own (kept in its folder, online_xuid.txt), has the "
              "multiplayer privileges and a network cable. Off: offline, as before",
              kLockedInGame);
  REX_SETTING(std::string, online_xuid, "",
              "The online XUID to use instead of the profile's (16 hexadecimal digits beginning "
              "0009), for two instances of a title on one PC with copies of one profile. Empty: "
              "the profile's",
              kLockedInGame);
  REX_SETTING(u32, online_port, 3074,
              "Online play: the UDP port this PC's title takes for its friends (one port for "
              "every player; a second instance on one PC needs another). 0 takes a free one",
              Range{0, 65535}, kLockedInGame);
  REX_SETTING(std::string, online_host, "",
              "Online play: the friend whose title to join, as address:port (a direct "
              "connection). Empty: this PC's title is the host its friends join",
              kLockedInGame);
  REX_SETTING(bool, online_steam, false,
              "Online play through Steam (Steam running and signed in): the Steam friends running "
              "this title in its friends list, invites, and Valve's relays, so no port is opened. "
              "Steam runs in rexsteam.exe, next to the title, as app 480 (Spacewar), which Steam "
              "shows to the friends",
              kLockedInGame);
  REX_SETTING(bool, online_upnp, true,
              "Online play, hosting: ask the router (UPnP) to forward the UDP port (online_port) "
              "to this PC while the title runs, so friends over the internet can join; nothing is "
              "asked when the router's own internet address is private (carrier-grade NAT), which "
              "the log says. Off: the port is forwarded by hand, or not at all",
              kLockedInGame);
  REX_SETTING(bool, net_loopback_without_online, true,
              "Without online play (the profile not signed in to Xbox Live), a socket the title "
              "binds to every network (0.0.0.0) is bound to this PC's loopback (127.0.0.1) "
              "instead: the title's own network code still works on the PC, nothing outside it "
              "can reach the socket, and Windows' firewall does not ask for access",
              kLockedInGame);

  KernelSettings();
};

}  // namespace rex::kernel
