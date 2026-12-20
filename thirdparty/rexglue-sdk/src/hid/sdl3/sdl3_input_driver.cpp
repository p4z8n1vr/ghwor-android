/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include "hid/sdl3/sdl3_input_driver.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <chrono>
#include <charconv>
#include <optional>
#include <array>
#include <atomic>
#include <cctype>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include <rex/driver.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/logging/log_category.h>
#include <rex/hid/input_driver.h>
#include <rex/hid/pad.h>
#include <rex/platform.h>
#include <rex/platform/file.h>
#include <rex/settings_registry.h>
#include <rex/string/text.h>

#include "hid/input_internal.h"
#include "hid/sdl3/gameinput_instruments.h"

namespace rex::hid::sdl3 {

namespace {

constexpr u32 kRumbleDurationMs = 0xFFFF;
constexpr size_t kMaxEventsBeforeFlush = 64;

constexpr u8 kSubtypeGamepad = 0x01;
constexpr u8 kSubtypeWheel = 0x02;
constexpr u8 kSubtypeArcadeStick = 0x03;
constexpr u8 kSubtypeFlightStick = 0x04;
constexpr u8 kSubtypeDancePad = 0x05;
constexpr u8 kSubtypeGuitar = 0x06;
constexpr u8 kSubtypeDrumKit = 0x08;
constexpr u8 kSubtypeArcadePad = 0x13;
constexpr u16 kCapsWireless = 0x0002;
constexpr u16 kCapsNoNavigation = 0x0010;
constexpr u16 kSupportedButtons = 0xF3FF | kPadGuide;

// --- hid.sdl.gamepad_remap ---

/**
 * The controls gamepad_remap can move: A B X Y LB RB LT RT LS RS Start Back Guide, and the D-pad's
 * four directions (GHWoRRecomp issue #19: a Wii guitar through a raphnet adapter strums on buttons a
 * mapping file may not put on the D-pad, and the strum is the D-pad in the menus).
 */
constexpr size_t kRemapControls = 17;

/** For each control, the physical inputs that press it. */
using RemapSources = std::array<u64, kRemapControls>;

/** Physical inputs are SDL_GamepadButton bits, and these two for the triggers. */
constexpr u32 kInputLeftTrigger = 32;
constexpr u32 kInputRightTrigger = 33;
static_assert(SDL_GAMEPAD_BUTTON_COUNT <= kInputLeftTrigger);

/** A trigger on a button presses it past this, as for the keystrokes. */
constexpr u8 kTriggerPressThreshold = 0x1F;

constexpr u64 Bit(u32 input) {
  return u64{1} << input;
}

/** The controls, in RemapSources order. */
enum RemapControl : u8 {
  kA, kB, kX, kY, kLB, kRB, kLT, kRT, kLS, kRS, kStart, kBack, kGuide, kDUp, kDDown, kDLeft, kDRight
};
constexpr std::array<std::string_view, kRemapControls> kControlNames = {
    "a",  "b",  "x",  "y",     "lb",   "rb",    "lt",   "rt",     "ls",
    "rs", "start", "back", "guide", "dpup", "dpdown", "dpleft", "dpright"};
/** The guest's button for each control; the triggers are analog. */
constexpr std::array<u16, kRemapControls> kControlButtons = {
    kPadA,     kPadB,         kPadX,          kPadY,       kPadLeftShoulder, kPadRightShoulder,
    0,         0,             kPadLeftThumb,  kPadRightThumb, kPadStart,     kPadBack,
    kPadGuide, kPadDPadUp,    kPadDPadDown,   kPadDPadLeft, kPadDPadRight};

struct InputName {
  std::string_view name;
  u32 input;
};
constexpr InputName kInputNames[] = {
    {"south", SDL_GAMEPAD_BUTTON_SOUTH},
    {"east", SDL_GAMEPAD_BUTTON_EAST},
    {"west", SDL_GAMEPAD_BUTTON_WEST},
    {"north", SDL_GAMEPAD_BUTTON_NORTH},
    {"back", SDL_GAMEPAD_BUTTON_BACK},
    {"guide", SDL_GAMEPAD_BUTTON_GUIDE},
    {"start", SDL_GAMEPAD_BUTTON_START},
    {"ls", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"rs", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"dpup", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"dpdown", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"dpleft", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"dpright", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"misc1", SDL_GAMEPAD_BUTTON_MISC1},
    // SDL's mapping strings number the paddles in this order (paddle1 is the Elite's P1).
    {"paddle1", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
    {"paddle2", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
    {"paddle3", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"paddle4", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
    {"touchpad", SDL_GAMEPAD_BUTTON_TOUCHPAD},
    {"misc2", SDL_GAMEPAD_BUTTON_MISC2},
    {"misc3", SDL_GAMEPAD_BUTTON_MISC3},
    {"misc4", SDL_GAMEPAD_BUTTON_MISC4},
    {"misc5", SDL_GAMEPAD_BUTTON_MISC5},
    {"misc6", SDL_GAMEPAD_BUTTON_MISC6},
    {"lt", kInputLeftTrigger},
    {"rt", kInputRightTrigger},
};

/**
 * The standard layout, the fixed table this driver had: the face buttons by position, the Elite's
 * paddles on the face buttons, Misc1 and the PlayStation touchpad on Guide.
 */
constexpr RemapSources kDefaultSources = {
    Bit(SDL_GAMEPAD_BUTTON_SOUTH) | Bit(SDL_GAMEPAD_BUTTON_LEFT_PADDLE2),
    Bit(SDL_GAMEPAD_BUTTON_EAST) | Bit(SDL_GAMEPAD_BUTTON_LEFT_PADDLE1),
    Bit(SDL_GAMEPAD_BUTTON_WEST) | Bit(SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2),
    Bit(SDL_GAMEPAD_BUTTON_NORTH) | Bit(SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1),
    Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
    Bit(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
    Bit(kInputLeftTrigger),
    Bit(kInputRightTrigger),
    Bit(SDL_GAMEPAD_BUTTON_LEFT_STICK),
    Bit(SDL_GAMEPAD_BUTTON_RIGHT_STICK),
    Bit(SDL_GAMEPAD_BUTTON_START),
    Bit(SDL_GAMEPAD_BUTTON_BACK),
    Bit(SDL_GAMEPAD_BUTTON_GUIDE) | Bit(SDL_GAMEPAD_BUTTON_MISC1) |
        Bit(SDL_GAMEPAD_BUTTON_TOUCHPAD),
    Bit(SDL_GAMEPAD_BUTTON_DPAD_UP),
    Bit(SDL_GAMEPAD_BUTTON_DPAD_DOWN),
    Bit(SDL_GAMEPAD_BUTTON_DPAD_LEFT),
    Bit(SDL_GAMEPAD_BUTTON_DPAD_RIGHT),
};

std::string_view Trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

/** Calls visit with each trimmed piece of text between separators. */
template <typename Visit>
void ForEachPiece(std::string_view text, char separator, Visit visit) {
  while (true) {
    const size_t end = text.find(separator);
    visit(Trim(text.substr(0, end)));
    if (end == std::string_view::npos) {
      return;
    }
    text.remove_prefix(end + 1);
  }
}

bool EqualsCI(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) {
    return std::tolower(static_cast<unsigned char>(x)) ==
           std::tolower(static_cast<unsigned char>(y));
  });
}

/** Moves the controls a section lists ("control=input|input,...") onto their inputs. */
void ApplySection(std::string_view entries, RemapSources& sources) {
  ForEachPiece(entries, ',', [&](std::string_view entry) {
    const size_t equals = entry.find('=');
    if (entry.empty() || equals == std::string_view::npos) {
      return;
    }
    const std::string_view control = Trim(entry.substr(0, equals));
    const auto found = std::ranges::find_if(
        kControlNames, [&](std::string_view name) { return EqualsCI(control, name); });
    if (found == kControlNames.end()) {
      REXHID_WARN("hid.sdl.gamepad_remap: unknown control '{}'", control);
      return;
    }
    u64 mask = 0;
    ForEachPiece(entry.substr(equals + 1), '|', [&](std::string_view input) {
      if (input.empty()) {
        return;  // "a=": the control is not on the controller at all.
      }
      const auto name = std::ranges::find_if(
          kInputNames, [&](const InputName& known) { return EqualsCI(input, known.name); });
      if (name == std::end(kInputNames)) {
        REXHID_WARN("hid.sdl.gamepad_remap: unknown input '{}'", input);
        return;
      }
      mask |= Bit(name->input);
    });
    sources[static_cast<size_t>(found - kControlNames.begin())] = mask;
  });
}

/**
 * The sources of each control for a controller: the standard layout, then the '*' sections of the
 * remap, then the sections for its type, then hid.sdl.gamepad_device_remap's section for this
 * controller (its serial number's, else its GUID's).
 *
 * @param changes Receives what differs from the standard layout, empty when nothing does.
 */
RemapSources RemapFor(SDL_GamepadType type, std::string_view text, std::string_view serial,
                      std::string_view guid, std::string_view device_text, std::string& changes) {
  RemapSources sources = kDefaultSources;
  const char* type_name = SDL_GetGamepadStringForType(type);
  for (const bool any_type : {true, false}) {
    ForEachPiece(text, ';', [&](std::string_view section) {
      const size_t colon = section.find(':');
      if (colon == std::string_view::npos) {
        return;
      }
      const std::string_view section_type = Trim(section.substr(0, colon));
      const bool match =
          any_type ? section_type == "*" : (type_name && EqualsCI(section_type, type_name));
      if (match) {
        ApplySection(section.substr(colon + 1), sources);
      }
    });
  }
  // A controller's name is cut at its section's last ':' (the entries have none; a serial number
  // may).
  std::optional<std::string_view> by_serial;
  std::optional<std::string_view> by_guid;
  ForEachPiece(device_text, ';', [&](std::string_view section) {
    const size_t colon = section.rfind(':');
    if (colon == std::string_view::npos) {
      return;
    }
    const std::string_view controller = Trim(section.substr(0, colon));
    if (!serial.empty() && EqualsCI(controller, serial)) {
      by_serial = section.substr(colon + 1);
    } else if (!guid.empty() && EqualsCI(controller, guid)) {
      by_guid = section.substr(colon + 1);
    }
  });
  if (by_serial || by_guid) {
    ApplySection(by_serial ? *by_serial : *by_guid, sources);
  }
  for (size_t control = 0; control < kRemapControls; ++control) {
    if (sources[control] == kDefaultSources[control]) {
      continue;
    }
    std::string inputs;
    for (const InputName& known : kInputNames) {
      if ((sources[control] & Bit(known.input)) != 0) {
        inputs += (inputs.empty() ? "" : "|") + std::string(known.name);
      }
    }
    changes += (changes.empty() ? "" : ",") + std::string(kControlNames[control]) + "=" + inputs;
  }
  return sources;
}

/**
 * hid.sdl.gamepad_song_binds: the actions of Guitar Hero III's layout in a song, the sticks pushed
 * as two more inputs, and the layout's own inputs for each (what the title's controller code reads:
 * the triggers, the bumpers, A, B, Back, the D-pad and either stick).
 */
constexpr u32 kInputLeftStick = 34;
constexpr u32 kInputRightStick = 35;
constexpr size_t kSongActions = 12;
enum SongAction : u8 {
  kGreen,
  kRed,
  kYellow,
  kBlue,
  kOrange,
  kOpen,
  kStar,
  kWhammy,
  kStrumUp,
  kStrumDown,
  kTilt,
  kKick,
};
constexpr std::array<std::string_view, kSongActions> kSongActionNames = {
    "green", "red", "yellow", "blue", "orange", "open", "star", "whammy",
    "strum_up", "strum_down", "tilt", "kick"};
using SongSources = std::array<u64, kSongActions>;
constexpr u64 kDpadInputs = Bit(SDL_GAMEPAD_BUTTON_DPAD_UP) | Bit(SDL_GAMEPAD_BUTTON_DPAD_DOWN) |
                            Bit(SDL_GAMEPAD_BUTTON_DPAD_LEFT) | Bit(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
constexpr SongSources kDefaultSongSources = {
    Bit(kInputLeftTrigger),
    Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
    Bit(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
    Bit(kInputRightTrigger),
    Bit(SDL_GAMEPAD_BUTTON_SOUTH),
    Bit(SDL_GAMEPAD_BUTTON_EAST),
    Bit(SDL_GAMEPAD_BUTTON_BACK) | kDpadInputs,
    Bit(kInputLeftStick) | Bit(kInputRightStick),
    0,
    0,
    0,
    0,
};
/** An Xbox 360 guitar's own inputs, strummed (hid.sdl.gamepad_strum_song_binds). */
constexpr SongSources kDefaultStrumSources = {
    Bit(SDL_GAMEPAD_BUTTON_SOUTH),         Bit(SDL_GAMEPAD_BUTTON_EAST),
    Bit(SDL_GAMEPAD_BUTTON_NORTH),         Bit(SDL_GAMEPAD_BUTTON_WEST),
    Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), 0,
    Bit(SDL_GAMEPAD_BUTTON_BACK),          Bit(kInputRightStick),
    Bit(SDL_GAMEPAD_BUTTON_DPAD_UP),       Bit(SDL_GAMEPAD_BUTTON_DPAD_DOWN),
    0,                                     0,
};
/** An Xbox 360 drum kit's own inputs (hid.sdl.gamepad_drum_song_binds). */
constexpr SongSources kDefaultDrumSources = {
    Bit(SDL_GAMEPAD_BUTTON_SOUTH), Bit(SDL_GAMEPAD_BUTTON_EAST),           Bit(SDL_GAMEPAD_BUTTON_NORTH),
    Bit(SDL_GAMEPAD_BUTTON_WEST),  Bit(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), 0,
    Bit(SDL_GAMEPAD_BUTTON_BACK),  0,                                      0,
    0,                             0,                                      Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
};
/** The index of Start in kControlNames, the pause menu's in a song. */
constexpr size_t kControlStart = 10;

/**
 * gamepad_song_binds' section for a controller (its serial number's, else its GUID's) over Guitar
 * Hero III's own inputs.
 */
SongSources SongSourcesFor(std::string_view text, std::string_view serial, std::string_view guid,
                           const SongSources& defaults = kDefaultSongSources) {
  SongSources sources = defaults;
  std::optional<std::string_view> by_serial;
  std::optional<std::string_view> by_guid;
  ForEachPiece(text, ';', [&](std::string_view section) {
    const size_t colon = section.rfind(':');
    if (colon == std::string_view::npos) {
      return;
    }
    const std::string_view controller = Trim(section.substr(0, colon));
    if (!serial.empty() && EqualsCI(controller, serial)) {
      by_serial = section.substr(colon + 1);
    } else if (!guid.empty() && EqualsCI(controller, guid)) {
      by_guid = section.substr(colon + 1);
    }
  });
  if (!by_serial && !by_guid) {
    return sources;
  }
  ForEachPiece(by_serial ? *by_serial : *by_guid, ',', [&](std::string_view entry) {
    const size_t equals = entry.find('=');
    if (entry.empty() || equals == std::string_view::npos) {
      return;
    }
    const std::string_view action = Trim(entry.substr(0, equals));
    const auto found = std::ranges::find_if(
        kSongActionNames, [&](std::string_view name) { return EqualsCI(action, name); });
    if (found == kSongActionNames.end()) {
      REXHID_WARN("hid.sdl.gamepad_song_binds: unknown action '{}'", action);
      return;
    }
    u64 mask = 0;
    ForEachPiece(entry.substr(equals + 1), '|', [&](std::string_view input) {
      if (input.empty()) {
        return;
      }
      if (EqualsCI(input, "dpad")) {
        mask |= kDpadInputs;
      } else if (EqualsCI(input, "lstick")) {
        mask |= Bit(kInputLeftStick);
      } else if (EqualsCI(input, "rstick")) {
        mask |= Bit(kInputRightStick);
      } else if (const auto name = std::ranges::find_if(
                     kInputNames,
                     [&](const InputName& known) { return EqualsCI(input, known.name); });
                 name != std::end(kInputNames)) {
        mask |= Bit(name->input);
      } else {
        REXHID_WARN("hid.sdl.gamepad_song_binds: unknown input '{}'", input);
      }
    });
    sources[static_cast<size_t>(found - kSongActionNames.begin())] = mask;
  });
  return sources;
}

/** A whammy bar a launcher calibrated (hid.sdl.gamepad_whammy_calibration). */
struct WhammyCalibration {
  i32 axis = -1; /**< SDL_GamepadAxis, -1 for none. */
  i32 rest = 0;  /**< The axis's value with the bar at rest. */
  i32 full = 0;  /**< And pressed all the way. */
};

/** gamepad_whammy_calibration's entry for a controller: its serial number's, else its GUID's. */
WhammyCalibration WhammyCalibrationFor(std::string_view text, std::string_view serial,
                                       std::string_view guid) {
  // SDL_GamepadAxis's order, then the accelerometer's axes (kAccelSource on), then an Xbox One
  // guitar's tilt byte (kGipTiltSource).
  constexpr std::array<std::string_view, 10> kAxes = {"lx", "ly", "rx", "ry", "lt",
                                                      "rt", "ax", "ay", "az", "gip"};
  std::optional<WhammyCalibration> by_serial;
  std::optional<WhammyCalibration> by_guid;
  ForEachPiece(text, ',', [&](std::string_view entry) {
    const size_t equals = entry.rfind('=');
    if (equals == std::string_view::npos) {
      return;
    }
    const std::string_view controller = Trim(entry.substr(0, equals));
    const std::string_view value = Trim(entry.substr(equals + 1));
    const size_t first = value.find(':');
    const size_t second = first == std::string_view::npos ? first : value.find(':', first + 1);
    if (second == std::string_view::npos) {
      return;
    }
    WhammyCalibration calibration;
    const std::string_view axis = Trim(value.substr(0, first));
    for (size_t i = 0; i < kAxes.size(); ++i) {
      if (EqualsCI(axis, kAxes[i])) {
        calibration.axis = static_cast<i32>(i);
      }
    }
    const std::string_view rest = Trim(value.substr(first + 1, second - first - 1));
    const std::string_view full = Trim(value.substr(second + 1));
    if (calibration.axis < 0 ||
        std::from_chars(rest.data(), rest.data() + rest.size(), calibration.rest).ec !=
            std::errc() ||
        std::from_chars(full.data(), full.data() + full.size(), calibration.full).ec !=
            std::errc() ||
        calibration.rest == calibration.full) {
      REXHID_WARN("hid.sdl.gamepad_whammy_calibration: '{}' is not axis:rest:full", value);
      return;
    }
    if (!serial.empty() && EqualsCI(controller, serial)) {
      by_serial = calibration;
    } else if (!guid.empty() && EqualsCI(controller, guid)) {
      by_guid = calibration;
    }
  });
  return by_serial ? *by_serial : by_guid ? *by_guid : WhammyCalibration{};
}

/** Past SDL_GamepadAxis, the accelerometer's axes, as calibration sources. */
constexpr i32 kAccelSource = SDL_GAMEPAD_AXIS_COUNT;
/** Past the accelerometer's, an Xbox One guitar's tilt byte (gameinput_instruments.h). */
constexpr i32 kGipTiltSource = kAccelSource + 3;

/**
 * An Xbox One guitar SDL reads through GameInput's raw reports as a Rock Band 4 guitar
 * (SDL_gameinputjoystick.cpp's GAMEINPUT_GetDeviceRawType): the PDP Riffmaster and Jaguar, the Mad
 * Catz Stratocaster, the CRKD / RedOctane Stage Tour guitar. SDL gives it an Xbox 360 guitar's
 * layout (the frets A B X Y LB, the strum on the D-pad, the whammy bar on the right stick's X from
 * -32768) but its tilt as the right shoulder, on past its report's byte 0xD0, its pickup selector
 * as the right stick's Y (Guitar Hero's tilt axis) and its lower frets as the left trigger too.
 */
bool IsGameInputRockBandGuitar(SDL_Gamepad* gamepad) {
  SDL_Joystick* joystick = SDL_GetGamepadJoystick(gamepad);
  if (SDL_GetJoystickType(joystick) != SDL_JOYSTICK_TYPE_GUITAR ||
      SDL_GetJoystickGUID(joystick).data[14] != 'g') {
    return false;  // 'g': SDL's GameInput driver
  }
  const u16 vendor = SDL_GetGamepadVendor(gamepad);
  const u16 product = SDL_GetGamepadProduct(gamepad);
  return (vendor == 0x0E6F &&
          (product == 0x0248 || product == 0x0170)) ||                   // PDP Riffmaster, Jaguar
         (vendor == 0x0738 && product == 0x4161) ||                      // Mad Catz Stratocaster
         ((vendor == 0x3651 || vendor == 0x3958) && product == 0x4161);  // Stage Tour guitar
}

/**
 * A Rock Band 4 guitar for PS4 or PS5 SDL reads through its PlayStation drivers (GHWoRRecomp issue
 * #23: the Mad Catz Stratocaster and PDP Jaguar dongles, the PDP Riffmaster, the CRKD guitars; SDL
 * 3.4's SDL_hidapi_ps4.c / _ps5.c, from the report's device type). SDL gives it an Xbox 360
 * guitar's layout (the frets A B Y X LB, the strum on the D-pad, the whammy bar on the right stick's
 * X from -32768) but its pickup selector as the right stick's Y (Guitar Hero's tilt axis), its tilt
 * as the accelerometer's X (the report's byte over 255 times g) and as the right shoulder past 0xF0.
 */
bool IsPlayStationRockBandGuitar(SDL_Gamepad* gamepad) {
  const SDL_GamepadType type = SDL_GetGamepadType(gamepad);
  return SDL_GetJoystickType(SDL_GetGamepadJoystick(gamepad)) == SDL_JOYSTICK_TYPE_GUITAR &&
         (type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5);
}

/**
 * A controller SDL reads through GameInput that is not an instrument. With GameInput's raw reports
 * on (for the Xbox One guitars above), SDL's GameInput driver also takes every plain controller
 * GameInput lists unless another of SDL's drivers has it already, and which comes first varies: the
 * same controller came twice, one in each of two slots, both played by every press. So such a
 * controller is open, but left out of the devices (EnumerateDevices) while another driver reads one
 * of the same USB IDs: GameInput is there for the instruments only it reads.
 */
bool IsGameInputGamepad(SDL_Gamepad* gamepad) {
  SDL_Joystick* joystick = SDL_GetGamepadJoystick(gamepad);
  const SDL_JoystickType type = SDL_GetJoystickType(joystick);
  return SDL_GetJoystickGUID(joystick).data[14] == 'g' && type != SDL_JOYSTICK_TYPE_GUITAR &&
         type != SDL_JOYSTICK_TYPE_DRUM_KIT;
}

/**
 * An Xbox One guitar's tilt by default: the report's byte from 0 (the guitar level) to SDL's own
 * tilted point, 0xD0, so that the right stick's Y is all the way (32767) from four fifths of that
 * (0xA6) on. A launcher's calibration (gip) still wins.
 */
constexpr WhammyCalibration kGipGuitarTilt{.axis = kGipTiltSource, .rest = 0x00, .full = 0xD0};

/**
 * A PlayStation Rock Band guitar's tilt by default: the accelerometer's X (in thousandths of m/s2),
 * from 0 (the guitar level) to the Xbox One guitar's tilted point, 0xD0 of 255 times g (7998), so
 * that the right stick's Y is all the way from four fifths of that on. A calibration still wins.
 */
constexpr WhammyCalibration kPsGuitarTilt{.axis = kAccelSource, .rest = 0, .full = 7998};

/**
 * Xbox One guitars and drum kits: SDL reads them through GameInput's raw reports (with GameInput's
 * API 3, thirdparty/gameinput), a guitar's tilt through this driver's own GameInput. Only while one
 * is connected as the controllers start: with the raw reports on, SDL's GameInput driver, which
 * comes before its XInput one, also takes Xbox 360 instruments and controllers, as gamepads (an
 * X-plorer guitar connected before the start came as a controller, its guitar subtype lost) or as
 * well as XInput (a wireless guitar in two slots, its USB IDs differing between the two). Called on
 * the UI thread before SDL's gamepads start.
 */
void StartGameInput(bool enabled) {
#if REX_PLATFORM_WIN32
  std::string status;
  if (!enabled) {
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT_RAW, "0");
    REXHID_INFO(
        "GameInput: off (hid.sdl.gamepad_gameinput): Xbox One guitars and drum kits go "
        "unread.");
    return;
  }
  if (!gameinput::Start(status)) {
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT_RAW, "0");
    REXHID_INFO(
        "GameInput 3 not available ({}): Xbox One guitars and drum kits (such as the PDP "
        "Riffmaster) need the Microsoft GameInput redistributable.",
        status);
    return;
  }
  std::string names;
  if (const int instruments = gameinput::CountRawInstruments(&names); instruments > 0) {
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT_RAW, "1");
    REXHID_INFO("GameInput 3: on: its raw reports for the Xbox One instruments connected ({}: {}).",
                instruments, names);
  } else {
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT_RAW, "0");
    REXHID_INFO(
        "GameInput 3: on, but no Xbox One guitar or drum kit is connected: its raw reports "
        "stay off, so that Xbox 360 instruments and controllers are XInput's (an Xbox One "
        "guitar connected later is read from the next start).");
  }
#else
  (void)enabled;
#endif
}

/**
 * A calibrated tilt as the right stick's Y: 0 at rest, 32767 from a fifth short of where it was
 * held. Guitar Hero: Metallica's star_tilt_threshold is -1.0 of the axis, so it takes the stick at
 * its very end (98 %): a scale that ends at the position held would rarely get there.
 */
i16 CalibratedTilt(const WhammyCalibration& calibration, i32 value) {
  const f64 t = static_cast<f64>(value - calibration.rest) /
                static_cast<f64>(calibration.full - calibration.rest) / 0.8;
  return static_cast<i16>(std::lround(std::clamp(t, 0.0, 1.0) * 32767.0));
}

/** A calibrated bar's position as the right stick's X: from -32768 at rest to 32767 all the way. */
i16 CalibratedWhammy(const WhammyCalibration& calibration, i32 value) {
  const f64 t = std::clamp(static_cast<f64>(value - calibration.rest) /
                               static_cast<f64>(calibration.full - calibration.rest),
                           0.0, 1.0);
  return static_cast<i16>(std::lround(-32768.0 + t * 65535.0));
}

/**
 * A gamepad's right stick's X has stayed within kStillReach of where it was for kStillTime: it
 * rests there, a whammy bar's rest when that is within kRestReach of -32768, a stick's when within
 * kRestReach of the middle.
 */
constexpr i32 kStillReach = 1024;
constexpr auto kStillTime = std::chrono::seconds(1);
constexpr i32 kRestReach = 3277;

enum class RightXRest : u8 { kUnknown, kStick, kBar };

/**
 * A PS3 Guitar Hero guitar: USB 12BA:0100, the ID that console's games look for, so a CRKD guitar
 * should report it on its P3 setting too. SDL's PS3 driver reads its report as a DualShock 3's,
 * whose Square and Triangle bits are this guitar's yellow and blue: as SDL's West and North they
 * reach a title as X and Y, which are blue and yellow on an Xbox 360 guitar. Its bar rests at the
 * middle of the axis (0x7F or 0x80, 0xFF all the way). PlasticBand's documentation of the protocol:
 * Docs/Instruments/5-Fret Guitar/Guitar Hero/PS3.md.
 */
constexpr WhammyCalibration kPs3GuitarWhammy{SDL_GAMEPAD_AXIS_RIGHTX, 128, 32767};

/**
 * The same report through DirectInput, for a guitar SDL's PS3 driver did not take (that driver asks
 * the device for a feature report first): without a mapping of its own it is no gamepad at all.
 */
constexpr char kPs3GuitarDirectInput[] =
    "PS3 Guitar Hero guitar,a:b1,b:b2,back:b8,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,"
    "guide:b12,leftshoulder:b4,leftstick:b10,leftx:a0,lefty:a1,rightshoulder:b5,rightstick:b11,"
    "rightx:a2,righty:a3,start:b9,x:b3,y:b0,";

bool IsPs3Guitar(u16 vendor, u16 product) {
  return vendor == 0x12BA && product == 0x0100;
}

/**
 * Its mapping with yellow and blue put right. SDL's own has x:b2 and y:b3; any other (swapped
 * already, when the guitar reconnects, or one from the mappings file) stays as it is.
 */
void MapPs3Guitar(SDL_JoystickID id) {
  std::string mapping;
  if (char* current = SDL_GetGamepadMappingForID(id)) {
    mapping = current;
    SDL_free(current);
    const size_t x = mapping.find(",x:b2,");
    const size_t y = mapping.find(",y:b3,");
    if (x == std::string::npos || y == std::string::npos) {
      return;
    }
    mapping[x + 4] = '3';
    mapping[y + 4] = '2';
  } else {
    char guid[33] = {};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    mapping = std::string(guid) + "," + kPs3GuitarDirectInput;
  }
  if (SDL_SetGamepadMapping(id, mapping.c_str())) {
    REXHID_INFO(
        "SDL: a PS3 Guitar Hero guitar: yellow and blue put right, its whammy bar at rest at the "
        "axis's middle.");
  } else {
    REXHID_WARN("SDL: a PS3 Guitar Hero guitar's mapping failed: {}", SDL_GetError());
  }
}

/**
 * How soon after a controller is added its D-pad's left, pressed, counts as held from its
 * connection: the time a USB adapter takes to send its first reports.
 */
constexpr auto kDpadLeftStuckWindow = std::chrono::seconds(2);

Error NotConnected() {
  return Error(ErrorCategory::kNotFound, "the pad disconnected");
}

bool NameContainsCI(const char* name, std::string_view needle) {
  if (!name || needle.empty()) {
    return false;
  }
  const std::string_view haystack(name);
  return std::search(
             haystack.begin(), haystack.end(), needle.begin(), needle.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == static_cast<unsigned char>(b);
             }) != haystack.end();
}

u8 SDLTypeToSubtype(SDL_JoystickType type, const char* name) {
  switch (type) {
    case SDL_JOYSTICK_TYPE_GAMEPAD:
      if (NameContainsCI(name, "guitar")) {
        return kSubtypeGuitar;
      }
      if (NameContainsCI(name, "drum")) {
        return kSubtypeDrumKit;
      }
      if (NameContainsCI(name, "wheel")) {
        return kSubtypeWheel;
      }
      if (NameContainsCI(name, "dancepad") || NameContainsCI(name, "dance pad")) {
        return kSubtypeDancePad;
      }
      if (NameContainsCI(name, "flightstick") || NameContainsCI(name, "flight stick") ||
          NameContainsCI(name, "hotas")) {
        return kSubtypeFlightStick;
      }
      if (NameContainsCI(name, "arcadepad") || NameContainsCI(name, "arcade pad")) {
        return kSubtypeArcadePad;
      }
      if (NameContainsCI(name, "arcade")) {
        return kSubtypeArcadeStick;
      }
      return kSubtypeGamepad;
    case SDL_JOYSTICK_TYPE_WHEEL:
      return kSubtypeWheel;
    case SDL_JOYSTICK_TYPE_ARCADE_STICK:
      return kSubtypeArcadeStick;
    case SDL_JOYSTICK_TYPE_FLIGHT_STICK:
      return kSubtypeFlightStick;
    case SDL_JOYSTICK_TYPE_DANCE_PAD:
      return kSubtypeDancePad;
    case SDL_JOYSTICK_TYPE_GUITAR:
      return kSubtypeGuitar;
    case SDL_JOYSTICK_TYPE_DRUM_KIT:
      return kSubtypeDrumKit;
    case SDL_JOYSTICK_TYPE_ARCADE_PAD:
      return kSubtypeArcadePad;
    default:
      return kSubtypeGamepad;
  }
}

u8 GamepadSubtype(SDL_Gamepad* gamepad) {
  return SDLTypeToSubtype(SDL_GetJoystickType(SDL_GetGamepadJoystick(gamepad)),
                          SDL_GetGamepadName(gamepad));
}

PadType ToPadType(SDL_GamepadType type) {
  switch (type) {
    case SDL_GAMEPAD_TYPE_STANDARD:
      return PadType::kStandard;
    case SDL_GAMEPAD_TYPE_XBOX360:
      return PadType::kX360;
    case SDL_GAMEPAD_TYPE_XBOXONE:
      return PadType::kXOne;
    case SDL_GAMEPAD_TYPE_PS3:
      return PadType::kPS3;
    case SDL_GAMEPAD_TYPE_PS4:
      return PadType::kPS4;
    case SDL_GAMEPAD_TYPE_PS5:
      return PadType::kPS5;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
      return PadType::kSwitchPro;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
      return PadType::kSwitchJoyCon;
    default:
      return PadType::kUnknown;
  }
}

i32 GetXInputSlot([[maybe_unused]] SDL_Gamepad* gamepad) {
#if REX_PLATFORM_WIN32
  constexpr i32 kXInputSlotCount = 4;
  const char* path = SDL_GetGamepadPath(gamepad);
  if (path && std::string_view(path).starts_with("XInput#")) {
    const int index = SDL_GetGamepadPlayerIndex(gamepad);
    if (index >= 0 && index < kXInputSlotCount) {
      return index;
    }
  }
#endif
  return -1;
}

/**
 * Reports whether hid.sdl.gamepad_ignore names a controller: its serial number, its GUID or its
 * XInput slot (xinputN).
 */
bool IsIgnored(std::string_view list, std::string_view serial, std::string_view guid,
               i32 xinput_slot) {
  for (std::string_view entry : string::utf8_split(list, ",", true)) {
    while (!entry.empty() && entry.front() == ' ') {
      entry.remove_prefix(1);
    }
    while (!entry.empty() && entry.back() == ' ') {
      entry.remove_suffix(1);
    }
    if (entry.empty()) {
      continue;
    }
    if ((!serial.empty() && entry == serial) || string::utf8_equal_case(entry, guid)) {
      return true;
    }
    if (xinput_slot >= 0 && entry.size() == 7 && entry.starts_with("xinput") &&
        entry[6] == char('0' + xinput_slot)) {
      return true;
    }
  }
  return false;
}

}  // namespace

struct SDL3InputDriver::State {
  struct Controller {
    SDL_Gamepad* sdl = nullptr;
    PadDeviceID id = kInvalidPadDeviceID;
    PadState state;
    u16 presses = 0;
    i32 xinput_slot = -1;
    /**
     * What the controller itself reports: the SDL_GamepadButton bits held and the two triggers.
     * The guest's buttons and triggers follow from them through sources (ApplyRemap).
     */
    u64 physical_buttons = 0;
    std::array<u8, 2> physical_triggers{};
    RemapSources sources = kDefaultSources;
    /**
     * A guitar whose whammy bar (the right stick's X axis, -32768 at rest) has not reported a
     * position yet: an Xbox 360 guitar reads 0 there, half pressed, until the bar first moves, and
     * SDL sends no motion while the value does not change. Until then the bar is at rest
     * (hid.sdl.guitar_whammy_rest).
     */
    bool whammy_unknown = false;
    /** The calibrated bar (hid.sdl.gamepad_whammy_calibration), axis -1 for none. */
    WhammyCalibration whammy;
    /** Its calibrated tilt (hid.sdl.gamepad_tilt_calibration): the right stick's Y. */
    WhammyCalibration tilt;
    /**
     * Where the right stick's X rests, judged once it stays still a second: a guitar that reports
     * itself as a gamepad (a CRKD guitar in its Xbox 360 mode may) has its bar there, at -32768.
     */
    RightXRest right_x_rest = RightXRest::kUnknown;
    /**
     * A PlayStation 2 guitar through a USB adapter holds its D-pad's left at all times: held since
     * the controller connected, it is left out until it is let go.
     */
    std::chrono::steady_clock::time_point added_at{};
    bool dpad_left_checked = false;
    bool dpad_left_stuck = false;
    /** The buttons for songs on Guitar Hero III's layout (hid.sdl.gamepad_song_binds). */
    SongSources song_sources = kDefaultSongSources;
    /** Strummed as a guitar, and as a drum kit (hid.sdl.gamepad_strum_song_binds, _drum_). */
    SongSources strum_sources = kDefaultStrumSources;
    SongSources drum_sources = kDefaultDrumSources;
    /** The right stick as the controller gives it, before a calibrated bar or tilt takes it. */
    i16 raw_rx = 0;
    i16 raw_ry = 0;
    i32 right_x_still_value = 0;
    std::chrono::steady_clock::time_point right_x_still_since{};
    /**
     * An Xbox One guitar SDL reads through GameInput's raw reports (IsGameInputRockBandGuitar). Its
     * tilt, which SDL gives as the right shoulder past a fixed point, is the report's byte, read
     * through gip_device (the GameInput device; null: SDL's button stands for it, on or off).
     */
    bool gip_guitar = false;
    void* gip_device = nullptr;
    /**
     * A PS4 or PS5 Rock Band guitar (IsPlayStationRockBandGuitar): its tilt the accelerometer's X,
     * its pickup selector (the right stick's Y), right shoulder (SDL's tilt) and left trigger left
     * out.
     */
    bool ps_guitar = false;
    /**
     * A plain controller read through GameInput (IsGameInputGamepad): left out of the devices
     * while another driver reads one of the same USB IDs, the last answer kept for the log.
     */
    bool gameinput_gamepad = false;
    bool gameinput_left_out = false;
    /** The tilt's raw values seen so far and those last logged, for the log. */
    bool gip_tilt_seen = false;
    u8 gip_tilt_low = 0;
    u8 gip_tilt_high = 0;
    u8 gip_tilt_logged_low = 0;
    u8 gip_tilt_logged_high = 0;
  };

  IDriverContext* context = nullptr;
  std::atomic<u64> revision{1};
  /** hid.sdl.guitar_ps3_protocol, set by its watch on the writing thread. */
  std::atomic<bool> guitar_ps3_protocol{false};
  /** hid.sdl.guitar_whammy_rest, set by its watch on the writing thread. */
  std::atomic<bool> guitar_whammy_rest{false};
  std::atomic<bool> running{false};
  std::atomic<size_t> unflushed{0};

  std::mutex event_mutex;
  std::vector<SDL_Event> pending;

  std::mutex mutex;
  std::vector<Controller> controllers;
  u64 next_id = 1;

  std::atomic<bool> events_up{false};
  std::atomic<bool> gamepad_up{false};

  /** hid.sdl.gamepad_remap, set by its watch on the writing thread. */
  std::mutex remap_mutex;
  std::string remap_text;
  /** hid.sdl.gamepad_device_remap, set by its watch on the writing thread. */
  std::string device_remap_text;
  /** hid.sdl.gamepad_whammy_calibration, set by its watch on the writing thread. */
  std::string calibration_text;
  /** hid.sdl.gamepad_song_binds, set by its watch on the writing thread. */
  std::string song_binds_text;
  /** hid.sdl.gamepad_strum_song_binds and gamepad_drum_song_binds, likewise. */
  std::string strum_binds_text;
  std::string drum_binds_text;
  /** hid.sdl.gamepad_tilt_calibration, set by its watch on the writing thread. */
  std::string tilt_text;
  /** hid.sdl.gamepad_ignore, set by its watch on the writing thread. */
  std::string ignore_text;
  std::atomic<bool> remap_changed{false};

  static bool EventWatch(void* userdata, SDL_Event* event);
  void HandleEvent(const SDL_Event& event);
  std::unique_lock<std::mutex> DrainAndLock();
  void ProcessEventLocked(const SDL_Event& event);
  void OnJoystickAddedLocked(const SDL_Event& event);
  void OnGamepadAddedLocked(const SDL_Event& event);
  void OnGamepadRemovedLocked(const SDL_Event& event);
  void OnAxisLocked(const SDL_Event& event);
  void OnButtonLocked(const SDL_Event& event);
  void OnSensorLocked(const SDL_Event& event);
  void ResolveRemapLocked(Controller& controller);
  static void ApplyRemap(Controller& controller);
  /** An Xbox One guitar's tilt from its GameInput report, as the right stick's Y. */
  static void PollGipTilt(Controller& controller);
  static void LogGipTiltRange(Controller& controller, std::string_view when);
  Controller* FindByInstance(SDL_JoystickID instance);
  Controller* FindByID(PadDeviceID id);
  void Pump() const;
};

bool SDL3InputDriver::State::EventWatch(void* userdata, SDL_Event* event) {
  if (!userdata || !event) {
    return false;
  }
  const auto type = event->type;
  if (type < SDL_EVENT_JOYSTICK_AXIS_MOTION || type >= SDL_EVENT_FINGER_DOWN) {
    return false;
  }
  static_cast<State*>(userdata)->HandleEvent(*event);
  return false;
}

void SDL3InputDriver::State::HandleEvent(const SDL_Event& event) {
  // SDL's queue is never polled and can reach 3.5 MB, so flush it every 64 events.
  if (++unflushed > kMaxEventsBeforeFlush) {
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_FINGER_DOWN - 1);
    unflushed = 0;
  }
  if (event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED) {
    ++revision;
  }
  std::lock_guard<std::mutex> guard(event_mutex);
  pending.push_back(event);
}

std::unique_lock<std::mutex> SDL3InputDriver::State::DrainAndLock() {
  std::vector<SDL_Event> events;
  {
    std::lock_guard<std::mutex> guard(event_mutex);
    events.swap(pending);
  }
  std::unique_lock<std::mutex> guard(mutex);
  if (remap_changed.exchange(false)) {
    for (Controller& controller : controllers) {
      ResolveRemapLocked(controller);
    }
  }
  for (const SDL_Event& event : events) {
    ProcessEventLocked(event);
  }
  return guard;
}

void SDL3InputDriver::State::ResolveRemapLocked(Controller& controller) {
  std::string text;
  std::string device_text;
  {
    std::lock_guard<std::mutex> remap_guard(remap_mutex);
    text = remap_text;
    device_text = device_remap_text;
  }
  const SDL_GamepadType type = SDL_GetGamepadType(controller.sdl);
  const char* serial = SDL_GetGamepadSerial(controller.sdl);
  char guid[33] = {};
  SDL_GUIDToString(SDL_GetGamepadGUIDForID(SDL_GetGamepadID(controller.sdl)), guid, sizeof(guid));
  std::string calibration_text_copy;
  std::string song_text;
  std::string strum_text;
  std::string drum_text;
  std::string tilt_text_copy;
  {
    std::lock_guard<std::mutex> remap_guard(remap_mutex);
    calibration_text_copy = calibration_text;
    song_text = song_binds_text;
    strum_text = strum_binds_text;
    drum_text = drum_binds_text;
    tilt_text_copy = tilt_text;
  }
  WhammyCalibration tilt = WhammyCalibrationFor(tilt_text_copy, serial ? serial : "", guid);
  if (tilt.axis < 0 && controller.gip_guitar) {
    tilt = kGipGuitarTilt;
  }
  if (tilt.axis < 0 && controller.ps_guitar) {
    tilt = kPsGuitarTilt;
  }
  if (tilt.axis == kGipTiltSource && !controller.gip_device) {
    controller.gip_device = gameinput::OpenDevice(SDL_GetGamepadPath(controller.sdl));
  }
  if (tilt.axis != controller.tilt.axis || tilt.rest != controller.tilt.rest ||
      tilt.full != controller.tilt.full) {
    controller.tilt = tilt;
    if (tilt.axis >= 0) {
      controller.state.thumb_ry = 0;
      REXHID_INFO(
          "SDL: \"{}\"'s tilt calibrated (hid.sdl.gamepad_tilt_calibration): source {}, {} at "
          "rest, {} tilted.",
          SDL_GetGamepadName(controller.sdl), tilt.axis, tilt.rest, tilt.full);
      if (tilt.axis >= kAccelSource && tilt.axis < kGipTiltSource &&
          !SDL_SetGamepadSensorEnabled(controller.sdl, SDL_SENSOR_ACCEL, true)) {
        REXHID_WARN("SDL: the accelerometer did not start: {}", SDL_GetError());
      }
    }
  }
  const SongSources song = SongSourcesFor(song_text, serial ? serial : "", guid);
  if (song != controller.song_sources && song != kDefaultSongSources) {
    REXHID_INFO(
        "SDL: \"{}\" in a song on Guitar Hero III's layout: its own buttons "
        "(hid.sdl.gamepad_song_binds)",
        SDL_GetGamepadName(controller.sdl));
  }
  controller.song_sources = song;
  controller.strum_sources = SongSourcesFor(strum_text, serial ? serial : "", guid, kDefaultStrumSources);
  controller.drum_sources = SongSourcesFor(drum_text, serial ? serial : "", guid, kDefaultDrumSources);
  WhammyCalibration whammy =
      WhammyCalibrationFor(calibration_text_copy, serial ? serial : "", guid);
  if (whammy.axis < 0 && guitar_ps3_protocol.load(std::memory_order_relaxed) &&
      IsPs3Guitar(SDL_GetGamepadVendor(controller.sdl), SDL_GetGamepadProduct(controller.sdl))) {
    whammy = kPs3GuitarWhammy;
  }
  if (whammy.axis != controller.whammy.axis || whammy.rest != controller.whammy.rest ||
      whammy.full != controller.whammy.full) {
    controller.whammy = whammy;
    ++revision;
    if (whammy.axis >= 0) {
      controller.state.thumb_rx = INT16_MIN;
      REXHID_INFO(
          "SDL: \"{}\"'s whammy bar calibrated (hid.sdl.gamepad_whammy_calibration): SDL axis {}, "
          "{} at rest, {} all the way.",
          SDL_GetGamepadName(controller.sdl), whammy.axis, whammy.rest, whammy.full);
    }
  }
  std::string changes;
  const RemapSources sources =
      RemapFor(type, text, serial ? serial : "", guid, device_text, changes);
  if (sources != controller.sources && !changes.empty()) {
    const char* type_name = SDL_GetGamepadStringForType(type);
    REXHID_INFO("SDL: hid.sdl.gamepad_remap for \"{}\" ({}): {}",
                SDL_GetGamepadName(controller.sdl), type_name ? type_name : "?", changes);
  }
  controller.sources = sources;
  ApplyRemap(controller);
}

void SDL3InputDriver::State::ApplyRemap(Controller& controller) {
  const auto pressed = [&controller](u64 sources) {
    return (sources & controller.physical_buttons) != 0 ||
           ((sources & Bit(kInputLeftTrigger)) != 0 &&
            controller.physical_triggers[0] > kTriggerPressThreshold) ||
           ((sources & Bit(kInputRightTrigger)) != 0 &&
            controller.physical_triggers[1] > kTriggerPressThreshold);
  };
  // An analog trigger keeps its travel; a button on a trigger pulls it all the way.
  const auto trigger = [&controller](u64 sources) {
    u8 value = 0;
    if ((sources & Bit(kInputLeftTrigger)) != 0) {
      value = std::max(value, controller.physical_triggers[0]);
    }
    if ((sources & Bit(kInputRightTrigger)) != 0) {
      value = std::max(value, controller.physical_triggers[1]);
    }
    if ((sources & controller.physical_buttons) != 0) {
      value = 0xFF;
    }
    return value;
  };

  // Every control, the D-pad's directions too (its own directions by default).
  u16 buttons = 0;
  for (size_t control = 0; control < kRemapControls; ++control) {
    if (kControlButtons[control] != 0 && pressed(controller.sources[control])) {
      buttons = static_cast<u16>(buttons | kControlButtons[control]);
    }
  }
  PadState& pad = controller.state;
  controller.presses = static_cast<u16>(controller.presses | (buttons & ~pad.buttons));
  pad.buttons = buttons;
  pad.left_trigger = trigger(controller.sources[kLT]);
  pad.right_trigger = trigger(controller.sources[kRT]);
}

void SDL3InputDriver::State::ProcessEventLocked(const SDL_Event& event) {
  switch (event.type) {
    case SDL_EVENT_JOYSTICK_ADDED:
      OnJoystickAddedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_ADDED:
      OnGamepadAddedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      OnGamepadRemovedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      OnAxisLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      OnButtonLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
      OnSensorLocked(event);
      break;
    default:
      break;
  }
}

void SDL3InputDriver::State::OnSensorLocked(const SDL_Event& event) {
  Controller* controller = FindByInstance(event.gsensor.which);
  if (!controller || event.gsensor.sensor != SDL_SENSOR_ACCEL) {
    return;
  }
  const i32 source = controller->tilt.axis - kAccelSource;
  if (source < 0 || source > 2) {
    return;
  }
  controller->state.thumb_ry = CalibratedTilt(
      controller->tilt, static_cast<i32>(std::lround(event.gsensor.data[source] * 1000.0f)));
}

void SDL3InputDriver::State::OnJoystickAddedLocked(const SDL_Event& event) {
  const SDL_JoystickID id = event.jdevice.which;
  const char* name = SDL_GetJoystickNameForID(id);
  const bool is_gamepad = SDL_IsGamepad(id);
  REXHID_DEBUG("SDL JoystickAdded: \"{}\", VendorID(0x{:04X}), ProductID(0x{:04X}), mapped({})",
               name ? name : "?", SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id),
               is_gamepad);
  // Before the gamepad's event, which comes next: the mapping is read when it is opened (without
  // one, SDL sends the gamepad's event as the mapping is set).
  if (guitar_ps3_protocol.load(std::memory_order_relaxed) &&
      IsPs3Guitar(SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id))) {
    MapPs3Guitar(id);
    return;
  }
  if (!is_gamepad) {
    REXHID_WARN(
        "SDL JoystickAdded: \"{}\" has no gamepad mapping, so it will not be usable. Add "
        "one to the file named by hid.sdl.mappings_file.",
        name ? name : "?");
  }
}

void SDL3InputDriver::State::OnGamepadAddedLocked(const SDL_Event& event) {
  SDL_Gamepad* gamepad = SDL_OpenGamepad(event.gdevice.which);
  if (!gamepad) {
    REXHID_WARN("SDL: cannot open gamepad: {}", SDL_GetError());
    return;
  }
  Controller controller;
  controller.sdl = gamepad;
  controller.id = PadDeviceID{next_id++};
  controller.xinput_slot = GetXInputSlot(gamepad);
  // The names settings give a pad by (hid.gamepad_device_subtypes): its serial number, else its
  // GUID.
  char guid[33] = {};
  SDL_GUIDToString(SDL_GetGamepadGUIDForID(event.gdevice.which), guid, sizeof(guid));
  const char* serial = SDL_GetGamepadSerial(gamepad);
  REXHID_INFO(
      "SDL GamepadAdded: \"{}\", VendorID(0x{:04X}), ProductID(0x{:04X}), slot {}, GUID {}, "
      "serial {}",
      SDL_GetGamepadName(gamepad), SDL_GetGamepadVendor(gamepad), SDL_GetGamepadProduct(gamepad),
      controller.xinput_slot, guid, serial && *serial ? serial : "none");
  // A controller another instance or program plays (hid.sdl.gamepad_ignore).
  bool ignored = false;
  {
    std::lock_guard<std::mutex> remap_guard(remap_mutex);
    ignored = IsIgnored(ignore_text, serial ? serial : "", guid, controller.xinput_slot);
  }
  if (ignored) {
    REXHID_INFO("SDL GamepadAdded: \"{}\" left alone (hid.sdl.gamepad_ignore).",
                SDL_GetGamepadName(gamepad));
    SDL_CloseGamepad(gamepad);
    return;
  }
  controller.gameinput_gamepad = IsGameInputGamepad(gamepad);
  if (controller.gameinput_gamepad) {
    REXHID_INFO(
        "SDL GamepadAdded: \"{}\" through GameInput: left out while another driver reads a "
        "controller of the same USB IDs (its twin), used otherwise.",
        SDL_GetGamepadName(gamepad));
  }
  // Played as an Xbox 360 guitar: its tilt as the right stick's Y (the report's byte, or SDL's
  // button without this driver's GameInput), its right shoulder, pickup selector and lower frets'
  // trigger left out.
  controller.gip_guitar = IsGameInputRockBandGuitar(gamepad);
  controller.ps_guitar = IsPlayStationRockBandGuitar(gamepad);
  ResolveRemapLocked(controller);
  if (controller.ps_guitar) {
    REXHID_INFO(
        "SDL GamepadAdded: a PS4 / PS5 Rock Band guitar (USB {:04X}:{:04X}): played as an Xbox "
        "360 guitar, its tilt as the right stick's Y ({}), its pickup selector, right shoulder "
        "(SDL's tilt) and left trigger left out.",
        SDL_GetGamepadVendor(gamepad), SDL_GetGamepadProduct(gamepad),
        controller.tilt.axis == kAccelSource && controller.tilt.rest == kPsGuitarTilt.rest &&
                controller.tilt.full == kPsGuitarTilt.full
            ? std::string("the accelerometer's X, SDL's reading of its tilt byte")
            : std::string("hid.sdl.gamepad_tilt_calibration's source"));
  }
  if (controller.gip_guitar) {
    const std::optional<u8> tilt = gameinput::ReadGuitarTilt(controller.gip_device);
    REXHID_INFO(
        "SDL GamepadAdded: an Xbox One guitar read through GameInput: its tilt as the right "
        "stick's Y ({}), its right shoulder (SDL's tilt), pickup selector and lower frets' "
        "trigger left out.",
        controller.gip_device
            ? std::format("its report's byte, 0x{:02X} now, from 0x{:02X} level to 0x{:02X} tilted",
                          tilt.value_or(0), controller.tilt.rest, controller.tilt.full)
        : controller.tilt.axis == kGipTiltSource
            ? std::string("SDL's tilt button: the GameInput device was not found")
            : std::string("hid.sdl.gamepad_tilt_calibration's source"));
  }
  // A PlayStation 2 guitar through a USB adapter: its D-pad's left already held as it connects (or
  // pressed within kDpadLeftStuckWindow, as the adapter's first reports arrive: OnButtonLocked).
  controller.added_at = std::chrono::steady_clock::now();
  if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) {
    controller.dpad_left_checked = true;
    controller.dpad_left_stuck = true;
    REXHID_INFO(
        "SDL: \"{}\"'s D-pad's left is held as it connects (a PlayStation 2 guitar through an "
        "adapter holds it at all times): left out until it is let go.",
        SDL_GetGamepadName(gamepad));
  }
  if (guitar_whammy_rest.load(std::memory_order_relaxed) &&
      SDL_GetJoystickType(SDL_GetGamepadJoystick(gamepad)) == SDL_JOYSTICK_TYPE_GUITAR) {
    controller.whammy_unknown = true;
    controller.state.thumb_rx = INT16_MIN;
  }
  if (controller.xinput_slot < 0 && SDL_GetGamepadPlayerIndex(gamepad) < 0) {
    i32 free_index = 0;
    while (std::ranges::any_of(controllers, [free_index](const Controller& other) {
      return SDL_GetGamepadPlayerIndex(other.sdl) == free_index;
    })) {
      ++free_index;
    }
    SDL_SetGamepadPlayerIndex(gamepad, free_index);
  }
  controllers.push_back(controller);
}

void SDL3InputDriver::State::OnGamepadRemovedLocked(const SDL_Event& event) {
  Controller* controller = FindByInstance(event.gdevice.which);
  if (!controller) {
    REXHID_WARN("SDL GamepadRemoved: ignored, instance {} not in use.", event.gdevice.which);
    return;
  }
  if (controller->gip_guitar) {
    LogGipTiltRange(*controller, "when it was removed");
  }
  gameinput::CloseDevice(controller->gip_device);
  SDL_CloseGamepad(controller->sdl);
  controllers.erase(controllers.begin() + (controller - controllers.data()));
}

void SDL3InputDriver::State::OnAxisLocked(const SDL_Event& event) {
  Controller* controller = FindByInstance(event.gaxis.which);
  if (!controller) {
    return;
  }
  PadState& pad = controller->state;
  if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTX) {
    controller->raw_rx = event.gaxis.value;
  } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY) {
    controller->raw_ry = static_cast<i16>(~event.gaxis.value);
  }
  if (controller->whammy.axis == event.gaxis.axis) {
    pad.thumb_rx = CalibratedWhammy(controller->whammy, event.gaxis.value);
  }
  if (controller->tilt.axis == event.gaxis.axis) {
    pad.thumb_ry = CalibratedTilt(controller->tilt, event.gaxis.value);
  }
  switch (event.gaxis.axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:
      pad.thumb_lx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_LEFTY:
      pad.thumb_ly = static_cast<i16>(~event.gaxis.value);
      break;
    case SDL_GAMEPAD_AXIS_RIGHTX:
      if (controller->whammy.axis >= 0) {
        break;  // The calibrated bar's, above.
      }
      if (controller->right_x_rest == RightXRest::kUnknown &&
          (controller->right_x_still_since == std::chrono::steady_clock::time_point{} ||
           std::abs(event.gaxis.value - controller->right_x_still_value) > kStillReach)) {
        controller->right_x_still_value = event.gaxis.value;
        controller->right_x_still_since = std::chrono::steady_clock::now();
      }
      if (controller->whammy_unknown) {
        if (event.gaxis.value == 0) {
          break;
        }
        controller->whammy_unknown = false;
        REXHID_INFO("SDL: device {}'s whammy bar reported its first position, {}.",
                    controller->id.value, event.gaxis.value);
      }
      pad.thumb_rx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_RIGHTY:
      if (controller->tilt.axis >= 0) {
        break;  // The calibrated tilt's, above.
      }
      pad.thumb_ry = static_cast<i16>(~event.gaxis.value);
      break;
    // The triggers go through the remap, as the buttons do.
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
      if (controller->gip_guitar || controller->ps_guitar) {
        break;  // Its lower frets held, which press their frets too: an Xbox 360 guitar has none.
      }
      controller->physical_triggers[0] = static_cast<u8>(event.gaxis.value >> 7);
      ApplyRemap(*controller);
      break;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
      controller->physical_triggers[1] = static_cast<u8>(event.gaxis.value >> 7);
      ApplyRemap(*controller);
      break;
    default:
      break;
  }
}

void SDL3InputDriver::State::OnButtonLocked(const SDL_Event& event) {
  Controller* controller = FindByInstance(event.gbutton.which);
  if (!controller || event.gbutton.button >= SDL_GAMEPAD_BUTTON_COUNT) {
    return;
  }
  // The D-pad's left held since the controller connected (a PlayStation 2 guitar through a USB
  // adapter, which holds it at all times; a controller is not connected with its D-pad held): left
  // out until it is let go.
  if (event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
    if (event.gbutton.down && !controller->dpad_left_checked &&
        std::chrono::steady_clock::now() - controller->added_at < kDpadLeftStuckWindow) {
      controller->dpad_left_stuck = true;
      REXHID_INFO(
          "SDL: \"{}\"'s D-pad's left is held from its connection (a PlayStation 2 guitar through "
          "an adapter holds it at all times): left out until it is let go.",
          SDL_GetGamepadName(controller->sdl));
    }
    controller->dpad_left_checked = true;
    if (controller->dpad_left_stuck) {
      if (event.gbutton.down) {
        return;
      }
      controller->dpad_left_stuck = false;
      REXHID_INFO("SDL: \"{}\"'s D-pad's left let go: read again.",
                  SDL_GetGamepadName(controller->sdl));
    }
  }
  // An Xbox One guitar's right shoulder is SDL's tilt, on or off: the tilt's own (the report's
  // byte) when this driver reads it, else the right stick's Y all the way while it is on.
  if (controller->gip_guitar && event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
    if (!controller->gip_device && controller->tilt.axis == kGipTiltSource) {
      controller->state.thumb_ry = event.gbutton.down ? 32767 : 0;
    }
    return;
  }
  // A PlayStation Rock Band guitar's right shoulder is SDL's tilt past 0xF0: the tilt comes from
  // the accelerometer's X instead.
  if (controller->ps_guitar && event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
    return;
  }
  // The controller's own button; the guest's follow from the remap (the standard layout by
  // default). Holding two inputs of one control and releasing one keeps it held.
  if (event.gbutton.down) {
    controller->physical_buttons |= Bit(event.gbutton.button);
  } else {
    controller->physical_buttons &= ~Bit(event.gbutton.button);
  }
  ApplyRemap(*controller);
}

void SDL3InputDriver::State::PollGipTilt(Controller& controller) {
  const std::optional<u8> raw = gameinput::ReadGuitarTilt(controller.gip_device);
  if (!raw) {
    return;
  }
  // The range seen, logged as it widens by a sixteenth, so that a player's log tells where this
  // guitar's tilt rests and how far it goes.
  if (!controller.gip_tilt_seen) {
    controller.gip_tilt_seen = true;
    controller.gip_tilt_low = controller.gip_tilt_high = *raw;
    controller.gip_tilt_logged_low = controller.gip_tilt_logged_high = *raw;
    REXHID_INFO("SDL: \"{}\"'s tilt (its GameInput report's byte) first read 0x{:02X}.",
                SDL_GetGamepadName(controller.sdl), *raw);
  } else {
    controller.gip_tilt_low = std::min(controller.gip_tilt_low, *raw);
    controller.gip_tilt_high = std::max(controller.gip_tilt_high, *raw);
    if (controller.gip_tilt_logged_low - controller.gip_tilt_low >= 0x10 ||
        controller.gip_tilt_high - controller.gip_tilt_logged_high >= 0x10) {
      LogGipTiltRange(controller, "so far");
    }
  }
  controller.state.thumb_ry = CalibratedTilt(controller.tilt, *raw);
}

void SDL3InputDriver::State::LogGipTiltRange(Controller& controller, std::string_view when) {
  if (!controller.gip_tilt_seen) {
    REXHID_INFO("SDL: \"{}\"'s tilt: no GameInput reading {}.", SDL_GetGamepadName(controller.sdl),
                when);
    return;
  }
  REXHID_INFO(
      "SDL: \"{}\"'s tilt read 0x{:02X} to 0x{:02X} {} (the right stick's Y all the way from "
      "0x{:02X}).",
      SDL_GetGamepadName(controller.sdl), controller.gip_tilt_low, controller.gip_tilt_high, when,
      controller.tilt.rest + (controller.tilt.full - controller.tilt.rest) * 4 / 5);
  controller.gip_tilt_logged_low = controller.gip_tilt_low;
  controller.gip_tilt_logged_high = controller.gip_tilt_high;
}

SDL3InputDriver::State::Controller* SDL3InputDriver::State::FindByInstance(
    SDL_JoystickID instance) {
  for (Controller& controller : controllers) {
    if (SDL_GetJoystickID(SDL_GetGamepadJoystick(controller.sdl)) == instance) {
      return &controller;
    }
  }
  return nullptr;
}

SDL3InputDriver::State::Controller* SDL3InputDriver::State::FindByID(PadDeviceID id) {
  for (Controller& controller : controllers) {
    if (controller.id == id) {
      return &controller;
    }
  }
  return nullptr;
}

void SDL3InputDriver::State::Pump() const {
  if (!running || !events_up) {
    return;
  }
  std::ignore = context->RunOnUIThread([] { SDL_PumpEvents(); });
}

SDL3InputDriver::SDL3InputDriver() : SettingOwner("hid.sdl") {}

std::string_view SDL3InputDriver::GetName() const {
  return "sdl3";
}

Result<void> SDL3InputDriver::Initialize(IDriverContext& context) {
  REX_TRY_VOID(context.GetSettingsRegistry().Register(*this));

  state_ = std::make_shared<State>();
  state_->context = &context;
  state_->running = true;
  remap_watch_ = gamepad_remap.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->remap_text = text;
    }
    state->remap_changed = true;
  });
  device_remap_watch_ = gamepad_device_remap.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->device_remap_text = text;
    }
    state->remap_changed = true;
  });
  ignore_watch_ = gamepad_ignore.Bind([state = state_](const std::string& text) {
    std::lock_guard<std::mutex> guard(state->remap_mutex);
    state->ignore_text = text;
  });
  tilt_watch_ = gamepad_tilt_calibration.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->tilt_text = text;
    }
    state->remap_changed = true;
  });
  ps3_watch_ = guitar_ps3_protocol.Bind([state = state_](const bool& on) {
    state->guitar_ps3_protocol.store(on, std::memory_order_relaxed);
    state->remap_changed = true;
  });
  song_binds_watch_ = gamepad_song_binds.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->song_binds_text = text;
    }
    state->remap_changed = true;
  });
  strum_binds_watch_ = gamepad_strum_song_binds.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->strum_binds_text = text;
    }
    state->remap_changed = true;
  });
  drum_binds_watch_ = gamepad_drum_song_binds.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->drum_binds_text = text;
    }
    state->remap_changed = true;
  });
  calibration_watch_ = gamepad_whammy_calibration.Bind([state = state_](const std::string& text) {
    {
      std::lock_guard<std::mutex> guard(state->remap_mutex);
      state->calibration_text = text;
    }
    state->remap_changed = true;
  });
  whammy_watch_ = guitar_whammy_rest.Bind([state = state_](const bool& rest) {
    state->guitar_whammy_rest.store(rest, std::memory_order_relaxed);
  });

  std::filesystem::path mappings = mappings_file.Get();
  const bool use_gameinput = gamepad_gameinput.Get();
  const Result<void> ran =
      context.RunOnUIThread([state = state_, mappings = std::move(mappings), use_gameinput]() {
        if (!state->running) {
          return;
        }
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        if (!SDL_InitSubSystem(SDL_INIT_EVENTS)) {
          REXHID_ERROR("SDL: failed to init events subsystem: {}", SDL_GetError());
          return;
        }
        state->events_up = true;
        state->pending.reserve(64);
        SDL_AddEventWatch(&State::EventWatch, state.get());

        StartGameInput(use_gameinput);
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
          REXHID_ERROR("SDL: failed to init gamepad subsystem: {}", SDL_GetError());
          return;
        }
        state->gamepad_up = true;
        ++state->revision;

        if (!mappings.empty()) {
          const std::filesystem::path path =
              mappings.is_relative() ? rex::platform::GetExecutableFolder() / mappings : mappings;
          // SDL reads file names as UTF-8.
          const std::string file_name = rex::string::PathToUTF8(path);
          std::error_code exists_ec;
          if (!std::filesystem::exists(path, exists_ec)) {
            REXHID_WARN("SDL GameControllerDB: file '{}' does not exist{}.", file_name,
                        exists_ec ? ", " + exists_ec.message() : std::string());
          } else {
            const int count = SDL_AddGamepadMappingsFromFile(file_name.c_str());
            if (count < 0) {
              REXHID_ERROR("SDL GameControllerDB: error loading file '{}': {}.", file_name,
                           SDL_GetError());
            } else {
              REXHID_INFO("SDL GameControllerDB: loaded {} mappings.", count);
            }
          }
        }
        REXHID_INFO("SDL input driver initialized");
      });
  if (!ran) {
    state_->running = false;
    remap_watch_.Reset();
    whammy_watch_.Reset();
    device_remap_watch_.Reset();
    calibration_watch_.Reset();
    song_binds_watch_.Reset();
    strum_binds_watch_.Reset();
    drum_binds_watch_.Reset();
    ps3_watch_.Reset();
    tilt_watch_.Reset();
    ignore_watch_.Reset();
    state_.reset();
    context.GetSettingsRegistry().Unregister(*this);
    return ran;
  }
  return {};
}

void SDL3InputDriver::Shutdown() {
  if (!state_) {
    return;
  }
  state_->running = false;
  remap_watch_.Reset();
  whammy_watch_.Reset();
  device_remap_watch_.Reset();
  calibration_watch_.Reset();
  song_binds_watch_.Reset();
  strum_binds_watch_.Reset();
  drum_binds_watch_.Reset();
  ps3_watch_.Reset();
  tilt_watch_.Reset();
  ignore_watch_.Reset();
  state_->context->GetSettingsRegistry().Unregister(*this);
  std::shared_ptr<State> state = std::move(state_);
  const Result<void> ran = state->context->RunOnUIThread([state]() {
    {
      std::lock_guard<std::mutex> guard(state->mutex);
      for (State::Controller& controller : state->controllers) {
        if (controller.gip_guitar) {
          State::LogGipTiltRange(controller, "at the end");
        }
        gameinput::CloseDevice(controller.gip_device);
        SDL_CloseGamepad(controller.sdl);
      }
      state->controllers.clear();
    }
    gameinput::Stop();
    if (state->gamepad_up) {
      SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
      state->gamepad_up = false;
    }
    if (state->events_up) {
      SDL_RemoveEventWatch(&State::EventWatch, state.get());
      SDL_QuitSubSystem(SDL_INIT_EVENTS);
      state->events_up = false;
    }
  });
  if (!ran) {
    REXHID_WARN("SDL input was not stopped, {}", ran.error().message);
  }
}

u64 SDL3InputDriver::GetDeviceRevision() const {
  if (!state_) {
    return 0;
  }
  state_->Pump();
  return state_->revision.load();
}

void SDL3InputDriver::EnumerateDevices(std::vector<PadDevice>& out) {
  out.clear();
  if (!state_ || !state_->gamepad_up) {
    return;
  }
  state_->Pump();
  auto guard = state_->DrainAndLock();
  // GameInput's twins (IsGameInputGamepad): as many of them left out, for each pair of USB IDs, as
  // other drivers read.
  std::map<u32, int> others;
  const auto usb_ids = [](SDL_Gamepad* gamepad) {
    return (u32(SDL_GetGamepadVendor(gamepad)) << 16) | SDL_GetGamepadProduct(gamepad);
  };
  for (const State::Controller& controller : state_->controllers) {
    if (!controller.gameinput_gamepad) {
      ++others[usb_ids(controller.sdl)];
    }
  }
  for (State::Controller& controller : state_->controllers) {
    if (controller.gameinput_gamepad) {
      int& twins = others[usb_ids(controller.sdl)];
      const bool left_out = twins > 0;
      if (left_out) {
        --twins;
      }
      if (left_out != controller.gameinput_left_out) {
        controller.gameinput_left_out = left_out;
        REXHID_INFO(
            "SDL: \"{}\" through GameInput {}.", SDL_GetGamepadName(controller.sdl),
            left_out ? "left out: another driver reads it" : "used: no other driver reads it");
      }
      if (left_out) {
        continue;
      }
    }
    SDL_Gamepad* sdl = controller.sdl;
    PadDevice device;
    device.id = controller.id;
    const char* name = SDL_GetGamepadName(sdl);
    device.name = name ? name : "";
    device.info.type = ToPadType(SDL_GetGamepadType(sdl));
    device.info.vendor = SDL_GetGamepadVendor(sdl);
    device.info.product = SDL_GetGamepadProduct(sdl);
    device.identity.xinput_slot = controller.xinput_slot;
    device.identity.vendor = device.info.vendor;
    device.identity.product = device.info.product;
    const char* serial = SDL_GetGamepadSerial(sdl);
    device.identity.serial = serial ? serial : "";
    char guid[33] = {};
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(SDL_GetGamepadID(sdl)), guid, sizeof(guid));
    device.identity.guid = guid;
    device.whammy_bar = controller.whammy.axis >= 0 || controller.right_x_rest == RightXRest::kBar;
    device.whammy_rests = controller.right_x_rest == RightXRest::kBar;
    out.push_back(std::move(device));
  }
}

Result<PadState> SDL3InputDriver::GetDeviceSongState(PadDeviceID id, SongMode mode) {
  if (!state_ || !state_->gamepad_up) {
    return std::unexpected(NotConnected());
  }
  state_->Pump();
  auto guard = state_->DrainAndLock();
  State::Controller* controller = state_->FindByID(id);
  if (!controller) {
    return std::unexpected(NotConnected());
  }
  if (controller->gip_device) {
    State::PollGipTilt(*controller);
  }
  const PadState& pad_state = controller->state;
  // The sticks as the controller gives them (a calibrated bar or tilt takes the right stick's place
  // in its state). A guitar whose right stick's X rests at -32768 has its bar there.
  const bool right_bar = controller->right_x_rest == RightXRest::kBar;
  const i16 right_x = controller->whammy.axis >= 0 ? controller->raw_rx : pad_state.thumb_rx;
  const i16 right_y = controller->tilt.axis >= 0 ? controller->raw_ry : pad_state.thumb_ry;
  // A stick's push: its distance from the centre past a sixth (a stick's drift), 0 to 1; a bar's
  // travel from its rest.
  const auto stick = [&](bool right) {
    if (right && right_bar) {
      return std::clamp((right_x + 32768.0) / 65535.0, 0.0, 1.0);
    }
    const f64 x = right ? right_x : pad_state.thumb_lx;
    const f64 y = right ? right_y : pad_state.thumb_ly;
    constexpr f64 kDeadZone = 0.16;
    const f64 push = std::min(1.0, std::sqrt(x * x + y * y) / 32767.0);
    return std::max(0.0, (push - kDeadZone) / (1.0 - kDeadZone));
  };
  // Pressed: a button; a trigger past the driver's threshold; a stick past half way.
  const auto pressed = [&](u64 sources) {
    return (sources & controller->physical_buttons) != 0 ||
           ((sources & Bit(kInputLeftTrigger)) != 0 &&
            controller->physical_triggers[0] > kTriggerPressThreshold) ||
           ((sources & Bit(kInputRightTrigger)) != 0 &&
            controller->physical_triggers[1] > kTriggerPressThreshold) ||
           ((sources & Bit(kInputLeftStick)) != 0 && stick(false) > 0.5) ||
           ((sources & Bit(kInputRightStick)) != 0 && stick(true) > 0.5);
  };
  const SongSources& song = mode == SongMode::kStrum   ? controller->strum_sources
                            : mode == SongMode::kDrums ? controller->drum_sources
                                                       : controller->song_sources;
  detail::SongInputs in;
  // Start, for the pause menu, where the menus have it.
  in.start = (controller->sources[kControlStart] & controller->physical_buttons) != 0;
  in.green = pressed(song[kGreen]);
  in.red = pressed(song[kRed]);
  in.yellow = pressed(song[kYellow]);
  in.blue = pressed(song[kBlue]);
  in.orange = pressed(song[kOrange]);
  in.open = pressed(song[kOpen]);
  in.star = pressed(song[kStar]);
  in.strum_up = pressed(song[kStrumUp]);
  in.strum_down = pressed(song[kStrumDown]);
  in.kick = pressed(song[kKick]);
  // The tilt: its buttons, or a calibrated tilt (the right stick's Y, 0 to 32767) past half way.
  in.tilt = pressed(song[kTilt]) || (controller->tilt.axis >= 0 && pad_state.thumb_ry > 16384);
  // The whammy bar: a button swings (WhammyFromButton), a trigger as far as it is pressed, a stick
  // pushed (on Guitar Hero III's layout as it is: its code reads either axis of that stick), a
  // calibrated bar's travel. The one furthest.
  const u64 whammy_sources = song[kWhammy];
  f64 best = 0.0;
  if ((whammy_sources & controller->physical_buttons) != 0) {
    best = detail::WhammyFromButton();
  }
  if ((whammy_sources & Bit(kInputLeftTrigger)) != 0) {
    best = std::max(best, controller->physical_triggers[0] / 255.0);
  }
  if ((whammy_sources & Bit(kInputRightTrigger)) != 0) {
    best = std::max(best, controller->physical_triggers[1] / 255.0);
  }
  if (controller->whammy.axis >= 0) {
    best = std::max(best, std::clamp((pad_state.thumb_rx + 32768.0) / 65535.0, 0.0, 1.0));
  }
  for (const bool right : {false, true}) {
    if ((whammy_sources & Bit(right ? kInputRightStick : kInputLeftStick)) == 0) {
      continue;
    }
    const f64 push = stick(right);
    if (push > 0.0 && push >= best) {
      best = push;
      if (mode == SongMode::kGh3 && !(right && right_bar)) {
        in.whammy_stick = true;
        in.stick_x = right ? right_x : pad_state.thumb_lx;
        in.stick_y = right ? right_y : pad_state.thumb_ly;
      } else {
        in.whammy_stick = false;
      }
    }
  }
  in.whammy = best;
  return detail::SongPadState(mode, in);
}

Result<PadState> SDL3InputDriver::GetDeviceState(PadDeviceID id) {
  if (!state_ || !state_->gamepad_up) {
    return std::unexpected(NotConnected());
  }
  state_->Pump();
  auto guard = state_->DrainAndLock();
  State::Controller* controller = state_->FindByID(id);
  if (!controller) {
    return std::unexpected(NotConnected());
  }
  if (controller->gip_device) {
    State::PollGipTilt(*controller);
  }
  // A right stick found resting at -32768 is a whammy bar already: the device list says so.
  if (controller->right_x_rest == RightXRest::kUnknown &&
      controller->right_x_still_since != std::chrono::steady_clock::time_point{} &&
      std::chrono::steady_clock::now() - controller->right_x_still_since >= kStillTime) {
    const i32 still = controller->right_x_still_value;
    if (still <= -32768 + kRestReach || std::abs(still) <= kRestReach) {
      controller->right_x_rest =
          still <= -32768 + kRestReach ? RightXRest::kBar : RightXRest::kStick;
      REXHID_INFO("SDL: \"{}\"'s right stick's X rests at {}: {}.",
                  SDL_GetGamepadName(controller->sdl), still,
                  controller->right_x_rest == RightXRest::kBar ? "a whammy bar" : "a stick");
      if (controller->right_x_rest == RightXRest::kBar) {
        ++state_->revision;
      }
    }
  }
  return controller->state;
}

u16 SDL3InputDriver::TakeDevicePresses(PadDeviceID id) {
  if (!state_ || !state_->gamepad_up) {
    return 0;
  }
  auto guard = state_->DrainAndLock();
  State::Controller* controller = state_->FindByID(id);
  if (!controller) {
    return 0;
  }
  return std::exchange(controller->presses, u16{0});
}

Result<PadCapabilities> SDL3InputDriver::GetDeviceCapabilities(PadDeviceID id) {
  if (!state_ || !state_->gamepad_up) {
    return std::unexpected(NotConnected());
  }
  state_->Pump();
  auto guard = state_->DrainAndLock();
  const State::Controller* controller = state_->FindByID(id);
  if (!controller) {
    return std::unexpected(NotConnected());
  }

  SDL_Gamepad* sdl = controller->sdl;
  SDL_Joystick* joystick = SDL_GetGamepadJoystick(sdl);
  u16 flags = 0;
  if (SDL_GetJoystickConnectionState(joystick) == SDL_JOYSTICK_CONNECTION_WIRELESS) {
    flags |= kCapsWireless;
  } else {
    const SDL_PowerState power = SDL_GetJoystickPowerInfo(joystick, nullptr);
    if (power == SDL_POWERSTATE_ON_BATTERY || power == SDL_POWERSTATE_CHARGING ||
        power == SDL_POWERSTATE_CHARGED) {
      flags |= kCapsWireless;
    }
  }
  static constexpr std::array<SDL_GamepadButton, 6> kNavButtons = {
      SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,      SDL_GAMEPAD_BUTTON_DPAD_UP,
      SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
  };
  for (SDL_GamepadButton button : kNavButtons) {
    if (!SDL_GamepadHasButton(sdl, button)) {
      flags |= kCapsNoNavigation;
      break;
    }
  }

  PadCapabilities caps;
  caps.subtype = GamepadSubtype(sdl);
  caps.flags = flags;
  caps.supported.buttons = kSupportedButtons;
  caps.supported.left_trigger = 0xFF;
  caps.supported.right_trigger = 0xFF;
  caps.supported.thumb_lx = static_cast<i16>(0xFFFFu);
  caps.supported.thumb_ly = static_cast<i16>(0xFFFFu);
  caps.supported.thumb_rx = static_cast<i16>(0xFFFFu);
  caps.supported.thumb_ry = static_cast<i16>(0xFFFFu);
  caps.motors.left_motor = 0xFFFF;
  caps.motors.right_motor = 0xFFFF;
  return caps;
}

Result<void> SDL3InputDriver::SetDeviceVibration(PadDeviceID id, const PadVibration& vibration) {
  if (!state_ || !state_->gamepad_up) {
    return std::unexpected(NotConnected());
  }
  state_->Pump();
  auto guard = state_->DrainAndLock();
  const State::Controller* controller = state_->FindByID(id);
  if (!controller) {
    return std::unexpected(NotConnected());
  }
  if (!SDL_RumbleGamepad(controller->sdl, vibration.left_motor, vibration.right_motor,
                         kRumbleDurationMs)) {
    return Err(ErrorCategory::kPlatform, "the pad refused the vibration");
  }
  return {};
}

std::string_view SDL3InputProvider::GetName() const {
  return "rexhid-sdl3";
}

Result<void> SDL3InputProvider::Connect(IInterfaceFactory&) {
  rex::memory::SetTagName(rex::hid::kHID, "HID");
  return {};
}

void SDL3InputProvider::Disconnect() {}

Result<void> SDL3InputProvider::Init() {
  return Ok();
}

void SDL3InputProvider::Shutdown() {}

namespace {

std::unique_ptr<IDriver> CreateSDL3() {
  return std::make_unique<SDL3InputDriver>();
}

constexpr std::array<DriverRegistration, 1> kDrivers = {
    DriverRegistration{DriverType::kInput, "sdl3", {}, &CreateSDL3}};

}  // namespace

std::span<const DriverRegistration> SDL3InputProvider::GetDrivers() const {
  return kDrivers;
}

}  // namespace rex::hid::sdl3

REX_DECLARE_MODULE(rex::hid::sdl3::SDL3InputProvider)
