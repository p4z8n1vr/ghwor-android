/**
 * @file        xam/xam_module.h
 * @brief       The XAM module and the settings it reads
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <span>
#include <string_view>

#include <rex/logging/logger.h>
#include <rex/module.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/xam/language.h>
#include <rex/xam/online.h>
#include <rex/xam/title_lifecycle.h>

#include "xam/categories.h"
#include "xam/xam_title_lifecycle.h"
#include "xam/xam_bodies.h"

REXLOG_TABLE(kXAMLog, xam)

namespace rex::xam {

/** The kernel settings the XAM exports read. Each points into the kernel module. */
struct XAMSettings {
  Setting<bool>* headless = nullptr;    /**< System dialogs answer at once without showing. */
  Setting<u32>* user_country = nullptr; /**< Console country code. */
  Setting<u32>* license_mask = nullptr; /**< Content license mask. */
  /** XamShowSigninUI acts as the sign-in UI the player cancels. */
  Setting<bool>* signin_ui_cancel = nullptr;
  /** Users 1-3 with a controller are guests of the profile. */
  Setting<bool>* signin_guests = nullptr;
  /** The signed-in profile's folder, empty for the user data folder. */
  Setting<std::filesystem::path>* profile_root = nullptr;
  /** The signed-in profile's name, UTF-8, empty for User. */
  Setting<std::string>* profile_name = nullptr;
  /** Online play: the profile is signed in to Xbox Live with an online XUID of its own. */
  Setting<bool>* online_play = nullptr;
  /** Online play: the online XUID in place of the profile's, empty for the profile's. */
  Setting<std::string>* online_xuid = nullptr;
  /** Online play: the UDP port of the virtual network, 0 for a free one. */
  Setting<u32>* online_port = nullptr;
  /** Online play: the friend to join as address:port, empty to be the host. */
  Setting<std::string>* online_host = nullptr;
  /** Online play through Steam, in the helper process rexsteam.exe. */
  Setting<bool>* online_steam = nullptr;
  /** Online play, hosting: the router asked to forward the port (UPnP). */
  Setting<bool>* online_upnp = nullptr;
  /** Without online play, a native socket bound to every address takes the loopback. */
  Setting<bool>* net_loopback_without_online = nullptr;
};

/** Returns the settings the XAM exports read. */
const XAMSettings& GetXAMSettings();

/**
 * Reports whether user 1-3 is signed in as a guest of the profile (kernel.signin_guests): a
 * controller is assigned to it. Guests have no saves of their own, so the content exports refuse
 * them (xam_content.cpp).
 */
bool IsGuestUser(u32 user_index);

/**
 * The XAM module. It serves the title events, the title managers, the language detection and what
 * the app tells online play.
 */
class XAMModule final : public IModule {
 public:
  REX_MODULE_SERVES(::rex::xam::IXAMTitleLifecycle, ::rex::xam::IXAMTitleServices,
                    ::rex::xam::IXAMLanguage, ::rex::xam::IXAMExports, ::rex::xam::IXAMOnline)

  std::string_view GetName() const override;
  std::span<const InterfaceType> GetRequiredInterfaces() const override;
  [[nodiscard]] Result<void> Connect(IInterfaceFactory& factory) override;
  void Disconnect() override;
  [[nodiscard]] Result<void> Init() override;
  void Shutdown() override;
  IInterface* QueryInterface(std::string_view name, u32 version) override;

 private:
  XAMTitleLifecycle events_;
  XAMLanguage language_;
  XAMExports exports_;
  ISettingsRegistry* settings_ = nullptr;
  ILogger* logger_ = nullptr;
};

}  // namespace rex::xam
