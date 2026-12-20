/**
 * @file        apu/audio_system.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <span>
#include <memory>
#include <string>
#include <vector>

#include <rex/apu/audio_driver.h>
#include <rex/platform.h>
#include <rex/module.h>
#include <rex/result.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::apu {

enum class AudioStreamID : u32 {};

/** One frame in host byte order, channels in the order FL, FR, C, LFE, SL, SR. */
using AudioFrame = std::span<const f32, kAudioFrameSamples>;

struct AudioStats {
  u32 open_streams = 0;
  u32 queued_frames = 0;
  u64 underruns = 0;  /**< Periods where an open stream had nothing queued. */
  u32 latency_us = 0; /**< Time from Submit to the device, averaged over the last second. */
};

class REX_APU_API AudioSettings final : public SettingOwner {
 public:
  AudioSettings();

  REX_SETTING(std::string, driver, "sdl3",
              "Audio driver, none for silence in an app that does not require audio", kInitOnly);
  REX_SETTING(bool, mute, false, "Mute the audio output");
  REX_SETTING(bool, mute_unfocused, false, "Mute while the window does not have focus");
  REX_SETTING(f64, gain, 1.0, "Output gain, 1 is unity", Range{0.0, 4.0});
  REX_SETTING(f64, center, 1.0, "Center level on a surround device", Range{0.0, 2.0});
  REX_SETTING(f64, surround, 1.0, "Surround level on a surround device", Range{0.0, 2.0});
  REX_SETTING(f64, lfe, 1.0, "LFE level on a surround device", Range{0.0, 2.0});
  REX_SETTING(std::string, output_device, "",
              "Output device by its name as the system lists it (\"Speakers (Realtek(R) Audio)\"); "
              "empty or \"default\": the system's default output, followed when it changes. A name "
              "not found plays on the default one",
              kInitOnly);
  REX_SETTING(
      std::string, channels, "auto",
      "auto: a title's 5.1 to a device of more than two channels, folded to stereo for the "
      "others; stereo: always folded to stereo (as force_stereo); mono: folded, then the same "
      "sound on both sides (one earphone, one speaker)",
      kInitOnly);
  REX_SETTING(i32, volume, 100,
              "The player's volume in percent, a factor of gain; above 100 the loudest moments can clip",
              Range{0, 200});
  REX_SETTING(
      bool, wasapi_exclusive, false,
      "Windows: the sound through WASAPI in exclusive mode on the output device, a few "
      "milliseconds ahead (wasapi_exclusive_buffer_ms), past the system's audio engine: much "
      "less delay on most devices, and other programs cannot play on it meanwhile. 48 kHz "
      "stereo. The shared output when the device refuses",
      kInitOnly);
  REX_SETTING(
      u32, wasapi_exclusive_buffer_ms, 10,
      "wasapi_exclusive: the sound kept in the device's buffer, in milliseconds: less is "
      "less delay, too little and a device that takes its sound in larger blocks plays gaps",
      Range{2, 50}, kInitOnly);
  REX_SETTING(u32, wasapi_exclusive_queue, 0,
              "wasapi_exclusive: a title's frames (5.3 ms each) a stream queues, in place of "
              "max_queued_frames (0: the same): the exclusive output takes them steadily, so 2 is "
              "about 10 ms less delay than 4",
              Range{0, 64}, kInitOnly);
  REX_SETTING(bool, force_stereo, false,
              "Open the device with 2 channels and fold the mix to stereo", kInitOnly);
  REX_SETTING(f64, peak_limit, 0.0, "Silence a stream that stays above this peak, 0 is off",
              Range{0.0, 8.0});
  REX_SETTING(u32, max_queued_frames, 8, "Frames a stream may queue", Range{4, 64}, kLockedInGame);
  REX_SETTING(u32, callback_min_interval_us, 0,
              "Least time from the start of a title's render callback to the start of its next "
              "call, in microseconds, 0 to call it as soon as a frame is free. The console calls "
              "it every 5333 us; the device frees frames in bursts",
              Range{0, 5000});
  REX_SETTING(bool, thread_priority, false,
              "The audio threads (the audio worker, which runs a title's sound callback, and the "
              "XMA decoder) in Windows' multimedia class \"Pro Audio\", as the sound device's own "
              "thread: a busy PC holds them up less, and their lateness is what leaves the sound "
              "behind (silence, lost blocks). Off: normal priority",
              kInitOnly);
  REX_SETTING(
      bool, keep_time, false,
      "The sound keeps real time when a title's audio comes late: each frame of silence the "
      "device plays for want of the title's (its audio thread held up longer than the queue "
      "lasts) is made up by dropping one of the title's next frames while the device has "
      "others of them to play, a short skip instead of the sound staying that much behind (a "
      "music game's notes do not wait). Off: the silence delays the rest of the sound");
  REX_SETTING(
      bool, keep_time_device_gaps, true,
      "With keep_time: a gap in the device's own output is made up too. When the device's "
      "call comes late and the device runs dry, it plays the gap and then the title's sound, "
      "late by that much for good, though no frame was missing from the queue. The frames "
      "given to the device are compared with the time that passed, and when they fall "
      "behind and stay behind (4 ms or more from one 1.5 s window to the next), as many of "
      "the title's next frames are dropped");
  REX_SETTING(std::string, usb_microphone_1, "",
              "Recording device that answers for the title's USB microphone 1: a device's name as "
              "the system lists it, \"default\" for the system's default recording device, empty "
              "for none");
  REX_SETTING(
      std::string, usb_microphone_2, "",
      "Recording device that answers for the title's USB microphone 2, as usb_microphone_1");
  REX_SETTING(i32, usb_microphone_1_channel, 0,
              "The channel of microphone 1's recording device the title hears: 0 = all of them "
              "mixed, 1 = the first (an interface's input 1), 2 = the second, ...",
              Range{0, 8});
  REX_SETTING(i32, usb_microphone_2_channel, 0,
              "The channel of microphone 2's recording device the title hears, as "
              "usb_microphone_1_channel",
              Range{0, 8});
  REX_SETTING(f64, usb_microphone_1_gain, 0.0,
              "Gain applied to microphone 1's recording, in dB (negative: quieter)",
              Range{-40.0, 20.0});
  REX_SETTING(f64, usb_microphone_2_gain, 0.0,
              "Gain applied to microphone 2's recording, in dB (negative: quieter)",
              Range{-40.0, 20.0});
  REX_SETTING(bool, usb_microphone_raw, true,
              "Record the microphones without the system's processing of a voice (automatic gain, "
              "noise suppression, echo cancellation: a raw stream where the driver offers one), as "
              "a title's pitch detector expects");
};

/**
 * Mixes the open streams. For every period the device asks for, the mix takes one frame from every
 * open stream and applies the player's settings. A stream with nothing queued adds silence. With no
 * driver the mix runs on a timer, so every stream receives its frame played callbacks.
 *
 * A sample that is not finite becomes silence. With apu.peak_limit above 0, a stream whose peak
 * stays above it for two periods ramps to silence until a frame comes back under it.
 */
REX_DECLARE_INTERFACE(IAudioSystem, 7)
  static constexpr u32 kMaxStreams = 8;

  virtual AudioSettings& GetSettings() = 0;

  /**
   * @param on_frame_played Called on the mixing thread once for every frame the mix took from this
   *        stream. It must not block or call back into the system.
   *
   * @return The stream, or an error when kMaxStreams are open.
   */
  [[nodiscard]] virtual Result<AudioStreamID> OpenStream(
      MoveOnlyFunction<void()> on_frame_played) = 0;

  /**
   * Closes a stream. Queued frames are discarded. Returns after the stream's last callback.
   */
  virtual void CloseStream(AudioStreamID stream) = 0;

  /**
   * Queues a copy of a frame. Never waits for the device.
   *
   * @return Ok, or an error when the stream is unknown or holds max_queued_frames.
   */
  [[nodiscard]] virtual Result<void> Submit(AudioStreamID stream, AudioFrame frame) = 0;

  /**
   * Reports whether a stream owes frames for silence the device played (keep_time): its next
   * frames are dropped as they come, and its title should be asked for them without delay.
   */
  virtual bool IsCatchingUp(AudioStreamID stream) const = 0;

  /**
   * Returns the channel count the device plays. It is fixed before any title launches. The count is
   * 6 or 2, and 2 with no driver.
   */
  virtual u32 GetOutputChannels() const = 0;

  /**
   * Returns the frames a stream may queue: max_queued_frames, or what the device's output asks for
   * (wasapi_exclusive_queue). It is fixed before any title launches.
   */
  virtual u32 GetQueuedFrames() const = 0;

  /**
   * @return A snapshot of the audio counters.
   */
  virtual AudioStats GetStats() const = 0;

  /** Notifies the mix whether the window has focus. The UI system calls it. */
  virtual void SetFocused(bool focused) = 0;

  /** Returns the names of the host's recording devices, empty without a driver that records. */
  virtual std::vector<std::string> ListRecordingDevices() = 0;

  /**
   * Opens a recording from a host recording device (a title's USB microphone).
   *
   * @return The recording, started, or an error.
   */
  [[nodiscard]] virtual Result<std::unique_ptr<IAudioRecording>> OpenRecording(
      RecordingConfig config) = 0;
};

}  // namespace rex::apu
