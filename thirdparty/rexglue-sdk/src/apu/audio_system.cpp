#include "apu/audio_system.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <rex/apu/audio_driver.h>
#include <rex/logging/log_category.h>
#include <rex/string/text.h>
#include <rex/utility.h>

#include "apu/mix.h"

namespace rex::apu {

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kPeriod = std::chrono::nanoseconds(1'000'000'000LL * rex::apu::kAudioChannelSamples /
                                                  rex::apu::kAudioSampleRate);
constexpr u32 kReopenPeriods = 188;
constexpr auto kDeviceWatch = std::chrono::milliseconds(20);
constexpr f64 kPeriodMs = 1000.0 * rex::apu::kAudioChannelSamples / rex::apu::kAudioSampleRate;

// keep_time: the most frames of silence made up at once (2 s), a longer wait is not caught up
// beyond it; silence counts only while the stream submits, within this of its last frame.
constexpr u32 kMaxOwedFrames = 375;
constexpr auto kStreamActive = std::chrono::milliseconds(500);
// keep_time_device_gaps: a window's length and least calls, and the least rise of its lowest
// lateness taken for a gap.
constexpr auto kGapWindow = std::chrono::milliseconds(1500);
constexpr u32 kGapWindowCalls = 32;
constexpr f64 kGapLeastMs = 4.0;

struct QueuedFrame {
  std::array<f32, rex::apu::kAudioFrameSamples> samples;
  Clock::time_point submitted;
};

struct Slot {
  bool open = false;
  u32 generation = 0;
  std::deque<QueuedFrame> queue;
  MoveOnlyFunction<void()> on_frame_played;
  /**
   * keep_time: frames of silence played for want of this stream's (while it submits), each owing
   * one of its next frames to drop; the frames dropped so far in this catch-up; its last frame.
   */
  u32 owed = 0;
  u32 dropped = 0;
  Clock::time_point last_submit{};
};

struct MixSlot {
  u32 generation = 0;
  StreamGuard guard;
};

}  // namespace

/**
 * keep_time_device_gaps, on the device's thread only. The device asks for samples as it plays
 * them, so the samples given so far are the time it has played, give or take what it buffers.
 * Each call's lateness is its time less that played time: it moves by a frame or so from call to
 * call (the device takes one or two at once, its thread wakes a little late), but its least value
 * over a window is steady and slides only with the device's clock against the host's (well under
 * 0.2 ms a window). When the device's thread is held up until the device runs dry, the device plays
 * nothing for a while and then goes on from where it was: every later call is that much later than
 * its samples, so the window's least value steps up by the gap. A call that only came late, the
 * device not dry, is followed by an early one and leaves the least value where it was.
 */
struct AudioSystem::GapWatch {
  u64 given_samples = 0;
  Clock::time_point since{};
  Clock::time_point window_since{};
  u32 window_calls = 0;
  f64 window_least = 0.0;
  f64 last_least = 0.0;
  bool last_valid = false;
  /** Of the gaps made up so far, the part not in whole frames. */
  f64 carry_ms = 0.0;

  /** Returns the rise of a gap found at this call, in ms, or 0. */
  f64 Watch(Clock::time_point now) {
    if (since == Clock::time_point{}) {
      since = now;
      window_since = now;
    }
    const f64 lateness = std::chrono::duration<f64, std::milli>(now - since).count() -
                         static_cast<f64>(given_samples) * 1000.0 / rex::apu::kAudioSampleRate;
    if (window_calls == 0 || lateness < window_least) {
      window_least = lateness;
    }
    if (++window_calls < kGapWindowCalls || now - window_since < kGapWindow) {
      return 0.0;
    }
    const f64 rise = window_least - last_least;
    const bool compare = last_valid;
    last_least = window_least;
    last_valid = true;
    window_since = now;
    window_calls = 0;
    return compare && rise >= kGapLeastMs ? rise : 0.0;
  }
};

struct AudioSystem::State {
  rex::apu::IAudioDriver* driver = nullptr;
  std::atomic<bool> focused{true};

  mutable std::mutex mutex;
  std::array<Slot, kMaxStreams> slots;
  u32 next_generation = 1;

  std::thread thread;
  std::mutex wake_mutex;
  std::condition_variable wake;
  bool stop = false;

  std::atomic<u32> channels{2};
  /** The frames a stream may queue, fixed when the system starts (GetQueuedFrames). */
  std::atomic<u32> queued_frames{8};
  /** apu.channels = mono: both sides of the stereo mix their mean. */
  bool mono = false;
  /** keep_time: the most periods mixed in one call of the device (2 on a 10 ms WASAPI period). */
  std::atomic<u32> burst_periods{1};
  std::atomic<u64> underruns{0};
  std::atomic<u32> latency_us{0};

  std::mutex mix_mutex;
  std::array<f32, rex::apu::kAudioFrameSamples> planar{};
  std::array<f32, rex::apu::kAudioFrameSamples> out{};
  u32 out_samples = 0;
  u32 out_pos = 0;
  u32 out_channels = 0;
  bool pad = false;
  MoveOnlyFunction<void(u32)> mix_period;

  std::array<MixSlot, kMaxStreams> mix_slots;
  f32 master_applied = 1.0f;
  bool device_open = false;
  bool reopen_failed = false;
  u32 reopen_wait = 0;
  u64 latency_sum_us = 0;
  u64 latency_count = 0;
  Clock::time_point latency_window = Clock::now();
};

rex::apu::AudioSettings::AudioSettings() : SettingOwner("apu") {}

AudioSystem::AudioSystem() : state_(std::make_unique<State>()) {}

AudioSystem::~AudioSystem() {
  Stop();
}

void AudioSystem::SetFocused(bool focused) {
  state_->focused = focused;
}

Result<rex::apu::AudioStreamID> AudioSystem::OpenStream(MoveOnlyFunction<void()> on_frame_played) {
  std::lock_guard lock(state_->mutex);
  for (u32 i = 0; i < kMaxStreams; ++i) {
    Slot& slot = state_->slots[i];
    if (slot.open) {
      continue;
    }
    slot.open = true;
    slot.generation = state_->next_generation++;
    slot.queue.clear();
    slot.on_frame_played = std::move(on_frame_played);
    return rex::apu::AudioStreamID(i + 1);
  }
  return Err<rex::apu::AudioStreamID>(ErrorCategory::kRuntime, "all audio streams are open");
}

void AudioSystem::CloseStream(rex::apu::AudioStreamID stream) {
  const u32 index = static_cast<u32>(stream);
  if (index == 0 || index > kMaxStreams) {
    return;
  }
  std::lock_guard lock(state_->mutex);
  Slot& slot = state_->slots[index - 1];
  slot.open = false;
  slot.queue.clear();
  slot.on_frame_played = nullptr;
}

Result<void> AudioSystem::Submit(rex::apu::AudioStreamID stream, rex::apu::AudioFrame frame) {
  const u32 index = static_cast<u32>(stream);
  if (index == 0 || index > kMaxStreams) {
    return Err(ErrorCategory::kNotFound, "unknown audio stream");
  }
  std::lock_guard lock(state_->mutex);
  Slot& slot = state_->slots[index - 1];
  if (!slot.open) {
    return Err(ErrorCategory::kNotFound, "unknown audio stream");
  }
  const auto now = Clock::now();
  if (settings_.keep_time.Get()) {
    slot.last_submit = now;
    // Only while the device has as many of the stream's frames to play as it takes at once:
    // dropping one it is about to take would play more silence, owed in turn, and a client barely
    // faster than the device then fell into long silences (the catch-up only as fast as it outran
    // the device). At most 3 kept: the shared output queues at least 4.
    const u32 keep = std::clamp<u32>(state_->burst_periods.load(std::memory_order_relaxed), 1, 3);
    if (slot.owed != 0 && slot.queue.size() >= keep) {
      // The device already played silence in this frame's time: dropped, and the client asked
      // for the next one at once.
      --slot.owed;
      ++slot.dropped;
      if (slot.owed == 0) {
        const u32 dropped = std::exchange(slot.dropped, 0);
        REXAPU_INFO(
            "keep_time: {} frames ({:.0f} ms) of stream {}'s sound dropped for the silence "
            "played "
            "while it came late",
            dropped, dropped * kPeriodMs, index);
      }
      if (slot.on_frame_played) {
        slot.on_frame_played();
      }
      return Ok();
    }
  }
  if (slot.queue.size() >= state_->queued_frames.load(std::memory_order_relaxed)) {
    return Err(ErrorCategory::kRuntime, "audio stream queue is full");
  }
  QueuedFrame queued;
  std::ranges::copy(frame, queued.samples.begin());
  queued.submitted = now;
  slot.queue.push_back(queued);
  return Ok();
}

bool AudioSystem::IsCatchingUp(rex::apu::AudioStreamID stream) const {
  const u32 index = static_cast<u32>(stream);
  if (index == 0 || index > kMaxStreams) {
    return false;
  }
  std::lock_guard lock(state_->mutex);
  return state_->slots[index - 1].owed != 0;
}

u32 AudioSystem::GetOutputChannels() const {
  return state_->channels.load();
}

u32 AudioSystem::GetQueuedFrames() const {
  return state_->queued_frames.load();
}

rex::apu::AudioStats AudioSystem::GetStats() const {
  rex::apu::AudioStats stats;
  {
    std::lock_guard lock(state_->mutex);
    for (const Slot& slot : state_->slots) {
      if (!slot.open) {
        continue;
      }
      ++stats.open_streams;
      stats.queued_frames += static_cast<u32>(slot.queue.size());
    }
  }
  stats.underruns = state_->underruns.load();
  stats.latency_us = state_->latency_us.load();
  return stats;
}

Result<void> AudioSystem::Start(rex::apu::IAudioDriver* device) {
  State& s = *state_;
  if (s.thread.joinable()) {
    return Err(ErrorCategory::kRuntime, "audio system already started");
  }
  s.driver = device;
  s.stop = false;
  s.device_open = false;
  s.reopen_wait = 0;
  s.reopen_failed = false;
  s.channels = 2;
  s.out_samples = 0;
  s.out_pos = 0;
  s.out_channels = 0;

  s.mix_period = [this](u32 out_channels) {
    State& s = *state_;
    std::array<bool, kMaxStreams> have{};
    std::array<QueuedFrame, kMaxStreams> taken;
    std::array<u32, kMaxStreams> generations{};
    {
      std::lock_guard lock(s.mutex);
      const auto now = Clock::now();
      const bool keep_time = settings_.keep_time.Get();
      for (u32 i = 0; i < kMaxStreams; ++i) {
        Slot& slot = s.slots[i];
        if (!slot.open) {
          continue;
        }
        generations[i] = slot.generation;
        if (slot.queue.empty()) {
          s.underruns.fetch_add(1);
          s.pad = true;
          // keep_time: while the stream submits, this silence is time its sound must make up.
          if (keep_time && slot.last_submit != Clock::time_point{} &&
              now - slot.last_submit < kStreamActive && slot.owed < kMaxOwedFrames) {
            ++slot.owed;
          }
          continue;
        }
        taken[i] = slot.queue.front();
        slot.queue.pop_front();
        have[i] = true;
        s.latency_sum_us += static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(now - taken[i].submitted)
                .count());
        ++s.latency_count;
        if (slot.on_frame_played) {
          slot.on_frame_played();
        }
      }
      if (now - s.latency_window >= std::chrono::seconds(1)) {
        s.latency_us = s.latency_count ? static_cast<u32>(s.latency_sum_us / s.latency_count) : 0;
        s.latency_sum_us = 0;
        s.latency_count = 0;
        s.latency_window = now;
      }
    }

    const f64 limit = settings_.peak_limit.Get();
    s.planar.fill(0.0f);
    for (u32 i = 0; i < kMaxStreams; ++i) {
      MixSlot& slot = s.mix_slots[i];
      if (generations[i] == 0) {
        slot = MixSlot{};
        continue;
      }
      if (slot.generation != generations[i]) {
        slot = MixSlot{};
        slot.generation = generations[i];
      }
      if (!have[i]) {
        continue;
      }
      slot.guard.Apply(taken[i].samples, limit);
      for (u32 k = 0; k < rex::apu::kAudioFrameSamples; ++k) {
        s.planar[k] += taken[i].samples[k];
      }
    }

    const bool muted =
        settings_.mute.Get() || (settings_.mute_unfocused.Get() && !s.focused.load());
    const f32 master_target =
        muted ? 0.0f
              : static_cast<f32>(settings_.gain.Get() * std::clamp(settings_.volume.Get(), 0, 200) /
                                 100.0);
    f32 constant_gain = master_target;
    if (s.master_applied != master_target) {
      RampGain(s.planar.data(), rex::apu::kAudioChannelSamples, s.master_applied, master_target);
      constant_gain = 1.0f;
    }
    s.master_applied = master_target;

    if (out_channels == rex::apu::kAudioFrameChannels) {
      const SurroundWeights weights{static_cast<f32>(settings_.center.Get()),
                                    static_cast<f32>(settings_.surround.Get()),
                                    static_cast<f32>(settings_.lfe.Get())};
      MixSurround(s.out.data(), s.planar.data(), rex::apu::kAudioChannelSamples, weights,
                  constant_gain);
    } else {
      MixStereo(s.out.data(), s.planar.data(), rex::apu::kAudioChannelSamples, StereoWeights{},
                constant_gain);
      if (s.mono) {
        FoldToMono(s.out.data(), rex::apu::kAudioChannelSamples);
      }
    }
    s.out_channels = out_channels;
    s.out_samples = out_channels * rex::apu::kAudioChannelSamples;
    s.out_pos = 0;
  };

  auto make_fill = [this] {
    state_->burst_periods = 1;
    return rex::apu::AudioFill(
        [this, gaps = GapWatch{}](std::span<f32> samples, u32 channels) mutable {
          State& s = *state_;
          if (settings_.keep_time.Get() && settings_.keep_time_device_gaps.Get()) {
            WatchDeviceGaps(gaps);
          }
          std::lock_guard lock(s.mix_mutex);
          s.pad = false;
          size_t done = 0;
          u32 periods = 0;
          while (done < samples.size()) {
            if (s.out_pos >= s.out_samples || s.out_channels != channels) {
              s.mix_period(channels);
              ++periods;
            }
            const size_t count = std::min<size_t>(samples.size() - done, s.out_samples - s.out_pos);
            std::copy_n(s.out.data() + s.out_pos, count, samples.data() + done);
            done += count;
            s.out_pos += static_cast<u32>(count);
          }
          if (periods > s.burst_periods.load(std::memory_order_relaxed)) {
            s.burst_periods.store(periods, std::memory_order_relaxed);
          }
          gaps.given_samples += channels != 0 ? samples.size() / channels : 0;
        });
  };

  const std::string channels = rex::string::utf8_lower_ascii(settings_.channels.Get());
  s.mono = channels == "mono";
  if (channels != "auto" && channels != "stereo" && channels != "mono") {
    REXAPU_WARN("apu.channels '{}' is not auto, stereo or mono: auto", settings_.channels.Get());
  }
  const u32 wanted_channels = settings_.force_stereo.Get() || channels == "stereo" || s.mono
                                  ? 2u
                                  : rex::apu::kAudioFrameChannels;
  s.queued_frames = settings_.max_queued_frames.Get();
  if (s.driver) {
    if (auto opened = s.driver->OpenDevice(wanted_channels, make_fill())) {
      s.channels = *opened;
      s.device_open = true;
      if (const u32 queued = s.driver->GetQueuedFrames(); queued != 0) {
        s.queued_frames = queued;
        REXAPU_INFO("Audio streams queue {} frames for the device's output", queued);
      }
    } else {
      REXAPU_WARN("the audio device did not open, {}", opened.error().message);
      s.reopen_failed = true;
    }
  }
  s.thread = std::thread([this, make_fill, wanted_channels] {
    State& s = *state_;
    auto next = Clock::now() + kPeriod;
    for (;;) {
      const bool pulled = s.driver && s.device_open;
      {
        std::unique_lock lock(s.wake_mutex);
        if (s.wake.wait_until(lock, pulled ? Clock::now() + kDeviceWatch : next,
                              [&] { return s.stop; })) {
          break;
        }
      }
      if (pulled) {
        if (s.driver->IsDeviceLost()) {
          REXAPU_WARN("the audio device was lost");
          s.driver->CloseDevice();
          s.device_open = false;
          s.channels = 2;
          s.reopen_wait = kReopenPeriods;
          next = Clock::now() + kPeriod;
        }
      } else {
        next += kPeriod;
        if (next < Clock::now()) {
          next = Clock::now() + kPeriod;
        }
        {
          std::lock_guard lock(s.mix_mutex);
          s.mix_period(s.channels.load());
        }
        if (s.driver) {
          if (s.reopen_wait > 0) {
            --s.reopen_wait;
          } else if (auto opened = s.driver->OpenDevice(wanted_channels, make_fill())) {
            s.channels = *opened;
            s.device_open = true;
            if (s.reopen_failed) {
              REXAPU_INFO("the audio device opened");
            }
            s.reopen_failed = false;
          } else {
            if (!s.reopen_failed) {
              REXAPU_WARN("the audio device did not reopen, {}", opened.error().message);
            } else {
              REXAPU_DEBUG("the audio device still did not reopen, {}", opened.error().message);
            }
            s.reopen_failed = true;
            s.reopen_wait = kReopenPeriods;
          }
        }
      }
    }
    if (s.driver && s.device_open) {
      s.driver->CloseDevice();
      s.device_open = false;
    }
  });
  return Ok();
}

void AudioSystem::WatchDeviceGaps(GapWatch& gaps) {
  const auto now = Clock::now();
  const f64 rise = gaps.Watch(now);
  if (rise <= 0.0) {
    return;
  }
  // Whole frames are dropped: what the rounding leaves goes into the next gap's count, so the
  // gaps of a session do not add up to an error (a 20 ms gap is 3.75 frames: 4 dropped, 1.3 ms
  // too many).
  const f64 owing = rise + gaps.carry_ms;
  const u32 frames = owing > 0.0 ? static_cast<u32>(owing / kPeriodMs + 0.5) : 0;
  gaps.carry_ms = owing - frames * kPeriodMs;
  u32 streams = 0;
  {
    std::lock_guard lock(state_->mutex);
    for (Slot& slot : state_->slots) {
      if (!slot.open || slot.last_submit == Clock::time_point{} ||
          now - slot.last_submit >= kStreamActive) {
        continue;
      }
      slot.owed += std::min(frames, kMaxOwedFrames - std::min(slot.owed, kMaxOwedFrames));
      ++streams;
    }
  }
  REXAPU_INFO(
      "keep_time: the device's output fell {:.1f} ms behind the samples it was given (a gap in "
      "its own output): {} frames of the sound {}",
      rise, frames, streams != 0 ? "to be dropped" : "not dropped, no stream is playing sound");
}

std::vector<std::string> AudioSystem::ListRecordingDevices() {
  rex::apu::IAudioDriver* driver = state_->driver;
  return driver ? driver->ListRecordingDevices() : std::vector<std::string>{};
}

Result<std::unique_ptr<rex::apu::IAudioRecording>> AudioSystem::OpenRecording(
    rex::apu::RecordingConfig config) {
  rex::apu::IAudioDriver* driver = state_->driver;
  if (!driver) {
    return Err<std::unique_ptr<rex::apu::IAudioRecording>>(ErrorCategory::kNotImplemented,
                                                           "no audio driver");
  }
  return driver->OpenRecording(std::move(config));
}

void AudioSystem::Stop() {
  if (!state_->thread.joinable()) {
    return;
  }
  {
    std::lock_guard lock(state_->wake_mutex);
    state_->stop = true;
  }
  state_->wake.notify_all();
  state_->thread.join();
  state_->driver = nullptr;
  state_->channels = 2;
}

}  // namespace rex::apu
