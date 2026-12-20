/**
 * @file        hid/keyboard_mouse_pad.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <initializer_list>
#include <array>
#include <cstring>
#include <string>
#include <ranges>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/platform.h>
#include <rex/hid/pad.h>

#include "hid/input_internal.h"

#if REX_PLATFORM_WIN32
#include <windows.h>
#endif

namespace rex::hid::detail {

namespace {

constexpr rex::hid::PadDeviceID kKeyboardMouseDevice = rex::hid::PadDeviceID{0x4D4E4B00};
constexpr size_t kMaxQueuedKeystrokes = 256;
constexpr f64 kMouseBaseScale = 200.0;

/**
 * Shift, Ctrl and Alt's six keys, a bit each in the mask of the ones bound alone. A modifier key
 * bound alone ("LAlt", or "Alt" for either side: a music game's Star Power) is that control's key
 * and no longer a modifier, for every bind: holding it leaves the other binds as they are, and a
 * bind that needs it as a prefix works with the other side's key only.
 */
struct SideKey {
  VirtualKey key;
  VirtualKey either; /**< kShift, kControl or kMenu. */
  u8 bit;
  KeyModifiers modifier;
  const char* name;
};
constexpr SideKey kSideKeys[] = {
    {VirtualKey::kLShift, VirtualKey::kShift, 1u << 0, KeyModifiers::kShift, "LShift"},
    {VirtualKey::kRShift, VirtualKey::kShift, 1u << 1, KeyModifiers::kShift, "RShift"},
    {VirtualKey::kLControl, VirtualKey::kControl, 1u << 2, KeyModifiers::kCtrl, "LCtrl"},
    {VirtualKey::kRControl, VirtualKey::kControl, 1u << 3, KeyModifiers::kCtrl, "RCtrl"},
    {VirtualKey::kLMenu, VirtualKey::kMenu, 1u << 4, KeyModifiers::kAlt, "LAlt"},
    {VirtualKey::kRMenu, VirtualKey::kMenu, 1u << 5, KeyModifiers::kAlt, "RAlt"},
};
constexpr u8 kSidesShift = 0x03;

/** The side keys a key names: one for "LAlt", both for "Alt", none for another key. */
u8 SideBits(VirtualKey key) {
  u8 bits = 0;
  for (const SideKey& side : kSideKeys) {
    if (side.key == key || side.either == key) {
      bits = static_cast<u8>(bits | side.bit);
    }
  }
  return bits;
}

/** The modifiers held, leaving out the keys bound alone. */
KeyModifiers HeldModifiers(const bool (&key_down)[256], u8 bare) {
  KeyModifiers mods = KeyModifiers::kNone;
  for (const SideKey& side : kSideKeys) {
    if (key_down[std::to_underlying(side.key)] && (bare & side.bit) == 0) {
      mods |= side.modifier;
    }
  }
  return mods;
}

bool IsBindPressed(const bool (&key_down)[256], const std::vector<KeyChord>& chords, u8 bare) {
  const KeyModifiers live = HeldModifiers(key_down, bare);
  return std::ranges::any_of(chords, [&](const KeyChord& chord) {
    const u16 index = static_cast<u16>(chord.key);
    return chord.modifiers == live && index < 256 && key_down[index];
  });
}

u8 VirtualKeyToHIDUsage(VirtualKey vk_enum) {
  const u32 vk = static_cast<u32>(vk_enum);
  if (vk >= 'A' && vk <= 'Z') {
    return static_cast<u8>(vk - 'A' + 0x04);
  }
  if (vk >= '1' && vk <= '9') {
    return static_cast<u8>(vk - '1' + 0x1E);
  }
  if (vk >= static_cast<u32>(VirtualKey::kF1) && vk <= static_cast<u32>(VirtualKey::kF12)) {
    return static_cast<u8>(vk - static_cast<u32>(VirtualKey::kF1) + 0x3A);
  }
  if (vk >= static_cast<u32>(VirtualKey::kF13) && vk <= static_cast<u32>(VirtualKey::kF24)) {
    return static_cast<u8>(vk - static_cast<u32>(VirtualKey::kF13) + 0x68);
  }
  if (vk >= static_cast<u32>(VirtualKey::kNumpad1) &&
      vk <= static_cast<u32>(VirtualKey::kNumpad9)) {
    return static_cast<u8>(vk - static_cast<u32>(VirtualKey::kNumpad1) + 0x59);
  }
  if (vk >= static_cast<u32>(VirtualKey::kLShift) && vk <= static_cast<u32>(VirtualKey::kLMenu)) {
    return static_cast<u8>(vk - static_cast<u32>(VirtualKey::kLShift) + 0xE1);
  }
  switch (vk_enum) {
    case VirtualKey::k0:
      return 0x27;
    case VirtualKey::kReturn:
      return 0x28;
    case VirtualKey::kEscape:
      return 0x29;
    case VirtualKey::kBack:
      return 0x2A;
    case VirtualKey::kTab:
      return 0x2B;
    case VirtualKey::kSpace:
      return 0x2C;
    case VirtualKey::kOemMinus:
      return 0x2D;
    case VirtualKey::kOemPlus:
      return 0x2E;
    case VirtualKey::kOem4:
      return 0x2F;
    case VirtualKey::kOem6:
      return 0x30;
    case VirtualKey::kOem5:
      return 0x31;
    case VirtualKey::kOem1:
      return 0x33;
    case VirtualKey::kOem7:
      return 0x34;
    case VirtualKey::kOem3:
      return 0x35;
    case VirtualKey::kOemComma:
      return 0x36;
    case VirtualKey::kOemPeriod:
      return 0x37;
    case VirtualKey::kOem2:
      return 0x38;
    case VirtualKey::kCapital:
      return 0x39;
    case VirtualKey::kSnapshot:
      return 0x46;
    case VirtualKey::kScroll:
      return 0x47;
    case VirtualKey::kPause:
      return 0x48;
    case VirtualKey::kInsert:
      return 0x49;
    case VirtualKey::kHome:
      return 0x4A;
    case VirtualKey::kPrior:
      return 0x4B;
    case VirtualKey::kDelete:
      return 0x4C;
    case VirtualKey::kEnd:
      return 0x4D;
    case VirtualKey::kNext:
      return 0x4E;
    case VirtualKey::kRight:
      return 0x4F;
    case VirtualKey::kLeft:
      return 0x50;
    case VirtualKey::kDown:
      return 0x51;
    case VirtualKey::kUp:
      return 0x52;
    case VirtualKey::kNumLock:
      return 0x53;
    case VirtualKey::kDivide:
      return 0x54;
    case VirtualKey::kMultiply:
      return 0x55;
    case VirtualKey::kSubtract:
      return 0x56;
    case VirtualKey::kAdd:
      return 0x57;
    case VirtualKey::kNumpad0:
      return 0x62;
    case VirtualKey::kDecimal:
      return 0x63;
    case VirtualKey::kApps:
      return 0x65;
    default:
      return 0x00;
  }
}

constexpr std::array<std::pair<size_t, u16>, 15> kButtonBinds = {{
    {kBindA, rex::hid::kPadA},
    {kBindB, rex::hid::kPadB},
    {kBindX, rex::hid::kPadX},
    {kBindY, rex::hid::kPadY},
    {kBindLeftShoulder, rex::hid::kPadLeftShoulder},
    {kBindRightShoulder, rex::hid::kPadRightShoulder},
    {kBindLStickPress, rex::hid::kPadLeftThumb},
    {kBindRStickPress, rex::hid::kPadRightThumb},
    {kBindBack, rex::hid::kPadBack},
    {kBindStart, rex::hid::kPadStart},
    {kBindGuide, rex::hid::kPadGuide},
    {kBindDPadUp, rex::hid::kPadDPadUp},
    {kBindDPadDown, rex::hid::kPadDPadDown},
    {kBindDPadLeft, rex::hid::kPadDPadLeft},
    {kBindDPadRight, rex::hid::kPadDPadRight},
}};

Error NotConnected() {
  return Error(ErrorCategory::kNotFound, "keyboard and mouse emulation is off");
}

}  // namespace

KeyboardMousePad::KeyboardMousePad(rex::hid::InputSettings& settings, hid::IBindingSet& bindings,
                                   const std::atomic<bool>& focused)
    : settings_(settings), bindings_(bindings), focused_(focused) {
  RefreshBinds();
}

KeyboardMousePad::~KeyboardMousePad() {
  std::lock_guard lock(mutex_);
  HoldShortcutsLocked(false);
}

void KeyboardMousePad::HoldShortcutsLocked(bool hold) {
  if (hold == shortcuts_held_) {
    return;
  }
  shortcuts_held_ = hold;
#if REX_PLATFORM_WIN32
  // The settings as they were when they were taken, given back as they were; not saved to the
  // user's profile.
  static STICKYKEYS saved_sticky = {sizeof(STICKYKEYS), 0};
  static FILTERKEYS saved_filter = {sizeof(FILTERKEYS), 0, 0, 0, 0, 0};
  if (hold) {
    SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof(saved_sticky), &saved_sticky, 0);
    SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof(saved_filter), &saved_filter, 0);
    // Not while the feature is on: its user needs it.
    if ((saved_sticky.dwFlags & SKF_STICKYKEYSON) == 0) {
      STICKYKEYS off = saved_sticky;
      off.dwFlags &= ~static_cast<DWORD>(SKF_HOTKEYACTIVE | SKF_CONFIRMHOTKEY);
      SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof(off), &off, 0);
    }
    if ((saved_filter.dwFlags & FKF_FILTERKEYSON) == 0) {
      FILTERKEYS off = saved_filter;
      off.dwFlags &= ~static_cast<DWORD>(FKF_HOTKEYACTIVE | FKF_CONFIRMHOTKEY);
      SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof(off), &off, 0);
    }
    REXHID_INFO(
        "Keyboard: a Shift key plays a control: Windows' Sticky Keys and Filter Keys shortcuts "
        "held off");
  } else {
    SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof(saved_sticky), &saved_sticky, 0);
    SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof(saved_filter), &saved_filter, 0);
    REXHID_INFO("Keyboard: Windows' Sticky Keys and Filter Keys shortcuts given back");
  }
#endif
}

void KeyboardMousePad::RefreshBinds() {
  for (const std::string& message : bindings_.TakeParseErrors()) {
    REXHID_WARN("{}, the binding keeps its previous keys", message);
  }
  const u32 generation = bindings_.GetGeneration();
  if (generation == bind_generation_) {
    return;
  }
  bind_generation_ = generation;
  std::array<std::vector<KeyChord>, kBindCount> fresh;
  for (size_t i = 0; i < kBindCount; ++i) {
    for (const InputSource& source : bindings_.GetSources(i)) {
      if (source.type == InputSourceType::kKey) {
        fresh[i].push_back({static_cast<VirtualKey>(source.code), source.modifiers});
      }
    }
  }
  // The modifier keys bound alone, a bit per side.
  u8 bare = 0;
  for (const std::vector<KeyChord>& chords : fresh) {
    for (const KeyChord& chord : chords) {
      if (chord.modifiers == KeyModifiers::kNone) {
        bare = static_cast<u8>(bare | SideBits(chord.key));
      }
    }
  }
  std::lock_guard lock(mutex_);
  binds_ = std::move(fresh);
  if (bare != bare_modifiers_) {
    bare_modifiers_ = bare;
    std::string names;
    for (const SideKey& side : kSideKeys) {
      if ((bare & side.bit) != 0) {
        names += (names.empty() ? "" : ", ") + std::string(side.name);
      }
    }
    REXHID_INFO("Keyboard: modifier keys bound alone: {}", names.empty() ? "none" : names);
  }
}

bool KeyboardMousePad::IsEnabled() const {
  return settings_.mnk_mode.Get() || settings_.mnk_passthrough.Get();
}

bool KeyboardMousePad::IsPassthrough() const {
  return settings_.mnk_passthrough.Get();
}

u64 KeyboardMousePad::GetDeviceRevision() const {
  const u32 mode = (IsEnabled() ? 1u : 0u) | (IsPassthrough() ? 2u : 0u);
  if (listed_mode_.exchange(mode, std::memory_order_relaxed) != mode) {
    revision_.fetch_add(1, std::memory_order_relaxed);
  }
  return revision_.load(std::memory_order_relaxed);
}

void KeyboardMousePad::EnumerateDevices(std::vector<rex::hid::PadDevice>& out) {
  if (!IsEnabled()) {
    return;
  }
  rex::hid::PadDevice device;
  device.id = kKeyboardMouseDevice;
  device.name = IsPassthrough() ? "Keyboard" : "Keyboard and Mouse";
  out.push_back(std::move(device));
}

Result<rex::hid::PadCapabilities> KeyboardMousePad::GetDeviceCapabilities(
    rex::hid::PadDeviceID id) {
  if (!IsEnabled() || id != kKeyboardMouseDevice) {
    return std::unexpected(NotConnected());
  }
  if (IsPassthrough()) {
    rex::hid::PadCapabilities caps;
    caps.subtype = kSubtypeUSBKeyboard;
    return caps;
  }
  return MakeFullPadCapabilities();
}

bool KeyboardMousePad::IsPressed(size_t index) const {
  return IsBindPressed(key_down_, binds_[index], bare_modifiers_);
}

Result<rex::hid::PadState> KeyboardMousePad::GetDeviceSongState(rex::hid::PadDeviceID id,
                                                                rex::hid::SongMode mode) {
  if (!IsEnabled() || id != kKeyboardMouseDevice) {
    return std::unexpected(NotConnected());
  }
  if (IsPassthrough()) {
    return Err<rex::hid::PadState>(ErrorCategory::kNotFound,
                                   "passthrough keeps the user free for a pad");
  }
  if (!focused_.load(std::memory_order_relaxed)) {
    return rex::hid::PadState{};
  }
  std::lock_guard guard(mutex_);
  // A song's keys (hid.keybind_song_*, keybind_drum_*), or where one has none the key of the menus'
  // control it stands on: a guitar's frets on A, B, Y, X and LB's (an Xbox 360 guitar's green, red,
  // yellow, blue and orange), the open note on RB's, Star Power on Back's, the whammy bar on the
  // right stick's, the strum on the D-pad's up and down; a drum kit's pads on B, Y, X, RB and A's,
  // its kick on LB's. On Guitar Hero III's layout the D-pad's keys do nothing (the D-pad is Star
  // Power there: every strum would be one). Start stays the menus'.
  const auto key = [&](size_t song, std::initializer_list<size_t> menus) {
    if (!binds_[song].empty() || settings_.keybind_song_only.Get()) {
      return IsPressed(song);
    }
    return std::ranges::any_of(menus, [&](size_t index) { return IsPressed(index); });
  };
  detail::SongInputs in;
  in.start = IsPressed(kBindStart);
  if (mode == rex::hid::SongMode::kDrums) {
    in.red = key(kBindDrumRed, {kBindB});
    in.yellow = key(kBindDrumYellow, {kBindY});
    in.blue = key(kBindDrumBlue, {kBindX});
    in.orange = key(kBindDrumOrange, {kBindRightShoulder});
    in.green = key(kBindDrumGreen, {kBindA});
    in.kick = key(kBindDrumKick, {kBindLeftShoulder});
    in.star = key(kBindDrumStar, {kBindBack});
  } else {
    in.green = key(kBindSongGreen, {kBindA});
    in.red = key(kBindSongRed, {kBindB});
    in.yellow = key(kBindSongYellow, {kBindY});
    in.blue = key(kBindSongBlue, {kBindX});
    in.orange = key(kBindSongOrange, {kBindLeftShoulder});
    in.open = key(kBindSongOpen, {kBindRightShoulder});
    in.star = key(kBindSongStar, {kBindBack});
    in.tilt = key(kBindSongTilt, {});
    if (mode == rex::hid::SongMode::kStrum) {
      in.strum_up = key(kBindSongStrumUp, {kBindDPadUp});
      in.strum_down = key(kBindSongStrumDown, {kBindDPadDown});
    }
    // The whammy bar: a key, all or nothing, swings while held (WhammyFromButton).
    if (key(kBindSongWhammy, {kBindRStickLeft, kBindRStickRight, kBindRStickUp, kBindRStickDown})) {
      in.whammy = detail::WhammyFromButton();
    }
  }
  return detail::SongPadState(mode, in);
}

Result<rex::hid::PadState> KeyboardMousePad::GetDeviceState(rex::hid::PadDeviceID id) {
  if (!IsEnabled() || id != kKeyboardMouseDevice) {
    return std::unexpected(NotConnected());
  }
  if (IsPassthrough()) {
    return Err<rex::hid::PadState>(ErrorCategory::kNotFound,
                                   "passthrough keeps the user free for a pad");
  }

  const bool focused = focused_.load(std::memory_order_relaxed);
  pointer_lock_.store(settings_.mnk_mouse.Get() && focused, std::memory_order_relaxed);
  if (!focused) {
    return rex::hid::PadState{};
  }

  std::lock_guard guard(mutex_);

  rex::hid::PadState state;
  u16 buttons = 0;
  for (const auto& [index, bit] : kButtonBinds) {
    if (IsPressed(index)) {
      buttons |= bit;
    }
  }

  i32 lx = 0;
  i32 ly = 0;
  i32 rx = 0;
  i32 ry = 0;
  if (IsPressed(kBindLStickLeft)) {
    lx -= INT16_MAX;
  }
  if (IsPressed(kBindLStickRight)) {
    lx += INT16_MAX;
  }
  if (IsPressed(kBindLStickUp)) {
    ly += INT16_MAX;
  }
  if (IsPressed(kBindLStickDown)) {
    ly -= INT16_MAX;
  }
  if (IsPressed(kBindRStickLeft)) {
    rx -= INT16_MAX;
  }
  if (IsPressed(kBindRStickRight)) {
    rx += INT16_MAX;
  }
  if (IsPressed(kBindRStickUp)) {
    ry += INT16_MAX;
  }
  if (IsPressed(kBindRStickDown)) {
    ry -= INT16_MAX;
  }

  if (settings_.mnk_mouse.Get()) {
    const f64 sensitivity = settings_.mnk_sensitivity.Get();
    rx += static_cast<i32>(static_cast<f64>(mouse_dx_) * sensitivity * kMouseBaseScale);
    ry += static_cast<i32>(static_cast<f64>(-mouse_dy_) * sensitivity * kMouseBaseScale);
  }
  mouse_dx_ = 0.0f;
  mouse_dy_ = 0.0f;

  auto clamp16 = [](i32 value) {
    return static_cast<i16>(
        std::clamp(value, static_cast<i32>(INT16_MIN), static_cast<i32>(INT16_MAX)));
  };
  state.buttons = buttons;
  state.left_trigger = IsPressed(kBindLeftTrigger) ? 0xFF : 0;
  state.right_trigger = IsPressed(kBindRightTrigger) ? 0xFF : 0;
  state.thumb_lx = clamp16(lx);
  state.thumb_ly = clamp16(ly);
  state.thumb_rx = clamp16(rx);
  state.thumb_ry = clamp16(ry);
  return state;
}

u16 KeyboardMousePad::TakeDevicePresses(rex::hid::PadDeviceID id) {
  if (!IsEnabled() || IsPassthrough() || id != kKeyboardMouseDevice) {
    return 0;
  }
  std::lock_guard lock(mutex_);
  return std::exchange(pressed_, u16{0});
}

Result<void> KeyboardMousePad::SetDeviceVibration(rex::hid::PadDeviceID id,
                                                  const rex::hid::PadVibration&) {
  if (!IsEnabled() || id != kKeyboardMouseDevice) {
    return std::unexpected(NotConnected());
  }
  return {};
}

Result<rex::hid::PadKeystroke> KeyboardMousePad::TakeKeystroke() {
  if (!IsEnabled() || !IsPassthrough()) {
    return std::unexpected(NotConnected());
  }
  std::lock_guard lock(mutex_);
  if (queue_.empty()) {
    return Err<rex::hid::PadKeystroke>(ErrorCategory::kNotFound, "no keystroke is queued");
  }
  rex::hid::PadKeystroke keystroke = queue_.front();
  queue_.pop_front();
  return keystroke;
}

void KeyboardMousePad::OnEvent(InputEvent& event) {
  RefreshBinds();
  switch (event.type) {
    case InputEvent::Type::kKeyDown:
      OnKey(event, true);
      break;
    case InputEvent::Type::kKeyUp:
      OnKey(event, false);
      break;
    case InputEvent::Type::kKeyChar:
      OnChar(event);
      break;
    case InputEvent::Type::kButtonDown:
      OnButton(event, true);
      break;
    case InputEvent::Type::kButtonUp:
      OnButton(event, false);
      break;
    case InputEvent::Type::kMotion:
      OnMotion(event);
      break;
    case InputEvent::Type::kFocusLost:
      OnFocusLost();
      break;
    default:
      break;
  }
}

void KeyboardMousePad::PushKeystroke(const rex::hid::PadKeystroke& keystroke) {
  if (queue_.size() >= kMaxQueuedKeystrokes) {
    queue_.pop_front();
  }
  queue_.push_back(keystroke);
}

void KeyboardMousePad::SetKeyState(u16 key, bool down) {
  if (key < 256) {
    key_down_[key] = down;
  }
}

void KeyboardMousePad::LatchPresses(u16 key) {
  const KeyModifiers live = HeldModifiers(key_down_, bare_modifiers_);
  for (const auto& [index, bit] : kButtonBinds) {
    if (std::ranges::any_of(binds_[index], [&](const KeyChord& chord) {
          return static_cast<u16>(chord.key) == key && chord.modifiers == live;
        })) {
      pressed_ = static_cast<u16>(pressed_ | bit);
    }
  }
}

void KeyboardMousePad::OnKey(const InputEvent& event, bool down) {
  if (!IsEnabled() || (down && !focused_.load(std::memory_order_relaxed))) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (IsPassthrough()) {
    rex::hid::PadKeystroke keystroke;
    keystroke.virtual_key = static_cast<u16>(event.key);
    keystroke.hid_code = VirtualKeyToHIDUsage(event.key);
    u16 flags = down ? kKeystrokeKeyDown : kKeystrokeKeyUp;
    if (down && event.repeat) {
      flags |= kKeystrokeRepeat;
    }
    if (HasFlags(event.modifiers, KeyModifiers::kShift)) {
      flags |= kKeystrokeShift;
    }
    if (HasFlags(event.modifiers, KeyModifiers::kCtrl)) {
      flags |= kKeystrokeCtrl;
    }
    if (HasFlags(event.modifiers, KeyModifiers::kAlt)) {
      flags |= kKeystrokeAlt;
    }
    keystroke.flags = flags;
    PushKeystroke(keystroke);
    return;
  }
  // A Shift key bound alone: the system's shortcuts it would set off are held off while it plays.
  HoldShortcutsLocked((bare_modifiers_ & kSidesShift) != 0);
  SetKeyEventState(event, down);
  if (down && !event.repeat) {
    LatchPresses(static_cast<u16>(event.key));
    if (event.side_key != VirtualKey::kNone) {
      LatchPresses(static_cast<u16>(event.side_key));
    }
  }
}

bool KeyboardMousePad::PlaysKey(VirtualKey key) {
  if (!settings_.mnk_mode.Get() || IsPassthrough()) {
    return false;
  }
  RefreshBinds();
  // A modifier by either side's key: "Alt" plays as LAlt or RAlt.
  const u8 sides = SideBits(key);
  std::lock_guard lock(mutex_);
  return std::ranges::any_of(binds_, [&](const std::vector<KeyChord>& chords) {
    return std::ranges::any_of(chords, [&](const KeyChord& chord) {
      return chord.key == key || (sides != 0 && (SideBits(chord.key) & sides) != 0);
    });
  });
}

void KeyboardMousePad::SetKeyEventState(const InputEvent& event, bool down) {
  // Shift, Ctrl and Alt: the side's key, and kShift, kControl or kMenu while either side is down.
  // A window that cannot tell the side: the left one's.
  const auto left = std::ranges::find_if(
      kSideKeys, [&](const SideKey& side) { return side.either == event.key; });
  if (left == std::end(kSideKeys)) {
    SetKeyState(static_cast<u16>(event.key), down);
    return;
  }
  const SideKey& right = left[1];
  const VirtualKey side = event.side_key != VirtualKey::kNone ? event.side_key : left->key;
  SetKeyState(static_cast<u16>(side), down);
  SetKeyState(static_cast<u16>(event.key),
              key_down_[std::to_underlying(left->key)] || key_down_[std::to_underlying(right.key)]);
}

void KeyboardMousePad::OnChar(const InputEvent& event) {
  if (!IsEnabled() || !IsPassthrough()) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (queue_.empty()) {
    return;
  }
  rex::hid::PadKeystroke& last = queue_.back();
  if (!(last.flags & kKeystrokeKeyDown) || last.unicode != 0) {
    return;
  }
  last.unicode = static_cast<u16>(event.character);
  last.flags = static_cast<u16>(last.flags | kKeystrokeValidUnicode);
}

void KeyboardMousePad::OnButton(const InputEvent& event, bool down) {
  if (!IsEnabled() || (down && !focused_.load(std::memory_order_relaxed))) {
    return;
  }
  std::lock_guard lock(mutex_);
  VirtualKey key = VirtualKey::kNone;
  switch (event.button) {
    case MouseButton::kLeft:
      key = VirtualKey::kLButton;
      break;
    case MouseButton::kRight:
      key = VirtualKey::kRButton;
      break;
    case MouseButton::kMiddle:
      key = VirtualKey::kMButton;
      break;
    case MouseButton::kX1:
      key = VirtualKey::kXButton1;
      break;
    case MouseButton::kX2:
      key = VirtualKey::kXButton2;
      break;
    case MouseButton::kNone:
      return;
  }
  SetKeyState(std::to_underlying(key), down);
  if (down && !IsPassthrough()) {
    LatchPresses(std::to_underlying(key));
  }
}

void KeyboardMousePad::OnMotion(const InputEvent& event) {
  if (!IsEnabled() || !focused_.load(std::memory_order_relaxed)) {
    return;
  }
  std::lock_guard lock(mutex_);
  mouse_dx_ += event.dx;
  mouse_dy_ += event.dy;
}

void KeyboardMousePad::OnFocusLost() {
  pointer_lock_.store(false, std::memory_order_relaxed);
  std::lock_guard lock(mutex_);
  HoldShortcutsLocked(false);
  std::memset(key_down_, 0, sizeof(key_down_));
  pressed_ = 0;
  mouse_dx_ = 0.0f;
  mouse_dy_ = 0.0f;
}

}  // namespace rex::hid::detail
