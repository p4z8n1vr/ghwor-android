/**
 * @file        gpu/xenos/display_vblank.h
 * @brief       The vertical blanks of the monitor a window is on (gpu.vblank_follows_display)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#pragma once

#include <chrono>
#include <memory>

#include <rex/types.h>

namespace rex::gpu {

/**
 * The vertical blanks of the monitor a window is on. On Windows a thread waits for them
 * (IDXGIOutput::WaitForVBlank, as the presenter's UI ticks do) and counts them; the vblank worker
 * waits for that count with a timeout, so a display that stops signalling (asleep, unplugged)
 * leaves the timer in charge. Elsewhere it never follows a display.
 */
class DisplayVblank {
 public:
  DisplayVblank();
  ~DisplayVblank();

  /**
   * Finds, about once a second, the window's monitor, its refresh rate, and how many of its
   * vertical blanks make one of the guest's (0: they do not fit within 2 %, and the timer keeps
   * the guest's rate). Logs what it chose when that changes.
   *
   * @param guest_hz The guest's vertical blank rate.
   * @param window The window's native handle (an HWND), or null.
   */
  void Update(f64 guest_hz, void* window);

  /** Returns the display's vertical blanks in one of the guest's, 0 while the timer keeps time. */
  u32 GetDivisor() const;

  /** Returns the display's refresh period. */
  std::chrono::nanoseconds GetPeriod() const;

  /**
   * Returns the rate the timer keeps for this display: the guest's, or on a variable refresh rate
   * display a little under the most it shows (its exact refresh rate). At that rate or above,
   * frames come faster than the panel can show them now and then and wait in the swap chain's
   * queue (a saw tooth in the frame times for a few seconds, then even, again and again). Under it,
   * the panel shows each frame when it comes. 0 before the first update.
   */
  f64 GetTimerHz() const;

  /**
   * Waits up to timeout for the display's vertical blanks since the previous call.
   *
   * @return How many came, 0 on a timeout.
   */
  u64 Wait(std::chrono::nanoseconds timeout);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace rex::gpu
