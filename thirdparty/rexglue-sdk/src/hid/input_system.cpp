#include "hid/input_system.h"

#include <optional>
#include <array>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <string_view>
#include <iterator>
#include <cmath>
#include <utility>

#include <rex/chrono.h>
#include <rex/input_keys.h>
#include <rex/logging/log_category.h>
#include <rex/hid/input_driver.h>
#include <rex/hid/pad.h>
#include <rex/utility.h>

#include "hid/binding_set.h"
#include "hid/input_internal.h"
#include "hid/key_capture.h"

namespace rex::hid {

using detail::Device;
using detail::DeviceKey;

namespace {

Error NotFound(const char* what) {
  return Error(ErrorCategory::kNotFound, what);
}

u32 ButtonBit(MouseButton button) {
  return 1u << static_cast<u32>(button);
}

struct Listener {
  MoveOnlyFunction<void(u32, bool)> fn;
  std::recursive_mutex call;
  bool alive = true;
};

struct ListenerList {
  std::mutex mutex;
  std::vector<std::shared_ptr<Listener>> list;
};

struct ConnectionEvent {
  u32 user;
  bool connected;
};

std::string_view Trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return text;
}

bool EqualsIgnoringCase(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) {
    return std::tolower(static_cast<unsigned char>(x)) ==
           std::tolower(static_cast<unsigned char>(y));
  });
}

/**
 * What hid.gamepad_device_subtypes gives a pad: a subtype (-1 when it does not name it) and, after
 * a colon, capability flags added to the driver's ("pad=8:1": a drum kit with flag 0x0001, which
 * Guitar Hero: World Tour's engine takes as a Rock Band kit, four lanes). A serial number tells two
 * pads of one model apart, which share a GUID; a pad without one (XInput's) goes by its GUID.
 */
struct DeviceKind {
  i32 subtype = -1;
  u16 flags = 0;
};

DeviceKind DeviceKindFor(std::string_view text, const rex::hid::PadIdentity& identity,
                         bool keyboard) {
  DeviceKind by_guid;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    const std::string_view entry = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
    const size_t equals = entry.find('=');
    if (equals == std::string_view::npos) {
      continue;
    }
    const std::string_view key = Trim(entry.substr(0, equals));
    std::string_view value = Trim(entry.substr(equals + 1));
    DeviceKind kind;
    if (const size_t colon = value.find(':'); colon != std::string_view::npos) {
      std::string_view flags = Trim(value.substr(colon + 1));
      value = Trim(value.substr(0, colon));
      int base = 10;
      if (flags.size() > 2 && flags[0] == '0' && (flags[1] == 'x' || flags[1] == 'X')) {
        flags.remove_prefix(2);
        base = 16;
      }
      u32 parsed = 0;
      if (std::from_chars(flags.data(), flags.data() + flags.size(), parsed, base).ec !=
              std::errc() ||
          parsed > 0xFFFF) {
        continue;
      }
      kind.flags = static_cast<u16>(parsed);
    }
    if (std::from_chars(value.data(), value.data() + value.size(), kind.subtype).ec !=
            std::errc() ||
        kind.subtype < 0 || kind.subtype > 0x13) {
      continue;
    }
    if (keyboard) {
      if (EqualsIgnoringCase(key, "keyboard")) {
        return kind;
      }
      continue;
    }
    if (!identity.serial.empty() && EqualsIgnoringCase(key, identity.serial)) {
      return kind;
    }
    if (!identity.guid.empty() && EqualsIgnoringCase(key, identity.guid)) {
      by_guid = kind;
    }
  }
  return by_guid;
}

/**
 * The layout hid.gamepad_device_guitar_layout gives a pad ("gh3", "guitar"), or empty when it
 * does not name it: its serial number's entry, else its GUID's.
 */
std::string_view DeviceGuitarLayout(std::string_view text, const rex::hid::PadIdentity& identity) {
  std::string_view by_guid;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    const std::string_view entry = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
    const size_t equals = entry.rfind('=');
    if (equals == std::string_view::npos) {
      continue;
    }
    const std::string_view key = Trim(entry.substr(0, equals));
    const std::string_view value = Trim(entry.substr(equals + 1));
    if (!identity.serial.empty() && EqualsIgnoringCase(key, identity.serial)) {
      return value;
    }
    if (!identity.guid.empty() && EqualsIgnoringCase(key, identity.guid)) {
      by_guid = value;
    }
  }
  return by_guid;
}

}  // namespace

struct InputSystem::State {
  explicit State(InputSystem& system)
      : owner(system),
        listeners(std::make_shared<ListenerList>()),
        bindings(detail::kKeyBindDescs, "hid"),
        keyboard_mouse(
            std::make_unique<detail::KeyboardMousePad>(system.GetSettings(), bindings, focused)) {}

  InputSystem& owner;
  std::mutex mutex;
  std::shared_ptr<ListenerList> listeners;

  hid::BindingSet bindings;
  std::unique_ptr<detail::KeyboardMousePad> keyboard_mouse;
  detail::IdlePad idle;
  std::vector<rex::hid::IInputDriver*> sources;
  u32 keyboard_mouse_source = 0;
  u32 idle_source = 0;
  bool started = false;

  std::vector<u64> revisions;
  bool stale = true;
  std::vector<detail::Device> devices;
  std::array<std::vector<detail::DeviceKey>, detail::kMaxUsers> users;
  detail::ActiveDeviceTracker active;
  std::array<detail::KeystrokeSynth, detail::kMaxUsers> synth;
  std::array<bool, detail::kMaxUsers> connected{};
  std::array<u16, detail::kMaxUsers> consumed{};
  std::array<u16, detail::kMaxUsers> presses{};
  std::array<u32, detail::kMaxUsers> packet{};
  std::array<rex::hid::PadState, detail::kMaxUsers> last_state{};
  std::array<u64, detail::kMaxUsers> last_signature{};
  std::atomic<i32> ui_blocks{0};
  /**
   * Users whose next read without a block ends a block (ReleaseUIBlock): the presses since are
   * dropped and the buttons held hidden from the title until released.
   */
  std::atomic<u32> release_pending{0};
  /** Its own lock: the UI thread sets the filter, and must never wait for the input lock. */
  std::mutex filter_mutex;
  /**
   * Each user's last state GetStateForUI gave (the UI thread's only): given again while a title
   * thread holds the input lock, which the UI thread must never wait for.
   */
  std::array<std::optional<rex::hid::PadState>, detail::kMaxUsers> ui_last;
  IInputSystem::HostInputFilter host_filter;
  u64 host_filter_serial = 0;
  /** The title's gate of the taps (SetTapGate), read at each read. */
  std::atomic<bool (*)()> tap_gate{nullptr};
  /** SetPrimaryPressWindow: open, and each user's buttons at its last read while it is. */
  bool primary_window = false;
  std::array<u16, detail::kMaxUsers> window_buttons{};
  /** The connection changes of a swap (MakePrimaryLocked), fired by the reader after the read. */
  std::vector<ConnectionEvent> swap_events;
  /**
   * Per user: the kind GetCapabilities last told the title (its device and subtype), the device
   * the user's reads came from since, and whether that one is of another kind.
   */
  struct ToldKind {
    bool told = false;
    detail::DeviceKey told_device;
    u8 subtype = 0;
    detail::DeviceKey device;
    bool changed = false;
  };
  std::array<ToldKind, detail::kMaxUsers> told_kinds{};
  /** The user's device changed since the title was told its kind: is it of another kind? */
  void CheckToldKindLocked(u32 user);

  std::atomic<bool> focused{true};
  std::atomic<bool> captured{true};
  std::array<std::atomic<u64>, 4> keys{};
  std::atomic<u32> buttons{0};
  std::atomic<f32> x{0.0f};
  std::atomic<f32> y{0.0f};
  std::atomic<u32> width{0};
  std::atomic<u32> height{0};
  std::atomic<bool> has_position{false};
  std::atomic<bool> moved{false};
  std::atomic<f32> motion_dx{0.0f};
  std::atomic<f32> motion_dy{0.0f};
  std::atomic<i32> wheel_accum{0};
  std::atomic<f32> wheel_remainder{0.0f};
  std::atomic<i32> wheel_taken{0};
  std::atomic<PointerMode> requested_mode{PointerMode::kFree};
  std::mutex pointer_mutex;
  MoveOnlyFunction<void()> pointer_listener;
  u64 pointer_serial = 0;

  void NotifyPointerListener() {
    std::lock_guard lock(pointer_mutex);
    if (pointer_listener) {
      pointer_listener();
    }
  }

  bool IsActive() const {
    return focused.load(std::memory_order_relaxed) && captured.load(std::memory_order_relaxed);
  }

  void RefreshDevicesLocked(std::vector<ConnectionEvent>& events);
  const detail::Device* FindDeviceLocked(const detail::DeviceKey& key) const;
  bool ChooseDeviceLocked(u32 user, detail::DeviceKey& out) const;
  Result<rex::hid::PadState> ReadRawLocked(u32 user, bool* blocked_out = nullptr);
  /** A device's buttons with its taps (hid.mnk_tap_target for the keyboard's pad). */
  u16 ApplyTapsLocked(detail::Device& device, u16 pad_buttons);
  /**
   * The subtype the title is told for a device whose driver reports a subtype (GetCapabilities),
   * and the capability flags added to the driver's.
   */
  u8 ReportedSubtype(const detail::Device& device, u8 subtype, u16* flags = nullptr) const;
  /**
   * A gamepad the title is told is a guitar plays as one: its frets strum (hid.gamepad_tap_target)
   * and its right stick's X is the whammy bar (hid.gamepad_whammy_rest).
   *
   * @return True when the device's right stick's X is a whammy bar (a real guitar's too), for the
   *         merge of the user's bars.
   */
  bool PlayAsGuitarLocked(detail::Device& device, rex::hid::PadState& state);
  /** The device plays on Guitar Hero III's layout (PlaysGh3Layout). */
  bool Gh3LayoutDevice(const detail::Device& device) const;
  /**
   * How the device plays in a song on its own buttons for songs (SongMode::kNone: on the menus'):
   * Guitar Hero III's layout, and with hid.song_binds_every_instrument a guitar strummed or a drum
   * kit.
   */
  rex::hid::SongMode SongModeOf(const detail::Device& device) const;
  /** The title's gate, asked now: open without one. */
  bool TapGateOpen() const;
  Result<InputSystem::PadReading> ReadUserLocked(u32 user);
  /** SetPrimaryPressWindow's swap: the user's controller becomes user 0's and user 0's its user. */
  bool MakePrimaryLocked(u32 user);
  void UpdateConnectionsLocked(std::vector<ConnectionEvent>& events);
  void Fire(const std::vector<ConnectionEvent>& events) const;
};

const detail::Device* InputSystem::State::FindDeviceLocked(const detail::DeviceKey& key) const {
  for (const detail::Device& device : devices) {
    if (device.key == key) {
      return &device;
    }
  }
  return nullptr;
}

void InputSystem::State::RefreshDevicesLocked(std::vector<ConnectionEvent>& events) {
  bool current = !stale && revisions.size() == sources.size();
  for (size_t i = 0; current && i < sources.size(); ++i) {
    current = revisions[i] == sources[i]->GetDeviceRevision();
  }
  if (current) {
    return;
  }
  revisions.resize(sources.size());
  for (size_t i = 0; i < sources.size(); ++i) {
    revisions[i] = sources[i]->GetDeviceRevision();
  }
  stale = false;

  std::vector<detail::Device> seen;
  std::vector<rex::hid::PadDevice> enumerated;
  for (u32 source = 0; source < sources.size(); ++source) {
    const bool is_keyboard_mouse = source == keyboard_mouse_source;
    const bool is_idle = source == idle_source;
    const bool synthetic = is_keyboard_mouse || is_idle;
    enumerated.clear();
    sources[source]->EnumerateDevices(enumerated);
    for (rex::hid::PadDevice& pad : enumerated) {
      if (!synthetic && std::ranges::any_of(seen, [&](const detail::Device& kept) {
            return !kept.synthetic && detail::IsSamePad(kept.pad.identity, pad.identity);
          })) {
        continue;
      }
      detail::Device device;
      device.key = {source, pad.id};
      device.synthetic = synthetic;
      device.counts =
          is_idle ? false : (is_keyboard_mouse ? !keyboard_mouse->IsPassthrough() : true);
      device.pad = std::move(pad);
      seen.push_back(std::move(device));
    }
  }

  detail::AssignOrdinals(devices, seen);
  for (detail::Device& device : seen) {
    if (const detail::Device* old = FindDeviceLocked(device.key)) {
      device.seen_buttons = old->seen_buttons;
      device.tap = old->tap;
      device.subtype = old->subtype;
    } else if (auto caps = sources[device.key.source]->GetDeviceCapabilities(device.key.id)) {
      device.subtype = caps->subtype;
    }
  }
  for (const detail::Device& old : devices) {
    if (std::ranges::none_of(seen,
                             [&](const detail::Device& device) { return device.key == old.key; })) {
      active.Forget(old.key);
    }
  }
  devices = std::move(seen);
  users = detail::AssignUsers(devices, owner.GetSettings().shared_pads.Get());
  UpdateConnectionsLocked(events);
}

void InputSystem::State::UpdateConnectionsLocked(std::vector<ConnectionEvent>& events) {
  for (u32 user = 0; user < detail::kMaxUsers; ++user) {
    bool now = false;
    for (const detail::DeviceKey& key : users[user]) {
      const detail::Device* device = FindDeviceLocked(key);
      now = now || (device != nullptr && device->counts);
    }
    if (now == connected[user]) {
      continue;
    }
    connected[user] = now;
    if (now) {
      REXHID_INFO("New controller connected to user {}.", user);
    } else {
      REXHID_INFO("Controller disconnected from user {}.", user);
      consumed[user] = 0;
      presses[user] = 0;
    }
    events.push_back({user, now});
  }
}

bool InputSystem::State::ChooseDeviceLocked(u32 user, detail::DeviceKey& out) const {
  if (user >= detail::kMaxUsers || users[user].empty()) {
    return false;
  }
  detail::DeviceKey chosen;
  if (active.GetActive(user, chosen) &&
      std::ranges::find(users[user], chosen) != users[user].end()) {
    out = chosen;
    return true;
  }
  out = users[user].front();
  return true;
}

Result<rex::hid::PadState> InputSystem::State::ReadRawLocked(u32 user, bool* blocked_out) {
  if (user >= detail::kMaxUsers || users[user].empty()) {
    return std::unexpected(NotFound("no pad is assigned to the user"));
  }
  const u32 user_bit = u32{1} << user;
  const bool blocked = ui_blocks.load() > 0;
  if (blocked_out) {
    *blocked_out = blocked;
  }
  const bool releasing = !blocked && (release_pending.load() & user_bit) != 0;
  rex::hid::PadState merged;
  bool any = false;
  // The user's whammy bars (PlayAsGuitarLocked): the one pressed furthest. The merge takes the
  // right stick's larger magnitude, which for a bar at rest at -32768 is the bar at rest.
  bool whammy = false;
  i32 whammy_rx = INT16_MIN;
  // A song played on Guitar Hero III's layout (the title's gate, as the taps', and the device in
  // the player's hands on it, as PlaysGh3Layout chooses): such devices on their buttons for songs,
  // and only they. Another device of the user (the keyboard's pad shares user 0) would put its
  // whammy bar at rest, -32768, on the right stick's X, which the title's controller code reads as
  // a stick pushed all the way. Its state is still read, so that using it makes it the one in the
  // player's hands.
  detail::DeviceKey chosen_key;
  const detail::Device* chosen =
      ChooseDeviceLocked(user, chosen_key) ? FindDeviceLocked(chosen_key) : nullptr;
  const bool song_layout =
      chosen && SongModeOf(*chosen) != rex::hid::SongMode::kNone && TapGateOpen();
  for (const detail::DeviceKey& key : users[user]) {
    const detail::Device* known = FindDeviceLocked(key);
    const rex::hid::SongMode mode = known ? SongModeOf(*known) : rex::hid::SongMode::kNone;
    const bool song = song_layout && mode != rex::hid::SongMode::kNone;
    auto state = song ? sources[key.source]->GetDeviceSongState(key.id, mode)
                      : sources[key.source]->GetDeviceState(key.id);
    if (!state) {
      continue;
    }
    const bool neutral = key.source == keyboard_mouse_source
                             ? !IsActive()
                             : !focused.load(std::memory_order_relaxed) &&
                                   !owner.GetSettings().background_input.Get();
    if (neutral) {
      *state = rex::hid::PadState{};
    }
    detail::Device* device = nullptr;
    for (detail::Device& candidate : devices) {
      if (candidate.key == key) {
        device = &candidate;
        break;
      }
    }
    // A device with buttons for songs plays as it is: no tap, no whammy bar made of its stick (its
    // song's state has its own).
    const bool gh3 = device && SongModeOf(*device) != rex::hid::SongMode::kNone;
    if (device && !gh3) {
      state->buttons = ApplyTapsLocked(*device, state->buttons);
    }
    // The controller in the player's hands, judged on the stick's own value: a stick read as a bar
    // at rest is not moved.
    active.Observe(user, key, *state);
    if (song_layout && !song) {
      continue;
    }
    if (device && !gh3 && PlayAsGuitarLocked(*device, *state)) {
      whammy = true;
      whammy_rx = std::max<i32>(whammy_rx, state->thumb_rx);
    }
    u16 pressed = sources[key.source]->TakeDevicePresses(key.id);
    if (device) {
      pressed |= static_cast<u16>(state->buttons & ~device->seen_buttons);
      device->seen_buttons = state->buttons;
    }
    if (!blocked && !releasing && !neutral) {
      presses[user] |= pressed;
    }
    if (!any) {
      merged = *state;
      any = true;
    } else {
      detail::MergeInto(merged, *state);
    }
  }
  if (!any) {
    return std::unexpected(NotFound("no device answers for the user"));
  }
  if (whammy) {
    merged.thumb_rx = static_cast<i16>(whammy_rx);
  }
  if (!owner.GetSettings().guide_button.Get()) {
    merged.buttons = static_cast<u16>(merged.buttons & ~rex::hid::kPadGuide);
  }
  detail::ApplyDeadzones(merged, owner.GetSettings().left_stick_deadzone.Get(),
                         owner.GetSettings().right_stick_deadzone.Get());
  if (releasing) {
    release_pending.fetch_and(~user_bit);
    consumed[user] |= merged.buttons;
  }
  return merged;
}

bool InputSystem::State::TapGateOpen() const {
  bool (*gate)() = tap_gate.load(std::memory_order_acquire);
  return !gate || gate();
}

bool InputSystem::State::Gh3LayoutDevice(const detail::Device& device) const {
  return SongModeOf(device) == rex::hid::SongMode::kGh3;
}

rex::hid::SongMode InputSystem::State::SongModeOf(const detail::Device& device) const {
  using rex::hid::SongMode;
  const InputSettings& settings = owner.GetSettings();
  const bool every = settings.song_binds_every_instrument.Get();
  // A guitar's style: gh3 (Guitar Hero III's layout), strum (strummed on its buttons for songs,
  // with hid.song_binds_every_instrument), else none (an Xbox 360 guitar on the menus' buttons).
  const auto guitar_mode = [&](std::string_view layout, bool gh3_allowed) {
    if (EqualsIgnoringCase(layout, "gh3") && gh3_allowed) return SongMode::kGh3;
    if (every && EqualsIgnoringCase(layout, "strum")) return SongMode::kStrum;
    return SongMode::kNone;
  };
  if (device.synthetic) {
    if (device.key.source != keyboard_mouse_source || device.subtype != detail::kSubtypeGamepad) {
      return SongMode::kNone;
    }
    const u8 reported = ReportedSubtype(device, device.subtype);
    if (detail::IsGuitarSubtype(reported) || reported == detail::kSubtypeGamepad) {
      return guitar_mode(settings.keyboard_guitar_layout.Get(), true);
    }
    return every && reported == detail::kSubtypeDrumKit ? SongMode::kDrums : SongMode::kNone;
  }
  if (device.subtype != detail::kSubtypeGamepad) {
    return SongMode::kNone;  // a real guitar or drum kit: its own controls
  }
  const u8 reported = ReportedSubtype(device, device.subtype);
  if (detail::IsGuitarSubtype(reported)) {
    // Its own style, else every gamepad's. A guitar SDL takes for a controller (its whammy bar found
    // resting; without song_binds_every_instrument, calibrated too) is not on Guitar Hero III's.
    const std::string own_text = settings.gamepad_device_guitar_layout.Get();
    const std::string_view own = DeviceGuitarLayout(own_text, device.pad.identity);
    const std::string every_text = settings.gamepad_guitar_layout.Get();
    const std::string_view layout = own.empty() ? std::string_view(every_text) : own;
    return guitar_mode(layout, every ? !device.pad.whammy_rests : !device.pad.whammy_bar);
  }
  return every && reported == detail::kSubtypeDrumKit ? SongMode::kDrums : SongMode::kNone;
}

u16 InputSystem::State::ApplyTapsLocked(detail::Device& device, u16 pad_buttons) {
  const InputSettings& settings = owner.GetSettings();
  u16 target = 0;
  u16 tap_sources = 0;
  if (device.key.source == keyboard_mouse_source) {
    target = detail::TapControlBits(settings.mnk_tap_target.Get());
    tap_sources = detail::TapControlBits(settings.mnk_tap_sources.Get());
  } else if (!device.synthetic && device.subtype == detail::kSubtypeGamepad &&
             detail::IsGuitarSubtype(ReportedSubtype(device, device.subtype))) {
    // A gamepad the title is told is a guitar: its frets strum as they are pressed.
    target = detail::TapControlBits(settings.gamepad_tap_target.Get());
    tap_sources = detail::TapControlBits(settings.gamepad_tap_sources.Get());
  }
  if (target == 0) {
    device.tap.Reset(0);
    return pad_buttons;
  }
  // The title's gate closed: no press is a tap, and the sources held are not new when it opens.
  if (bool (*gate)() = tap_gate.load(std::memory_order_acquire); gate && !gate()) {
    device.tap.Reset(static_cast<u16>(pad_buttons & tap_sources));
    return pad_buttons;
  }
  return device.tap.Apply(pad_buttons, target, tap_sources, settings.mnk_tap_window_ms.Get(),
                          settings.mnk_tap_hold_ms.Get());
}

u8 InputSystem::State::ReportedSubtype(const detail::Device& device, u8 subtype, u16* flags) const {
  // A music game asks for the kind of controller and gives a plain gamepad another part (Guitar
  // Hero's and Rock Band's band games make it the singer, who needs a microphone). Reported as a
  // guitar or a drum kit, the pad plays that part with the XInput controls those instruments use
  // (frets on A, B, Y, X and LB, strumming on the D-pad, the whammy bar on the right stick); a pad
  // named in hid.gamepad_device_subtypes plays its own (the singer stays a gamepad while the others
  // play guitars), with the capability flags it adds.
  const InputSettings& settings = owner.GetSettings();
  const DeviceKind kind = DeviceKindFor(settings.gamepad_device_subtypes.Get(), device.pad.identity,
                                        device.key.source == keyboard_mouse_source);
  if (flags) {
    *flags = static_cast<u16>(*flags | kind.flags);
  }
  if (subtype == detail::kSubtypeGamepad) {
    if (kind.subtype >= 0) {
      return kind.subtype > detail::kSubtypeGamepad ? static_cast<u8>(kind.subtype) : subtype;
    }
    const i32 gamepad = settings.gamepad_subtype.Get();
    return gamepad != 0 ? static_cast<u8>(gamepad) : subtype;
  }
  // SDL gives every guitar one joystick type, so the SDL driver reports them all as a guitar (6),
  // Rock Band's subtype; Guitar Hero's guitars are the alternate guitar (7) on the console, and
  // Guitar Hero III's engine takes only that one as a guitar.
  const i32 guitar = settings.guitar_subtype.Get();
  if (guitar != 0 && subtype == detail::kSubtypeGuitar) {
    return static_cast<u8>(guitar);
  }
  return subtype;
}

bool InputSystem::State::PlayAsGuitarLocked(detail::Device& device, rex::hid::PadState& state) {
  const bool whammy_rest = owner.GetSettings().gamepad_whammy_rest.Get();
  if (device.subtype != detail::kSubtypeGamepad) {
    // A real guitar's bar is a bar already.
    return whammy_rest && detail::IsGuitarSubtype(device.subtype);
  }
  if (!detail::IsGuitarSubtype(ReportedSubtype(device, device.subtype))) {
    return false;
  }
  // The whammy bar: a guitar's rests at -32768 and the title reads the axis from there (Guitar
  // Hero: Metallica takes its scripts' resting position, -0.76 of the axis, as the bar at rest), so
  // a centred stick, 0, was the bar held about half way on every sustain. The stick's distance from
  // the centre, on either side, is the bar's travel, past a tenth of it, where a stick may drift.
  // A bar already (calibrated, or a guitar that reports itself as a gamepad, found resting at
  // -32768: folded, its rest would be the bar all the way) is left as it is.
  if (whammy_rest && !device.pad.whammy_bar) {
    constexpr i32 kDeadZone = 3277;
    const i32 stick = state.thumb_rx;
    const i32 travel = std::max(0, std::min(32767, stick < 0 ? -stick : stick) - kDeadZone);
    state.thumb_rx =
        static_cast<i16>(-32768 + static_cast<i64>(travel) * 65535 / (32767 - kDeadZone));
  }
  return whammy_rest;
}

void InputSystem::State::CheckToldKindLocked(u32 user) {
  ToldKind& kind = told_kinds[user];
  detail::DeviceKey chosen;
  if (!kind.told || !ChooseDeviceLocked(user, chosen) || chosen == kind.device) {
    return;
  }
  kind.device = chosen;
  const detail::Device* device = FindDeviceLocked(chosen);
  if (!device) {
    kind.changed = false;
    return;
  }
  const u8 subtype = ReportedSubtype(*device, device->subtype);
  kind.changed = subtype != kind.subtype;
  if (kind.changed) {
    REXHID_INFO(
        "User {} is played on another kind of controller now: subtype {} ({}), the title was "
        "told {}.",
        user, subtype, device->pad.name.empty() ? "?" : device->pad.name, kind.subtype);
  }
}

Result<InputSystem::PadReading> InputSystem::State::ReadUserLocked(u32 user) {
  bool blocked = false;
  auto raw = ReadRawLocked(user, &blocked);
  if (!raw) {
    return std::unexpected(raw.error());
  }
  CheckToldKindLocked(user);
  rex::hid::PadState state = *raw;
  IInputSystem::HostFilterResult verdict;
  {
    std::lock_guard filter_lock(filter_mutex);
    if (host_filter) {
      verdict = host_filter(user, *raw, blocked);
    }
  }
  if (blocked) {
    state = {};
  } else if (verdict.take) {
    consumed[user] |= raw->buttons;
    state = {};
  } else {
    // The buttons the filter hides join those hidden until released; then the press it hands back.
    consumed[user] |= static_cast<u16>(raw->buttons & verdict.hide);
    if (consumed[user] != 0) {
      consumed[user] &= state.buttons;
      state.buttons = static_cast<u16>(state.buttons & ~consumed[user]);
    }
    state.buttons = static_cast<u16>(state.buttons | verdict.add);
  }
  // SetPrimaryPressWindow: a new press on another user's controller makes it user 0's. This read
  // sees that user's new controller (user 0's old one) at rest; user 0's next read sees the press.
  if (primary_window) {
    const u16 pressed = static_cast<u16>(state.buttons & ~window_buttons[user]);
    window_buttons[user] = state.buttons;
    if (user != 0 && pressed != 0 && MakePrimaryLocked(user)) {
      window_buttons[0] = 0;
      window_buttons[user] = 0xFFFF;
      state = {};
    }
  }
  u64 signature = 0xCBF29CE484222325ull;
  for (const detail::DeviceKey& key : users[user]) {
    signature =
        (signature ^ ((static_cast<u64>(key.source) << 32) ^ key.id.value)) * 0x100000001B3ull;
  }
  const rex::hid::PadState& before = last_state[user];
  const bool same = before.buttons == state.buttons && before.left_trigger == state.left_trigger &&
                    before.right_trigger == state.right_trigger &&
                    before.thumb_lx == state.thumb_lx && before.thumb_ly == state.thumb_ly &&
                    before.thumb_rx == state.thumb_rx && before.thumb_ry == state.thumb_ry;
  if (!same || last_signature[user] != signature) {
    ++packet[user];
    last_state[user] = state;
    last_signature[user] = signature;
  }
  return InputSystem::PadReading{packet[user], state};
}

bool InputSystem::State::MakePrimaryLocked(u32 user) {
  if (user == 0 || user >= detail::kMaxUsers || owner.GetSettings().shared_pads.Get()) {
    return false;
  }
  // The user's physical controller (the keyboard's pad is always user 0's) and user 0's.
  detail::Device* moving = nullptr;
  detail::Device* primary = nullptr;
  for (detail::Device& device : devices) {
    if (device.synthetic) {
      continue;
    }
    if (device.ordinal == user) {
      moving = &device;
    } else if (device.ordinal == 0) {
      primary = &device;
    }
  }
  if (!moving) {
    return false;
  }
  moving->ordinal = 0;
  if (primary) {
    primary->ordinal = user;
  }
  users = detail::AssignUsers(devices, false);
  consumed[0] = 0;
  consumed[user] = 0;
  presses[0] = 0;
  presses[user] = 0;
  UpdateConnectionsLocked(swap_events);
  // The title asks for the controllers' kinds again (a guitar and a pad swapped).
  swap_events.push_back({0, connected[0]});
  swap_events.push_back({user, connected[user]});
  REXHID_INFO(
      "The controller of user {} pressed first: it is now user 0's, the profile's (user 0's "
      "controller moves to user {}).",
      user, user);
  return true;
}

void InputSystem::State::Fire(const std::vector<ConnectionEvent>& events) const {
  if (events.empty()) {
    return;
  }
  std::vector<std::shared_ptr<Listener>> snapshot;
  {
    std::lock_guard lock(listeners->mutex);
    snapshot = listeners->list;
  }
  for (const ConnectionEvent& event : events) {
    for (const std::shared_ptr<Listener>& listener : snapshot) {
      std::lock_guard call(listener->call);
      if (listener->alive) {
        listener->fn(event.user, event.connected);
      }
    }
  }
}

rex::hid::InputSettings::InputSettings() : SettingOwner("hid") {}

InputSystem::InputSystem() : state_(std::make_unique<State>(*this)) {}

InputSystem::~InputSystem() = default;

hid::IBindingSet& InputSystem::GetKeyBindings() {
  return state_->bindings;
}

std::unique_ptr<hid::IBindingSet> InputSystem::CreateBindingSet(
    std::span<const hid::BindingConfig> configs, std::string_view scope) {
  return std::make_unique<hid::BindingSet>(configs, scope);
}

std::unique_ptr<hid::IKeyCapture> InputSystem::CreateKeyCapture(hid::KeyCaptureConfig config) {
  return std::make_unique<hid::KeyCapture>(*this, config);
}

Result<KeyChord> InputSystem::ParseKeyChord(std::string_view text) const {
  return rex::ParseKeyChord(text);
}

std::string InputSystem::FormatKeyChord(KeyChord chord) const {
  return rex::KeyChordToString(chord);
}

VirtualKey InputSystem::ParseVirtualKey(std::string_view name) const {
  return ::rex::ParseVirtualKey(name);
}

std::string InputSystem::VirtualKeyToString(VirtualKey key) const {
  return ::rex::VirtualKeyToString(key);
}

Result<InputSource> InputSystem::ParseInputSource(std::string_view text) const {
  return ::rex::ParseInputSource(text);
}

std::string InputSystem::InputSourceToString(const InputSource& source) const {
  return ::rex::InputSourceToString(source);
}

Result<void> InputSystem::RegisterBindings(ISettingsRegistry& settings) {
  State& state = *state_;
  Result<void> registered = state.bindings.Register(settings);
  if (registered) {
    state.keyboard_mouse->RefreshBinds();
  }
  return registered;
}

void InputSystem::UnregisterBindings() {
  state_->bindings.Unregister();
}

Result<void> InputSystem::Start(std::span<rex::hid::IInputDriver* const> selected) {
  State& state = *state_;
  state.keyboard_mouse->RefreshBinds();
  std::lock_guard lock(state.mutex);
  state.sources.assign(selected.begin(), selected.end());
  state.keyboard_mouse_source = static_cast<u32>(state.sources.size());
  state.sources.push_back(state.keyboard_mouse.get());
  state.idle_source = static_cast<u32>(state.sources.size());
  state.sources.push_back(&state.idle);
  state.stale = true;
  state.started = true;
  return {};
}

void InputSystem::Stop() {
  State& state = *state_;
  std::lock_guard lock(state.mutex);
  state.sources.clear();
  state.devices.clear();
  state.users = {};
  state.revisions.clear();
  state.connected = {};
  state.started = false;
}

Result<InputSystem::PadReading> InputSystem::GetState(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<PadReading> result = std::unexpected(NotFound("input is not started"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started) {
      state.RefreshDevicesLocked(events);
      result = state.ReadUserLocked(user);
      std::ranges::move(state.swap_events, std::back_inserter(events));
      state.swap_events.clear();
    }
  }
  state.Fire(events);
  return result;
}

Result<u16> InputSystem::TakePadPresses(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<u16> result = std::unexpected(NotFound("input is not started"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started) {
      state.RefreshDevicesLocked(events);
      auto raw = state.ReadRawLocked(user);
      if (raw) {
        u16 taken = std::exchange(state.presses[user], u16{0});
        if (state.ui_blocks.load() > 0) {
          taken = 0;
        }
        if (!settings_.guide_button.Get()) {
          taken = static_cast<u16>(taken & ~rex::hid::kPadGuide);
        }
        result = taken;
      } else {
        result = std::unexpected(raw.error());
      }
    }
  }
  state.Fire(events);
  return result;
}

Result<rex::hid::PadState> InputSystem::GetStateForUI(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<rex::hid::PadState> result = std::unexpected(NotFound("the user has no controller"));
  {
    // The UI thread (the on-screen keyboard's dialog) must never wait for the input lock: a title
    // thread may hold it in GetState while it waits for the UI thread to pump SDL's events
    // (SDL3InputDriver's Pump, RunOnUIThread), and each would wait for the other for good (a song
    // list's search froze the game with the keyboard open). Taken, the last state is given again.
    std::unique_lock lock(state.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      if (user < detail::kMaxUsers && state.ui_last[user]) {
        return *state.ui_last[user];
      }
      return std::unexpected(NotFound("the input is busy"));
    }
    if (state.started && user < detail::kMaxUsers) {
      state.RefreshDevicesLocked(events);
      rex::hid::PadState merged;
      bool any = false;
      for (const detail::DeviceKey& key : state.users[user]) {
        // Not the keyboard and mouse source's pad (the dialog types its keys) nor the idle pad.
        const detail::Device* device = state.FindDeviceLocked(key);
        if (!device || device->synthetic) {
          continue;
        }
        auto read = state.sources[key.source]->GetDeviceState(key.id);
        if (!read) {
          continue;
        }
        if (any) {
          detail::MergeInto(merged, *read);
        } else {
          merged = *read;
          any = true;
        }
      }
      if (any) {
        result = merged;
        state.ui_last[user] = merged;
      } else {
        state.ui_last[user].reset();
      }
    }
  }
  state.Fire(events);
  return result;
}

Result<rex::hid::PadCapabilities> InputSystem::GetCapabilities(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<rex::hid::PadCapabilities> result =
      std::unexpected(NotFound("no pad is assigned to the user"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started) {
      state.RefreshDevicesLocked(events);
      detail::DeviceKey chosen;
      if (state.ChooseDeviceLocked(user, chosen)) {
        result = state.sources[chosen.source]->GetDeviceCapabilities(chosen.id);
        if (result && !settings_.guide_button.Get()) {
          result->supported.buttons =
              static_cast<u16>(result->supported.buttons & ~rex::hid::kPadGuide);
        }
        // A music game asks for the kind of controller and gives a plain gamepad another part
        // (Guitar Hero's and Rock Band's band games make it the singer, who needs a microphone).
        // Reported as a guitar or a drum kit, the pad plays that part with the XInput controls
        // those instruments use (frets on A, B, Y, X and LB, strumming on the D-pad, the whammy bar
        // on the right stick); a pad named in hid.gamepad_device_subtypes plays its own (the singer
        // stays a gamepad while the others play guitars), with the capability flags it adds.
        // The kind the title is told (ReportedSubtype), noted for TakeDeviceKindChange.
        if (result) {
          const detail::Device* device = state.FindDeviceLocked(chosen);
          if (device) {
            result->subtype = state.ReportedSubtype(*device, result->subtype, &result->flags);
          }
          State::ToldKind& kind = state.told_kinds[user];
          if (!kind.told || !(kind.told_device == chosen) || kind.subtype != result->subtype) {
            REXHID_INFO("User {}'s kind of controller, as the title is told: subtype {} ({}).",
                        user, result->subtype,
                        device && !device->pad.name.empty() ? device->pad.name : "?");
          }
          kind = {.told = true,
                  .told_device = chosen,
                  .subtype = result->subtype,
                  .device = chosen,
                  .changed = false};
        }
      }
    }
  }
  state.Fire(events);
  return result;
}

Result<void> InputSystem::SetVibration(u32 user, const rex::hid::PadVibration& motors) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<void> result = std::unexpected(NotFound("no pad is assigned to the user"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started) {
      state.RefreshDevicesLocked(events);
      rex::hid::PadVibration applied = motors;
      if (!settings_.vibration.Get()) {
        applied = {};
      }
      bool any_pad = false;
      bool any_synthetic = false;
      bool pad_rumbled = false;
      Error pad_error = NotFound("no pad is assigned to the user");
      if (user < detail::kMaxUsers) {
        for (const detail::DeviceKey& key : state.users[user]) {
          const detail::Device* device = state.FindDeviceLocked(key);
          if (device == nullptr) {
            continue;
          }
          auto set = state.sources[key.source]->SetDeviceVibration(key.id, applied);
          if (device->synthetic) {
            any_synthetic = true;
            continue;
          }
          any_pad = true;
          if (set) {
            pad_rumbled = true;
          } else {
            pad_error = set.error();
          }
        }
      }
      if (any_pad) {
        result = pad_rumbled ? Result<void>{} : Result<void>(std::unexpected(pad_error));
      } else if (any_synthetic) {
        result = {};
      }
    }
  }
  state.Fire(events);
  return result;
}

Result<rex::hid::PadKeystroke> InputSystem::GetKeystroke(u32 user, KeystrokeSource sources) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<rex::hid::PadKeystroke> result = std::unexpected(NotFound("no keystroke is waiting"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started) {
      state.RefreshDevicesLocked(events);
      const u32 first = user == kAnyUser ? 0 : user;
      const u32 last = user == kAnyUser ? detail::kMaxUsers : user + 1;
      for (u32 candidate = first; candidate < last && candidate < detail::kMaxUsers && !result;
           ++candidate) {
        const bool has_keyboard =
            std::ranges::any_of(state.users[candidate], [&](const detail::DeviceKey& key) {
              return key.source == state.keyboard_mouse_source;
            });
        if (has_keyboard && HasFlags(sources, KeystrokeSource::kKeyboard)) {
          result = state.keyboard_mouse->TakeKeystroke();
        }
        if (!result && HasFlags(sources, KeystrokeSource::kPad)) {
          auto reading = state.ReadUserLocked(candidate);
          if (reading) {
            result = state.synth[candidate].Next(reading->state, Clock::GetGuestUptimeMillis());
          }
        }
        if (result) {
          result->user = static_cast<u8>(candidate);
        }
      }
    }
  }
  state.Fire(events);
  return result;
}

Result<rex::hid::PadInfo> InputSystem::GetPadInfo(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  Result<rex::hid::PadInfo> result = std::unexpected(NotFound("no pad is assigned to the user"));
  {
    std::lock_guard lock(state.mutex);
    if (state.started && user < detail::kMaxUsers) {
      state.RefreshDevicesLocked(events);
      detail::DeviceKey chosen;
      const bool has_chosen = state.ChooseDeviceLocked(user, chosen);
      const detail::Device* first_pad = nullptr;
      for (const detail::DeviceKey& key : state.users[user]) {
        const detail::Device* device = state.FindDeviceLocked(key);
        if (device == nullptr || device->synthetic) {
          continue;
        }
        if (has_chosen && key == chosen) {
          first_pad = device;
          break;
        }
        if (first_pad == nullptr) {
          first_pad = device;
        }
      }
      if (first_pad != nullptr) {
        result = first_pad->pad.info;
      }
    }
  }
  state.Fire(events);
  return result;
}

ScopeGuard InputSystem::OnConnectionChange(MoveOnlyFunction<void(u32 user, bool connected)> fn) {
  auto entry = std::make_shared<Listener>();
  entry->fn = std::move(fn);
  std::shared_ptr<ListenerList> listeners = state_->listeners;
  {
    std::lock_guard lock(listeners->mutex);
    listeners->list.push_back(entry);
  }
  return ScopeGuard([listeners, entry] {
    {
      std::lock_guard lock(listeners->mutex);
      std::erase(listeners->list, entry);
    }
    std::lock_guard call(entry->call);
    entry->alive = false;
  });
}

void InputSystem::AcquireUIBlock() {
  state_->ui_blocks.fetch_add(1);
  state_->NotifyPointerListener();
}

ScopeGuard InputSystem::SetHostInputFilter(HostInputFilter filter) {
  State* state = state_.get();
  u64 serial = 0;
  {
    std::lock_guard lock(state->filter_mutex);
    state->host_filter = std::move(filter);
    serial = ++state->host_filter_serial;
  }
  return ScopeGuard([state, serial] {
    std::lock_guard lock(state->filter_mutex);
    if (state->host_filter_serial == serial) {
      state->host_filter = {};
    }
  });
}

bool InputSystem::PlaysKey(VirtualKey key) const {
  const State& state = *state_;
  return state.keyboard_mouse && state.keyboard_mouse->PlaysKey(key);
}

void InputSystem::SetTapGate(bool (*gate)()) {
  state_->tap_gate.store(gate, std::memory_order_release);
}

void InputSystem::SetPrimaryPressWindow(bool open) {
  State& state = *state_;
  std::lock_guard lock(state.mutex);
  if (state.primary_window == open) {
    return;
  }
  state.primary_window = open;
  // Opening: whatever is held now is not a new press until it is released.
  state.window_buttons.fill(0xFFFF);
}

bool InputSystem::PlaysGh3Layout(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  bool plays = false;
  {
    std::lock_guard lock(state.mutex);
    if (state.started && user < detail::kMaxUsers) {
      state.RefreshDevicesLocked(events);
      // The device that speaks for the user now: the keyboard's pad, which shares user 0 with the
      // first controller, plays as a guitar while it is the one in the player's hands.
      detail::DeviceKey chosen;
      if (state.ChooseDeviceLocked(user, chosen)) {
        const detail::Device* device = state.FindDeviceLocked(chosen);
        plays = device && state.Gh3LayoutDevice(*device);
      }
    }
  }
  state.Fire(events);
  return plays;
}

bool InputSystem::TakeDeviceKindChange(u32 user) {
  State& state = *state_;
  std::lock_guard lock(state.mutex);
  if (user >= detail::kMaxUsers || !state.told_kinds[user].changed) {
    return false;
  }
  state.told_kinds[user].changed = false;
  return true;
}

bool InputSystem::UserHasDevice(u32 user) {
  State& state = *state_;
  std::vector<ConnectionEvent> events;
  bool has = false;
  {
    std::lock_guard lock(state.mutex);
    if (state.started && user < detail::kMaxUsers) {
      state.RefreshDevicesLocked(events);
      has = state.connected[user];
    }
  }
  state.Fire(events);
  return has;
}

void InputSystem::ReleaseUIBlock() {
  State& state = *state_;
  // The UI thread releases the block of its dialogs (UISystem's SyncOverlayBlock) while a title
  // thread may hold the input lock in GetState, waiting for the UI thread to pump the SDL events:
  // reading the pads here, under that lock, would wait forever. Each user's next read does what
  // this read did (ReadRawLocked). Marked before the block ends, so a read that sees no block sees
  // the mark.
  state.release_pending.fetch_or((u32{1} << detail::kMaxUsers) - 1);
  state.ui_blocks.fetch_sub(1);
  state.NotifyPointerListener();
}

void InputSystem::OnInputEvent(InputEvent& event) {
  using Type = InputEvent::Type;
  State& state = *state_;
  InputEvent forwarded = event;
  switch (event.type) {
    case Type::kKeyDown:
    case Type::kKeyUp: {
      const auto index = static_cast<u16>(event.key);
      if (index < 256) {
        const u64 bit = u64{1} << (index & 63);
        if (event.type == Type::kKeyDown) {
          state.keys[index >> 6].fetch_or(bit, std::memory_order_relaxed);
        } else {
          state.keys[index >> 6].fetch_and(~bit, std::memory_order_relaxed);
        }
      }
      break;
    }
    case Type::kButtonDown:
      state.buttons.fetch_or(ButtonBit(event.button), std::memory_order_relaxed);
      break;
    case Type::kButtonUp:
      state.buttons.fetch_and(~ButtonBit(event.button), std::memory_order_relaxed);
      break;
    case Type::kMotion: {
      const bool locked =
          state.focused.load(std::memory_order_relaxed) &&
          state.captured.load(std::memory_order_relaxed) &&
          (state.keyboard_mouse->IsPointerLockWanted() ||
           state.requested_mode.load(std::memory_order_relaxed) == PointerMode::kLocked);
      if (locked) {
        state.motion_dx.fetch_add(event.dx, std::memory_order_relaxed);
        state.motion_dy.fetch_add(event.dy, std::memory_order_relaxed);
      } else if (!state.focused.load(std::memory_order_relaxed)) {
        forwarded.dx = 0.0f;
        forwarded.dy = 0.0f;
      } else {
        const f32 previous_x = state.x.exchange(event.x, std::memory_order_relaxed);
        const f32 previous_y = state.y.exchange(event.y, std::memory_order_relaxed);
        const bool had_position = state.has_position.exchange(true, std::memory_order_relaxed);
        forwarded.dx = had_position ? event.x - previous_x : 0.0f;
        forwarded.dy = had_position ? event.y - previous_y : 0.0f;
        if (!had_position || forwarded.dx != 0.0f || forwarded.dy != 0.0f) {
          state.moved.store(true, std::memory_order_relaxed);
        }
      }
      break;
    }
    case Type::kWheel: {
      if (!state.focused.load(std::memory_order_relaxed)) {
        break;
      }
      f32 remainder = state.wheel_remainder.load(std::memory_order_relaxed);
      f32 whole = 0.0f;
      f32 next = 0.0f;
      do {
        const f32 total = remainder + event.scroll_y;
        whole = std::trunc(total);
        next = total - whole;
      } while (
          !state.wheel_remainder.compare_exchange_weak(remainder, next, std::memory_order_relaxed));
      state.wheel_accum.fetch_add(static_cast<i32>(whole), std::memory_order_relaxed);
      break;
    }
    case Type::kFocusGained:
      state.focused.store(true, std::memory_order_relaxed);
      break;
    case Type::kFocusLost:
      state.focused.store(false, std::memory_order_relaxed);
      for (auto& word : state.keys) {
        word.store(0, std::memory_order_relaxed);
      }
      state.buttons.store(0, std::memory_order_relaxed);
      state.motion_dx.store(0.0f, std::memory_order_relaxed);
      state.motion_dy.store(0.0f, std::memory_order_relaxed);
      state.wheel_accum.store(0, std::memory_order_relaxed);
      state.wheel_remainder.store(0.0f, std::memory_order_relaxed);
      state.wheel_taken.store(0, std::memory_order_relaxed);
      state.moved.store(false, std::memory_order_relaxed);
      state.has_position.store(false, std::memory_order_relaxed);
      break;
    case Type::kResize:
      state.width.store(event.width, std::memory_order_relaxed);
      state.height.store(event.height, std::memory_order_relaxed);
      break;
    case Type::kKeyChar:
      break;
  }
  state.keyboard_mouse->OnEvent(forwarded);
}

void InputSystem::SetInputCaptured(bool captured) {
  state_->captured.store(captured, std::memory_order_relaxed);
}

bool InputSystem::IsKeyDown(VirtualKey key) const {
  const auto index = static_cast<u16>(key);
  if (index >= 256) {
    return false;
  }
  return (state_->keys[index >> 6].load(std::memory_order_relaxed) >> (index & 63)) & 1;
}

bool InputSystem::IsAnyKeyDown() const {
  return std::ranges::any_of(
      state_->keys, [](const auto& word) { return word.load(std::memory_order_relaxed) != 0; });
}

KeyModifiers InputSystem::GetModifiers() const {
  KeyModifiers mods = KeyModifiers::kNone;
  if (IsKeyDown(VirtualKey::kShift)) {
    mods |= KeyModifiers::kShift;
  }
  if (IsKeyDown(VirtualKey::kControl)) {
    mods |= KeyModifiers::kCtrl;
  }
  if (IsKeyDown(VirtualKey::kMenu)) {
    mods |= KeyModifiers::kAlt;
  }
  return mods;
}

PointerState InputSystem::GetPointer() const {
  const State& state = *state_;
  return {.x = state.x.load(std::memory_order_relaxed),
          .y = state.y.load(std::memory_order_relaxed),
          .window_width = state.width.load(std::memory_order_relaxed),
          .window_height = state.height.load(std::memory_order_relaxed),
          .has_position = state.has_position.load(std::memory_order_relaxed)};
}

bool InputSystem::IsButtonDown(MouseButton button) const {
  return (state_->buttons.load(std::memory_order_relaxed) & ButtonBit(button)) != 0;
}

bool InputSystem::IsAnyButtonDown() const {
  return state_->buttons.load(std::memory_order_relaxed) != 0;
}

bool InputSystem::TakePointerMoved() {
  return state_->moved.exchange(false, std::memory_order_relaxed);
}

PointerDelta InputSystem::TakeMotion() {
  return {.dx = state_->motion_dx.exchange(0.0f, std::memory_order_relaxed),
          .dy = state_->motion_dy.exchange(0.0f, std::memory_order_relaxed)};
}

PointerDelta InputSystem::PeekMotion() const {
  return {.dx = state_->motion_dx.load(std::memory_order_relaxed),
          .dy = state_->motion_dy.load(std::memory_order_relaxed)};
}

i32 InputSystem::TakeWheel() {
  const i32 detents = state_->wheel_accum.exchange(0, std::memory_order_relaxed);
  state_->wheel_taken.store(detents, std::memory_order_relaxed);
  return detents;
}

i32 InputSystem::GetWheel() const {
  return state_->wheel_taken.load(std::memory_order_relaxed);
}

void InputSystem::SetPointerMode(PointerMode mode) {
  state_->requested_mode.store(mode, std::memory_order_relaxed);
  state_->NotifyPointerListener();
}

PointerMode InputSystem::GetPointerModeToApply() const {
  const State& state = *state_;
  if (state.ui_blocks.load() > 0 || !state.IsActive()) {
    return PointerMode::kFree;
  }
  if (state.keyboard_mouse->IsPointerLockWanted()) {
    return PointerMode::kLocked;
  }
  return state.requested_mode.load(std::memory_order_relaxed);
}

ScopeGuard InputSystem::SetPointerModeListener(MoveOnlyFunction<void()> listener) {
  State* state = state_.get();
  u64 serial = 0;
  {
    std::lock_guard lock(state->pointer_mutex);
    state->pointer_listener = std::move(listener);
    serial = ++state->pointer_serial;
  }
  return ScopeGuard([state, serial] {
    std::lock_guard lock(state->pointer_mutex);
    if (state->pointer_serial == serial) {
      state->pointer_listener = {};
    }
  });
}

}  // namespace rex::hid
