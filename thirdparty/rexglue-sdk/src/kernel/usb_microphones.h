/**
 * @file        kernel/usb_microphones.h
 * @brief       The title's USB microphones, answered with the host's recording devices (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#include <rex/apu/audio_system.h>
#include <rex/kernel/types/status.h>
#include <rex/kernel/usb_microphones.h>
#include <rex/platform/sync.h>
#include <rex/result.h>
#include <rex/types.h>
#include <rex/utility.h>

namespace rex::kernel {

class TitleRuntime;

/**
 * MicDeviceRequest: a request block with a code, the device's handle, the code's arguments and a
 * completion routine the kernel calls when the request ends, from a thread of its own, as the
 * console's USB stack does: the state (code 0, answered in place), open (1), the volume control's
 * transfers (2), the sample rate (4), reads of 1 ms packets (7) and the rates (8). A read ends when
 * the recording device has recorded its packets, 16-bit little-endian; what the title did not ask
 * for in time is dropped down to two reads' worth (at least 40 ms kept). The volume control is
 * fixed (its range is 0 to 0 dB): the player's gain is apu.usb_microphone_N_gain. Nothing runs
 * while no microphone is configured.
 */
class UsbMicrophones final : public NonCopyable {
 public:
  static constexpr u32 kCount = 2;

  UsbMicrophones(TitleRuntime& runtime, rex::apu::IAudioSystem& audio);
  ~UsbMicrophones();

  /** Reads the settings and starts the worker thread if a microphone is configured. */
  [[nodiscard]] Result<void> Setup();

  /** Stops the worker thread and closes the recordings. */
  void Shutdown();

  /** See IUsbMicrophones::GetMicrophoneContext. */
  IUsbMicrophones::Presence GetContext(u32 index, u32* out_context);

  /**
   * MicDeviceRequest.
   *
   * @return X_STATUS_PENDING when the completion routine will be called, else the request's end.
   */
  X_STATUS Request(u32 request_ptr);

 private:
  struct Pending {
    u32 request_ptr = 0;
    u32 slot = 0;
    u16 code = 0;
    u32 routine = 0; /**< The completion routine when it was queued. */
  };

  struct Slot {
    u32 index = 0;
    std::string device; /**< The setting's value: a device's name, or "default". */
    u32 channel = 0;    /**< 0 = the device's channels mixed, n = channel n only. */
    f32 gain = 1.0f;    /**< apu.usb_microphone_N_gain, as a factor. */
    bool configured = false;
    bool present = false;
    u16 handle = 0;
    bool open = false;
    u32 rate = 48000;
    u32 packet_bytes = 96;
    i16 volume = 0;   /**< 1/256 dB, as the title set it. */
    u32 level_ms = 0; /**< Read since the open, up to the level's report. */
    i32 level_peak = 0;
    std::unique_ptr<rex::apu::IAudioRecording> recording;
    std::deque<u32> reads;
  };

  void WorkerMain();
  void RefreshPresence();
  bool OpenRecording(Slot& slot);
  void Complete(const Pending& pending);
  bool CompleteRead(Slot& slot, std::unique_lock<std::mutex>& lock);
  void CallCompletion(u32 request_ptr, X_STATUS status, u32 statuses_ptr, u32 lengths_ptr);
  X_STATUS Control(Slot& slot, u32 request_ptr);
  u8* Translate(u32 address) const;

  TitleRuntime& runtime_;
  rex::apu::IAudioSystem& audio_;
  bool enabled_ = false;
  bool raw_ = true;

  std::mutex mutex_;
  std::array<Slot, kCount> slots_;
  std::deque<Pending> pending_;
  u16 next_handle_ = 1;
  bool stale_logged_ = false;
  u32 packet_statuses_ptr_ = 0;
  u32 packet_lengths_ptr_ = 0;

  std::atomic<bool> worker_running_{false};
  std::unique_ptr<platform::Event> work_event_;
  X_HANDLE worker_thread_ = 0;
};

}  // namespace rex::kernel
