/**
 * @file        hid/sdl3/sdl3_input_driver.h
 * @brief       The SDL3 input driver and the rexhid-sdl3 provider (private to the module)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <rex/hid/input_driver.h>
#include <rex/hid/pad.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/driver_module.h>
#include <rex/setting.h>

namespace rex::hid::sdl3 {

/**
 * Pads through the SDL3 gamepad API. On Windows PadIdentity::xinput_slot is SDL's player index,
 * which SDL sets to the XInput slot for XInput pads.
 */
class SDL3InputDriver final : public IInputDriver, public SettingOwner {
 public:
  REX_SETTING(std::filesystem::path, mappings_file, "{app.root}/gamecontrollerdb.txt",
              "SDL gamepad mappings file", kInitOnly);
  REX_SETTING(bool, gamepad_gameinput, true,
              "Xbox One guitars and drum kits that are neither XInput nor HID devices (GIP "
              "instruments such as the PDP Riffmaster, the PDP Jaguar or the Mad Catz "
              "Stratocaster) read through GameInput's raw reports, which needs the Microsoft "
              "GameInput redistributable, version 3 or newer (Windows). A guitar's tilt is then "
              "its report's byte (gip in gamepad_tilt_calibration). Only while one is connected as "
              "the controllers start (with the raw reports on, SDL also takes Xbox 360 instruments "
              "through GameInput, as gamepads). False: they go unread",
              kInitOnly);
  REX_SETTING(std::string, gamepad_ignore, "",
              "Controllers this program leaves alone, for another program or a second instance "
              "of a game on this PC: entries separated by commas, each a serial number, an SDL "
              "GUID (as the log's GamepadAdded lines give them) or xinputN, the controller in "
              "XInput's slot N (0-3: an Xbox 360 controller's ring light N + 1), which tells "
              "identical XInput controllers apart. Empty: every controller. A controller "
              "connected before a change keeps its state");
  REX_SETTING(
      std::string, gamepad_remap, "",
      "Controller buttons moved to other Xbox 360 controls: sections "
      "'type:control=input,...' joined by ';'. type is SDL's gamepad type (xbox360, "
      "xboxone, ps3, ps4, ps5, switchpro, joyconpair, standard...) or * for any; control "
      "is a b x y lb rb lt rt ls rs start back guide dpup dpdown dpleft dpright; input is the controller's south east "
      "west north lb rb lt rt ls rs start back guide dpup dpdown dpleft dpright misc1-6 "
      "paddle1-4 touchpad, alternatives joined by '|', none to take the control off. Empty: "
      "the standard layout. Example: 'ps5:a=east,b=south'");
  REX_SETTING(std::string, gamepad_device_remap, "",
              "As gamepad_remap, for particular controllers, applied after it: sections "
              "'controller:control=input,...' joined by ';', a controller named by its serial "
              "number or else its GUID (as the log's GamepadAdded lines give them). A launcher "
              "writes it");
  REX_SETTING(
      std::string, gamepad_song_binds, "",
      "A gamepad's buttons in a song played on Guitar Hero III's layout, apart from the "
      "menus': sections 'controller:action=input|input,...' joined by ';', a controller named "
      "as in gamepad_device_remap; action green red yellow blue orange open star whammy; "
      "input as gamepad_remap's, or dpad, lstick, rstick (the stick pushed past a sixth). An "
      "action left out keeps the layout's own: LT, LB, RB, RT, A, B, Back or the D-pad, "
      "either stick");
  REX_SETTING(
      std::string, gamepad_strum_song_binds, "",
      "As gamepad_song_binds, for a gamepad strummed as a guitar in a song "
      "(hid.gamepad_guitar_layout strum, with hid.song_binds_every_instrument): action green red "
      "yellow blue orange star whammy strum_up strum_down tilt; left out, an Xbox 360 guitar's "
      "own: A, B, Y, X, LB, Back, the right stick, the D-pad's up and down, none");
  REX_SETTING(
      std::string, gamepad_drum_song_binds, "",
      "As gamepad_song_binds, for a gamepad playing drums in a song (with "
      "hid.song_binds_every_instrument): action red yellow blue orange green kick star; left "
      "out, an Xbox 360 drum kit's own: B, Y, X, RB, A, LB, Back");
  REX_SETTING(
      std::string, gamepad_whammy_calibration, "",
      "Whammy bars a launcher calibrated: controller=axis:rest:full entries separated by "
      "commas, a controller named as in gamepad_device_remap, axis one of lx ly rx ry lt rt, "
      "rest and full the axis's SDL values with the bar at rest and pressed all the way. The "
      "right stick's X is then that axis, from -32768 at rest to 32767");
  REX_SETTING(
      bool, guitar_ps3_protocol, false,
      "A PS3 Guitar Hero guitar (USB 12BA:0100, as a CRKD guitar on its P3 setting should "
      "be) plays as an Xbox 360 guitar: yellow and blue, swapped on that protocol, put right, "
      "and its whammy bar at rest at the middle of its axis. A launcher's calibration of the "
      "bar still wins. For a title that plays guitars");
  REX_SETTING(
      std::string, gamepad_tilt_calibration, "",
      "Tilts a launcher calibrated: controller=source:rest:full entries separated by "
      "commas, a controller named as in gamepad_device_remap, source one of lx ly rx ry lt rt, "
      "ax ay az (the controller's accelerometer, in thousandths of m/s2) or gip (an Xbox One "
      "guitar's tilt, its GameInput report's byte, 0-255), rest and full its values at rest "
      "and tilted. The right stick's Y, a guitar's tilt, is then that "
      "source, from 0 at rest to 32767 a fifth short of full");
  REX_SETTING(
      bool, guitar_whammy_rest, false,
      "A guitar's whammy bar (the right stick's X axis) is at rest, -32768, until the "
      "guitar reports a position: an Xbox 360 guitar reads 0 there, half pressed, until the "
      "bar first moves. For a title that plays guitars; in another the bar at rest is the "
      "stick held left");

  SDL3InputDriver();

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Initialize(IDriverContext& context) override;
  void Shutdown() override;

  u64 GetDeviceRevision() const override;
  void EnumerateDevices(std::vector<PadDevice>& out) override;
  [[nodiscard]] Result<PadState> GetDeviceState(PadDeviceID id) override;
  [[nodiscard]] Result<PadState> GetDeviceSongState(PadDeviceID id, SongMode mode) override;
  [[nodiscard]] Result<PadCapabilities> GetDeviceCapabilities(PadDeviceID id) override;
  [[nodiscard]] u16 TakeDevicePresses(PadDeviceID id) override;
  [[nodiscard]] Result<void> SetDeviceVibration(PadDeviceID id,
                                                const PadVibration& vibration) override;

 private:
  struct State;
  std::shared_ptr<State> state_;
  ScopeGuard remap_watch_;
  ScopeGuard whammy_watch_;
  ScopeGuard device_remap_watch_;
  ScopeGuard calibration_watch_;
  ScopeGuard song_binds_watch_;
  ScopeGuard strum_binds_watch_;
  ScopeGuard drum_binds_watch_;
  ScopeGuard ps3_watch_;
  ScopeGuard tilt_watch_;
  ScopeGuard ignore_watch_;
};

class SDL3InputProvider final : public IModule, public IDriverModule {
 public:
  REX_MODULE_SERVES(::rex::IDriverModule)

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Connect(IInterfaceFactory& factory) override;
  void Disconnect() override;
  [[nodiscard]] Result<void> Init() override;
  void Shutdown() override;
  IInterface* QueryInterface(std::string_view name, u32 version) override {
    return FindModuleInterface<IDriverModule>(*this, name, version);
  }
  std::span<const DriverRegistration> GetDrivers() const override;
};

}  // namespace rex::hid::sdl3
