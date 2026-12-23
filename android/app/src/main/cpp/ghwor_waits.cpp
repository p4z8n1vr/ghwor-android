#include "ghwor_pch.h"
#include <rex/kernel/object/kernel_thread.h>
#include <chrono>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// A polling guest may never reach a kernel call once its producer stops.
// Check for shutdown here and use the desktop spin and sleep intervals
// without depending on Win32 events. Keep each loop's timing independent.
struct PollWait {
    Clock::time_point start{}, last{};

    void poll() {
        rex::kernel::KernelThread::CheckStop();
        const auto now = Clock::now();
        if (now - last > 1ms) start = now;
        last = now;
        if (now - start >= 100us) {
            std::this_thread::sleep_for(200us);
            last = Clock::now();
        }
    }
};
thread_local PollWait job, frame, render, swap, vblank, gpu;
} // namespace

// Register comparisons mirror the instructions in hooks/thread_waits.toml.
void GHWoRJobWaitHook() { job.poll(); }
void GHWoRFrameWaitHook(PPCRegister& ready) {
    if (ready.u32 != 0) frame.poll();
}
void GHWoRRenderWaitHook(PPCRegister& current, PPCRegister& previous) {
    if (current.u32 == previous.u32) render.poll();
}
void GHWoRVblankWaitHook(PPCRegister& counter, PPCRegister& target) {
    if (counter.u64 < target.u64) swap.poll();
}
void GHWoRVblankWait2Hook(PPCRegister& counter, PPCRegister& target) {
    if (counter.u64 < target.u64) vblank.poll();
}
void GHWoRGpuWaitHook() { gpu.poll(); }
