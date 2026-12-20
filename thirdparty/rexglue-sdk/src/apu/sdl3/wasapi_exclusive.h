/**
 * @file        apu/sdl3/wasapi_exclusive.h
 * @brief       The sound through WASAPI in exclusive mode (Windows), an output of the SDL3 driver
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#pragma once

#include <atomic>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <rex/apu/audio_driver.h>
#include <rex/result.h>
#include <rex/types.h>

namespace rex::apu::sdl3 {

/**
 * A playback device held in exclusive mode, past the system's audio engine: 48 kHz stereo, a few
 * milliseconds kept in the device's buffer. Its own thread tops the buffer up from the fill every
 * half millisecond (pushed rather than event driven: a driver may signal far less often than the
 * period it accepts). Other programs cannot play on the device meanwhile.
 */
class WasapiExclusiveOutput {
 public:
  /**
   * Opens the device and starts it playing.
   *
   * @param device_name A playback device's name as the system shows it, empty or "default" for the
   *        default output.
   * @param buffer_ms The sound kept in the device's buffer.
   * @param fill Called on the output's thread for interleaved stereo; it must outlive the output.
   * @return The output, or an error when the device refuses exclusive mode or every format.
   */
  [[nodiscard]] static Result<std::unique_ptr<WasapiExclusiveOutput>> Open(
      const std::string& device_name, u32 buffer_ms, AudioFill& fill);

  ~WasapiExclusiveOutput();

  /** Reports whether the device stopped taking sound (removed, or taken by another program). */
  bool IsLost() const { return lost_.load(std::memory_order_acquire); }

  /**
   * Logs, at most every 10 s, how many times the device's buffer ran empty. Called off the output's
   * thread, so that a log line never holds it up.
   */
  void LogUnderruns();

 private:
  WasapiExclusiveOutput() = default;
  struct Device;
  /** The output thread: opens the device, says how in opened, then keeps it filled. */
  void Run(std::promise<std::string>& opened);

  AudioFill* fill_ = nullptr;
  std::string device_name_;
  u32 buffer_ms_ = 10;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> lost_{false};
  std::atomic<u32> underruns_{0};
  u32 underruns_logged_ = 0;
  i64 underruns_logged_at_ms_ = 0;
};

}  // namespace rex::apu::sdl3
