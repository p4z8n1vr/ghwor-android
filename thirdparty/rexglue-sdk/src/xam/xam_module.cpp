/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2019 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include "xam/xam_module.h"

#include <format>

#include <rex/logging/logger.h>

#include "xam/xam_state.h"
#include "xam/xam_ui.h"
#include <rex/xam/title_lifecycle.h>
#include <rex/xam/language.h>

namespace rex {
namespace xam {

using namespace rex::kernel;

namespace {

XAMSettings g_settings;

template <typename T>
Result<Setting<T>*> FindSetting(ISettingsRegistry& settings, std::string_view name) {
  auto found = settings.Find(name);
  if (!found) {
    return Err<Setting<T>*>(ErrorCategory::kModule,
                            std::format("the setting {} is not registered", name));
  }
  if ((*found)->GetType() != ::rex::detail::TypeOf<T>()) {
    return Err<Setting<T>*>(ErrorCategory::kModule,
                            std::format("the setting {} has an unexpected type", name));
  }
  return static_cast<Setting<T>*>(*found);
}

}  // namespace

const XAMSettings& GetXAMSettings() {
  return g_settings;
}

std::string_view XAMModule::GetName() const {
  return "rexxam";
}

std::span<const InterfaceType> XAMModule::GetRequiredInterfaces() const {
  static constexpr InterfaceType kRequired[] = {ISettingsRegistry::kInterface, ILogger::kInterface};
  return kRequired;
}

Result<void> XAMModule::Connect(IInterfaceFactory& factory) {
  settings_ = factory.Get<ISettingsRegistry>();
  logger_ = factory.Get<ILogger>();
  return logger_->AddCategories(log::kXAMLog);
}

void XAMModule::Disconnect() {
  logger_->RemoveCategories(log::kXAMLog);
  logger_ = nullptr;
  settings_ = nullptr;
}

Result<void> XAMModule::Init() {
  XAMSettings found;
  auto headless = FindSetting<bool>(*settings_, "kernel.headless");
  if (!headless) {
    return Err(headless.error());
  }
  found.headless = *headless;
  auto user_country = FindSetting<u32>(*settings_, "kernel.user_country");
  if (!user_country) {
    return Err(user_country.error());
  }
  found.user_country = *user_country;
  auto license_mask = FindSetting<u32>(*settings_, "kernel.license_mask");
  if (!license_mask) {
    return Err(license_mask.error());
  }
  found.license_mask = *license_mask;
  auto signin_ui_cancel = FindSetting<bool>(*settings_, "kernel.signin_ui_cancel");
  if (!signin_ui_cancel) {
    return Err(signin_ui_cancel.error());
  }
  found.signin_ui_cancel = *signin_ui_cancel;
  auto signin_guests = FindSetting<bool>(*settings_, "kernel.signin_guests");
  if (!signin_guests) {
    return Err(signin_guests.error());
  }
  found.signin_guests = *signin_guests;
  auto profile_root = FindSetting<std::filesystem::path>(*settings_, "kernel.profile_root");
  if (!profile_root) {
    return Err(profile_root.error());
  }
  found.profile_root = *profile_root;
  auto profile_name = FindSetting<std::string>(*settings_, "kernel.profile_name");
  if (!profile_name) {
    return Err(profile_name.error());
  }
  found.profile_name = *profile_name;
  auto online_play = FindSetting<bool>(*settings_, "kernel.online_play");
  if (!online_play) {
    return Err(online_play.error());
  }
  found.online_play = *online_play;
  auto online_xuid = FindSetting<std::string>(*settings_, "kernel.online_xuid");
  if (!online_xuid) {
    return Err(online_xuid.error());
  }
  found.online_xuid = *online_xuid;
  auto online_port = FindSetting<u32>(*settings_, "kernel.online_port");
  if (!online_port) {
    return Err(online_port.error());
  }
  found.online_port = *online_port;
  auto online_host = FindSetting<std::string>(*settings_, "kernel.online_host");
  if (!online_host) {
    return Err(online_host.error());
  }
  found.online_host = *online_host;
  auto online_steam = FindSetting<bool>(*settings_, "kernel.online_steam");
  if (!online_steam) {
    return Err(online_steam.error());
  }
  found.online_steam = *online_steam;
  auto online_upnp = FindSetting<bool>(*settings_, "kernel.online_upnp");
  if (!online_upnp) {
    return Err(online_upnp.error());
  }
  found.online_upnp = *online_upnp;
  auto net_loopback_without_online =
      FindSetting<bool>(*settings_, "kernel.net_loopback_without_online");
  if (!net_loopback_without_online) {
    return Err(net_loopback_without_online.error());
  }
  found.net_loopback_without_online = *net_loopback_without_online;
  g_settings = found;
  return {};
}

void XAMModule::Shutdown() {
  g_settings = {};
}

IInterface* XAMModule::QueryInterface(std::string_view name, u32 version) {
  if (name == IXAMTitleLifecycle::kInterface.name &&
      version == IXAMTitleLifecycle::kInterface.version) {
    return static_cast<IXAMTitleLifecycle*>(&events_);
  }
  if (name == IXAMTitleServices::kInterface.name &&
      version == IXAMTitleServices::kInterface.version) {
    return static_cast<IXAMTitleServices*>(&events_);
  }
  if (name == IXAMLanguage::kInterface.name && version == IXAMLanguage::kInterface.version) {
    return static_cast<IXAMLanguage*>(&language_);
  }
  if (name == IXAMExports::kInterface.name && version == IXAMExports::kInterface.version) {
    return static_cast<IXAMExports*>(&exports_);
  }
  if (name == IXAMOnline::kInterface.name && version == IXAMOnline::kInterface.version) {
    return static_cast<IXAMOnline*>(&events_);
  }
  return IModule::QueryInterface(name, version);
}

bool XAMIsUIActive() {
  XAMState* xam = FindCurrentXAM();
  return xam && xam->GetShownPrompts() > 0;
}

}  // namespace xam
}  // namespace rex
