/**
 * @file        tests/unit/hid/sdl3_input_test.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "rex_test.h"

#include <algorithm>
#include <cctype>
#include <string>

#include <vector>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_joystick.h>

#include <rex/driver.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/hid/input_driver.h>
#include <rex/logging/logger.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/utility.h>

#include "base/driver_context.h"
#include "base/module_group.h"
#include "base/module_registration.h"

namespace {

class TrackingContext final : public rex::IDriverContext {
 public:
  rex::ISettingsRegistry& GetSettingsRegistry() override { return REX_SETTINGS(); }
  rex::ILogger& GetLogger() override { return REX_LOGGER(); }
  rex::Result<void> RunOnUIThread(rex::MoveOnlyFunction<void()> fn) override {
    fn();
    return rex::Ok();
  }
  void PostToUIThread(rex::MoveOnlyFunction<void()> fn) override {
    posted.push_back(std::move(fn));
  }

  void RunPosted() {
    std::vector<rex::MoveOnlyFunction<void()>> run;
    run.swap(posted);
    for (auto& fn : run) {
      fn();
    }
  }

  std::vector<rex::MoveOnlyFunction<void()>> posted;
};

struct Fixture {
  Fixture() {
    REQUIRE(group.Load("rexhid-sdl3").has_value());
    REQUIRE(group.Connect().has_value());
  }

  std::unique_ptr<rex::hid::IInputDriver> Create() {
    for (const rex::DriverRegistration* registration :
         rex::test::GetRegistrations(group, rex::DriverType::kInput)) {
      if (registration->name == "sdl3") {
        std::unique_ptr<rex::IDriver> driver = registration->create();
        return std::unique_ptr<rex::hid::IInputDriver>(
            static_cast<rex::hid::IInputDriver*>(driver.release()));
      }
    }
    return nullptr;
  }

  rex::ModuleGroup group;
};

}  // namespace

REX_TEST_CASE_METHOD(Fixture, "sdl3 devices are live after Initialize", "[hid][sdl3]") {
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  const u64 before = driver->GetDeviceRevision();
  REQUIRE(driver->Initialize(context).has_value());
  CHECK(driver->GetDeviceRevision() > before);

  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture,
                     "mappings file setting is hid.sdl.mappings_file with alias from "
                     "hid.mappings_file",
                     "[hid][sdl3]") {
  auto driver = Create();
  REQUIRE(driver);
  rex::AppDriverContext context(REX_SETTINGS(), REX_LOGGER());
  REQUIRE(driver->Initialize(context).has_value());

  auto found = REX_SETTINGS().Find("hid.sdl.mappings_file");
  REQUIRE(found.has_value());
  REQUIRE(REX_SETTINGS()
              .SetText(rex::SettingLayer::kTitle, "hid.mappings_file", "pads.txt")
              .has_value());
  CHECK((*found)->GetText() == "pads.txt");

  driver->Shutdown();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 a pad read returns the state of the poll it makes",
                     "[hid][sdl3]") {
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());

  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = 0x7FFF;
  desc.axis_mask = 0x3F;
  desc.name = "virtual pad";
  const SDL_JoystickID instance = SDL_AttachVirtualJoystick(&desc);
  REQUIRE(instance != 0);
  SDL_Joystick* joystick = SDL_OpenJoystick(instance);
  REQUIRE(joystick != nullptr);

  std::vector<rex::hid::PadDevice> devices;
  for (int attempt = 0; attempt < 10 && devices.empty(); ++attempt) {
    context.RunPosted();
    driver->EnumerateDevices(devices);
  }
  REQUIRE(devices.size() == 1);
  const rex::hid::PadDeviceID id = devices[0].id;

  auto before = driver->GetDeviceState(id);
  REQUIRE(before.has_value());
  CHECK((before->buttons & rex::hid::kPadA) == 0);

  REQUIRE(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
  auto after = driver->GetDeviceState(id);
  REQUIRE(after.has_value());
  CHECK((after->buttons & rex::hid::kPadA) != 0);

  SDL_CloseJoystick(joystick);
  SDL_DetachVirtualJoystick(instance);
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 a press and release between two reads is a press",
                     "[hid][sdl3]") {
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());

  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = 0x7FFF;
  desc.axis_mask = 0x3F;
  desc.name = "virtual pad";
  const SDL_JoystickID instance = SDL_AttachVirtualJoystick(&desc);
  REQUIRE(instance != 0);
  SDL_Joystick* joystick = SDL_OpenJoystick(instance);
  REQUIRE(joystick != nullptr);

  std::vector<rex::hid::PadDevice> devices;
  for (int attempt = 0; attempt < 10 && devices.empty(); ++attempt) {
    context.RunPosted();
    driver->EnumerateDevices(devices);
  }
  REQUIRE(devices.size() == 1);
  const rex::hid::PadDeviceID id = devices[0].id;
  REQUIRE(driver->GetDeviceState(id).has_value());
  CHECK(driver->TakeDevicePresses(id) == 0);

  REQUIRE(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
  SDL_UpdateJoysticks();
  REQUIRE(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
  auto after = driver->GetDeviceState(id);
  REQUIRE(after.has_value());
  CHECK((after->buttons & rex::hid::kPadA) == 0);
  CHECK(driver->TakeDevicePresses(id) == rex::hid::kPadA);
  CHECK(driver->TakeDevicePresses(id) == 0);

  SDL_CloseJoystick(joystick);
  SDL_DetachVirtualJoystick(instance);
  driver->Shutdown();
  context.RunPosted();
}

namespace {

/** A virtual SDL gamepad, opened and found by the driver. */
struct VirtualPad {
  VirtualPad(rex::hid::IInputDriver& driver, TrackingContext& context,
             SDL_JoystickType type = SDL_JOYSTICK_TYPE_GAMEPAD) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = type;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask = 0x7FFF;
    desc.axis_mask = 0x3F;
    desc.name = "virtual pad";
    // The pads already there (a real controller connected to the machine) are not this one.
    std::vector<rex::hid::PadDevice> before;
    context.RunPosted();
    driver.EnumerateDevices(before);
    instance = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(instance != 0);
    joystick = SDL_OpenJoystick(instance);
    REQUIRE(joystick != nullptr);
    if (type != SDL_JOYSTICK_TYPE_GAMEPAD) {
      // SDL maps only a virtual gamepad by itself: a guitar gets the gamepad buttons and axes in
      // their own order.
      char guid[33];
      SDL_GUIDToString(SDL_GetJoystickGUIDForID(instance), guid, sizeof(guid));
      const std::string mapping =
          std::string(guid) +
          ",virtual guitar,a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,"
          "rightstick:b8,leftshoulder:b9,rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,"
          "dpright:b14,leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,";
      SDL_AddGamepadMapping(mapping.c_str());
    }
    for (int attempt = 0; attempt < 10 && id == rex::hid::kInvalidPadDeviceID; ++attempt) {
      context.RunPosted();
      std::vector<rex::hid::PadDevice> devices;
      driver.EnumerateDevices(devices);
      for (const rex::hid::PadDevice& device : devices) {
        if (std::ranges::none_of(
                before, [&](const rex::hid::PadDevice& old) { return old.id == device.id; })) {
          id = device.id;
        }
      }
    }
    if (id == rex::hid::kInvalidPadDeviceID) {
      // Not left attached for the next tests.
      SDL_CloseJoystick(joystick);
      SDL_DetachVirtualJoystick(instance);
    }
    REQUIRE(id != rex::hid::kInvalidPadDeviceID);
  }

  ~VirtualPad() {
    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(instance);
  }

  SDL_JoystickID instance = 0;
  SDL_Joystick* joystick = nullptr;
  rex::hid::PadDeviceID id = rex::hid::kInvalidPadDeviceID;
};

void SetRemap(const char* text) {
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_remap", text));
}

}  // namespace

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_ignore leaves a controller to another instance",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  char guid[33] = {};
  {
    VirtualPad pad(*driver, context);
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(pad.instance), guid, sizeof(guid));
  }
  context.RunPosted();
  std::vector<rex::hid::PadDevice> before;
  driver->EnumerateDevices(before);

  // Named by its GUID, among other entries and in another case: the same pad again is not added.
  std::string list = std::string("xinput3, 0123456789, ") + guid;
  std::ranges::transform(list, list.begin(), [](char c) { return char(std::toupper(c)); });
  REQUIRE(REX_SETTINGS()
              .SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_ignore", list)
              .has_value());
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.button_mask = 0x7FFF;
  desc.axis_mask = 0x3F;
  desc.name = "virtual pad";
  const SDL_JoystickID instance = SDL_AttachVirtualJoystick(&desc);
  REQUIRE(instance != 0);
  for (int i = 0; i < 10; ++i) {
    context.RunPosted();
    std::vector<rex::hid::PadDevice> devices;
    driver->EnumerateDevices(devices);
    CHECK(devices.size() == before.size());
  }
  SDL_DetachVirtualJoystick(instance);
  context.RunPosted();

  // Without the entry the pad plays again.
  REQUIRE(
      REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_ignore", "").has_value());
  {
    VirtualPad pad(*driver, context);
    CHECK(pad.id != rex::hid::kInvalidPadDeviceID);
  }
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_remap moves buttons to other controls",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SetRemap("*:a=east,b=south|north,x=,y=;ps5:a=west");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    const auto buttons = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->buttons;
    };
    CHECK(buttons() == 0);

    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    CHECK(buttons() == rex::hid::kPadB);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, true));
    CHECK(buttons() == rex::hid::kPadB);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    CHECK(buttons() == rex::hid::kPadB);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, false));
    CHECK(buttons() == 0);
    CHECK(driver->TakeDevicePresses(pad.id) == rex::hid::kPadB);

    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_EAST, true));
    CHECK(buttons() == rex::hid::kPadA);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_EAST, false));
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_WEST, true));
    CHECK(buttons() == 0);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_WEST, false));
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true));
    CHECK(buttons() == rex::hid::kPadDPadUp);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false));

    // A change applies to the pads already connected.
    SetRemap("");
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    CHECK(buttons() == rex::hid::kPadA);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    CHECK(buttons() == 0);
  }
  SetRemap("");
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_remap moves the D-pad's directions",
                     "[hid][sdl3]") {
  // A Wii guitar through a raphnet adapter strums on buttons its mapping may not put on the D-pad
  // (GHWoRRecomp issue #19): the strum moved there (the sticks' clicks taken off their own controls, as a
  // launcher's assignment does), and the D-pad's own up taken off.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SetRemap("*:dpup=misc1|ls,dpdown=rs,ls=,rs=");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    const auto buttons = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->buttons;
    };
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_LEFT_STICK, true));
    CHECK(buttons() == rex::hid::kPadDPadUp);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_LEFT_STICK, false));
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true));
    CHECK(buttons() == rex::hid::kPadDPadDown);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_RIGHT_STICK, false));
    // The D-pad's up is on other buttons now; its right is still its own (not its left: held soon
    // after the connection, it is a PlayStation 2 guitar adapter's stuck left).
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true));
    CHECK(buttons() == 0);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false));
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true));
    CHECK(buttons() == rex::hid::kPadDPadRight);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false));
    CHECK(buttons() == 0);
  }
  SetRemap("");
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_remap puts buttons and triggers on each other",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SetRemap("*:lt=north,y=rt");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    const auto read = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return *state;
    };
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768));
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768));
    rex::hid::PadState state = read();
    CHECK(state.buttons == 0);
    CHECK(state.left_trigger == 0);

    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, true));
    state = read();
    CHECK(state.buttons == 0);
    CHECK(state.left_trigger == 0xFF);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, false));

    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767));
    state = read();
    CHECK(state.buttons == rex::hid::kPadY);
    CHECK(state.right_trigger == 0xFF);
    CHECK(state.left_trigger == 0);
    CHECK(driver->TakeDevicePresses(pad.id) == rex::hid::kPadY);
  }
  SetRemap("");
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.guitar_whammy_rest keeps a guitar's bar at rest",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.guitar_whammy_rest", "true"));
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad guitar(*driver, context, SDL_JOYSTICK_TYPE_GUITAR);
    const auto bar = [&] {
      auto state = driver->GetDeviceState(guitar.id);
      REQUIRE(state.has_value());
      return state->thumb_rx;
    };
    // At rest until the guitar reports a position other than 0 (half pressed).
    CHECK(bar() == INT16_MIN);
    REQUIRE(SDL_SetJoystickVirtualAxis(guitar.joystick, SDL_GAMEPAD_AXIS_RIGHTX, 0));
    CHECK(bar() == INT16_MIN);
    REQUIRE(SDL_SetJoystickVirtualAxis(guitar.joystick, SDL_GAMEPAD_AXIS_RIGHTX, 12000));
    CHECK(bar() == 12000);
    REQUIRE(SDL_SetJoystickVirtualAxis(guitar.joystick, SDL_GAMEPAD_AXIS_RIGHTX, 0));
    CHECK(bar() == 0);
  }
  {
    // A gamepad keeps its stick as it is.
    VirtualPad pad(*driver, context);
    auto state = driver->GetDeviceState(pad.id);
    REQUIRE(state.has_value());
    CHECK(state->thumb_rx == 0);
  }
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.guitar_whammy_rest", "false"));
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture,
                     "sdl3 hid.sdl.gamepad_device_remap remaps one controller after its type",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SetRemap("*:a=east");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(pad.instance), guid, sizeof(guid));
    // The controller's own section, after the '*' one: A back on South, B on North, Y off.
    REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_device_remap",
                                   std::string("nobody:a=west;") + guid + ":a=south,b=north,y="));
    const auto buttons = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->buttons;
    };
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    CHECK(buttons() == rex::hid::kPadA);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, true));
    CHECK(buttons() == rex::hid::kPadB);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_NORTH, false));
  }
  SetRemap("");
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_device_remap", ""));
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_whammy_calibration makes an axis the bar",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(pad.instance), guid, sizeof(guid));
    REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_whammy_calibration",
                                   std::string(guid) + "=lx:0:32767"));
    const auto bar = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->thumb_rx;
    };
    CHECK(bar() == INT16_MIN);
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFTX, 32767));
    CHECK(bar() == INT16_MAX);
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFTX, -20000));
    CHECK(bar() == INT16_MIN);
    std::vector<rex::hid::PadDevice> devices;
    driver->EnumerateDevices(devices);
    const auto found = std::ranges::find_if(
        devices, [&](const rex::hid::PadDevice& device) { return device.id == pad.id; });
    REQUIRE(found != devices.end());
    CHECK(found->whammy_bar);
  }
  REQUIRE(
      REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_whammy_calibration", ""));
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 a D-pad left held from the connection is left out until let go",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    const auto buttons = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->buttons;
    };
    // Pressed as the controller's first reports come (a PlayStation 2 guitar's adapter).
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true));
    CHECK(buttons() == 0);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_LEFT, false));
    CHECK(buttons() == 0);
    // Let go once: read again.
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true));
    CHECK(buttons() == rex::hid::kPadDPadLeft);
    REQUIRE(SDL_SetJoystickVirtualButton(pad.joystick, SDL_GAMEPAD_BUTTON_DPAD_LEFT, false));
  }
  driver->Shutdown();
  context.RunPosted();
}

REX_TEST_CASE_METHOD(Fixture, "sdl3 hid.sdl.gamepad_tilt_calibration makes an axis the tilt",
                     "[hid][sdl3]") {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  auto driver = Create();
  REQUIRE(driver);
  TrackingContext context;
  REQUIRE(driver->Initialize(context).has_value());
  {
    VirtualPad pad(*driver, context);
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(pad.instance), guid, sizeof(guid));
    REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_tilt_calibration",
                                   std::string(guid) + "=ly:0:10000"));
    const auto tilt = [&] {
      auto state = driver->GetDeviceState(pad.id);
      REQUIRE(state.has_value());
      return state->thumb_ry;
    };
    CHECK(tilt() == 0);
    // A fifth short of the position held is all the way.
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFTY, 8000));
    CHECK(tilt() == INT16_MAX);
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_LEFTY, 4000));
    CHECK(tilt() == 16384);
    REQUIRE(SDL_SetJoystickVirtualAxis(pad.joystick, SDL_GAMEPAD_AXIS_RIGHTY, 20000));
    CHECK(tilt() == 16384);
  }
  REQUIRE(
      REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.sdl.gamepad_tilt_calibration", ""));
  driver->Shutdown();
  context.RunPosted();
}
