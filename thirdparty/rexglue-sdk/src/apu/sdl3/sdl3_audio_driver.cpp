#include "apu/sdl3/sdl3_audio_driver.h"

#include <rex/platform.h>
#if REX_PLATFORM_WIN32
#include "apu/sdl3/wasapi_exclusive.h"
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include <rex/apu/audio_driver.h>
#include <rex/logging/log_category.h>
#include <rex/platform/perf.h>
#include <rex/driver.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace rex::apu::sdl3 {

namespace {

std::unique_ptr<IDriver> CreateDriver() {
  return std::make_unique<SDL3AudioDriver>();
}

void SDLCALL OnPull(void* userdata, SDL_AudioStream* stream, int additional_amount, int) {
  static_cast<SDL3AudioDriver*>(userdata)->Pull(stream, additional_amount);
}

/** The playback device a name gives, the default one for an empty name, "default" or none found. */
SDL_AudioDeviceID FindPlaybackDevice(const std::string& device) {
  if (device.empty() || device == "default") {
    return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
  }
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
  SDL_AudioDeviceID found = 0;
  for (int i = 0; ids && i < count; ++i) {
    const char* name = SDL_GetAudioDeviceName(ids[i]);
    if (name && device == name) {
      found = ids[i];
      break;
    }
  }
  SDL_free(ids);
  if (!found) {
    REXAPU_WARN("apu.output_device '{}' is not found, the default output plays", device);
    return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
  }
  return found;
}

/** The recording device a name gives, 0 when the system has none of that name. */
SDL_AudioDeviceID FindRecordingDevice(const std::string& device) {
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioRecordingDevices(&count);
  SDL_AudioDeviceID found = 0;
  if (device == "default") {
    found = count > 0 ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : 0;
  } else {
    for (int i = 0; ids && i < count; ++i) {
      const char* name = SDL_GetAudioDeviceName(ids[i]);
      if (name && device == name) {
        found = ids[i];
        break;
      }
    }
  }
  SDL_free(ids);
  return found;
}

/** A recording through an SDL audio stream bound to a recording device. */
class SDL3Recording final : public IAudioRecording {
 public:
  explicit SDL3Recording(MoveOnlyFunction<void()> on_recorded)
      : on_recorded_(std::move(on_recorded)) {}
  ~SDL3Recording() override {
    if (stream_) {
      SDL_DestroyAudioStream(stream_);
    }
  }

  Result<void> Open(SDL_AudioDeviceID device, u32 rate, bool raw) {
    SDL_AudioSpec device_spec = {};
    int device_frames = 0;
    if (!SDL_GetAudioDeviceFormat(device, &device_spec, &device_frames)) {
      device_spec.channels = 1;
    }
    channels_ = static_cast<u32>(std::clamp(device_spec.channels, 1, 8));
    // The device's own channels, so that one of them can be taken alone (a microphone on one
    // input of an interface); SDL converts the format and the rate.
    SDL_AudioSpec spec = {};
    spec.format = SDL_AUDIO_S16;
    spec.channels = static_cast<int>(channels_);
    spec.freq = static_cast<int>(rate);
    // The raw stream (WASAPI's AUDCLNT_STREAMOPTIONS_RAW) only for this device: SDL reads the
    // hint when it opens one, and the output keeps the system's processing.
    const char* previous = SDL_GetHint(SDL_HINT_AUDIO_DEVICE_RAW_STREAM);
    const std::string previous_value = previous ? previous : "";
    if (raw) {
      SDL_SetHint(SDL_HINT_AUDIO_DEVICE_RAW_STREAM, "1");
    }
    stream_ = SDL_OpenAudioDeviceStream(device, &spec, &OnRecorded, this);
    if (raw) {
      if (previous) {
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_RAW_STREAM, previous_value.c_str());
      } else {
        SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_RAW_STREAM);
      }
    }
    if (!stream_) {
      return Err(ErrorCategory::kPlatform,
                 std::format("SDL_OpenAudioDeviceStream() failed: {}", SDL_GetError()));
    }
    const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_));
    name_ = name ? name : "";
    SDL_ResumeAudioStreamDevice(stream_);
    REXAPU_INFO("Recording from {} ({} Hz, {} channels, {} frames a period){}", name_,
                device_spec.freq, channels_, device_frames, raw ? ", raw" : "");
    return Ok();
  }

  u32 GetChannels() const override { return channels_; }
  const std::string& GetDeviceName() const override { return name_; }

  u32 GetAvailableFrames() override {
    const int bytes = SDL_GetAudioStreamAvailable(stream_);
    return bytes > 0 ? static_cast<u32>(bytes) / (2 * channels_) : 0;
  }

  u32 Read(std::span<i16> samples) override {
    const u32 frames = static_cast<u32>(samples.size()) / channels_;
    if (frames == 0) {
      return 0;
    }
    const int got =
        SDL_GetAudioStreamData(stream_, samples.data(), static_cast<int>(frames * 2 * channels_));
    return got > 0 ? static_cast<u32>(got) / (2 * channels_) : 0;
  }

  void SetRate(u32 rate) override {
    SDL_AudioSpec spec = {};
    spec.format = SDL_AUDIO_S16;
    spec.channels = static_cast<int>(channels_);
    spec.freq = static_cast<int>(rate);
    SDL_SetAudioStreamFormat(stream_, nullptr, &spec);
    SDL_ClearAudioStream(stream_);
  }

 private:
  static void SDLCALL OnRecorded(void* userdata, SDL_AudioStream*, int, int) {
    auto* self = static_cast<SDL3Recording*>(userdata);
    if (self->on_recorded_) {
      self->on_recorded_();
    }
  }

  MoveOnlyFunction<void()> on_recorded_;
  SDL_AudioStream* stream_ = nullptr;
  u32 channels_ = 1;
  std::string name_;
};

constexpr std::array<DriverRegistration, 1> kDrivers = {
    DriverRegistration{DriverType::kAudio, "sdl3", {}, &CreateDriver}};

}  // namespace

SDL3AudioDriver::SDL3AudioDriver() = default;

SDL3AudioDriver::~SDL3AudioDriver() {
  CloseDevice();
}

std::string_view SDL3AudioDriver::GetName() const {
  return "sdl3";
}

Result<void> SDL3AudioDriver::Initialize(IDriverContext& context) {
  context_ = &context;
  Result<void> result = Ok();
  const Result<void> ran = context.RunOnUIThread([&result] {
    SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "playback");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
      result = Err(ErrorCategory::kPlatform,
                   std::format("SDL_InitSubSystem(SDL_INIT_AUDIO) failed: {}", SDL_GetError()));
    }
  });
  if (!ran) {
    return ran;
  }
  return result;
}

void SDL3AudioDriver::Shutdown() {
  CloseDevice();
  if (context_) {
    if (const auto quit = context_->RunOnUIThread([] { SDL_QuitSubSystem(SDL_INIT_AUDIO); });
        !quit) {
      REXAPU_WARN("SDL audio was not stopped, {}", quit.error().message);
    }
    context_ = nullptr;
  }
}

std::string SDL3AudioDriver::ReadSetting(std::string_view name) const {
  if (context_) {
    if (auto setting = context_->GetSettingsRegistry().Find(name)) {
      return (*setting)->GetText();
    }
  }
  return {};
}

Result<u32> SDL3AudioDriver::OpenDevice(u32 channels, AudioFill fill) {
  CloseDevice();
  fill_ = std::move(fill);
  const std::string device_name = ReadSetting("apu.output_device");
#if REX_PLATFORM_WIN32
  if (ReadSetting("apu.wasapi_exclusive") == "true") {
    u32 buffer_ms = 10;
    u32 queue = 0;
    const std::string buffer_text = ReadSetting("apu.wasapi_exclusive_buffer_ms");
    const std::string queue_text = ReadSetting("apu.wasapi_exclusive_queue");
    std::from_chars(buffer_text.data(), buffer_text.data() + buffer_text.size(), buffer_ms);
    std::from_chars(queue_text.data(), queue_text.data() + queue_text.size(), queue);
    if (auto opened = WasapiExclusiveOutput::Open(device_name, buffer_ms, fill_)) {
      exclusive_ = std::move(*opened);
      exclusive_queue_ = queue >= 2 ? queue : 0;
      channels_ = 2;
      return channels_;
    } else {
      REXAPU_WARN("apu.wasapi_exclusive: {}, the shared output plays", opened.error().message);
    }
  }
#endif
  const SDL_AudioDeviceID output = FindPlaybackDevice(device_name);
  SDL_AudioSpec spec = {};
  spec.freq = static_cast<int>(kAudioSampleRate);
  spec.format = SDL_AUDIO_F32;
  spec.channels = static_cast<int>(channels);
  channels_ = channels;
  stream_ = SDL_OpenAudioDeviceStream(output, &spec, &OnPull, this);
  if (!stream_) {
    channels_ = 0;
    return Err<u32>(ErrorCategory::kPlatform,
                    std::format("SDL_OpenAudioDeviceStream() failed: {}", SDL_GetError()));
  }
  SDL_AudioSpec device = {};
  if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &device, nullptr) &&
      device.channels <= 2 && channels > 2) {
    SDL_DestroyAudioStream(stream_);
    spec.channels = 2;
    channels_ = 2;
    stream_ = SDL_OpenAudioDeviceStream(output, &spec, &OnPull, this);
    if (!stream_) {
      channels_ = 0;
      return Err<u32>(ErrorCategory::kPlatform,
                      std::format("SDL_OpenAudioDeviceStream() stereo failed: {}", SDL_GetError()));
    }
  }
  if (!SDL_ResumeAudioStreamDevice(stream_)) {
    const std::string why = SDL_GetError();
    CloseDevice();
    return Err<u32>(ErrorCategory::kPlatform,
                    std::format("SDL_ResumeAudioStreamDevice() failed: {}", why));
  }
  const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_));
  REXAPU_INFO("Playing on {} ({} channels)", name ? name : "the default output", channels_);
  return channels_;
}

void SDL3AudioDriver::CloseDevice() {
#if REX_PLATFORM_WIN32
  exclusive_.reset();
  exclusive_queue_ = 0;
#endif
  if (stream_) {
    SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
  }
  channels_ = 0;
  fill_ = nullptr;
}

bool SDL3AudioDriver::IsDeviceLost() const {
#if REX_PLATFORM_WIN32
  if (exclusive_) {
    exclusive_->LogUnderruns();
    return exclusive_->IsLost();
  }
#endif
  return stream_ && SDL_GetAudioStreamDevice(stream_) == 0;
}

u32 SDL3AudioDriver::GetQueuedFrames() const {
#if REX_PLATFORM_WIN32
  if (exclusive_) {
    return exclusive_queue_;
  }
#endif
  return 0;
}

std::vector<std::string> SDL3AudioDriver::ListRecordingDevices() {
  std::vector<std::string> names;
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioRecordingDevices(&count);
  for (int i = 0; ids && i < count; ++i) {
    if (const char* name = SDL_GetAudioDeviceName(ids[i])) {
      names.emplace_back(name);
    }
  }
  SDL_free(ids);
  return names;
}

Result<std::unique_ptr<IAudioRecording>> SDL3AudioDriver::OpenRecording(RecordingConfig config) {
  const SDL_AudioDeviceID device = FindRecordingDevice(config.device);
  if (!device) {
    return Err<std::unique_ptr<IAudioRecording>>(
        ErrorCategory::kNotFound, std::format("no recording device named {}", config.device));
  }
  auto recording = std::make_unique<SDL3Recording>(std::move(config.on_recorded));
  if (auto opened = recording->Open(device, config.rate, config.raw); !opened) {
    return Err<std::unique_ptr<IAudioRecording>>(opened.error());
  }
  return std::unique_ptr<IAudioRecording>(std::move(recording));
}

void SDL3AudioDriver::Pull(SDL_AudioStream* stream, int additional_amount) {
  const u32 samples = static_cast<u32>(std::max(additional_amount, 0)) / sizeof(f32);
  const u32 count = samples - samples % channels_;
  if (count == 0 || !fill_) {
    return;
  }
  scratch_.resize(count);
  fill_(std::span<f32>(scratch_.data(), count), channels_);
  SDL_PutAudioStreamData(stream, scratch_.data(), static_cast<int>(count * sizeof(f32)));
}

std::string_view SDL3AudioProvider::GetName() const {
  return "rexapu-sdl3";
}

Result<void> SDL3AudioProvider::Connect(IInterfaceFactory&) {
  rex::memory::SetTagName(rex::apu::kAPU, "APU");
  for (const char* name : {"audio_frame_latency_us", "buffer_queue_depth"}) {
    if (auto counter = rex::platform::RegisterCounter(name); !counter) {
      REXAPU_WARN("{}", counter.error().message);
    }
  }
  return Ok();
}

void SDL3AudioProvider::Disconnect() {}

Result<void> SDL3AudioProvider::Init() {
  return Ok();
}

void SDL3AudioProvider::Shutdown() {}

std::span<const DriverRegistration> SDL3AudioProvider::GetDrivers() const {
  return kDrivers;
}

}  // namespace rex::apu::sdl3

REX_DECLARE_MODULE(rex::apu::sdl3::SDL3AudioProvider)
