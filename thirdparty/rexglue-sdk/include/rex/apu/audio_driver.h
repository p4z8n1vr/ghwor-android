/**
 * @file        apu/audio_driver.h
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
#include <vector>

#include <rex/driver.h>
#include <rex/memory/host.h>
#include <rex/result.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::apu {

/** The tag of audio emulation and the audio drivers. The audio provider names it "APU". */
inline constexpr memory::Tag kAPU{4};

/** A submitted frame holds 6 channels one after another, 256 samples each at 48 kHz. */
inline constexpr u32 kAudioFrameChannels = 6;
inline constexpr u32 kAudioChannelSamples = 256;
inline constexpr u32 kAudioSampleRate = 48000;
inline constexpr u32 kAudioFrameSamples = kAudioFrameChannels * kAudioChannelSamples;

/**
 * Fills the samples the device is about to play. The device calls it from its own thread.
 *
 * @param samples Interleaved 48 kHz f32 in host byte order, written in full.
 */
using AudioFill = MoveOnlyFunction<void(std::span<f32> samples, u32 channels)>;

/** An audio device that pulls samples through its AudioFill. The mix thread makes the calls. */
/**
 * A recording from one of the host's recording devices, such as the one that answers for a title's
 * USB microphone. 16-bit frames in the device's own channels, at the rate asked for. Any thread,
 * one at a time.
 */
class IAudioRecording {
 public:
  virtual ~IAudioRecording() = default;

  /** Returns the channels of each frame, the device's own. */
  virtual u32 GetChannels() const = 0;

  /** Returns the name of the device opened. */
  virtual const std::string& GetDeviceName() const = 0;

  /** Returns the frames recorded and not read yet. */
  virtual u32 GetAvailableFrames() = 0;

  /**
   * Reads whole frames, interleaved.
   *
   * @return The frames read.
   */
  virtual u32 Read(std::span<i16> samples) = 0;

  /** Changes the rate of the frames, dropping what was recorded. */
  virtual void SetRate(u32 rate) = 0;
};

/** How to open a recording. */
struct RecordingConfig {
  std::string device; /**< A device's name as the system lists it, or "default". */
  u32 rate = 48000;
  /** Without the system's processing of a voice (automatic gain, noise suppression), if offered. */
  bool raw = true;
  /** Called on the driver's thread when frames arrive. It must not block. */
  MoveOnlyFunction<void()> on_recorded;
};

class IAudioDriver : public IDriver {
 public:
  /**
   * Opens the default output device and starts it playing.
   *
   * @param channels The channel count wanted, 6 or 2.
   * @param fill Called for every buffer the device needs. It stays valid until CloseDevice returns.
   * @return The channel count the device plays, 6 or 2, or an error when no device opens.
   */
  [[nodiscard]] virtual Result<u32> OpenDevice(u32 channels, AudioFill fill) = 0;

  /** Closes the device. Returns once no call to the fill is running and none starts again. */
  virtual void CloseDevice() = 0;

  virtual bool IsDeviceLost() const = 0;

  /**
   * Returns the frames a stream should queue for the device opened, 0 for apu.max_queued_frames.
   * An output that takes its frames steadily needs fewer than one that takes them in bursts.
   */
  virtual u32 GetQueuedFrames() const { return 0; }

  /** Returns the names of the host's recording devices, empty without recording. */
  virtual std::vector<std::string> ListRecordingDevices() { return {}; }

  /**
   * Opens a recording from a host recording device, started.
   *
   * @return The recording, or an error when the device is absent or the driver does not record.
   */
  [[nodiscard]] virtual Result<std::unique_ptr<IAudioRecording>> OpenRecording(
      RecordingConfig config) {
    static_cast<void>(config);
    return Err<std::unique_ptr<IAudioRecording>>(ErrorCategory::kNotImplemented,
                                                 "the audio driver does not record");
  }
};

}  // namespace rex::apu
