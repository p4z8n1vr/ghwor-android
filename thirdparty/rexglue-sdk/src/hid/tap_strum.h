/**
 * @file        hid/tap_strum.h
 * @brief       A control pressed briefly when one of some others is pressed: a music game's
 *              strum on each fret (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <chrono>
#include <string_view>

#include <rex/types.h>

namespace rex::hid::detail {

/**
 * Returns the pad button bits of a comma separated list of controls: a, b, x, y, lb, rb, back,
 * start, ls, rs, dpad_up, dpad_down, dpad_left, dpad_right. Unknown names are left out.
 */
u16 TapControlBits(std::string_view list);

/**
 * One device's taps: a target pressed for a while when one of some sources is pressed, the sources
 * pressed within a window of the first making one press (a chord, one strum), which comes when the
 * window ends; the target is then released at least 20 ms, so that a title reading the pad once a
 * frame sees each press. While the target is pressed, the sources of its press stay pressed too: a
 * button tapped and released within the window still reaches the title with its strum.
 */
class TapStrum {
 public:
  /**
   * Returns the device's buttons with its taps. Once per read of the device, the caller
   * serializing the calls.
   *
   * @param buttons The device's buttons.
   * @param target The control pressed, 0 for none (the state is let go).
   * @param sources The controls that press it.
   * @param window_ms Sources pressed within this many milliseconds of the first are one press.
   * @param hold_ms How long the target stays pressed.
   */
  u16 Apply(u16 buttons, u16 target, u16 sources, i32 window_ms, i32 hold_ms);

  /** Lets go of the taps: the sources held now are not new presses later. */
  void Reset(u16 held_sources);

 private:
  using Clock = std::chrono::steady_clock;

  u16 previous_ = 0;     /**< The sources pressed at the last read. */
  u16 pending_mask_ = 0; /**< The sources of the coming press of the target. */
  u16 active_mask_ = 0;  /**< The sources of the current press. */
  bool pending_ = false;
  Clock::time_point first_{}; /**< When the coming press began. */
  Clock::time_point until_{}; /**< When the current press ends. */
  Clock::time_point ready_{}; /**< When the next press may start. */
};

}  // namespace rex::hid::detail
