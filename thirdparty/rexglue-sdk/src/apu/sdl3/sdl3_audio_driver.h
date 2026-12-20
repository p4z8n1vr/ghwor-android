/**
 * @file        apu/sdl3/sdl3_audio_driver.h
 * @brief       The SDL3 audio driver and the rexapu-sdl3 provider (private to the module)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include <rex/apu/audio_driver.h>
#include <rex/platform.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/driver_module.h>

struct SDL_AudioStream;

namespace rex::apu::sdl3 {

class WasapiExclusiveOutput;

/**
 * Plays through one SDL3 audio stream bound to a playback device (apu.output_device), or on
 * Windows through the device held in exclusive mode (apu.wasapi_exclusive).
 */
class SDL3AudioDriver final : public IAudioDriver {
 public:
  SDL3AudioDriver();
  ~SDL3AudioDriver() override;

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Initialize(IDriverContext& context) override;
  void Shutdown() override;

  [[nodiscard]] Result<u32> OpenDevice(u32 channels, AudioFill fill) override;
  void CloseDevice() override;
  bool IsDeviceLost() const override;
  u32 GetQueuedFrames() const override;
  std::vector<std::string> ListRecordingDevices() override;
  [[nodiscard]] Result<std::unique_ptr<IAudioRecording>> OpenRecording(
      RecordingConfig config) override;

  /** Runs on the SDL audio thread when the stream needs more data. */
  void Pull(SDL_AudioStream* stream, int additional_amount);

 private:
  /** A setting's value as text, empty when it is not registered. */
  std::string ReadSetting(std::string_view name) const;

  IDriverContext* context_ = nullptr;
#if REX_PLATFORM_WIN32
  /** apu.wasapi_exclusive: the device held in exclusive mode, in place of the SDL stream. */
  std::unique_ptr<WasapiExclusiveOutput> exclusive_;
  u32 exclusive_queue_ = 0;
#endif
  SDL_AudioStream* stream_ = nullptr;
  u32 channels_ = 0;
  AudioFill fill_;
  std::vector<f32> scratch_;
};

/** The module that registers the SDL3 audio driver under the name "sdl3". */
class SDL3AudioProvider final : public IModule, public IDriverModule {
 public:
  REX_MODULE_SERVES(::rex::IDriverModule)

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Connect(IInterfaceFactory& factory) override;
  void Disconnect() override;
  [[nodiscard]] Result<void> Init() override;
  void Shutdown() override;
  IInterface* QueryInterface(std::string_view name, u32 version) override {
    return FindModuleInterface<IDriverModule>(*this, name, version);
  }
  std::span<const DriverRegistration> GetDrivers() const override;
};

}  // namespace rex::apu::sdl3
