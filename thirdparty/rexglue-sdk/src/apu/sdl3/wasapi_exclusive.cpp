/**
 * @file        apu/sdl3/wasapi_exclusive.cpp
 * @brief       The sound through WASAPI in exclusive mode (Windows), an output of the SDL3 driver
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#include "apu/sdl3/wasapi_exclusive.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <future>
#include <span>
#include <string>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/platform/thread.h>

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

namespace rex::apu::sdl3 {

using Microsoft::WRL::ComPtr;

namespace {

constexpr u32 kRate = kAudioSampleRate;

// KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT (ksmedia.h's need ksuser.lib or INITGUID).
constexpr GUID kSubtypePcm = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubtypeFloat = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

// PKEY_Device_FriendlyName (functiondiscoverykeys_devpkey.h needs propkeydef.h's macros).
constexpr PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

/** A sample format tried, best first: the container's bits, the valid bits, float or integer. */
struct SampleFormat {
  WORD container;
  WORD valid;
  bool is_float;
  const char* name;
};
constexpr SampleFormat kFormats[] = {
    {32, 32, true, "32-bit float"}, {32, 32, false, "32-bit"}, {32, 24, false, "24-bit in 32"},
    {24, 24, false, "24-bit"},      {16, 16, false, "16-bit"},
};

WAVEFORMATEXTENSIBLE MakeFormat(const SampleFormat& sample) {
  WAVEFORMATEXTENSIBLE format = {};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = 2;
  format.Format.nSamplesPerSec = kRate;
  format.Format.wBitsPerSample = sample.container;
  format.Format.nBlockAlign = static_cast<WORD>(2 * sample.container / 8);
  format.Format.nAvgBytesPerSec = kRate * format.Format.nBlockAlign;
  format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  format.Samples.wValidBitsPerSample = sample.valid;
  format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  format.SubFormat = sample.is_float ? kSubtypeFloat : kSubtypePcm;
  return format;
}

/** Writes one sample in the device's format. */
void WriteSample(u8*& out, f32 value, const SampleFormat& sample) {
  value = std::clamp(value, -1.0f, 1.0f);
  if (sample.is_float) {
    std::memcpy(out, &value, 4);
  } else if (sample.container == 32) {
    const i32 v = static_cast<i32>(std::lround(static_cast<f64>(value) * 2147483647.0));
    std::memcpy(out, &v, 4);
  } else if (sample.container == 24) {
    const i32 v = static_cast<i32>(std::lround(static_cast<f64>(value) * 8388607.0));
    out[0] = static_cast<u8>(v);
    out[1] = static_cast<u8>(v >> 8);
    out[2] = static_cast<u8>(v >> 16);
  } else {
    const i16 v = static_cast<i16>(std::lround(static_cast<f64>(value) * 32767.0));
    std::memcpy(out, &v, 2);
  }
  out += sample.container / 8;
}

std::string ToUTF8(const wchar_t* text) {
  if (!text) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string result(size > 0 ? static_cast<size_t>(size - 1) : 0, '\0');
  if (size > 1) {
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
  }
  return result;
}

/** An endpoint's name as the system shows it (SDL's devices have the same names). */
std::string FriendlyName(IMMDevice* device) {
  std::string text;
  ComPtr<IPropertyStore> properties;
  if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
    PROPVARIANT name;
    PropVariantInit(&name);
    if (SUCCEEDED(properties->GetValue(kFriendlyName, &name)) && name.vt == VT_LPWSTR) {
      text = ToUTF8(name.pwszVal);
    }
    PropVariantClear(&name);
  }
  return text;
}

i64 NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

struct WasapiExclusiveOutput::Device {
  ComPtr<IAudioClient> client;
  ComPtr<IAudioRenderClient> render;
  u32 buffer_frames = 0; /**< The device's buffer. */
  u32 target_frames = 0; /**< Kept in it (apu.wasapi_exclusive_buffer_ms). */
  SampleFormat sample = kFormats[0];

  ~Device() {
    if (client) {
      client->Stop();
    }
  }
};

Result<std::unique_ptr<WasapiExclusiveOutput>> WasapiExclusiveOutput::Open(
    const std::string& device_name, u32 buffer_ms, AudioFill& fill) {
  std::unique_ptr<WasapiExclusiveOutput> output(new WasapiExclusiveOutput());
  output->fill_ = &fill;
  output->buffer_ms_ = std::clamp<u32>(buffer_ms, 2, 50);
  output->device_name_ = device_name;
  std::promise<std::string> opened;
  std::future<std::string> result = opened.get_future();
  WasapiExclusiveOutput* self = output.get();
  output->thread_ =
      std::thread([self, opened = std::move(opened)]() mutable { self->Run(opened); });
  if (std::string error = result.get(); !error.empty()) {
    output->thread_.join();
    return Err<std::unique_ptr<WasapiExclusiveOutput>>(ErrorCategory::kPlatform, std::move(error));
  }
  return output;
}

WasapiExclusiveOutput::~WasapiExclusiveOutput() {
  stop_ = true;
  if (thread_.joinable()) {
    thread_.join();
  }
}

void WasapiExclusiveOutput::LogUnderruns() {
  const u32 underruns = underruns_.load(std::memory_order_relaxed);
  if (underruns == underruns_logged_) {
    return;
  }
  const i64 now = NowMs();
  if (now - underruns_logged_at_ms_ >= 10000) {
    REXAPU_WARN(
        "apu.wasapi_exclusive: the device's buffer ran empty ({} times so far): a larger "
        "apu.wasapi_exclusive_buffer_ms may be needed",
        underruns);
    underruns_logged_ = underruns;
    underruns_logged_at_ms_ = now;
  }
}

void WasapiExclusiveOutput::Run(std::promise<std::string>& opened) {
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  // As the sound device's own thread: Windows' multimedia class "Pro Audio".
  static_cast<void>(platform::RaiseCurrentThreadForAudio());
  Device device;
  HRESULT hr = E_FAIL;
  const char* step = "the default output device";
  std::string name;
  [&] {
    ComPtr<IMMDeviceEnumerator> enumerator;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) {
      return;
    }
    // The player's output (apu.output_device) among the active ones, else the default one.
    ComPtr<IMMDevice> endpoint;
    if (!device_name_.empty() && device_name_ != "default") {
      ComPtr<IMMDeviceCollection> devices;
      UINT count = 0;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) &&
          SUCCEEDED(devices->GetCount(&count))) {
        for (UINT i = 0; i < count && !endpoint; ++i) {
          ComPtr<IMMDevice> candidate;
          if (SUCCEEDED(devices->Item(i, &candidate)) &&
              FriendlyName(candidate.Get()) == device_name_) {
            endpoint = candidate;
          }
        }
      }
      if (!endpoint) {
        REXAPU_WARN("apu.output_device '{}' is not found, the default output in exclusive mode",
                    device_name_);
      } else {
        step = "the chosen output device";
      }
    }
    if (!endpoint) {
      hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint);
      if (FAILED(hr)) {
        return;
      }
    }
    name = FriendlyName(endpoint.Get());
    step = "exclusive mode";
    hr = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &device.client);
    if (FAILED(hr)) {
      return;
    }
    step = "a format (48 kHz stereo)";
    WAVEFORMATEXTENSIBLE format = {};
    hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
    for (const SampleFormat& sample : kFormats) {
      format = MakeFormat(sample);
      if (device.client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr) ==
          S_OK) {
        device.sample = sample;
        hr = S_OK;
        break;
      }
    }
    if (FAILED(hr)) {
      return;
    }
    step = "exclusive mode";
    REFERENCE_TIME default_period = 0;
    REFERENCE_TIME period = 0;
    hr = device.client->GetDevicePeriod(&default_period, &period);
    if (FAILED(hr)) {
      return;
    }
    // Pushed rather than event driven: a driver may signal far less often than the period it
    // accepts (a Focusrite Scarlett signalled every 7 ms for a 3 ms period, so a stream refilled
    // one period per event played 43 % of the sound). The buffer holds 40 ms; the thread keeps
    // apu.wasapi_exclusive_buffer_ms of it filled.
    REFERENCE_TIME duration = 400000;
    hr = device.client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, duration, period, &format.Format,
                                   nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
      // The size the device aligns its buffer to, and a new client for it.
      UINT32 frames = 0;
      device.client->GetBufferSize(&frames);
      duration = static_cast<REFERENCE_TIME>(10000000.0 * frames / kRate + 0.5);
      device.client.Reset();
      hr = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &device.client);
      if (FAILED(hr)) {
        return;
      }
      hr = device.client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, duration, period,
                                     &format.Format, nullptr);
    }
    if (FAILED(hr)) {
      return;
    }
    UINT32 buffer_frames = 0;
    hr = device.client->GetBufferSize(&buffer_frames);
    if (FAILED(hr)) {
      return;
    }
    device.buffer_frames = buffer_frames;
    device.target_frames = std::min<u32>(buffer_frames, buffer_ms_ * kRate / 1000);
    hr = device.client->GetService(IID_PPV_ARGS(&device.render));
    if (FAILED(hr)) {
      return;
    }
    // The amount kept, silent, then the thread keeps it filled.
    BYTE* data = nullptr;
    hr = device.render->GetBuffer(device.target_frames, &data);
    if (FAILED(hr)) {
      return;
    }
    hr = device.render->ReleaseBuffer(device.target_frames, AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(hr)) {
      return;
    }
    hr = device.client->Start();
  }();
  if (FAILED(hr)) {
    device.render.Reset();
    device.client.Reset();
    if (com) {
      CoUninitialize();
    }
    opened.set_value(std::format("'{}' refused {} (0x{:08X})", name.empty() ? "the device" : name,
                                 step, static_cast<u32>(hr)));
    return;
  }
  REXAPU_INFO(
      "apu.wasapi_exclusive: playing on {} in exclusive mode, 48 kHz stereo {}, {:.1f} ms kept in "
      "a {:.1f} ms buffer",
      name, device.sample.name, device.target_frames * 1000.0 / kRate,
      device.buffer_frames * 1000.0 / kRate);
  device_name_ = name;
  opened.set_value({});

  std::vector<f32> mix(static_cast<size_t>(device.buffer_frames) * 2);
  while (!stop_.load(std::memory_order_relaxed)) {
    // Every half millisecond, the buffer topped up to the amount kept.
    platform::SleepOnTimer(std::chrono::microseconds(500));
    UINT32 padding = 0;
    const bool ok = SUCCEEDED(device.client->GetCurrentPadding(&padding));
    if (ok && padding >= device.target_frames) {
      continue;
    }
    if (ok && padding == 0) {
      // Empty before it was topped up: the device played a gap (logged by LogUnderruns).
      underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    const u32 frames = ok ? device.target_frames - padding : 0;
    BYTE* data = nullptr;
    if (!ok || FAILED(device.render->GetBuffer(frames, &data))) {
      lost_.store(true, std::memory_order_release);
      break;
    }
    const std::span<f32> samples(mix.data(), static_cast<size_t>(frames) * 2);
    (*fill_)(samples, 2);
    u8* out = data;
    for (const f32 value : samples) {
      WriteSample(out, value, device.sample);
    }
    if (FAILED(device.render->ReleaseBuffer(frames, 0))) {
      lost_.store(true, std::memory_order_release);
      break;
    }
  }
  device.render.Reset();
  device.client.Reset();
  if (com) {
    CoUninitialize();
  }
}

}  // namespace rex::apu::sdl3
