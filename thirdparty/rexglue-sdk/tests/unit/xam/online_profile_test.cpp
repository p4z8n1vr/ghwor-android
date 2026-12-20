/**
 * @file        tests/unit/xam/online_profile_test.cpp
 * @brief       Online play's identity: the profile signed in to Xbox Live with an online XUID
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 89).
 */

#include "rex_test.h"

#include <filesystem>
#include <format>
#include <string>

#include <rex/platform/file.h>
#include <rex/settings_registry.h>
#include <rex/xam/user_profile.h>

#include "kernel/kernel_fixture.h"
#include "kernel/title_fixture.h"
#include "temp_folder.h"
#include "xam/xam_state.h"

using rex::test::Caller;
using rex::test::KernelFixture;

namespace {

constexpr u64 kChosenXUID = 0x0009000000ABCDEFull;
constexpr u32 kXNetEthernetLinkActive = 0x01;
constexpr u32 kXNetEthernetLink100Mbps = 0x02;
constexpr u32 kXNetEthernetLinkFullDuplex = 0x08;

std::string ReadText(const std::filesystem::path& file) {
  auto bytes = rex::platform::ReadHostFile(file);
  REQUIRE(bytes);
  return std::string(bytes->begin(), bytes->end());
}

/** XamUserGetSigninInfo into new guest memory: the XUID, the info flags, the sign-in state. */
struct SigninInfo {
  u64 xuid = 0;
  u32 info_flags = 0;
  u32 signin_state = 0;
};

SigninInfo GetSigninInfo(Caller& c, u32 user_index, u32 flags) {
  const u32 info = c.Alloc(40);
  REQUIRE(c.XAM("XamUserGetSigninInfo", {user_index, flags, info}) == 0);
  return {(static_cast<u64>(c.Load32(info)) << 32) | c.Load32(info + 4), c.Load32(info + 8),
          c.Load32(info + 12)};
}

u64 GetXUID(Caller& c, u32 type_mask) {
  const u32 xuid = c.Alloc(8);
  REQUIRE(c.XAM("XamUserGetXUID", {0, type_mask, xuid}) == 0);
  return (static_cast<u64>(c.Load32(xuid)) << 32) | c.Load32(xuid + 4);
}

u32 CheckPrivilege(Caller& c, u32 privilege) {
  const u32 value = c.Alloc(4);
  c.Store32(value, 0xFFFFFFFF);
  REQUIRE(c.XAM("XamUserCheckPrivilege", {0, privilege, value}) == 0);
  return c.Load32(value);
}

}  // namespace

REX_TEST_CASE("Online play: a profile's online XUID is made once and kept in its folder",
              "[xam][online]") {
  rex::test::TempFolder folder("rex_online_profile_");
  rex::xam::UserProfile profile;
  CHECK_FALSE(profile.IsOnline());
  CHECK(profile.GetSigninState() == 1);
  CHECK(profile.GetSigninXUID() == profile.GetXUID());

  profile.SignInOnline(folder.path, "");
  REQUIRE(profile.IsOnline());
  const u64 xuid = profile.GetOnlineXUID();
  CHECK((xuid >> 48) == 0x0009);
  CHECK(xuid != profile.GetXUID());
  CHECK(profile.GetSigninXUID() == xuid);
  CHECK(profile.GetSigninState() == 2);
  // The offline XUID, the content folders', stays the one every profile shares.
  CHECK(profile.GetXUID() == rex::xam::UserProfile().GetXUID());
  CHECK(ReadText(folder.path / "online_xuid.txt") == std::format("{:016X}\n", xuid));

  // The same profile again: the same XUID.
  rex::xam::UserProfile again;
  again.SignInOnline(folder.path, "");
  CHECK(again.GetOnlineXUID() == xuid);

  // kernel.online_xuid takes its place, written in any case and with spaces around.
  rex::xam::UserProfile chosen;
  chosen.SignInOnline(folder.path, " 0009000000abcdef ");
  CHECK(chosen.GetOnlineXUID() == kChosenXUID);
  CHECK(ReadText(folder.path / "online_xuid.txt") == std::format("{:016X}\n", xuid));

  // Not an online XUID (another prefix, the prefix alone, not 16 digits): the profile's.
  for (const char* text : {"0008000000ABCDEF", "0009000000000000", "9000000ABCDEF", "nonsense"}) {
    rex::xam::UserProfile refused;
    refused.SignInOnline(folder.path, text);
    INFO(text);
    CHECK(refused.GetOnlineXUID() == xuid);
  }
}

REX_TEST_CASE("Online play: a broken online_xuid.txt is replaced, no folder keeps none",
              "[xam][online]") {
  rex::test::TempFolder folder("rex_online_profile_");
  REQUIRE(rex::platform::WriteHostFile(folder.path / "online_xuid.txt", "not a XUID\n"));
  rex::xam::UserProfile profile;
  profile.SignInOnline(folder.path, "");
  REQUIRE(profile.IsOnline());
  CHECK(ReadText(folder.path / "online_xuid.txt") ==
        std::format("{:016X}\n", profile.GetOnlineXUID()));

  rex::xam::UserProfile no_folder;
  no_folder.SignInOnline({}, "");
  CHECK((no_folder.GetOnlineXUID() >> 48) == 0x0009);
}

REX_TEST_CASE("Online play: kernel.online_play signs the profile in when the title loads",
              "[xam][online]") {
  {
    rex::test::LoadedTitle loaded({}, false, [] {
      REQUIRE(REX_SETTINGS().SetText("kernel.online_play", "true"));
      REQUIRE(REX_SETTINGS().SetText("kernel.online_xuid", "0009000000ABCDEF"));
    });
    const auto& profile = rex::xam::CurrentXAM().GetUserProfile();
    CHECK(profile.IsOnline());
    CHECK(profile.GetOnlineXUID() == kChosenXUID);
    CHECK(REX_SETTINGS().Reset("kernel.online_play"));
    CHECK(REX_SETTINGS().Reset("kernel.online_xuid"));
  }
  rex::test::LoadedTitle offline;
  CHECK_FALSE(rex::xam::CurrentXAM().GetUserProfile().IsOnline());
}

REX_TEST_CASE("Online play: the old names set the online settings", "[xam][online]") {
  CHECK(REX_SETTINGS().IsAlias("online_play"));
  CHECK(REX_SETTINGS().IsAlias("online_xuid"));
}

REX_TEST_CASE("Online play: XAM reports the profile signed in to Xbox Live", "[xam][online]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([](Caller& c) {
    auto& profile = rex::xam::CurrentXAM().GetUserProfile();
    const u64 offline = profile.GetXUID();

    // Offline, as before: signed in locally, no privileges, no cable.
    SigninInfo info = GetSigninInfo(c, 0, 0);
    CHECK(info.xuid == offline);
    CHECK(info.info_flags == 0);
    CHECK(info.signin_state == 1);
    CHECK(CheckPrivilege(c, 254) == 0);
    CHECK(c.XAM("NetDll_XNetGetEthernetLinkStatus", {1}) == 0);

    profile.SignInOnline({}, "0009000000ABCDEF");
    info = GetSigninInfo(c, 0, 0);
    CHECK(info.xuid == kChosenXUID);
    CHECK(info.info_flags == 0x1);  // XUSER_INFO_FLAG_LIVE_ENABLED
    CHECK(info.signin_state == 2);
    // XUSER_GET_SIGNIN_INFO_OFFLINE_XUID_ONLY: the offline XUID.
    CHECK(GetSigninInfo(c, 0, 2).xuid == offline);
    // XamUserGetXUID: the offline type gives the offline XUID, the online types the online one.
    CHECK(GetXUID(c, 1) == offline);
    CHECK(GetXUID(c, 2) == kChosenXUID);
    CHECK(GetXUID(c, 3) == kChosenXUID);
    // Multiplayer sessions granted; voice and video chat and buying content withheld.
    CHECK(CheckPrivilege(c, 254) == 1);
    for (const u32 withheld : {252u, 251u, 235u, 234u, 245u}) {
      INFO(withheld);
      CHECK(CheckPrivilege(c, withheld) == 0);
    }
    CHECK(c.XAM("XamUserGetMembershipTier", {0}) == 6);
    CHECK(c.XAM("NetDll_XNetGetEthernetLinkStatus", {1}) ==
          (kXNetEthernetLinkActive | kXNetEthernetLink100Mbps | kXNetEthernetLinkFullDuplex));
  });
}
