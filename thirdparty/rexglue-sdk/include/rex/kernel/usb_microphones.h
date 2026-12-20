/**
 * @file        rex/kernel/usb_microphones.h
 * @brief       The title's USB microphones, answered with the host's recording devices
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/types.h>

namespace rex::kernel {

/**
 * The XDK's USB microphone library (the USB Audio Class microphones of Guitar Hero and Rock Band)
 * finds a microphone with XamUserGetDeviceContext(index, kDeviceType) and drives it with the
 * kernel's MicDeviceRequest. apu.usb_microphone_1 and apu.usb_microphone_2 give the title's
 * microphones 1 and 2 a recording device of the host each. The kernel gives XAM this view of them.
 */
class IUsbMicrophones {
 public:
  /** XamUserGetDeviceContext's device type for a USB microphone. */
  static constexpr u32 kDeviceType = 4;

  enum class Presence : u8 {
    kNotConfigured, /**< No recording device answers for it: XAM goes on as without. */
    kConnected,
    kDisconnected, /**< Configured, its recording device absent now. */
  };

  /**
   * Returns a microphone's presence and, while it is connected, its device context: its class (a
   * microphone) and its handle. Any thread.
   *
   * @param index The microphone, 0 or 1.
   * @param out_context Receives the context while connected.
   */
  virtual Presence GetMicrophoneContext(u32 index, u32* out_context) = 0;

 protected:
  ~IUsbMicrophones() = default;
};

}  // namespace rex::kernel
