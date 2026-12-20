/**
 * @file        hid/input_system.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <rex/hid/binding.h>
#include <rex/input_keys.h>
#include <rex/hid/pad.h>
#include <rex/module.h>
#include <rex/platform.h>
#include <rex/result.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::hid {

class REX_HID_API InputSettings final : public SettingOwner {
 public:
  InputSettings();

  REX_SETTING(std::string, drivers, "sdl3", "Input drivers in priority order, comma separated",
              kInitOnly);
  REX_SETTING(bool, shared_pads, false, "Every pad feeds user 0", kInitOnly);
  REX_SETTING(bool, vibration, true, "Allow vibration");
  REX_SETTING(bool, guide_button, false, "Pass the guide button to the title");
  REX_SETTING(bool, background_input, false,
              "Pads deliver input while the window does not have focus");
  REX_SETTING(f64, left_stick_deadzone, 0.0, "Left stick deadzone", Range{0.0, 0.99});
  REX_SETTING(f64, right_stick_deadzone, 0.0, "Right stick deadzone", Range{0.0, 0.99});
  REX_SETTING(bool, mnk_mode, false, "Keyboard and mouse act as a pad");
  REX_SETTING(bool, mnk_mouse, false, "The mouse moves the right stick");
  REX_SETTING(f64, mnk_sensitivity, 1.0, "Mouse to stick sensitivity", Range{0.01, 100.0});
  REX_SETTING(bool, mnk_passthrough, false, "Keys reach the title as keystrokes");
  REX_SETTING(i32, gamepad_subtype, 0,
              "Device subtype reported for a plain gamepad and the keyboard's pad: 0 = gamepad, "
              "6 = guitar, 7 = alternate guitar, 8 = drum kit, 11 = bass guitar. A device of "
              "another kind (a real guitar) keeps its own",
              Range{0, 0x13});
  REX_SETTING(
      std::string, gamepad_device_subtypes, "",
      "Device subtype reported for particular pads, in place of gamepad_subtype: "
      "pad=subtype entries separated by commas, a pad named by its serial number or else its "
      "GUID (as the log's GamepadAdded lines give them; keyboard = the keyboard's pad), 1 = "
      "gamepad; subtype:flags adds capability flags (8:1 = a drum kit Guitar Hero's engine "
      "plays as a Rock Band kit, four lanes). A launcher writes it");
  REX_SETTING(
      i32, guitar_subtype, 0,
      "Device subtype reported for a guitar: 0 = the driver's (SDL reports every guitar as 6, "
      "guitar), 7 = alternate guitar (Guitar Hero's guitars, which Guitar Hero III's engine "
      "requires). A gamepad changed by gamepad_subtype is not changed again",
      Range{0, 0x13});
  REX_SETTING(std::string, mnk_tap_target, "",
              "A control the keyboard's pad also presses, briefly, when one of mnk_tap_sources is "
              "pressed: a music game's strum on each fret (dpad_down; a, b, x, y, lb, rb, back, "
              "start, ls, rs, dpad_up, dpad_down, dpad_left, dpad_right). Empty for none");
  REX_SETTING(std::string, mnk_tap_sources, "",
              "The controls whose press presses mnk_tap_target, comma separated (a,b,y,x,lb)");
  REX_SETTING(std::string, gamepad_tap_target, "",
              "As mnk_tap_target, for a gamepad the title is told is a guitar (gamepad_subtype, "
              "gamepad_device_subtypes): a control it also presses, briefly, when one of "
              "gamepad_tap_sources is pressed, timed by mnk_tap_window_ms and mnk_tap_hold_ms and "
              "allowed by the title's gate as the keyboard's. Empty for none");
  REX_SETTING(std::string, gamepad_tap_sources, "",
              "The controls whose press presses gamepad_tap_target, comma separated (a,b,y,x,lb)");
  REX_SETTING(
      std::string, gamepad_guitar_layout, "guitar",
      "How a gamepad the title is told is a guitar plays: guitar = an Xbox 360 guitar's "
      "controls (frets A, B, Y, X and LB, strum on the D-pad, the whammy bar on the right "
      "stick's X); gh3 = Guitar Hero III's controller layout, played by the title's own "
      "controller code, which its hooks choose (PlaysGh3Layout): frets on LT, LB, RB, RT and "
      "A, a fret pressed plays, Star Power on the D-pad, the whammy bar on either stick, and "
      "in a song on the pad's buttons for songs (hid.sdl.gamepad_song_binds). Real guitars, "
      "drum kits, the keyboard's pad and a gamepad with a calibrated whammy bar keep theirs");
  REX_SETTING(
      bool, song_binds_every_instrument, false,
      "Buttons for songs apart from the menus' for every gamepad and the keyboard's pad that "
      "plays guitar or drums (not a real guitar or drum kit): a guitar on Guitar Hero III's "
      "layout (gh3) or strummed on an Xbox 360 guitar's controls from its own buttons (strum, "
      "in gamepad_guitar_layout and keyboard_guitar_layout), a drum kit on an Xbox 360 drum "
      "kit's (hid.sdl.gamepad_strum_song_binds, gamepad_drum_song_binds, hid.keybind_song_*, "
      "keybind_drum_*); a whammy bar on a button swings while held, a tilt may be a button. "
      "Off: only gh3 has them. A launcher writes it");
  REX_SETTING(bool, keybind_song_only, false,
              "The keyboard's keys in a song are only keybind_song_* and keybind_drum_*: an action "
              "without keys has none. Off: it is on the key of the menus' control it stands on. A "
              "launcher that writes every song key sets it");
  REX_SETTING(std::string, gamepad_device_guitar_layout, "",
              "gamepad_guitar_layout for particular gamepads: pad=gh3 or pad=guitar entries "
              "separated by commas, a pad named as in gamepad_device_subtypes. One not named plays "
              "on gamepad_guitar_layout's. A launcher writes it");
  REX_SETTING(
      std::string, keyboard_guitar_layout, "",
      "gamepad_guitar_layout for the keyboard's pad when the title is told it is a guitar, or "
      "a gamepad (Guitar Hero III's own engine): gh3 = Guitar Hero III's controller layout: in "
      "a song the frets on the keys of A, B, Y, X and LB, the open note on RB's, Star Power on "
      "Back's, the whammy bar on the right stick's, the D-pad's keys and the tap off. Empty "
      "or guitar = an Xbox 360 guitar's controls. A launcher writes it");
  REX_SETTING(
      bool, gamepad_whammy_rest, false,
      "A gamepad, or the keyboard's pad, the title is told is a guitar: its right stick's X "
      "axis is the whammy bar, at rest (-32768) while the stick is centred and fully pressed "
      "at either side, as a guitar's bar. Off: the stick's own value, which a guitar title "
      "reads as the bar held half way");
  REX_SETTING(i32, mnk_tap_window_ms, 20,
              "Presses of the tap sources within this many milliseconds of the first are one press "
              "of the target (a chord, one strum), which comes when the window ends",
              Range{0, 1000});
  REX_SETTING(i32, mnk_tap_hold_ms, 30,
              "How long a tap's target stays pressed; it then stays released at least 20 ms, so "
              "that a title reading the pad once a frame sees each press",
              Range{1, 1000});
};

/**
 * Merges the selected drivers into four users. A pad seen by two drivers
 * counts once, from the driver listed first in hid.drivers. User 0 always has a pad, a neutral
 * one when nothing else is present. Without focus or input capture the keyboard and mouse source
 * reads neutral. Without focus the pads read neutral unless background_input is on.
 * AcquireUIBlock makes every user neutral. Any thread.
 */
REX_DECLARE_INTERFACE(IInputSystem, 15)
  static constexpr u32 kMaxUsers = 4;

  /** The user value for GetKeystroke that takes a keystroke from any user. */
  static constexpr u32 kAnyUser = 0xFF;

  struct PadReading {
    u32 packet = 0; /**< Increases whenever the state changes. */
    /**
     * After deadzone and guide masking. Neutral during a UI block, for a pad without focus unless
     * background_input is on, and for the keyboard and mouse source without focus or capture.
     */
    PadState state;
  };

  /**
   * What a host input filter does with a read (HostInputFilter). Ignored while a UI block hides the
   * pad from the title. A bool converts to it: true takes the read, false leaves it.
   */
  struct HostFilterResult {
    /**
     * Take the read: the title gets the pad at rest, and the buttons held stay hidden from it until
     * released.
     */
    bool take = false;
    /**
     * These buttons, held in this read, stay hidden from the title until released, the others
     * reach it: a press the host waits on (a button held for a time) without taking the pad.
     */
    u16 hide = 0;
    /**
     * These buttons read pressed in this read, after the hiding: a press handed back to the title,
     * such as a short one of a button the host waited on. The read changes, so its packet number
     * does too. Not with take.
     */
    u16 add = 0;

    constexpr HostFilterResult() = default;
    // A filter that answers a bool takes the read or not.
    // NOLINTNEXTLINE(google-explicit-constructor)
    constexpr HostFilterResult(bool take_read) : take(take_read) {}
  };

  /**
   * Watches a user's pad on each read by the title (GetState, and the pad keys of GetKeystroke),
   * also while a UI block hides it from the title. Runs on the reading thread with the input lock
   * held: it must not call back into the input system or wait for the UI thread.
   *
   * @param user Slot 0 to 3.
   * @param state The pad as held, after deadzone and guide masking, before the block and the
   *              buttons hidden from the title.
   * @param blocked A UI block hides the pad from the title.
   * @return What to do with the read (HostFilterResult); true takes it. Ignored while blocked.
   */
  using HostInputFilter =
      MoveOnlyFunction<HostFilterResult(u32 user, const PadState& state, bool blocked)>;

  virtual InputSettings& GetSettings() = 0;

  /**
   * Reads a user's pad.
   *
   * @param user Slot 0 to 3.
   * @return The reading, or kNotFound when no pad is assigned to the user.
   */
  [[nodiscard]] virtual Result<PadReading> GetState(u32 user) = 0;

  /**
   * Returns the pad buttons that went down since the last call, and clears them. A press and
   * release between two reads is kept. Guide masking and shared_pads follow GetState. While a UI
   * block is held the result is 0 and the presses made then are dropped. One consumer takes them.
   *
   * @param user Slot 0 to 3.
   * @return The button bits of PadButton, or kNotFound when no pad is assigned to the user.
   */
  [[nodiscard]] virtual Result<u16> TakePadPresses(u32 user) = 0;

  /**
   * Reads a user's controllers for a host dialog that the player drives with them (the on-screen
   * keyboard): their states merged, while a UI block hides them from the title too, and without the
   * keyboard and mouse source's pad (its keys are typed there) or the idle pad.
   *
   * Never waits for the input lock (a title thread may hold it while it waits for the UI thread):
   * while the lock is held, the user's last state is given again.
   *
   * @param user Slot 0 to 3.
   * @return The merged state, or kNotFound when the user has no controller.
   */
  [[nodiscard]] virtual Result<PadState> GetStateForUI(u32 user) = 0;

  /**
   * Returns the capabilities of a user's pad, with the guide bit cleared when guide_button is off,
   * or kNotFound.
   *
   * @param user Slot 0 to 3.
   */
  [[nodiscard]] virtual Result<PadCapabilities> GetCapabilities(u32 user) = 0;

  /**
   * Sets a user's motors. Sends zero speeds while vibration is off.
   *
   * @param user Slot 0 to 3.
   * @return Ok, or an error when no pad is assigned to the user.
   */
  [[nodiscard]] virtual Result<void> SetVibration(u32 user, const PadVibration& motors) = 0;

  /**
   * Takes the next keystroke.
   *
   * @param user 0 to 3, or kAnyUser.
   * @param sources The devices to take it from: kPad for controller keys, kKeyboard for keyboard
   * and chatpad text. A keystroke from a device left out stays queued.
   * @return The keystroke, or kNotFound when none is waiting.
   */
  [[nodiscard]] virtual Result<PadKeystroke> GetKeystroke(u32 user, KeystrokeSource sources) = 0;

  /**
   * Returns which pad a user holds, or kNotFound.
   *
   * @param user Slot 0 to 3.
   */
  [[nodiscard]] virtual Result<PadInfo> GetPadInfo(u32 user) = 0;

  /**
   * Calls a function when a user's pad connects or disconnects, on the detecting thread with no
   * lock held.
   *
   * @param fn Receives the user and whether a pad is now connected.
   * @return The guard, destroyed to stop the calls and wait for one in progress.
   */
  [[nodiscard]] virtual ScopeGuard OnConnectionChange(
      MoveOnlyFunction<void(u32 user, bool connected)> fn) = 0;

  /**
   * Hides pads from the title while a dialog or debug window is open. Calls nest.
   */
  virtual void AcquireUIBlock() = 0;

  /**
   * Ends a block. The buttons held at each user's next read, once no block is left, stay hidden
   * from the title until released. Never waits for the input lock, so the UI thread may call it
   * while a reading thread holds that lock and waits for the UI thread (the SDL driver's pump).
   */
  virtual void ReleaseUIBlock() = 0;

  /**
   * Lets a host UI watch the pads as the title reads them and take a read, such as the press that
   * opens a prompt the title offers on a screen. One filter at a time.
   *
   * @param filter Called for each read, as HostInputFilter says.
   * @return The guard, destroyed to remove the filter and wait for a call in progress.
   */
  [[nodiscard]] virtual ScopeGuard SetHostInputFilter(HostInputFilter filter) = 0;

  /**
   * Sets the title's gate of the taps (hid.mnk_tap_target): taps only while it returns true, such
   * as only in a song, where the menus move with the target. It runs on the thread that reads the
   * pads, at each read, with the input lock held: it reads the title's state and must not call back
   * into the input system. Any thread.
   *
   * @param gate The gate, or null for none (taps always).
   */
  virtual void SetTapGate(bool (*gate)()) = 0;

  /**
   * The player who starts the title gets the profile, as on the console, where the controller that
   * presses Start signs in: while the window is open (a title opens it on its title screen), a new
   * button press on a controller that is not user 0's makes that controller user 0, the signed-in
   * profile's, and moves user 0's controller to the user it leaves. The read that saw the press
   * returns the pad at rest; user 0's next read sees it. The keyboard's pad stays with user 0. A
   * swap is reported as a connection change of both users. Closed by default. Any thread.
   *
   * @param open True to open the window.
   */
  virtual void SetPrimaryPressWindow(bool open) = 0;

  /** Reports whether a controller (or the keyboard's pad) that counts is assigned to a user. */
  virtual bool UserHasDevice(u32 user) = 0;

  /**
   * Reports whether the device that speaks for a user now is of another kind than the title was
   * last told of (GetCapabilities): the keyboard's pad shares user 0 with the first controller, and
   * which of them answers follows the one in the player's hands. A title that asks for the kind
   * only when a controller connects (Guitar Hero's instruments and singer) keeps its first answer;
   * a title's hook makes it ask again where that is safe. True once per change. Any thread.
   */
  virtual bool TakeDeviceKindChange(u32 user) = 0;

  /**
   * Reports whether the device that speaks for a user plays on Guitar Hero III's controller layout
   * (hid.gamepad_guitar_layout, hid.gamepad_device_guitar_layout, hid.keyboard_guitar_layout): a
   * title's hooks choose its own controller code for it. Such a device reaches the title as it is
   * (no whammy bar made of its stick, no tap), and while the tap gate is open (a song) on its
   * buttons for songs (IInputDriver::GetDeviceSongState). Any thread.
   */
  virtual bool PlaysGh3Layout(u32 user) = 0;

  /**
   * Reports whether the keyboard's pad plays a key (a hid.keybind_* key, with or without
   * modifiers) while it is on. A host bind on that key does not fire: a fret on F4 opened the
   * settings overlay mid-song. Any thread.
   */
  virtual bool PlaysKey(VirtualKey key) const = 0;

  virtual bool IsKeyDown(VirtualKey key) const = 0;

  virtual bool IsAnyKeyDown() const = 0;

  virtual KeyModifiers GetModifiers() const = 0;

  /**
   * @return The pointer position and the window size.
   */
  virtual PointerState GetPointer() const = 0;

  virtual bool IsButtonDown(MouseButton button) const = 0;

  virtual bool IsAnyButtonDown() const = 0;

  /** Reports whether the pointer moved since the last call, and clears it. */
  virtual bool TakePointerMoved() = 0;

  /**
   * Returns the motion since the last call, and clears it.
   */
  virtual PointerDelta TakeMotion() = 0;

  /**
   * Returns the motion since the last TakeMotion.
   */
  virtual PointerDelta PeekMotion() const = 0;

  /**
   * Returns the wheel turns since the last call, and clears them, positive away from the player.
   */
  virtual i32 TakeWheel() = 0;

  virtual i32 GetWheel() const = 0;

  /**
   * Sets the pointer mode. The UI system applies it on the UI thread.
   */
  virtual void SetPointerMode(PointerMode mode) = 0;

  /**
   * Receives a window event from the UI system.
   *
   * @param event The event, which the call may change.
   */
  virtual void OnInputEvent(InputEvent& event) = 0;

  virtual void SetInputCaptured(bool captured) = 0;

  /**
   * Returns the pointer mode the UI applies.
   */
  virtual PointerMode GetPointerModeToApply() const = 0;

  /**
   * Sets the function called when the pointer mode to apply may have changed, replacing the earlier
   * one.
   *
   * @return The guard, destroyed to remove the listener and wait for a call in progress.
   */
  [[nodiscard]] virtual ScopeGuard SetPointerModeListener(MoveOnlyFunction<void()> listener) = 0;

  /**
   * Returns the 25 bindings of the hid.keybind_* settings, in button and stick order, used on the
   * UI thread.
   */
  virtual hid::IBindingSet& GetKeyBindings() = 0;

  /**
   * Creates an unregistered set of the bindings the application declares.
   *
   * @param configs The bindings, addressed by index. The descriptions must outlive the set.
   * @param scope The setting scope, a name without a dot.
   * @return The set, which must not outlive the input system.
   */
  [[nodiscard]] virtual std::unique_ptr<hid::IBindingSet> CreateBindingSet(
      std::span<const hid::BindingConfig> configs, std::string_view scope) = 0;

  /**
   * Creates a capture of the next keyboard or mouse input for a binding.
   *
   * @param config How the capture is canceled.
   * @return The capture, which must not outlive the input system.
   */
  [[nodiscard]] virtual std::unique_ptr<hid::IKeyCapture> CreateKeyCapture(
      hid::KeyCaptureConfig config) = 0;

  /**
   * Parses the text of a key chord such as "Ctrl+F3".
   *
   * @return The chord, or the reason the text does not parse.
   */
  [[nodiscard]] virtual Result<KeyChord> ParseKeyChord(std::string_view text) const = 0;

  /**
   * Writes a key chord as text, the form ParseKeyChord reads.
   *
   * @return The text, empty for a chord with no key.
   */
  [[nodiscard]] virtual std::string FormatKeyChord(KeyChord chord) const = 0;

  /**
   * Parses a key name.
   *
   * @param name A key name such as "F3", "Backtick", "A" or "Escape".
   * @return The key, or VirtualKey::kNone for an unknown name.
   */
  [[nodiscard]] virtual VirtualKey ParseVirtualKey(std::string_view name) const = 0;

  /**
   * @return The name ParseVirtualKey accepts, or empty for a key with no name.
   */
  [[nodiscard]] virtual std::string VirtualKeyToString(VirtualKey key) const = 0;

  /**
   * Parses one input such as "Shift+W", "LMB", "WheelUp", "PadA" or "LStick". Key text follows
   * ParseKeyChord and pad names take no modifiers. Names are case sensitive.
   *
   * @return The source, or ErrorCategory::kConfig naming text when it is empty, a bare modifier or
   *         names nothing.
   */
  [[nodiscard]] virtual Result<InputSource> ParseInputSource(std::string_view text) const = 0;

  /**
   * Writes a source as binding text, modifiers in the order Shift, Ctrl, Alt and then the name.
   *
   * @return The text ParseInputSource reads back, or empty when the source names nothing.
   */
  [[nodiscard]] virtual std::string InputSourceToString(const InputSource& source) const = 0;
};

}  // namespace rex::hid
