/**
 * @file        kernel/usb_microphones.cpp
 * @brief       The title's USB microphones (see kernel/usb_microphones.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "kernel/usb_microphones.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/kernel/object/object.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/thread_registry.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>

#include "kernel/thread_wait.h"
#include "kernel/title_state.h"

namespace rex::kernel {

namespace {

// MicDeviceRequest's request block (big-endian):
//   +0 u16 code, +2 u16 handle, +4 u32 the device's state (code 0), +12 u32 the completion
//   routine's context, +16 u32 the completion routine, +20 u32 a buffer, a sample rate or a result,
//   +24 u32 a count of packets or the bytes in each, +28 the USB setup packet of a control
//   transfer.
constexpr u32 kOffsetCode = 0;
constexpr u32 kOffsetHandle = 2;
constexpr u32 kOffsetState = 4;
constexpr u32 kOffsetRoutine = 16;
constexpr u32 kOffsetArgument = 20;
constexpr u32 kOffsetCount = 24;
constexpr u32 kOffsetSetup = 28;

constexpr u16 kCodeState = 0;
constexpr u16 kCodeOpen = 1;
constexpr u16 kCodeControl = 2;
constexpr u16 kCodeSetRate = 4;
constexpr u16 kCodeRead = 7;
constexpr u16 kCodeRates = 8;

// Code 0's answer: the library opens a device in states 1-3 and reads one in state 5.
constexpr u32 kStateNone = 0;
constexpr u32 kStateAttached = 1;
constexpr u32 kStateOpen = 5;

// XamUserGetDeviceContext's context: the device's class in the top nibble (6, a microphone; 5 is
// the wireless one, whose packets are compressed), its handle in the low 16 bits.
constexpr u32 kClassMicrophone = 0x60000000;

// Code 8's answer, the sample rates the device takes: 64 = 32 kHz, 256 = 48 kHz.
constexpr u32 kRatesMask = 64 | 256;
// The packets a read asks for at most (the library's limit), 1 ms of sound each.
constexpr u32 kMaxPackets = 8;
// The least recording kept for a title that has not read it yet (five reads of kMaxPackets).
constexpr u32 kBacklogMs = 40;

constexpr X_STATUS kStatusDeviceNotConnected = 0xC000009D;

// USB Audio Class 1.0: a feature unit's volume control, int16 in 1/256 dB. A fixed one: Guitar Hero
// turns its USB microphone down to the bottom of its range when a song starts, as its Logitech
// microphone needs; how far down a PC microphone should go depends on the microphone, so the player
// sets it (apu.usb_microphone_N_gain) and the device's range is 0 to 0 dB.
constexpr u8 kSelectorMute = 1;
constexpr u8 kSelectorVolume = 2;
constexpr u8 kRequestSetCur = 0x01;
constexpr u8 kRequestGetCur = 0x81;
constexpr u8 kRequestGetMin = 0x82;
constexpr u8 kRequestGetMax = 0x83;
constexpr u8 kRequestGetRes = 0x84;
constexpr i16 kVolumeMin = 0;
constexpr i16 kVolumeMax = 0;
constexpr i16 kVolumeRes = 256;

constexpr auto kPresenceInterval = std::chrono::seconds(1);
constexpr std::chrono::milliseconds kWorkerShutdownTimeout{2000};
// The log's look at what the title hears: the loudest sample of its first seconds of reading.
constexpr u32 kLevelReportMs = 5000;

bool IsDefault(const std::string& device) {
  return device == "default";
}

}  // namespace

UsbMicrophones::UsbMicrophones(TitleRuntime& runtime, rex::apu::IAudioSystem& audio)
    : runtime_(runtime), audio_(audio) {}

UsbMicrophones::~UsbMicrophones() {
  Shutdown();
}

u8* UsbMicrophones::Translate(u32 address) const {
  return StateOf(runtime_).GetAddressSpace()->TranslateVirtual<u8*>(address);
}

Result<void> UsbMicrophones::Setup() {
  const rex::apu::AudioSettings& settings = audio_.GetSettings();
  const std::string devices[kCount] = {settings.usb_microphone_1.Get(),
                                       settings.usb_microphone_2.Get()};
  const i32 channels[kCount] = {settings.usb_microphone_1_channel.Get(),
                                settings.usb_microphone_2_channel.Get()};
  const f64 gains[kCount] = {settings.usb_microphone_1_gain.Get(),
                             settings.usb_microphone_2_gain.Get()};
  raw_ = settings.usb_microphone_raw.Get();
  for (u32 i = 0; i < kCount; ++i) {
    Slot& slot = slots_[i];
    slot.index = i;
    slot.device = devices[i];
    slot.channel = static_cast<u32>(std::max(0, channels[i]));
    slot.gain = static_cast<f32>(std::pow(10.0, gains[i] / 20.0));
    slot.configured = !slot.device.empty();
    enabled_ = enabled_ || slot.configured;
  }
  if (!enabled_) {
    return Ok();
  }

  // The packets' statuses (u32) and lengths (u16) a read's completion routine takes.
  GuestAddressSpace* memory = StateOf(runtime_).GetAddressSpace();
  packet_statuses_ptr_ = memory->SystemHeapAlloc(kMaxPackets * 4);
  packet_lengths_ptr_ = memory->SystemHeapAlloc(kMaxPackets * 2);
  std::memset(Translate(packet_statuses_ptr_), 0, kMaxPackets * 4);

  RefreshPresence();

  work_event_ = platform::Event::CreateAutoResetEvent(false);
  worker_running_ = true;
  auto thread = std::make_unique<KernelThread>(runtime_, 128 * 1024, 0, [this]() {
    WorkerMain();
    return 0;
  });
  thread->SetName("USB Microphones");
  auto launched = runtime_.GetThreadRegistry().Launch(std::move(thread));
  if (!launched) {
    worker_running_ = false;
    return std::unexpected(launched.error());
  }
  worker_thread_ = *launched;
  return Ok();
}

void UsbMicrophones::Shutdown() {
  if (!enabled_) {
    return;
  }
  if (worker_thread_) {
    worker_running_ = false;
    work_event_->Set();
    if (ThreadPin pin = runtime_.GetThreadRegistry().FindByHandle(worker_thread_)) {
      pin->RequestStop();
      std::array<ThreadPin, 1> threads{std::move(pin)};
      WaitForThreadsToStop(threads, kWorkerShutdownTimeout, [](const ThreadPin&) {
        REXAPU_WARN("USB microphones: the worker thread is still running after {} ms",
                    kWorkerShutdownTimeout.count());
      });
    }
    CloseOwned(runtime_.GetObjectTable(), worker_thread_);
    worker_thread_ = 0;
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Slot& slot : slots_) {
      slot.recording.reset();
      slot.reads.clear();
    }
    pending_.clear();
  }
  if (packet_statuses_ptr_) {
    GuestAddressSpace* memory = StateOf(runtime_).GetAddressSpace();
    memory->SystemHeapFree(packet_statuses_ptr_);
    memory->SystemHeapFree(packet_lengths_ptr_);
    packet_statuses_ptr_ = 0;
    packet_lengths_ptr_ = 0;
  }
  enabled_ = false;
}

IUsbMicrophones::Presence UsbMicrophones::GetContext(u32 index, u32* out_context) {
  if (!enabled_ || index >= kCount || !slots_[index].configured) {
    return IUsbMicrophones::Presence::kNotConfigured;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const Slot& slot = slots_[index];
  if (!slot.present) {
    return IUsbMicrophones::Presence::kDisconnected;
  }
  *out_context = kClassMicrophone | slot.handle;
  return IUsbMicrophones::Presence::kConnected;
}

X_STATUS UsbMicrophones::Request(u32 request_ptr) {
  if (!enabled_ || !request_ptr) {
    return kStatusDeviceNotConnected;
  }
  u8* block = Translate(request_ptr);
  const u16 code = memory::load_and_swap<u16>(block + kOffsetCode);
  const u16 handle = memory::load_and_swap<u16>(block + kOffsetHandle);

  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = nullptr;
  for (Slot& candidate : slots_) {
    if (candidate.present && candidate.handle == handle) {
      slot = &candidate;
    }
  }

  // The library asks every frame; the only request it waits for in place.
  if (code == kCodeState) {
    const u32 state = !slot ? kStateNone : slot->open ? kStateOpen : kStateAttached;
    memory::store_and_swap<u32>(block + kOffsetState, state);
    return X_STATUS_SUCCESS;
  }
  if (!slot) {
    return kStatusDeviceNotConnected;
  }

  switch (code) {
    case kCodeOpen:
    case kCodeControl:
    case kCodeSetRate:
    case kCodeRates:
      pending_.push_back(
          {request_ptr, slot->index, code, memory::load_and_swap<u32>(block + kOffsetRoutine)});
      break;
    case kCodeRead: {
      const u32 count = memory::load_and_swap<u32>(block + kOffsetCount);
      if (!slot->open || count == 0 || count > kMaxPackets) {
        return kStatusDeviceNotConnected;
      }
      slot->reads.push_back(request_ptr);
      break;
    }
    default:
      REXAPU_WARN("USB microphone {}: request code {} is not supported", slot->index + 1, code);
      return X_STATUS_NOT_SUPPORTED;
  }
  // The other requests end in the completion routine, called from the worker thread as the
  // console's USB stack calls it once the transfer is done: the routine of an open goes on with the
  // next request of the library's sequence (the sample rate, then the volume control's range and
  // value).
  work_event_->Set();
  return X_STATUS_PENDING;
}

void UsbMicrophones::WorkerMain() {
  auto next_presence = std::chrono::steady_clock::now() + kPresenceInterval;
  std::vector<u32> failed_reads;
  while (worker_running_) {
    platform::Wait(work_event_.get(), false, std::chrono::milliseconds(20));
    if (!worker_running_) {
      break;
    }

    if (std::chrono::steady_clock::now() >= next_presence) {
      RefreshPresence();
      next_presence = std::chrono::steady_clock::now() + kPresenceInterval;
    }

    {
      // Reads of a device that went away end with an error, as on the console.
      std::lock_guard<std::mutex> lock(mutex_);
      for (Slot& slot : slots_) {
        if (!slot.present || !slot.open) {
          std::ranges::move(slot.reads, std::back_inserter(failed_reads));
          slot.reads.clear();
        }
      }
    }
    for (const u32 request_ptr : failed_reads) {
      CallCompletion(request_ptr, kStatusDeviceNotConnected, packet_statuses_ptr_,
                     packet_lengths_ptr_);
    }
    failed_reads.clear();

    // In order; a completion routine can queue the next request, taken in this same pass.
    for (;;) {
      Pending pending;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.empty()) {
          break;
        }
        pending = pending_.front();
        pending_.pop_front();
      }
      Complete(pending);
    }

    std::unique_lock<std::mutex> lock(mutex_);
    for (Slot& slot : slots_) {
      while (CompleteRead(slot, lock)) {}
    }
  }
}

void UsbMicrophones::RefreshPresence() {
  const std::vector<std::string> devices = audio_.ListRecordingDevices();
  std::array<bool, kCount> present = {};
  for (u32 i = 0; i < kCount; ++i) {
    const Slot& slot = slots_[i];
    present[i] =
        slot.configured &&
        (IsDefault(slot.device) ? !devices.empty()
                                : std::ranges::find(devices, slot.device) != devices.end());
  }
  std::lock_guard<std::mutex> lock(mutex_);
  for (u32 i = 0; i < kCount; ++i) {
    Slot& slot = slots_[i];
    if (present[i] == slot.present) {
      continue;
    }
    slot.present = present[i];
    slot.open = false;
    slot.recording.reset();
    if (slot.present) {
      // A device plugged in again is a new device to the title, with a handle of its own.
      slot.handle = next_handle_++;
      if (next_handle_ == 0) {
        next_handle_ = 1;
      }
      REXAPU_INFO("USB microphone {}: connected ({})", i + 1,
                  IsDefault(slot.device) ? "the default recording device" : slot.device);
    } else {
      REXAPU_INFO("USB microphone {}: no recording device {}", i + 1,
                  IsDefault(slot.device) ? "at all" : "named " + slot.device);
    }
  }
}

bool UsbMicrophones::OpenRecording(Slot& slot) {
  auto recording =
      audio_.OpenRecording({.device = slot.device,
                            .rate = slot.rate,
                            .raw = raw_,
                            .on_recorded = [event = work_event_.get()] { event->Set(); }});
  if (!recording) {
    REXAPU_ERROR("USB microphone {}: {}", slot.index + 1, recording.error().GetDescription());
    return false;
  }
  slot.recording = std::move(*recording);
  const u32 channels = slot.recording->GetChannels();
  REXAPU_INFO("USB microphone {}: opened, {}, {}", slot.index + 1, slot.recording->GetDeviceName(),
              slot.channel == 0 || channels == 1
                  ? std::string("all channels")
                  : "channel " + std::to_string(std::min(slot.channel, channels)));
  return true;
}

void UsbMicrophones::Complete(const Pending& pending) {
  X_STATUS status = X_STATUS_SUCCESS;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    Slot& slot = slots_[pending.slot];
    u8* block = Translate(pending.request_ptr);
    // A block the title used again before its request ended (The Beatles: Rock Band sets the
    // volume from a game thread with a block it rewrites at once): its routine is no longer the
    // request's, and calling what is there now would run whatever its bytes point to.
    if (memory::load_and_swap<u16>(block + kOffsetCode) != pending.code ||
        memory::load_and_swap<u32>(block + kOffsetRoutine) != pending.routine) {
      if (!stale_logged_) {
        stale_logged_ = true;
        REXAPU_DEBUG(
            "USB microphone {}: request {:08X} (code {}) was reused before it ended; "
            "ended without its completion routine",
            pending.slot + 1, pending.request_ptr, pending.code);
      }
      return;
    }
    if (!slot.present) {
      status = kStatusDeviceNotConnected;
    } else {
      switch (pending.code) {
        case kCodeOpen:
          slot.recording.reset();
          slot.open = OpenRecording(slot);
          slot.level_ms = 0;
          slot.level_peak = 0;
          status = slot.open ? X_STATUS_SUCCESS : kStatusDeviceNotConnected;
          break;
        case kCodeSetRate: {
          const u32 rate = memory::load_and_swap<u32>(block + kOffsetArgument);
          const u32 packet_bytes = memory::load_and_swap<u32>(block + kOffsetCount);
          if (rate != 48000 && rate != 32000) {
            status = X_STATUS_INVALID_PARAMETER;
            break;
          }
          slot.rate = rate;
          slot.packet_bytes = packet_bytes ? packet_bytes : rate / 1000 * 2;
          if (slot.recording) {
            slot.recording->SetRate(rate);
          }
          REXAPU_INFO("USB microphone {}: {} Hz, {} bytes a packet", slot.index + 1, rate,
                      slot.packet_bytes);
          break;
        }
        case kCodeRates:
          memory::store_and_swap<u32>(block + kOffsetArgument, kRatesMask);
          break;
        case kCodeControl:
          status = Control(slot, pending.request_ptr);
          break;
        default:
          break;
      }
    }
  }
  CallCompletion(pending.request_ptr, status, 0, 0);
}

X_STATUS UsbMicrophones::Control(Slot& slot, u32 request_ptr) {
  u8* block = Translate(request_ptr);
  const u32 data_ptr = memory::load_and_swap<u32>(block + kOffsetArgument);
  const u8 request_type = block[kOffsetSetup + 0];
  const u8 request = block[kOffsetSetup + 1];
  const u16 value = memory::load_and_swap<u16>(block + kOffsetSetup + 2);
  const u16 length = memory::load_and_swap<u16>(block + kOffsetSetup + 6);
  const auto selector = static_cast<u8>(value >> 8);
  if (!data_ptr || length < 2 || (selector != kSelectorVolume && selector != kSelectorMute)) {
    return X_STATUS_UNSUCCESSFUL;
  }
  // The data stage in USB's order, little-endian.
  u8* data = Translate(data_ptr);
  if (request_type & 0x80) {
    i16 answer = 0;
    switch (request) {
      case kRequestGetCur:
        answer = selector == kSelectorVolume ? slot.volume : 0;
        break;
      case kRequestGetMin:
        answer = kVolumeMin;
        break;
      case kRequestGetMax:
        answer = kVolumeMax;
        break;
      case kRequestGetRes:
        answer = kVolumeRes;
        break;
      default:
        return X_STATUS_UNSUCCESSFUL;
    }
    data[0] = static_cast<u8>(answer & 0xFF);
    data[1] = static_cast<u8>((answer >> 8) & 0xFF);
    return X_STATUS_SUCCESS;
  }
  if (request != kRequestSetCur) {
    return X_STATUS_UNSUCCESSFUL;
  }
  if (selector == kSelectorVolume) {
    const auto volume = static_cast<i16>(data[0] | (data[1] << 8));
    slot.volume = std::clamp(volume, kVolumeMin, kVolumeMax);
  }
  return X_STATUS_SUCCESS;
}

bool UsbMicrophones::CompleteRead(Slot& slot, std::unique_lock<std::mutex>& lock) {
  if (slot.reads.empty() || !slot.recording) {
    return false;
  }
  const u32 request_ptr = slot.reads.front();
  u8* block = Translate(request_ptr);
  const u32 count = memory::load_and_swap<u32>(block + kOffsetCount);
  const u32 buffer_ptr = memory::load_and_swap<u32>(block + kOffsetArgument);
  const u32 frames = count * (slot.packet_bytes / 2);
  const u32 channels = slot.recording->GetChannels();

  // The microphone's own clock paces the reads: one ends when the device has recorded its packets.
  // What the title did not ask for in time (before it starts reading, or while it does not) is
  // dropped down to two reads' worth, so that the singing reaches it late by no more than that. The
  // limit is five reads and at least kBacklogMs: a device hands over its recording in periods (1024
  // frames, 21 ms, for many), and a title that reads 2 ms at a time (Rock Band 2) would otherwise
  // lose a part of each.
  u32 available = slot.recording->GetAvailableFrames();
  std::vector<i16> samples;
  const u32 backlog_limit = std::max(frames * 5, slot.rate / 1000 * kBacklogMs);
  if (available > backlog_limit) {
    const u32 drop = available - frames * 2;
    samples.resize(static_cast<size_t>(drop) * channels);
    available -= slot.recording->Read(samples);
  }
  if (available < frames) {
    return false;
  }
  samples.resize(static_cast<size_t>(frames) * channels);
  if (slot.recording->Read(samples) < frames) {
    return false;
  }

  // One channel or their mean, at the player's gain.
  const u32 only = std::min(slot.channel, channels);
  u8* out = Translate(buffer_ptr);
  for (u32 i = 0; i < frames; ++i) {
    const i16* frame = &samples[static_cast<size_t>(i) * channels];
    f32 mixed = 0.0f;
    if (only != 0) {
      mixed = frame[only - 1];
    } else {
      for (u32 c = 0; c < channels; ++c) {
        mixed += frame[c];
      }
      mixed /= static_cast<f32>(channels);
    }
    const auto sample = static_cast<i32>(std::clamp(mixed * slot.gain, -32768.0f, 32767.0f));
    slot.level_peak = std::max(slot.level_peak, std::abs(sample));
    // Little-endian, as a USB device sends it; the library swaps it.
    out[i * 2 + 0] = static_cast<u8>(sample & 0xFF);
    out[i * 2 + 1] = static_cast<u8>((sample >> 8) & 0xFF);
  }
  if (slot.level_ms == 0) {
    REXAPU_INFO("USB microphone {}: the title reads it, {} packets a read", slot.index + 1, count);
  }
  if (slot.level_ms < kLevelReportMs && (slot.level_ms += count) >= kLevelReportMs) {
    REXAPU_INFO("USB microphone {}: loudest sample of the first {} s read: {:.1f} dBFS",
                slot.index + 1, kLevelReportMs / 1000,
                20.0 * std::log10(std::max(slot.level_peak, 1) / 32768.0));
  }

  u8* lengths = Translate(packet_lengths_ptr_);
  for (u32 i = 0; i < count; ++i) {
    memory::store_and_swap<u16>(lengths + i * 2, static_cast<u16>(slot.packet_bytes));
  }
  slot.reads.pop_front();

  lock.unlock();
  CallCompletion(request_ptr, X_STATUS_SUCCESS, packet_statuses_ptr_, packet_lengths_ptr_);
  lock.lock();
  return true;
}

void UsbMicrophones::CallCompletion(u32 request_ptr, X_STATUS status, u32 statuses_ptr,
                                    u32 lengths_ptr) {
  const u32 routine = memory::load_and_swap<u32>(Translate(request_ptr) + kOffsetRoutine);
  if (!routine) {
    return;
  }
  // routine(request, status, the packets' statuses, the packets' lengths); the last two for reads.
  u64 args[] = {request_ptr, static_cast<u32>(status), statuses_ptr, lengths_ptr};
  StateOf(runtime_).GetFunctionDispatcher()->Execute(
      KernelThread::GetCallingThread()->GetThreadState(), routine, args, std::size(args));
}

}  // namespace rex::kernel
