/**
 * @file        hid/tap_strum.cpp
 * @brief       A control pressed briefly when one of some others is pressed (see hid/tap_strum.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "hid/tap_strum.h"

#include <algorithm>
#include <cctype>

#include <rex/hid/pad.h>

namespace rex::hid::detail {

u16 TapControlBits(std::string_view list) {
  struct Name {
    std::string_view name;
    u16 bit;
  };
  static constexpr Name kNames[] = {
      {"a", kPadA},
      {"b", kPadB},
      {"x", kPadX},
      {"y", kPadY},
      {"lb", kPadLeftShoulder},
      {"rb", kPadRightShoulder},
      {"back", kPadBack},
      {"start", kPadStart},
      {"ls", kPadLeftThumb},
      {"rs", kPadRightThumb},
      {"dpad_up", kPadDPadUp},
      {"dpad_down", kPadDPadDown},
      {"dpad_left", kPadDPadLeft},
      {"dpad_right", kPadDPadRight},
  };
  u16 bits = 0;
  while (!list.empty()) {
    const size_t comma = list.find(',');
    std::string_view name = list.substr(0, comma);
    while (!name.empty() && name.front() == ' ') {
      name.remove_prefix(1);
    }
    while (!name.empty() && name.back() == ' ') {
      name.remove_suffix(1);
    }
    for (const Name& n : kNames) {
      if (std::ranges::equal(name, n.name, [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == b;
          })) {
        bits = static_cast<u16>(bits | n.bit);
      }
    }
    if (comma == std::string_view::npos) {
      break;
    }
    list.remove_prefix(comma + 1);
  }
  return bits;
}

void TapStrum::Reset(u16 held_sources) {
  previous_ = held_sources;
  pending_mask_ = 0;
  active_mask_ = 0;
  pending_ = false;
  until_ = {};
}

u16 TapStrum::Apply(u16 buttons, u16 target, u16 sources, i32 window_ms, i32 hold_ms) {
  sources = static_cast<u16>(sources & ~target);
  if (target == 0 || sources == 0) {
    Reset(0);
    return buttons;
  }
  // The target released between two presses: a title that reads the pad once a frame (16.7 ms at
  // 60 FPS) sees it.
  constexpr auto kReleased = std::chrono::milliseconds(20);
  const auto now = Clock::now();
  const u16 pressed = static_cast<u16>(buttons & sources);
  const u16 newly = static_cast<u16>(pressed & ~previous_);
  previous_ = pressed;
  // A source pressed: the first opens the window in which the others join the same press (a chord
  // pressed a few milliseconds apart).
  if (newly != 0) {
    if (!pending_) {
      pending_ = true;
      first_ = now;
      pending_mask_ = 0;
    }
    pending_mask_ = static_cast<u16>(pending_mask_ | newly);
  }
  const auto window = std::chrono::milliseconds(std::max(0, window_ms));
  if (pending_ && now - first_ >= window && now >= ready_) {
    pending_ = false;
    active_mask_ = pending_mask_;
    until_ = now + std::chrono::milliseconds(std::max(1, hold_ms));
    ready_ = until_ + kReleased;
  }
  // While the target is pressed, the sources of its press stay pressed too: a key tapped and
  // released within the window still reaches the title with its strum.
  if (now < until_) {
    buttons = static_cast<u16>(buttons | target | active_mask_);
  }
  return buttons;
}

}  // namespace rex::hid::detail
