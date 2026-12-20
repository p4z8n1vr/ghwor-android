/**
 * @file        hid/input_internal.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/input_keys.h>
#include <rex/hid/binding.h>
#include <rex/hid/input_driver.h>
#include <rex/hid/pad.h>
#include <rex/hid/input_system.h>
#include <rex/setting.h>
#include <rex/types.h>

#include "hid/tap_strum.h"

namespace rex::hid::detail {

inline constexpr u32 kMaxUsers = rex::hid::IInputSystem::kMaxUsers;
inline constexpr u32 kSyntheticOrdinal = UINT32_MAX;
inline constexpr i32 kThumbDeadzone = 7849;
inline constexpr u8 kTriggerThreshold = 30;
inline constexpr i32 kThumbKeyThreshold = 0x4E00;
inline constexpr u8 kTriggerKeyThreshold = 0x1F;
inline constexpr u32 kRepeatDelayMs = 400;
inline constexpr u32 kRepeatRateMs = 100;
inline constexpr u8 kSubtypeUSBKeyboard = 0x00;
inline constexpr u8 kSubtypeGamepad = 0x01;
inline constexpr u8 kSubtypeGuitar = 0x06;
inline constexpr u8 kSubtypeGuitarAlternate = 0x07;
inline constexpr u8 kSubtypeGuitarBass = 0x0B;
inline constexpr u8 kSubtypeDrumKit = 0x08;

/** Reports whether a device subtype is a guitar's: Rock Band's, Guitar Hero's or a bass. */
inline bool IsGuitarSubtype(u8 subtype) {
  return subtype == kSubtypeGuitar || subtype == kSubtypeGuitarAlternate ||
         subtype == kSubtypeGuitarBass;
}

/**
 * A song's actions on a pad's buttons for songs (IInputDriver::GetDeviceSongState), and the state
 * the title reads from them (SongPadState).
 */
struct SongInputs {
  bool green = false, red = false, yellow = false, blue = false, orange = false, open = false;
  bool star = false, strum_up = false, strum_down = false, tilt = false, kick = false, start = false;
  /** The whammy bar, 0 at rest to 1 all the way. */
  f64 whammy = 0.0;
  /** Guitar Hero III's layout: a stick as the bar goes as it is (X and Y, Guitar Hero III's code). */
  bool whammy_stick = false;
  i16 stick_x = 0;
  i16 stick_y = 0;
};

/**
 * A whammy bar on a button or a key, all or nothing: held, it swings between 55 % and 100 % about
 * five times a second. A title's whammy effect (Guitar Hero III's code, a guitar's) counts the bar
 * moving on a sustain, so a bar held still bends the note but did nothing else.
 */
inline f64 WhammyFromButton() {
  using namespace std::chrono;
  const f64 t = duration<f64>(steady_clock::now().time_since_epoch()).count();
  constexpr f64 kPi = 3.14159265358979323846;
  return 0.775 + 0.225 * std::sin(2.0 * kPi * 5.0 * t);
}

/** The state the title reads in a song from a pad's actions, for each SongMode. */
inline rex::hid::PadState SongPadState(rex::hid::SongMode mode, const SongInputs& in) {
  using rex::hid::SongMode;
  rex::hid::PadState pad;
  u16 buttons = in.start ? rex::hid::kPadStart : 0;
  const f64 whammy = std::clamp(in.whammy, 0.0, 1.0);
  switch (mode) {
    case SongMode::kStrum: {
      // An Xbox 360 guitar: the frets on A, B, Y, X and LB, the strum on the D-pad's up and down,
      // Star Power on Back, the whammy bar on the right stick's X from -32768 at rest, the tilt on
      // its Y.
      if (in.green) buttons |= rex::hid::kPadA;
      if (in.red) buttons |= rex::hid::kPadB;
      if (in.yellow) buttons |= rex::hid::kPadY;
      if (in.blue) buttons |= rex::hid::kPadX;
      if (in.orange) buttons |= rex::hid::kPadLeftShoulder;
      if (in.strum_up) buttons |= rex::hid::kPadDPadUp;
      if (in.strum_down) buttons |= rex::hid::kPadDPadDown;
      if (in.star) buttons |= rex::hid::kPadBack;
      pad.thumb_rx = static_cast<i16>(std::lround(-32768.0 + whammy * 65535.0));
      pad.thumb_ry = in.tilt ? INT16_MAX : 0;
      break;
    }
    case SongMode::kDrums: {
      // An Xbox 360 drum kit: the pads on B, Y, X and A, the orange cymbal on RB, the kick pedal
      // on LB, Star Power on Back.
      if (in.red) buttons |= rex::hid::kPadB;
      if (in.yellow) buttons |= rex::hid::kPadY;
      if (in.blue) buttons |= rex::hid::kPadX;
      if (in.orange) buttons |= rex::hid::kPadRightShoulder;
      if (in.green) buttons |= rex::hid::kPadA;
      if (in.kick) buttons |= rex::hid::kPadLeftShoulder;
      if (in.star) buttons |= rex::hid::kPadBack;
      break;
    }
    default: {
      // Guitar Hero III's layout: the frets on LT, LB, RB, RT and A, the open note on B, Star
      // Power (and a tilt) on Back, the whammy bar on the right stick. At rest a stick is at the
      // title's own centre: its code reads an axis as a byte, (x + 32767) >> 8 and (32767 - y) >> 8,
      // so XInput's 0 is 127, one short of its 128, and a left stick at 0 had a length that took
      // the bar from it.
      if (in.red) buttons |= rex::hid::kPadLeftShoulder;
      if (in.yellow) buttons |= rex::hid::kPadRightShoulder;
      if (in.orange) buttons |= rex::hid::kPadA;
      if (in.open) buttons |= rex::hid::kPadB;
      if (in.star || in.tilt) buttons |= rex::hid::kPadBack;
      pad.left_trigger = in.green ? 0xFF : 0;
      pad.right_trigger = in.blue ? 0xFF : 0;
      constexpr i16 kCentreX = 1;
      constexpr i16 kCentreY = -1;
      pad.thumb_lx = kCentreX;
      pad.thumb_rx = kCentreX;
      pad.thumb_ly = kCentreY;
      pad.thumb_ry = kCentreY;
      if (in.whammy_stick) {
        pad.thumb_rx = in.stick_x;
        pad.thumb_ry = in.stick_y;
      } else if (whammy > 0.0) {
        pad.thumb_rx = static_cast<i16>(std::max<long>(kCentreX, std::lround(whammy * 32767.0)));
      }
      break;
    }
  }
  pad.buttons = buttons;
  return pad;
}


inline constexpr u16 kKeystrokeKeyDown = 0x0001;
inline constexpr u16 kKeystrokeKeyUp = 0x0002;
inline constexpr u16 kKeystrokeRepeat = 0x0004;
inline constexpr u16 kKeystrokeShift = 0x0008;
inline constexpr u16 kKeystrokeCtrl = 0x0010;
inline constexpr u16 kKeystrokeAlt = 0x0020;
inline constexpr u16 kKeystrokeValidUnicode = 0x1000;

/** A pad inside the merged list, with the source that reported it and its ID there. */
struct DeviceKey {
  u32 source = 0;
  rex::hid::PadDeviceID id = rex::hid::kInvalidPadDeviceID;
  friend bool operator==(const DeviceKey&, const DeviceKey&) = default;
};

/** One pad of the merged list. */
struct Device {
  DeviceKey key;
  rex::hid::PadDevice pad;
  bool synthetic = false; /**< Keyboard and mouse and the idle pad take no ordinal. */
  bool counts = true;     /**< Counts as a connected pad of its user. */
  u16 seen_buttons = 0;   /**< The buttons down at the last read. */
  u32 ordinal = 0;
  u8 subtype = 0x01; /**< The driver's device subtype, read when the device appears. */
  TapStrum tap;      /**< The taps of its reads (hid.mnk_tap_target, hid.gamepad_tap_target). */
};

/**
 * ORs the buttons, takes the larger trigger and the larger stick deflection.
 *
 * @param dst Receives the merge.
 * @param src The state merged in.
 */
void MergeInto(rex::hid::PadState& dst, const rex::hid::PadState& src);

/**
 * Returns whether a state is at rest. A state is at rest when no button, trigger or stick passes
 * its threshold.
 */
bool IsNeutral(const rex::hid::PadState& state);

/**
 * Applies the radial stick deadzones.
 *
 * @param state The state, changed in place.
 * @param left The left stick deadzone, 0 to 1.
 * @param right The right stick deadzone, 0 to 1.
 */
void ApplyDeadzones(rex::hid::PadState& state, f64 left, f64 right);

/**
 * Returns whether two devices are one physical pad. Two devices are one pad when both have the same
 * XInput slot, or both have a serial and the same vendor, product and serial.
 */
bool IsSamePad(const rex::hid::PadIdentity& a, const rex::hid::PadIdentity& b);

/**
 * Tracks the device of each user that last changed: a button newly pressed, a trigger or a stick
 * leaving its rest. A device that rests off centre (pedals, a throttle, a whammy bar at -32768)
 * does not take over at every read, nor stick drift within the dead zone.
 */
class ActiveDeviceTracker {
 public:
  void Observe(u32 user, const DeviceKey& key, const rex::hid::PadState& state);
  bool GetActive(u32 user, DeviceKey& out) const;
  void Forget(const DeviceKey& key);

 private:
  std::array<DeviceKey, kMaxUsers> active_{};
  std::array<bool, kMaxUsers> has_{};
  /** Each device's previous read, what a change is told from. */
  std::vector<std::pair<DeviceKey, rex::hid::PadState>> previous_;
};

/**
 * Lists the devices in order, gives new pads the lowest free ordinal and keeps the ordinal of pads
 * in the previous list. Devices that take no ordinal come last.
 *
 * @param previous The list from the last enumeration.
 * @param seen The enumerated list, ordered on return.
 */
void AssignOrdinals(const std::vector<Device>& previous, std::vector<Device>& seen);

/**
 * Assigns devices to users.
 *
 * @param shared True when every device feeds user 0.
 * @return The devices of each user in list order. Devices without an ordinal go to user 0.
 */
std::array<std::vector<DeviceKey>, kMaxUsers> AssignUsers(const std::vector<Device>& devices,
                                                          bool shared);

/** Makes the keystrokes of one user from the sequence of pad states it reads. */
class KeystrokeSynth {
 public:
  /**
   * Takes the next keystroke for a state.
   *
   * @param now_ms A millisecond clock.
   * @return The keystroke without its user, or kNotFound.
   */
  Result<rex::hid::PadKeystroke> Next(const rex::hid::PadState& state, u32 now_ms);

 private:
  enum class Repeat : u8 { kIdle, kWaiting, kRepeating };
  u64 held_ = 0;
  Repeat repeat_ = Repeat::kIdle;
  u32 repeat_index_ = 0;
  u32 repeat_time_ = 0;
};

/** The pad that answers when nothing else does. */
class IdlePad final : public rex::hid::IInputDriver {
 public:
  std::string_view GetName() const override { return "idle"; }
  Result<void> Initialize(IDriverContext&) override { return {}; }
  void Shutdown() override {}
  u64 GetDeviceRevision() const override { return 1; }
  void EnumerateDevices(std::vector<rex::hid::PadDevice>& out) override;
  Result<rex::hid::PadState> GetDeviceState(rex::hid::PadDeviceID id) override;
  Result<rex::hid::PadCapabilities> GetDeviceCapabilities(rex::hid::PadDeviceID id) override;
  Result<void> SetDeviceVibration(rex::hid::PadDeviceID id,
                                  const rex::hid::PadVibration& vibration) override;
};

/** Returns the capabilities of a pad that reports every button and axis. */
rex::hid::PadCapabilities MakeFullPadCapabilities();

/** The keyboard and mouse bindings, in the order of kKeyBindDescs. */
enum KeyBind : u8 {
  kBindA,
  kBindB,
  kBindX,
  kBindY,
  kBindLeftShoulder,
  kBindRightShoulder,
  kBindLeftTrigger,
  kBindRightTrigger,
  kBindLStickPress,
  kBindRStickPress,
  kBindBack,
  kBindStart,
  kBindDPadUp,
  kBindDPadDown,
  kBindDPadLeft,
  kBindDPadRight,
  kBindLStickUp,
  kBindLStickDown,
  kBindLStickLeft,
  kBindLStickRight,
  kBindRStickUp,
  kBindRStickDown,
  kBindRStickLeft,
  kBindRStickRight,
  kBindGuide,
  // The keys in a song (hid.song_binds_every_instrument), apart from the menus': empty, a song's
  // action is on the key of the control it is on in the menus (a guitar's frets on A, B, Y, X and
  // LB's, a drum kit's pads on B, Y, X, RB and A's).
  kBindSongGreen,
  kBindSongRed,
  kBindSongYellow,
  kBindSongBlue,
  kBindSongOrange,
  kBindSongOpen,
  kBindSongStar,
  kBindSongWhammy,
  kBindSongStrumUp,
  kBindSongStrumDown,
  kBindSongTilt,
  kBindDrumRed,
  kBindDrumYellow,
  kBindDrumBlue,
  kBindDrumOrange,
  kBindDrumGreen,
  kBindDrumKick,
  kBindDrumStar,
  kBindCount,
};

/** The keys of the keyboard and mouse pad, settings named hid.keybind_*. */
inline constexpr std::array<hid::BindingConfig, kBindCount> kKeyBindDescs = {{
    {"keybind_a", "Semicolon,Space", "Keys for the A button", 0, PadAxes::kNone},
    {"keybind_b", "Quote,Backspace", "Keys for the B button", 0, PadAxes::kNone},
    {"keybind_x", "L", "Keys for the X button", 0, PadAxes::kNone},
    {"keybind_y", "P", "Keys for the Y button", 0, PadAxes::kNone},
    {"keybind_left_shoulder", "1", "Keys for the left shoulder", 0, PadAxes::kNone},
    {"keybind_right_shoulder", "3", "Keys for the right shoulder", 0, PadAxes::kNone},
    {"keybind_left_trigger", "Q,I", "Keys for the left trigger", 0, PadAxes::kNone},
    {"keybind_right_trigger", "E,O", "Keys for the right trigger", 0, PadAxes::kNone},
    {"keybind_lstick_press", "F", "Keys for the left stick press", 0, PadAxes::kNone},
    {"keybind_rstick_press", "K", "Keys for the right stick press", 0, PadAxes::kNone},
    {"keybind_back", "Z,Tab", "Keys for the back button", 0, PadAxes::kNone},
    {"keybind_start", "X,Return", "Keys for the start button", 0, PadAxes::kNone},
    {"keybind_dpad_up", "Shift+Up", "Keys for D pad up", 0, PadAxes::kNone},
    {"keybind_dpad_down", "Shift+Down", "Keys for D pad down", 0, PadAxes::kNone},
    {"keybind_dpad_left", "Shift+Left", "Keys for D pad left", 0, PadAxes::kNone},
    {"keybind_dpad_right", "Shift+Right", "Keys for D pad right", 0, PadAxes::kNone},
    {"keybind_lstick_up", "W", "Keys for the left stick up", 0, PadAxes::kNone},
    {"keybind_lstick_down", "S", "Keys for the left stick down", 0, PadAxes::kNone},
    {"keybind_lstick_left", "A", "Keys for the left stick left", 0, PadAxes::kNone},
    {"keybind_lstick_right", "D", "Keys for the left stick right", 0, PadAxes::kNone},
    {"keybind_rstick_up", "Up", "Keys for the right stick up", 0, PadAxes::kNone},
    {"keybind_rstick_down", "Down", "Keys for the right stick down", 0, PadAxes::kNone},
    {"keybind_rstick_left", "Left", "Keys for the right stick left", 0, PadAxes::kNone},
    {"keybind_rstick_right", "Right", "Keys for the right stick right", 0, PadAxes::kNone},
    {"keybind_guide", "", "Keys for the guide button", 0, PadAxes::kNone},
    {"keybind_song_green", "", "Keys for a guitar's green fret in a song", 0, PadAxes::kNone},
    {"keybind_song_red", "", "Keys for a guitar's red fret in a song", 0, PadAxes::kNone},
    {"keybind_song_yellow", "", "Keys for a guitar's yellow fret in a song", 0, PadAxes::kNone},
    {"keybind_song_blue", "", "Keys for a guitar's blue fret in a song", 0, PadAxes::kNone},
    {"keybind_song_orange", "", "Keys for a guitar's orange fret in a song", 0, PadAxes::kNone},
    {"keybind_song_open", "", "Keys for an open note in a song", 0, PadAxes::kNone},
    {"keybind_song_star", "", "Keys for Star Power in a song", 0, PadAxes::kNone},
    {"keybind_song_whammy", "", "Keys for the whammy bar in a song", 0, PadAxes::kNone},
    {"keybind_song_strum_up", "", "Keys for strumming up in a song", 0, PadAxes::kNone},
    {"keybind_song_strum_down", "", "Keys for strumming down in a song", 0, PadAxes::kNone},
    {"keybind_song_tilt", "", "Keys for the guitar's tilt in a song", 0, PadAxes::kNone},
    {"keybind_drum_red", "", "Keys for a drum kit's red pad in a song", 0, PadAxes::kNone},
    {"keybind_drum_yellow", "", "Keys for a drum kit's yellow pad in a song", 0, PadAxes::kNone},
    {"keybind_drum_blue", "", "Keys for a drum kit's blue pad in a song", 0, PadAxes::kNone},
    {"keybind_drum_orange", "", "Keys for a drum kit's orange cymbal in a song", 0, PadAxes::kNone},
    {"keybind_drum_green", "", "Keys for a drum kit's green pad in a song", 0, PadAxes::kNone},
    {"keybind_drum_kick", "", "Keys for a drum kit's kick pedal in a song", 0, PadAxes::kNone},
    {"keybind_drum_star", "", "Keys for Star Power on a drum kit in a song", 0, PadAxes::kNone},
}};

/** The keyboard and mouse as a pad, or as a keyboard that sends its keys as keystrokes. */
class KeyboardMousePad final : public rex::hid::IInputDriver {
 public:
  KeyboardMousePad(rex::hid::InputSettings& settings, hid::IBindingSet& bindings,
                   const std::atomic<bool>& focused);
  ~KeyboardMousePad() override;

  std::string_view GetName() const override { return "keyboard_mouse"; }
  Result<void> Initialize(IDriverContext&) override { return {}; }
  void Shutdown() override {}
  u64 GetDeviceRevision() const override;
  void EnumerateDevices(std::vector<rex::hid::PadDevice>& out) override;
  Result<rex::hid::PadState> GetDeviceState(rex::hid::PadDeviceID id) override;
  /**
   * Guitar Hero III's layout in a song (hid.keyboard_guitar_layout = gh3): the fret keys (A, B, Y,
   * X and LB's: an Xbox 360 guitar's green, red, yellow, blue, orange) on LT, LB, RB, RT and A,
   * where that layout reads the frets, RB's key as the open note (B), Back's as Star Power, the
   * right stick's keys as the whammy bar; the D-pad's keys (the strum) do nothing.
   */
  Result<rex::hid::PadState> GetDeviceSongState(rex::hid::PadDeviceID id,
                                                rex::hid::SongMode mode) override;
  Result<rex::hid::PadCapabilities> GetDeviceCapabilities(rex::hid::PadDeviceID id) override;
  Result<void> SetDeviceVibration(rex::hid::PadDeviceID id,
                                  const rex::hid::PadVibration& vibration) override;
  u16 TakeDevicePresses(rex::hid::PadDeviceID id) override;

  /** Reports whether the keyboard feeds keystrokes and no pad. */
  bool IsPassthrough() const;
  /** Reports whether a key plays a control while the pad is on (InputSystem::PlaysKey). */
  bool PlaysKey(VirtualKey key);

  /**
   * Takes the next raw keystroke queued in passthrough.
   *
   * @return The keystroke, or an error when none is queued.
   */
  Result<rex::hid::PadKeystroke> TakeKeystroke();

  bool IsPointerLockWanted() const { return pointer_lock_.load(std::memory_order_relaxed); }

  void OnEvent(InputEvent& event);

  /** Logs bindings that did not parse and reloads the keys. UI thread only. */
  void RefreshBinds();

 private:
  bool IsEnabled() const;
  void OnKey(const InputEvent& event, bool down);
  void OnChar(const InputEvent& event);
  void OnButton(const InputEvent& event, bool down);
  void OnMotion(const InputEvent& event);
  void OnFocusLost();
  void SetKeyState(u16 key, bool down);
  /** A key event's state: Shift, Ctrl and Alt by their side's key and either side's. */
  void SetKeyEventState(const InputEvent& event, bool down);
  void LatchPresses(u16 key);
  /** Holds Windows' Sticky Keys and Filter Keys shortcuts off while a Shift key plays a control. */
  void HoldShortcutsLocked(bool hold);
  void PushKeystroke(const rex::hid::PadKeystroke& keystroke);
  bool IsPressed(size_t index) const;

  rex::hid::InputSettings& settings_;
  hid::IBindingSet& bindings_;
  const std::atomic<bool>& focused_;
  mutable std::mutex mutex_;
  std::array<std::vector<KeyChord>, kBindCount> binds_;
  /** The modifier keys bound alone to a control, a bit per side (see keyboard_mouse_pad.cpp). */
  u8 bare_modifiers_ = 0;
  bool shortcuts_held_ = false;
  u32 bind_generation_ = 0;
  bool key_down_[256] = {};
  u16 pressed_ = 0;
  f32 mouse_dx_ = 0.0f;
  f32 mouse_dy_ = 0.0f;
  std::deque<rex::hid::PadKeystroke> queue_;
  std::atomic<bool> pointer_lock_{false};
  mutable std::atomic<u32> listed_mode_{0};
  mutable std::atomic<u64> revision_{1};
};

}  // namespace rex::hid::detail
