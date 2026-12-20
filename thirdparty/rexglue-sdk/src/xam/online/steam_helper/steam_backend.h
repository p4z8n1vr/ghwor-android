/**
 * @file        xam/online/steam_helper/steam_backend.h
 * @brief       The Steam helper's Steam: steam_api64.dll next to rexsteam
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 *
 * The Steam helper's Steam (steam_backend.cpp): steam_api64.dll (libsteam_api.so) in `folder`.
 */

#pragma once

#include <filesystem>
#include <memory>

#include "helper.h"

namespace rex::xam::online::steam_helper {

std::unique_ptr<Backend> CreateSteamBackend(const std::filesystem::path& folder);

}  // namespace rex::xam::online::steam_helper
