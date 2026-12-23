// Shared ReXGlue startup for the Android runtime tests and the GHWoR disc.
#if GHWOR_RECOMP
#include "ghwor_android.h"
#endif
#include <android/log.h>
#include <android/native_window.h>
#include <SDL3/SDL.h>

#include <rex/app_info.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/gpu/graphics_driver.h>
#include <rex/gpu/graphics_system.h>
#include <rex/gpu/xenos_graphics_driver.h>
#include <rex/xenos/format.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/packet.h>
#include <rex/xenos/register.h>
#include <rex/xenos/ucode.h>
#include <rex/settings_registry.h>
#include <rex/ppc/mmio.h>
#include "gpu/graphics_control.h"
#include "ui/ui_control.h"

#include <rex/init.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/export.h>
#include <rex/kernel/types/thread.h>
#include <rex/ppc/image.h>
#include "kernel/kernel_control.h"
#include "kernel/test_access.h"
#include <rex/logging/logger.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <functional>
#include <string_view>
#include <vector>
#include <memory>
#include <thread>
#include <utility>
#include <stdexcept>
#include <string>

void RunHomebrewCodegenProbe(rex::kernel::GuestAddressSpace&, rex::u32, rex::u32);
#if GHWOR_RECOMP
void RunGhworCodegenProbe(rex::kernel::GuestAddressSpace&, rex::u32, rex::u32);
#endif

namespace {
constexpr const char* kTag = "GHWOR";

void GuestLog(const char* message) {
    __android_log_print(ANDROID_LOG_INFO, kTag, "%s", message);
}

void Require(bool condition, const char* operation) {
    if (!condition) throw std::runtime_error(operation);
}

template <class T>
void RequireResult(const rex::Result<T>& result, const char* operation) {
    if (!result) {
        throw std::runtime_error(std::string(operation) + ": " + result.error().message);
    }
}

struct LogcatSink final : rex::log::ILogSink {
    std::atomic_bool xenos_presented{false};
    std::atomic_bool xenos_draw_completed{false};
    std::atomic_bool xenos_background_completed{false};
    std::atomic_bool xenos_guest_refreshed{false};
    std::atomic_bool xenos_guest_presented{false};
    std::atomic<rex::u32> xenos_refresh_count{0};
    std::atomic<rex::u32> xenos_present_checkpoints{0};
    std::atomic_bool audio_device_opened{false};
    std::atomic_bool hid_initialized{false};
    void Write(const rex::log::Message& m) override {
        if (m.text.find("Android Xenos Vulkan diagnostic guest present checkpoint:") !=
                std::string_view::npos) {
            xenos_present_checkpoints.fetch_add(1, std::memory_order_release);
        }
        if (m.text.find("Playing on ") != std::string_view::npos)
            audio_device_opened.store(true, std::memory_order_release);
        if (m.text.find("SDL input driver initialized") != std::string_view::npos)
            hid_initialized.store(true, std::memory_order_release);
        if (m.text.find("Android Xenos Vulkan: vkQueuePresentKHR succeeded") !=
            std::string_view::npos) {
            xenos_presented.store(true, std::memory_order_relaxed);
        }
        if (m.text.find("Xenos Vulkan diagnostic draw completed: vertices=3 pixel_shader=1 vertex_fetch0=1")
                != std::string_view::npos) {
            xenos_draw_completed.store(true, std::memory_order_release);
        }
        if (m.text.find("Xenos Vulkan diagnostic draw completed: vertices=6 pixel_shader=1 vertex_fetch0=1")
                != std::string_view::npos) {
            xenos_background_completed.store(true, std::memory_order_release);
        }
        if (m.text.find("Xenos Vulkan diagnostic swap refreshed: 128x128") !=
                std::string_view::npos) {
            xenos_guest_refreshed.store(true, std::memory_order_release);
            xenos_refresh_count.fetch_add(1, std::memory_order_release);
        }
        if (m.text.find("Android Xenos Vulkan: guest output vkQueuePresentKHR succeeded") !=
                std::string_view::npos) {
            xenos_guest_presented.store(true, std::memory_order_release);
        }
        __android_log_print(ANDROID_LOG_INFO, kTag, "SDK [%.*s] %.*s",
            static_cast<int>(m.category.size()), m.category.empty() ? "" : m.category.data(),
            static_cast<int>(m.text.size()), m.text.empty() ? "" : m.text.data());
    }
    void Flush() override {}
};

std::atomic<LogcatSink*> g_live_sink{nullptr};

struct ShutdownGuard {
    ~ShutdownGuard() { rex::Shutdown(); }
};

// A manually translated, original arithmetic function. It uses the SDK's PPCFunc
// ABI, including the ninth argument in the guest stack's big-endian argument area.
REX_FUNC(SyntheticAdd) {
    const rex::u64 ninth = rex::memory::load_and_swap<rex::u64>(
        base + ctx.r1.u32 + 0x50);
    const rex::u32 sum = static_cast<rex::u32>(ctx.r3.u64 + ctx.r4.u64 + ninth);
    rex::memory::store_and_swap<rex::u32>(base + ctx.r5.u32, sum);
    ctx.r3.u64 = sum;
}

void CheckVfs() {
    using namespace rex::filesystem;
    auto* factory = rex::AppInterfaces::Get<IFileSystemFactory>();
    Require(factory != nullptr, "filesystem factory unavailable");
    auto fs = factory->Create();
    Require(fs != nullptr, "filesystem creation");
    MountEntry mount{};
    mount.path = "\\Device\\ProbeMem";
    mount.type = ProviderType::kMemory;
    mount.flags = MountFlags::kWritable;
    RequireResult(fs->Mount(mount), "VFS memory mount");
    constexpr auto path = "\\Device\\ProbeMem\\Probe.bin";
    const std::array<rex::u8, 4> expected{0x12, 0x34, 0x56, 0x78};
    {
        auto created = fs->Open(path, {.disposition = Disposition::kCreate,
            .access = Access::kReadAccess | Access::kWriteAccess, .require_file = true});
        RequireResult(created, "VFS create");
        auto wrote = created->file->Write(expected, 0);
        RequireResult(wrote, "VFS write");
        Require(*wrote == expected.size(), "VFS short write");
    }
    {
        auto opened = fs->Open("\\Device\\ProbeMem\\probe.bin", {});
        RequireResult(opened, "VFS case-insensitive open");
        std::array<rex::u8, 4> actual{};
        auto read = opened->file->Read(actual, 0);
        RequireResult(read, "VFS read");
        Require(*read == actual.size() && actual == expected, "VFS content mismatch");
    }
    RequireResult(fs->Remove(path), "VFS remove");
    RequireResult(fs->Unmount(mount.path), "VFS unmount");
    GuestLog("PASS VFS memory mount create/write/read/delete");
}

void CheckGuestMemoryAndDispatch(rex::kernel::GuestAddressSpace& memory) {
    using namespace rex::kernel;
    GuestLog("START GuestAddressSpace::Initialize");
    Require(memory.Initialize(), "GuestAddressSpace::Initialize failed");
    Require(memory.GetVirtualMembase() != nullptr && memory.GetPhysicalMembase() != nullptr,
            "guest memory bases unavailable");
    GuestLog("PASS guest virtual and physical address space");

    constexpr rex::u32 kAllocationSize = 0x10000;
    const rex::u32 allocation = memory.SystemHeapAlloc(kAllocationSize, 0x1000);
    Require(allocation != 0, "guest system heap allocation");
    auto* bytes = memory.TryTranslateVirtual<rex::u8*>(
        allocation, kMemoryProtectRead | kMemoryProtectWrite);
    Require(bytes != nullptr, "guest heap translation");
    Require(memory.HostToGuestVirtual(bytes) == allocation, "guest pointer round-trip");
    rex::memory::store_and_swap<rex::u32>(bytes, 0x12345678u);
    Require(bytes[0] == 0x12 && bytes[1] == 0x34 && bytes[2] == 0x56 && bytes[3] == 0x78,
            "guest big-endian layout");
    Require(rex::memory::load_and_swap<rex::u32>(bytes) == 0x12345678u,
            "guest big-endian read");
    GuestLog("PASS guest allocation, pointer translation and big-endian memory");

    // Arbitrary synthetic module address range; no game image is loaded.
    constexpr rex::u32 kCode = 0x81000000;
    constexpr rex::u32 kImageSize = 0x10000;
    {
        FunctionDispatcher dispatcher(&memory);
        Require(dispatcher.InitializeFunctionTable(kCode, kImageSize, kCode, kImageSize, true),
                "guest function table");
        Require(dispatcher.SetFunction(kCode, &SyntheticAdd), "register synthetic PPCFunc");
        Require(dispatcher.GetFunction(kCode) == &SyntheticAdd, "function lookup mismatch");
        const rex::u32 stack = allocation + kAllocationSize - 0x100;
        ThreadState thread(1, stack, 0, &memory, nullptr);
        thread.GetContext()->r3.u64 = 0x1234;
        // 17 + 25 + 7 = 49, with the last operand passed on the stack.
        rex::u64 args[]{17, 25, allocation, 0, 0, 0, 0, 0, 7};
        Require(dispatcher.Execute(&thread, kCode, args, std::size(args)) == 49,
                "synthetic PPC ABI return value");
        Require(rex::memory::load_and_swap<rex::u32>(bytes) == 49,
                "synthetic PPC ABI guest store");
        Require(thread.GetContext()->r3.u64 == 0x1234 && thread.GetContext()->r1.u64 == stack,
                "PPC context restore");
        GuestLog("PASS synthetic PPCFunc dispatcher result=49, stack ABI and context restore");
    }
    Require(memory.DestroyFunctionTable(kCode), "release synthetic function table");
    RunHomebrewCodegenProbe(memory, allocation, allocation + kAllocationSize - 0x100);
#if GHWOR_RECOMP
    RunGhworCodegenProbe(memory, allocation, allocation + kAllocationSize - 0x100);
#endif
    memory.SystemHeapFree(allocation);
}

class ProbeAppInfo final : public rex::IModule, public rex::IAppInfo,
                           public rex::IAppNativeWindow {
public:
    explicit ProbeAppInfo(SDL_Window* window) {
        auto* native = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        Require(native != nullptr, "SDL Android native window unavailable");
        ANativeWindow_acquire(native);
        surface_.type = rex::NativeWindow::Type::kAndroid;
        surface_.window = native;
        surface_.sdl = window;
    }
    ~ProbeAppInfo() override { ANativeWindow_release(static_cast<ANativeWindow*>(surface_.window)); }
    rex::NativeWindow GetAppNativeWindow() const override { return surface_; }
    REX_MODULE_SERVES(rex::IAppInfo, rex::IAppNativeWindow)
    std::string_view GetName() const override { return "android-runtime-probe"; }
    std::string_view GetAppName() const override { return "Runtime probe"; }
    const rex::AppSysRequirements& GetRequirements() const override { return requirements_; }
    rex::Result<void> Connect(rex::IInterfaceFactory&) override { return {}; }
    void Disconnect() override {}
    rex::Result<void> Init() override { return {}; }
    void Shutdown() override {}
    rex::IInterface* QueryInterface(std::string_view name, rex::u32 version) override {
        return rex::FindModuleInterface<rex::IAppInfo, rex::IAppNativeWindow>(*this, name, version);
    }
private:
    rex::NativeWindow surface_{};
    rex::AppSysRequirements requirements_{.graphics_family=rex::GraphicsFamily::kXenos,
                                           .audio=true, .input=true, .ui=false};
};


// Generic kernel probe, with no executable or source assets. The tool-mode
// runtime uses the same kernel services as a loaded title; the thread start
// routines below are original, hand-written PPC ABI functions.
constexpr rex::u32 kKernelProbeCode = 0x8F000000;
constexpr rex::u32 kKernelProbeNoSlots = 0xFFFFFFFFu;
constexpr rex::u32 kKernelProbeTlsSlots = 8;
std::atomic<rex::u32> kernel_probe_process{0};
std::atomic_bool kernel_probe_completed{false};

rex::u32 CallKernelProbeExport(PPCContext& ctx, rex::u8* base,
                              std::string_view name,
                              std::initializer_list<rex::u64> args = {}) {
    using namespace rex::kernel;
    PPCRegister* regs[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6,
                          &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
    Require(args.size() <= std::size(regs), "kernel probe register argument count");
    for (auto* reg : regs) reg->u64 = 0;
    std::size_t i = 0;
    for (auto value : args) regs[i++]->u64 = value;
    for (const auto& entry : GetExports(ExportModule::kXboxkrnl)) {
        if (entry.name != name || !entry.fn) continue;
        const auto* ordinal = FindByOrdinal(ExportModule::kXboxkrnl, entry.ordinal);
        Require(ordinal && ordinal->fn == entry.fn && ordinal->name == name,
                "kernel probe ordinal resolution");
        ordinal->fn(ctx, base);
        return ctx.r3.u32;
    }
    throw std::runtime_error(std::string("kernel export not found: ") + std::string(name));
}

// Run on the real guest thread, not the calling SDL thread. Recover the
// synthetic process from its PCR and verify kernel time and no-TLS semantics.
REX_FUNC(KernelProbeNoTls) {
    using namespace rex;
    using namespace rex::kernel;
    try {
        const u32 scratch = ctx.r3.u32;
        auto* state = ThreadState::Get();
        Require(state && state->GetRuntime() == GetProcessRuntime() && state->GetThreadID() != 0,
                "guest ThreadState/runtime binding");
        Require(ctx.r13.u32 != 0 && ctx.r1.u32 != 0, "guest PCR and stack registers");
        const auto* pcr = reinterpret_cast<const X_KPCR*>(base + ctx.r13.u32);
        const u32 thread_address = static_cast<u32>(pcr->prcb_data.current_thread);
        Require(thread_address != 0, "guest PCR current thread");
        const auto* thread = reinterpret_cast<const X_KTHREAD*>(base + thread_address);
        const u32 process = static_cast<u32>(thread->process);
        Require(process != 0, "guest thread process");
        Require(CallKernelProbeExport(ctx, base, "KeTlsAlloc") == kKernelProbeNoSlots,
                "empty synthetic process unexpectedly has TLS slots");
        Require(CallKernelProbeExport(ctx, base, "KeTlsSetValue", {0, 123}) == 0,
                "empty process TLS write unexpectedly succeeded");
        Require(CallKernelProbeExport(ctx, base, "KeTlsGetValue", {0}) == 0,
                "empty process TLS read must return zero");
        memory::store_and_swap<u64>(base + scratch, 0);
        CallKernelProbeExport(ctx, base, "KeQuerySystemTime", {scratch});
        Require(memory::load_and_swap<u64>(base + scratch) != 0, "guest system time write");
        kernel_probe_process.store(process, std::memory_order_release);
        kernel_probe_completed.store(true, std::memory_order_release);
    } catch (const std::exception& error) {
        GuestLog(error.what());
    }
    ctx.r3.u64 = 0;
}

REX_FUNC(KernelProbeTlsEvent) {
    using namespace rex;
    try {
        const u32 scratch = ctx.r3.u32;
        const u32 slot = CallKernelProbeExport(ctx, base, "KeTlsAlloc");
        Require(slot < kKernelProbeTlsSlots, "synthetic TLS allocation");
        Require(CallKernelProbeExport(ctx, base, "KeTlsGetValue", {slot}) == 0,
                "new TLS slot not zeroed");
        constexpr u32 kValue = 0x51A7BEEF;
        Require(CallKernelProbeExport(ctx, base, "KeTlsSetValue", {slot, kValue}) == 1,
                "TLS set failed");
        Require(CallKernelProbeExport(ctx, base, "KeTlsGetValue", {slot}) == kValue,
                "TLS round-trip mismatch");
        Require(CallKernelProbeExport(ctx, base, "KeTlsSetValue", {kKernelProbeTlsSlots, 7}) == 0,
                "out-of-range TLS write accepted");
        Require(CallKernelProbeExport(ctx, base, "KeTlsFree", {slot}) == 1,
                "TLS free failed");
        Require(CallKernelProbeExport(ctx, base, "KeTlsGetValue", {slot}) == 0,
                "freed TLS value not cleared");
        Require(CallKernelProbeExport(ctx, base, "KeTlsAlloc") == slot,
                "freed TLS index not reusable");
        Require(CallKernelProbeExport(ctx, base, "KeTlsFree", {slot}) == 1,
                "TLS second free failed");

        memory::store_and_swap<u32>(base + scratch, 0);
        memory::store_and_swap<u64>(base + scratch + 8, 0);
        Require(CallKernelProbeExport(ctx, base, "NtCreateEvent", {scratch, 0, 0, 0}) == 0,
                "create unsignaled event");
        const u32 event = memory::load_and_swap<u32>(base + scratch);
        Require(event != 0, "guest event handle");
        const u32 unsignaled = CallKernelProbeExport(ctx, base, "NtWaitForSingleObjectEx",
                                                   {event, 1, 0, scratch + 8});
        Require(unsignaled == 0x102u, "unsignaled event did not time out");
        Require(CallKernelProbeExport(ctx, base, "NtSetEvent", {event, 0}) == 0,
                "signal guest event");
        Require(CallKernelProbeExport(ctx, base, "NtWaitForSingleObjectEx",
                                     {event, 1, 0, scratch + 8}) == 0,
                "signaled event wait");
        Require(CallKernelProbeExport(ctx, base, "NtClose", {event}) == 0,
                "close guest event handle");
        kernel_probe_completed.store(true, std::memory_order_release);
    } catch (const std::exception& error) {
        GuestLog(error.what());
    }
    ctx.r3.u64 = 0;
}

struct KernelProbeBinding {
    rex::kernel::ThreadState* previous = rex::kernel::ThreadState::Get();
    explicit KernelProbeBinding(rex::kernel::ThreadState* current) {
        rex::kernel::ThreadState::Bind(current);
    }
    ~KernelProbeBinding() { rex::kernel::ThreadState::Bind(previous); }
};

void RunKernelProbeThread(rex::kernel::TitleRuntime& runtime, PPCContext& host_ctx,
                          rex::u8* base, rex::u32 scratch, PPCFunc* routine) {
    using namespace rex;
    auto thunk = runtime.AllocateThunk(routine);
    RequireResult(thunk, "allocate guest start thunk");
    auto mapped = runtime.FindFunction(*thunk);
    RequireResult(mapped, "resolve guest start thunk");
    Require(*mapped == routine, "guest start thunk address mismatch");
    kernel_probe_completed.store(false, std::memory_order_relaxed);
    memory::store_and_swap<u32>(base + scratch, 0);
    memory::store_and_swap<u32>(base + scratch + 4, 0);
    // Give the host an owned thread handle before permitting guest execution.
    Require(CallKernelProbeExport(host_ctx, base, "ExCreateThread",
              {scratch, 0x10000, scratch + 4, 0, *thunk, scratch + 0x40, 1}) == 0,
            "ExCreateThread (suspended)");
    const u32 handle = memory::load_and_swap<u32>(base + scratch);
    const u32 tid = memory::load_and_swap<u32>(base + scratch + 4);
    Require(handle != 0 && tid != 0, "guest thread handle/id");
    Require(CallKernelProbeExport(host_ctx, base, "NtResumeThread", {handle, 0}) == 0,
            "NtResumeThread");
    memory::store_and_swap<u64>(base + scratch + 8, static_cast<u64>(-100000000LL));
    const u32 joined = CallKernelProbeExport(host_ctx, base, "NtWaitForSingleObjectEx",
                                             {handle, 1, 0, scratch + 8});
    Require(joined == 0, "guest thread join (10 second deadline)");
    Require(CallKernelProbeExport(host_ctx, base, "NtClose", {handle}) == 0,
            "close guest thread handle");
    Require(kernel_probe_completed.load(std::memory_order_acquire), "guest thread body failed");
}

void CheckKernelProbe() {
    using namespace rex;
    using namespace rex::kernel;
    GuestLog("START asset-free TitleRuntime and kernel exports");
    const ppc::PPCImage empty{};
    TitleRuntime runtime(empty);
    // Each round must construct fresh memory, kernel threads and TLS state.
    for (int round = 1; round <= 2; ++round) {
        kernel_probe_process.store(0, std::memory_order_relaxed);
        Require(!runtime.IsLoaded() && GetProcessRuntime() == nullptr,
                "kernel lifecycle initial state");
        RequireResult(runtime.Load(), "TitleRuntime::Load (asset-free tool mode)");
        Require(runtime.IsLoaded() && !runtime.IsRunning() && GetProcessRuntime() == &runtime,
                "loaded kernel runtime state");
        GuestLog("PASS TitleRuntime::Load (tool mode, no executable)");
        Require(!runtime.Load(), "duplicate runtime load accepted");
        {
            auto& guest = GetAddressSpace(runtime);
            auto& dispatcher = GetFunctionDispatcher(runtime);
            Require(dispatcher.InitializeFunctionTable(kKernelProbeCode, 0x10000,
                        kKernelProbeCode, 0x100000, true), "kernel probe function table");
            StartDPCQueue(runtime);
            const u32 scratch = guest.SystemHeapAlloc(0x100, 0x20);
            Require(scratch != 0, "kernel probe guest scratch");
            ThreadState host(0, 0, 0, &guest, &runtime);
            KernelProbeBinding binding(&host);
            auto* base = guest.GetVirtualMembase();
            RunKernelProbeThread(runtime, *host.GetContext(), base, scratch, &KernelProbeNoTls);
            GuestLog("PASS kernel export ordinals, guest thread create/resume/join and system time");
            const u32 process_address = kernel_probe_process.load(std::memory_order_acquire);
            Require(process_address != 0, "synthetic process address missing");
            auto* process = guest.TryTranslateVirtual<X_KPROCESS*>(
                process_address, kMemoryProtectRead | kMemoryProtectWrite);
            Require(process && static_cast<u16>(process->tls_slot_size) == 0,
                    "synthetic process TLS layout");
            // Like the SDK TLS unit fixture, install a small synthetic process
            // slot bitmap before creating a new thread. No XEX header is used.
            process->tls_slot_size = static_cast<u16>(4 * kKernelProbeTlsSlots);
            for (auto& bits : process->tls_slot_bitmap) bits = 0;
            process->tls_slot_bitmap[0] = 0xFF000000u;
            RunKernelProbeThread(runtime, *host.GetContext(), base, scratch, &KernelProbeTlsEvent);
            GuestLog("PASS synthetic process TLS allocate/set/get/free/reuse and event wait/signal");
            guest.SystemHeapFree(scratch);
        }
        runtime.Unload();
        Require(!runtime.IsLoaded() && !runtime.IsRunning() && GetProcessRuntime() == nullptr,
                "kernel runtime unload state");
        GuestLog(round == 1 ? "PASS TitleRuntime::Unload round 1" :
                             "PASS TitleRuntime::Load/Unload round 2");
    }
}

// Execute the existing original geometry probe from the live synthetic guest.
void CheckXenosRing(PPCContext& guest_ctx, rex::u8* guest_base,
                    rex::kernel::GuestAddressSpace& memory, LogcatSink& sink,
                    const std::function<void(rex::u32)>& tick) {
    using namespace rex;
    GuestLog("START Xenos Vulkan command processor synthetic ring");
    const u32 allocation = memory.SystemHeapAlloc(0x2000, 0x1000,
                                                   kernel::kSystemHeapPhysical);
    Require(allocation != 0, "Xenos ring physical allocation");
    // One independently allocated, page-aligned 128x128 RGBA8 tiled surface.
    constexpr u32 kSide = 128;
    constexpr u32 kFrameBytes = kSide * kSide * 4;
    const u32 framebuffer = memory.SystemHeapAlloc(kFrameBytes, 0x1000,
                                                    kernel::kSystemHeapPhysical);
    Require(framebuffer != 0, "resolve framebuffer allocation");
    const u32 frame_physical = memory.GetPhysicalAddress(framebuffer);
    Require((frame_physical & 0xfff) == 0, "resolve framebuffer alignment");
    auto* frame_bytes = memory.TranslatePhysical<u8*>(frame_physical);
    Require(frame_bytes != nullptr, "resolve framebuffer translation");
    std::memset(frame_bytes, 0xA5, kFrameBytes);
    const u32 ring = memory.GetPhysicalAddress(allocation);
    const u32 writeback = ring + 0x1000;
    const u32 target = ring + 0x1100;
    auto put = [&](u32 address, u32 value) {
        memory.TranslatePhysical<be_u32*>(address)->Store(value, std::memory_order_release);
    };
    auto get = [&](u32 address) -> u32 {
        return memory.TranslatePhysical<const be_u32*>(address)->Load(std::memory_order_acquire);
    };
    put(writeback, 0);
    for (u32 offset = 0; offset < 16; offset += 4) {
        put(target + offset, 0);
    }

    // The title owns these allocations until its GPU is detached on Unload.
    CallKernelProbeExport(guest_ctx, guest_base, "VdInitializeRingBuffer", {ring, 9});
    CallKernelProbeExport(guest_ctx, guest_base, "VdEnableRingBufferRPtrWriteBack", {writeback, 6});
    auto write_reg = [](u32 index, u32 value) {
        ppc::MMIOStore32(ppc::MMIOBlockBase(ppc::MMIOBlock::kGPU) + index * 4, value);
    };
    GuestLog("PASS live title kernel GPU ring setup and PPC MMIO route");
    constexpr u32 swap = std::to_underlying(xenos::Endian::k8in32);
    constexpr u32 kRingWords = 1024; // 1 << (9+3) bytes / 4.
    u32 wptr = 0, ring_wraps = 0;
    auto emit = [&](u32 word) {
        const u32 next = (wptr + 1) & (kRingWords - 1);
        Require(next != get(writeback), "synthetic ring would overrun consumer");
        put(ring + 4 * wptr, word);
        wptr = next;
        if (!wptr) ++ring_wraps;
    };
    auto submit = [&](u32 destination, u32 value, u32 fence) {
        // Original synthetic data sent via real GPU register / packet handling.
        const u32 packets[] = {
            xenos::BuildPacketType3(xenos::PM4_MEM_WRITE, 2),
            destination | swap,
            value,
            xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3),
            0,
            (destination + 4) | swap,
            fence,
        };
        for (u32 word : packets) {
            emit(word);
        }
        write_reg(std::to_underlying(xenos::Register::CP_RB_WPTR), wptr);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (get(writeback) != wptr && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        __android_log_print(ANDROID_LOG_INFO, kTag,
            "Xenos ring: wptr=%u rptr=%u mem=%08x fence=%08x",
            wptr, get(writeback), get(destination), get(destination + 4));
        Require(get(writeback) == wptr, "Xenos ring read-pointer writeback timeout");
        Require(get(destination) == value, "Xenos PM4_MEM_WRITE mismatch");
        Require(get(destination + 4) == fence, "Xenos PM4_EVENT_WRITE_SHD mismatch");
    };
    submit(target, 0x51A7B10Cu, 0x7E570001u);
    GuestLog("PASS Xenos PM4 MEM_WRITE, EVENT_WRITE_SHD and read-pointer writeback");
    submit(target + 8, 0xA13C52D4u, 0x7E570002u);
    Require(get(target) == 0x51A7B10Cu && get(target + 4) == 0x7E570001u,
            "Xenos second submission corrupted first result");
    GuestLog("PASS Xenos second ring submission and preserved guest memory");

    // Only original test geometry and shaders; no executable or asset input.
    GuestLog("START Xenos synthetic triangle");
    sink.xenos_draw_completed.store(false, std::memory_order_relaxed);
    sink.xenos_background_completed.store(false, std::memory_order_relaxed);
    const u32 vertex_address = ring + 0x1200;
    const u32 background_address = ring + 0x1300;
    const u32 resolve_rect_address = ring + 0x1400;
    const u32 completion = ring + 0x1140;
    put(completion, 0);
    constexpr std::array<float, 12> vertices{
        -0.65f, -0.55f, 0.5f, 1.0f,
         0.65f, -0.55f, 0.5f, 1.0f,
         0.00f,  0.65f, 0.5f, 1.0f};
    // Two triangles cover the viewport without depending on uninitialized
    // EDRAM or the optional render-target clear optimizer.
    constexpr std::array<float, 24> background_vertices{
        -1.f, -1.f, 0.5f, 1.f,  1.f, -1.f, 0.5f, 1.f,
        -1.f,  1.f, 0.5f, 1.f, -1.f,  1.f, 0.5f, 1.f,
         1.f, -1.f, 0.5f, 1.f,  1.f,  1.f, 0.5f, 1.f};
    // Resolve rectangle vertices are screen-space float2, not clip-space float4.
    constexpr std::array<float, 6> resolve_vertices{0.f, 0.f, 128.f, 0.f, 0.f, 128.f};
    auto store_vertices = [&](u32 address, const auto& data) {
        for (u32 i = 0; i < data.size(); ++i) {
            put(address + i * sizeof(float), std::bit_cast<u32>(data[i]));
        }
    };
    store_vertices(vertex_address, vertices);
    store_vertices(background_address, background_vertices);
    store_vertices(resolve_rect_address, resolve_vertices);

    // All register writes are emitted as Type 0 packets on the already tested
    // ring, rather than reaching inside the driver from the app.
    auto reg = [&](xenos::Register name, u32 word) {
        emit(xenos::BuildPacketType0(std::to_underlying(name), 1));
        emit(word);
    };
    auto freg = [&](xenos::Register name, float v) {
        reg(name, std::bit_cast<u32>(v));
    };
    using R = xenos::Register;
    xenos::reg::RB_MODECONTROL mode{};
    mode.edram_mode = xenos::EDRAMMode::kColorDepth;
    reg(R::RB_MODECONTROL, mode.value);
    xenos::reg::RB_SURFACE_INFO surface{};
    surface.surface_pitch = kSide;
    reg(R::RB_SURFACE_INFO, surface.value);
    xenos::reg::RB_COLOR_INFO color{};
    color.color_format = xenos::ColorRenderTargetFormat::k_8_8_8_8;
    reg(R::RB_COLOR_INFO, color.value);
    reg(R::RB_COLOR_MASK, 0xf);
    reg(R::RB_DEPTHCONTROL, 0);
    reg(R::RB_COLORCONTROL, 0);
    xenos::reg::RB_BLENDCONTROL blend{};
    blend.color_srcblend = xenos::BlendFactor::kOne;
    blend.alpha_srcblend = xenos::BlendFactor::kOne;
    reg(R::RB_BLENDCONTROL0, blend.value);

    reg(R::PA_SC_SCREEN_SCISSOR_TL, 0);
    reg(R::PA_SC_SCREEN_SCISSOR_BR, kSide | (kSide << 16));
    reg(R::PA_SC_WINDOW_SCISSOR_TL, 1u << 31);
    reg(R::PA_SC_WINDOW_SCISSOR_BR, kSide | (kSide << 16));
    reg(R::PA_SC_WINDOW_OFFSET, 0);
    reg(R::PA_CL_CLIP_CNTL, 0);
    reg(R::PA_SU_SC_MODE_CNTL, 0);
    // Pixel centers at .5: the viewport and resolve rectangle have exact edges.
    xenos::reg::PA_SU_VTX_CNTL vertex_control{};
    vertex_control.pix_center = xenos::PixelCenter::kOGLHalf;
    reg(R::PA_SU_VTX_CNTL, vertex_control.value);
    reg(R::PA_SC_VIZ_QUERY, 0);
    // Enable all viewport scale/offsets. Shader exports homogeneous XYZW.
    reg(R::PA_CL_VTE_CNTL, 0x43f);
    freg(R::PA_CL_VPORT_XSCALE, 64.f);
    freg(R::PA_CL_VPORT_XOFFSET, 64.f);
    freg(R::PA_CL_VPORT_YSCALE, -64.f);
    freg(R::PA_CL_VPORT_YOFFSET, 64.f);
    freg(R::PA_CL_VPORT_ZSCALE, 1.f);
    freg(R::PA_CL_VPORT_ZOFFSET, 0.f);
    freg(R::PA_CL_GB_VERT_CLIP_ADJ, 1.f);
    freg(R::PA_CL_GB_VERT_DISC_ADJ, 1.f);
    freg(R::PA_CL_GB_HORZ_CLIP_ADJ, 1.f);
    freg(R::PA_CL_GB_HORZ_DISC_ADJ, 1.f);

    xenos::reg::SQ_PROGRAM_CNTL program{};
    program.vs_num_reg = 1; // r0 and r1
    program.ps_num_reg = 0; // r0
    program.vs_export_mode = xenos::VertexShaderExportMode::kPosition1Vector;
    reg(R::SQ_PROGRAM_CNTL, program.value);
    reg(R::SQ_CONTEXT_MISC, 0);
    reg(R::SQ_VS_CONST, 0x000ff000);
    reg(R::SQ_PS_CONST, 0x000ff100);
    reg(R::VGT_MIN_VTX_INDX, 0);
    reg(R::VGT_MAX_VTX_INDX, 2);
    reg(R::VGT_INDX_OFFSET, 0);
    reg(R::VGT_OUTPUT_PATH_CNTL, 0);

    auto set_fetch = [&](u32 address, u32 words) {
        xenos::VertexFetch fetch{};
        fetch.type = xenos::FetchConstantType::kVertex;
        fetch.address = address >> 2;
        fetch.endian = xenos::Endian::k8in32;
        fetch.size = words;
        reg(R::SHADER_CONSTANT_FETCH_00_0, fetch.dword_0);
        reg(R::SHADER_CONSTANT_FETCH_00_1, fetch.dword_1);
    };
    auto set_color = [&](float red, float green, float blue) {
        freg(R::SHADER_CONSTANT_256_X, red);
        freg(R::SHADER_CONSTANT_256_Y, green);
        freg(R::SHADER_CONSTANT_256_Z, blue);
        freg(R::SHADER_CONSTANT_256_W, 1.f);
    };

    // Synthetic Xenos microcode, following the public SDK instruction layouts:
    // VS: exec_end [vfetch_full r1.xyzw, r0.x, vf0; max oPos, r1, r1].
    // PS: exec_end [max oC0, c0, c0].
    constexpr u32 exec_end = std::to_underlying(xenos::ucode::ControlFlowOpcode::kExecEnd);
    constexpr u32 op_max = std::to_underlying(xenos::ucode::AluVectorOpcode::kMax);
    constexpr u32 float4 = std::to_underlying(xenos::VertexFormat::k_32_32_32_32_FLOAT);
    constexpr u32 export_pos = std::to_underlying(xenos::ucode::ExportRegister::kVSPosition);
    constexpr u32 export_color = std::to_underlying(xenos::ucode::ExportRegister::kPSColor0);
    constexpr std::array<u32, 9> vs{
        1u | (2u << 12) | (0b1001u << 16), exec_end << 12, 0u,
        (1u << 12) | (1u << 19), 0b011'010'001'000u | (float4 << 16), 4u,
        export_pos | (1u << 15) | (0xfu << 16), 0u,
        (1u << 16) | (1u << 8) | (op_max << 24) | (7u << 29)};
    constexpr std::array<u32, 6> ps{
        1u | (1u << 12), exec_end << 12, 0u,
        export_color | (1u << 15) | (0xfu << 16), 0u, op_max << 24};
    auto load_shader = [&](xenos::ShaderType type, const auto& words) {
        emit(xenos::BuildPacketType3(xenos::PM4_IM_LOAD_IMMEDIATE,
                                    static_cast<u16>(words.size() + 2)));
        emit(std::to_underlying(type));
        emit(static_cast<u32>(words.size()));
        for (u32 word : words) emit(word);
    };
    load_shader(xenos::ShaderType::kVertex, vs);
    load_shader(xenos::ShaderType::kPixel, ps);
    auto emit_draw = [&](xenos::PrimitiveType type, u32 count) {
        xenos::reg::VGT_DRAW_INITIATOR draw{};
        draw.prim_type = type;
        draw.source_select = xenos::SourceSelect::kAutoIndex;
        draw.num_indices = count;
        emit(xenos::BuildPacketType3(xenos::PM4_DRAW_INDX_2, 1));
        emit(draw.value);
    };
    // Draw 1: all 16384 pixels must acquire the dark-blue background.
    set_fetch(background_address, static_cast<u32>(background_vertices.size()));
    reg(R::VGT_MAX_VTX_INDX, 5);
    set_color(16.f / 255.f, 32.f / 255.f, 64.f / 255.f);
    emit_draw(xenos::PrimitiveType::kTriangleList, 6);
    // Draw 2: overwrite the center with the original teal test triangle.
    set_fetch(vertex_address, static_cast<u32>(vertices.size()));
    reg(R::VGT_MAX_VTX_INDX, 2);
    set_color(0.125f, 0.8f, 0.6f);
    emit_draw(xenos::PrimitiveType::kTriangleList, 3);
    emit(xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3));
    emit(0);
    emit(completion | swap);
    emit(0x7E570003u);
    write_reg(std::to_underlying(R::CP_RB_WPTR), wptr);
    const auto draw_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (get(writeback) != wptr && std::chrono::steady_clock::now() < draw_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
        "Xenos draw: wptr=%u rptr=%u fence=%08x completed=%d",
        wptr, get(writeback), get(completion),
        static_cast<int>(sink.xenos_draw_completed.load(std::memory_order_acquire)));
    Require(get(writeback) == wptr, "synthetic triangle PM4 timeout");
    Require(get(completion) == 0x7E570003u, "synthetic triangle PM4 fence mismatch");
    Require(sink.xenos_draw_completed.load(std::memory_order_acquire),
            "synthetic triangle did not complete a real Vulkan draw with both shaders and vf0");
    GuestLog("PASS Xenos synthetic triangle: shader translation, vertex fetch and Vulkan GPU fence");

    Require(sink.xenos_background_completed.load(std::memory_order_acquire),
            "synthetic background draw did not complete");
    GuestLog("PASS Xenos background and triangle Vulkan draws");

    // Copy RT0's EDRAM into a guest tiled RGBA8 surface. The SDK's copy mode
    // interprets vf0 as three float2 screen-space rectangle vertices.
    GuestLog("START Xenos EDRAM resolve to physical framebuffer");
    set_fetch(resolve_rect_address, static_cast<u32>(resolve_vertices.size()));
    mode.edram_mode = xenos::EDRAMMode::kCopy;
    reg(R::RB_MODECONTROL, mode.value);
    xenos::reg::RB_COPY_CONTROL copy{};
    copy.copy_src_select = 0;
    copy.copy_sample_select = xenos::CopySampleSelect::k0;
    copy.copy_command = xenos::CopyCommand::kRaw;
    reg(R::RB_COPY_CONTROL, copy.value);
    xenos::reg::RB_COPY_DEST_INFO dest{};
    dest.copy_dest_format = xenos::ColorFormat::k_8_8_8_8;
    dest.copy_dest_number = xenos::SurfaceNumberFormat::kUnsignedRepeatingFraction;
    dest.copy_dest_endian = xenos::Endian128::kNone;
    reg(R::RB_COPY_DEST_INFO, dest.value);
    xenos::reg::RB_COPY_DEST_PITCH pitch{};
    pitch.copy_dest_pitch = kSide;
    pitch.copy_dest_height = kSide;
    reg(R::RB_COPY_DEST_PITCH, pitch.value);
    reg(R::RB_COPY_DEST_BASE, frame_physical);
    emit_draw(xenos::PrimitiveType::kRectangleList, 3);

    const u32 resolve_fence = completion + 4;
    put(resolve_fence, 0);
    emit(xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3));
    emit(0);
    emit(resolve_fence | swap);
    emit(0x7E570004u);
    write_reg(std::to_underlying(R::CP_RB_WPTR), wptr);
    const auto resolve_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (get(writeback) != wptr && std::chrono::steady_clock::now() < resolve_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
        "Xenos resolve: wptr=%u rptr=%u fence=%08x frame=%08x",
        wptr, get(writeback), get(resolve_fence), frame_physical);
    Require(get(writeback) == wptr, "EDRAM resolve PM4 timeout");
    // The full readback copies to guest memory before this release-store fence.
    Require(get(resolve_fence) == 0x7E570004u, "EDRAM resolve completion fence mismatch");

    using Pixel = std::array<u8, 4>;
    constexpr Pixel background_rgba{16, 32, 64, 255};
    constexpr Pixel triangle_rgba{32, 204, 153, 255};
    auto read_pixel = [&](u32 offset) -> Pixel {
        return {frame_bytes[offset], frame_bytes[offset + 1],
                frame_bytes[offset + 2], frame_bytes[offset + 3]};
    };
    auto matches = [](const Pixel& actual, const Pixel& expected) {
        for (size_t i = 0; i < actual.size(); ++i) {
            const int delta = int(actual[i]) - int(expected[i]);
            if (delta < -2 || delta > 2) return false;
        }
        return true;
    };
    auto print_pixel = [&](const char* label, const Pixel& pixel) {
        __android_log_print(ANDROID_LOG_INFO, kTag, "Xenos pixel %s RGBA=%u,%u,%u,%u",
            label, unsigned(pixel[0]), unsigned(pixel[1]), unsigned(pixel[2]), unsigned(pixel[3]));
    };
    // At 32x32 macro-tile origins, RGBA8 tiled addressing reduces to
    // (tile_y * pitch_tiles + tile_x) * 4096. This checks known locations
    // without invoking the GPU's own tiling implementation.
    auto tile_origin = [&](u32 x, u32 y) {
        return ((y / 32) * (kSide / 32) + x / 32) * 4096u;
    };
    const Pixel center = read_pixel(tile_origin(64, 64));
    const Pixel top_left = read_pixel(tile_origin(0, 0));
    const Pixel top_right = read_pixel(tile_origin(96, 0));
    const Pixel lower_left = read_pixel(tile_origin(0, 96));
    print_pixel("center", center);
    print_pixel("top-left", top_left);
    print_pixel("top-right-tile", top_right);
    print_pixel("lower-left-tile", lower_left);
    u32 foreground_count = 0, background_count = 0, unexpected_count = 0;
    Pixel first_unexpected{};
    // Tiling permutes the 16384 pixels, so counting all physical words checks
    // the coverage independently of the intra-tile swizzle.
    for (u32 offset = 0; offset < kFrameBytes; offset += 4) {
        const auto pixel = read_pixel(offset);
        if (matches(pixel, triangle_rgba)) {
            ++foreground_count;
        } else if (matches(pixel, background_rgba)) {
            ++background_count;
        } else {
            if (!unexpected_count) first_unexpected = pixel;
            ++unexpected_count;
        }
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
        "Xenos framebuffer RGBA8: foreground=%u background=%u unexpected=%u total=%u",
        foreground_count, background_count, unexpected_count, kSide * kSide);
    if (unexpected_count) print_pixel("first-unexpected", first_unexpected);
    Require(matches(center, triangle_rgba), "EDRAM readback center color mismatch");
    Require(matches(top_left, background_rgba) && matches(top_right, background_rgba) &&
            matches(lower_left, background_rgba), "EDRAM readback background color mismatch");
    // Analytical triangle area: (83.2 * 76.8)/2 ~= 3195 pixels (19.5%).
    // Allow generous variation for different rasterization conventions, but
    // fail if the triangle is absent, covers the screen, or pixels are stale.
    Require(foreground_count >= 2750 && foreground_count <= 3650,
            "EDRAM readback triangle coverage mismatch");
    Require(unexpected_count == 0, "EDRAM readback contained unexpected pixels");
    Require(background_count + foreground_count == kSide * kSide,
            "EDRAM readback did not contain the full framebuffer");
    GuestLog("PASS Xenos EDRAM resolve and RGBA8 framebuffer readback");
    GuestLog("PASS Xenos triangle pixel colors and raster coverage");

    // Use the *same* verified EDRAM resolve, with no CPU upload or host drawing
    // of the pattern. The Xenos texture cache reads this tiled RGBA8 resource.
    GuestLog("START Xenos PM4_XE_SWAP from resolved framebuffer");
    sink.xenos_guest_refreshed.store(false, std::memory_order_relaxed);
    sink.xenos_guest_presented.store(false, std::memory_order_relaxed);
    Require((frame_physical >> 12) != 0, "PM4 swap framebuffer page is zero");
    xenos::TextureFetch frontbuffer{};
    frontbuffer.type = xenos::FetchConstantType::kTexture;
    frontbuffer.sign_x = xenos::TextureSign::kUnsigned;
    frontbuffer.sign_y = xenos::TextureSign::kUnsigned;
    frontbuffer.sign_z = xenos::TextureSign::kUnsigned;
    frontbuffer.sign_w = xenos::TextureSign::kUnsigned;
    frontbuffer.clamp_x = xenos::ClampMode::kClampToEdge;
    frontbuffer.clamp_y = xenos::ClampMode::kClampToEdge;
    frontbuffer.clamp_z = xenos::ClampMode::kClampToEdge;
    frontbuffer.pitch = kSide / 32;
    frontbuffer.tiled = 1;
    frontbuffer.format = xenos::TextureFormat::k_8_8_8_8;
    frontbuffer.endianness = xenos::Endian::kNone;
    frontbuffer.base_address = frame_physical >> 12;
    frontbuffer.size_2d.width = kSide - 1;
    frontbuffer.size_2d.height = kSide - 1;
    frontbuffer.dimension = xenos::DataDimension::k2DOrStacked;
    frontbuffer.swizzle = xenos::REXGPU_SWIZZLE_RGBA;
    frontbuffer.mag_filter = xenos::TextureFilter::kPoint;
    frontbuffer.min_filter = xenos::TextureFilter::kPoint;
    frontbuffer.mip_filter = xenos::TextureFilter::kBaseMap;
    reg(R::SHADER_CONSTANT_FETCH_00_0, frontbuffer.dword_0);
    reg(R::SHADER_CONSTANT_FETCH_00_1, frontbuffer.dword_1);
    reg(R::SHADER_CONSTANT_FETCH_00_2, frontbuffer.dword_2);
    reg(R::SHADER_CONSTANT_FETCH_00_3, frontbuffer.dword_3);
    reg(R::SHADER_CONSTANT_FETCH_00_4, frontbuffer.dword_4);
    reg(R::SHADER_CONSTANT_FETCH_00_5, frontbuffer.dword_5);

    const u32 swap_fence = completion + 8;
    put(swap_fence, 0);
    emit(xenos::BuildPacketType3(xenos::PM4_XE_SWAP, 4));
    emit(xenos::kSwapSignature);
    emit(frame_physical);
    emit(kSide);
    emit(kSide);
    emit(xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3));
    emit(0);
    emit(swap_fence | swap);
    emit(0x7E570005u);
    write_reg(std::to_underlying(R::CP_RB_WPTR), wptr);

    const auto swap_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (get(writeback) != wptr && std::chrono::steady_clock::now() < swap_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
        "Xenos swap: wptr=%u rptr=%u fence=%08x refreshed=%d",
        wptr, get(writeback), get(swap_fence),
        int(sink.xenos_guest_refreshed.load(std::memory_order_acquire)));
    Require(get(writeback) == wptr, "PM4_XE_SWAP ring timeout");
    Require(get(swap_fence) == 0x7E570005u, "PM4_XE_SWAP completion fence mismatch");
    Require(sink.xenos_guest_refreshed.load(std::memory_order_acquire),
            "PM4_XE_SWAP failed to refresh guest output");
    GuestLog("PASS Xenos PM4_XE_SWAP refreshed resolved 128x128 framebuffer");

    const auto present_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!sink.xenos_guest_presented.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < present_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Require(sink.xenos_guest_presented.load(std::memory_order_acquire),
            "live title swap did not present guest image");
    GuestLog("PASS live title guest framebuffer presented by SDK graphics system");
    // The original geometry is repainted with alternating colors, resolved,
    // and swapped every iteration. Fences prevent premature ring reuse.
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr u32 kStressFrames = 180;
    constexpr auto period = 33333us;
    const auto start = Clock::now();
    const auto hard_deadline = start + 90s;
    const u32 start_refresh = sink.xenos_refresh_count.load(std::memory_order_acquire);
    const u32 start_present = sink.xenos_present_checkpoints.load(std::memory_order_acquire);
    const u32 start_wraps = ring_wraps;
    u32 late_frames = 0;
    long long total_work_us = 0, max_work_us = 0;
    constexpr Pixel amber{230, 128, 26, 255};
    tick(0);
    GuestLog("START stability: 180 original rendered frames, target 30 Hz");
    for (u32 frame = 1; frame <= kStressFrames; ++frame) {
        Require(Clock::now() < hard_deadline, "continuous rendering 90-second deadline");
        const auto frame_start = Clock::now();
        const Pixel& expected = (frame & 1) ? amber : triangle_rgba;
        const u32 previous_refresh = sink.xenos_refresh_count.load(std::memory_order_acquire);
        const u32 fence = 0x53540000u | frame;

        mode.edram_mode = xenos::EDRAMMode::kColorDepth;
        reg(R::RB_MODECONTROL, mode.value);
        set_fetch(background_address, static_cast<u32>(background_vertices.size()));
        reg(R::VGT_MAX_VTX_INDX, 5);
        set_color(16.f / 255.f, 32.f / 255.f, 64.f / 255.f);
        emit_draw(xenos::PrimitiveType::kTriangleList, 6);
        set_fetch(vertex_address, static_cast<u32>(vertices.size()));
        reg(R::VGT_MAX_VTX_INDX, 2);
        set_color(expected[0] / 255.f, expected[1] / 255.f, expected[2] / 255.f);
        emit_draw(xenos::PrimitiveType::kTriangleList, 3);

        set_fetch(resolve_rect_address, static_cast<u32>(resolve_vertices.size()));
        mode.edram_mode = xenos::EDRAMMode::kCopy;
        reg(R::RB_MODECONTROL, mode.value);
        reg(R::RB_COPY_CONTROL, copy.value);
        reg(R::RB_COPY_DEST_INFO, dest.value);
        reg(R::RB_COPY_DEST_PITCH, pitch.value);
        reg(R::RB_COPY_DEST_BASE, frame_physical);
        emit_draw(xenos::PrimitiveType::kRectangleList, 3);

        reg(R::SHADER_CONSTANT_FETCH_00_0, frontbuffer.dword_0);
        reg(R::SHADER_CONSTANT_FETCH_00_1, frontbuffer.dword_1);
        reg(R::SHADER_CONSTANT_FETCH_00_2, frontbuffer.dword_2);
        reg(R::SHADER_CONSTANT_FETCH_00_3, frontbuffer.dword_3);
        reg(R::SHADER_CONSTANT_FETCH_00_4, frontbuffer.dword_4);
        reg(R::SHADER_CONSTANT_FETCH_00_5, frontbuffer.dword_5);
        emit(xenos::BuildPacketType3(xenos::PM4_XE_SWAP, 4));
        emit(xenos::kSwapSignature);
        emit(frame_physical);
        emit(kSide);
        emit(kSide);
        put(swap_fence, 0);
        emit(xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3));
        emit(0);
        emit(swap_fence | swap);
        emit(fence);
        write_reg(std::to_underlying(R::CP_RB_WPTR), wptr);
        const auto deadline = Clock::now() + 5s;
        while (get(writeback) != wptr && Clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        Require(get(writeback) == wptr && get(swap_fence) == fence,
                "continuous rendering ring/fence timeout");
        Require(sink.xenos_refresh_count.load(std::memory_order_acquire) == previous_refresh + 1,
                "continuous rendering guest output refresh missing");
        const Pixel actual = read_pixel(tile_origin(64, 64));
        if (!matches(actual, expected)) {
            print_pixel("stability-actual", actual);
            print_pixel("stability-expected", expected);
            throw std::runtime_error("continuous rendering stale/wrong triangle color");
        }
        Require(matches(read_pixel(tile_origin(0, 0)), background_rgba),
                "continuous rendering background mismatch");
        if (frame % 30 == 0) {
            u32 foreground = 0, background = 0;
            for (u32 offset = 0; offset < kFrameBytes; offset += 4) {
                const auto pixel = read_pixel(offset);
                if (matches(pixel, expected)) ++foreground;
                else if (matches(pixel, background_rgba)) ++background;
            }
            Require(foreground >= 2750 && foreground <= 3650 &&
                        foreground + background == kSide * kSide,
                    "continuous rendering framebuffer coverage");
        }
        tick(frame);
        const auto work = std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - frame_start).count();
        total_work_us += work;
        if (work > max_work_us) max_work_us = work;
        if (work > period.count()) ++late_frames;
        if (frame % 30 == 0) {
            __android_log_print(ANDROID_LOG_INFO, kTag,
                "STABILITY GPU frame=%u/%u ring_wraps=%u late=%u avg_work_ms=%.2f",
                frame, kStressFrames, ring_wraps - start_wraps, late_frames,
                double(total_work_us) / frame / 1000.0);
        }
        std::this_thread::sleep_until(frame_start + period);
    }
    const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    const u32 refreshes = sink.xenos_refresh_count.load(std::memory_order_acquire) - start_refresh;
    const u32 checkpoints = sink.xenos_present_checkpoints.load(std::memory_order_acquire) - start_present;
    Require(refreshes == kStressFrames, "continuous rendering refresh count mismatch");
    Require(ring_wraps - start_wraps >= 2, "continuous rendering did not exercise ring wrap");
    Require(checkpoints > 0, "no repeated successful host guest-image presents");
    __android_log_print(ANDROID_LOG_INFO, kTag,
        "PASS STABILITY GPU frames=%u refreshes=%u ring_wraps=%u present_checkpoints=%u "
        "elapsed_s=%.2f guest_refresh_hz=%.2f late=%u max_work_ms=%.2f",
        kStressFrames, refreshes, ring_wraps - start_wraps, checkpoints,
        elapsed, kStressFrames / elapsed, late_frames, double(max_work_us) / 1000.0);
    std::this_thread::sleep_for(1s);
}
} // namespace

void RunIntegratedTitleGpuProbe(PPCContext& ctx, rex::u8* base,
                                rex::kernel::TitleRuntime& runtime,
                                const std::function<void(rex::u32)>& tick) {
    auto* sink = g_live_sink.load(std::memory_order_acquire);
    Require(sink != nullptr, "integrated GPU log sink");
    CheckXenosRing(ctx, base, rex::kernel::GetAddressSpace(runtime), *sink, tick);
}

void RunSyntheticTitleProbe(const std::filesystem::path& private_root, SDL_Window* window,
                            rex::ui::IUIControl& ui, rex::gpu::IGraphicsControl& graphics);
void RunHomebrewTitleProbe(const std::filesystem::path&, rex::ui::IUIControl&);

bool RunIsoDiagnosticIfConfigured();
bool RunHomebrewIsoIfConfigured(const std::filesystem::path&, rex::ui::IUIControl&);

int RunGuestProbe(SDL_Window* window, const std::filesystem::path& game_iso) {
    const bool game = !game_iso.empty();
    GuestLog(game ? "START GHWoR disc" : "START ReXGlue guest probe");
    ProbeAppInfo app_info(window);
    LogcatSink sink;
    auto sink_guard = rex::GetLogger().AddSink(sink);
    ShutdownGuard shutdown;
    rex::Config config;
    config.code_modules = {&app_info};
    // The SDK creates and owns the live drivers. The host supplies one SDL surface.
    config.modules = {"rexfilesystem", "rexhid", "rexapu", "rexui", "rexgpu",
                      "rexxam", "rexxbdm", "rexkernel"};
    std::unique_ptr<char, decltype(&SDL_free)> pref(SDL_GetPrefPath("ReXGlue", game ? "GHWoR" : "RuntimeProbe"),
                                                   &SDL_free);
    Require(pref != nullptr, "SDL private directory");
    const auto root = std::filesystem::path(pref.get()) / (game ? "41560883" : "kernel-probe");
    std::filesystem::create_directories(root / "user");
    std::filesystem::create_directories(root / "cache");
    rex::ui::IUIControl* ui_control = nullptr;
    rex::gpu::IGraphicsControl* graphics_control = nullptr;
    config.select_plugins = [&](rex::IInterfaceFactory& factory,
                                rex::IInterfaceFactory& private_factory)
        -> rex::Result<std::vector<std::string>> {
        auto* kernel = private_factory.Get<rex::kernel::IKernelControl>();
        auto* settings = factory.Get<rex::ISettingsRegistry>();
        ui_control = private_factory.Get<rex::ui::IUIControl>();
        graphics_control = private_factory.Get<rex::gpu::IGraphicsControl>();
        if (!kernel || !settings || !ui_control || !graphics_control) {
            return rex::Err<std::vector<std::string>>(rex::ErrorCategory::kModule,
                                                     "missing kernel/settings controls");
        }
        kernel->SetControls(private_factory);
        graphics_control->SetUIPump([ui = ui_control](auto timeout) {
            return ui->ServePosts(timeout);
        });
        const std::pair<std::string_view, std::string> values[] = {
            {"gpu.driver", "vulkan"}, {"apu.driver", "sdl3"},
            {"apu.mute_unfocused", "false"}, {"hid.drivers", "sdl3"},
            {"hid.shared_pads", "true"}, {"hid.background_input", "true"},
            {"title.entry", ""}, {"title.game_root", ""}, {"title.imports", ""},
            {"kernel.headless", "true"}, {"app.user_root", (root / "user").string()},
            {"app.cache_root", (root / "cache").string()},
            {"app.config_file", (root / (game ? "ghwor.toml" : "probe.toml")).string()},
        };
        for (const auto& [name, value] : values) {
            auto set = settings->SetText(rex::SettingLayer::kTitle, name, value);
            if (!set) return std::unexpected(set.error());
        }
        if (game) {
            // Match GHWoR's controller and FMOD timing defaults from src/startup.cpp.
            const std::pair<std::string_view, std::string_view> defaults[] = {
                {"hid.gamepad_subtype", "6"}, {"hid.gamepad_guitar_layout", "gh3"},
                {"kernel.signin_guests", "true"}, {"kernel.signin_ui_cancel", "true"},
                {"apu.callback_min_interval_us", "3000"}, {"apu.max_queued_frames", "4"},
                {"apu.keep_time", "true"}, {"gpu.xenos.render_target_draw_clears", "false"},
                {"gpu.xenos.clear_memory_page_state", "false"},
            };
            for (const auto& [name, value] : defaults) {
                auto set = settings->SetText(rex::SettingLayer::kTitle, name, value);
                if (!set) return std::unexpected(set.error());
            }
        }
        return std::vector<std::string>{"rexgpu-xenos-vulkan", "rexapu-sdl3", "rexhid-sdl3"};
    };
    RequireResult(rex::Init(config), "ReXGlue Init with kernel services");
    auto* gfx = rex::AppInterfaces::Get<rex::gpu::IGraphicsSystem>();
    Require(gfx && gfx->HasDriver(), "live graphics driver unavailable");
#if GHWOR_RECOMP
    if (game) {
        // The host owns the SDL window. The SDK presenter has no size until
        // we supply one, and opening the file picker can drain resize events.
        int width = 0, height = 0;
        Require(SDL_GetWindowSizeInPixels(window, &width, &height) && width > 0 && height > 0,
                "GHWoR window size unavailable");
        graphics_control->OnSurfaceResized(width, height);
        RunGhworGame(game_iso, *ui_control, *graphics_control, sink.xenos_guest_presented);
        return 0;
    }
#endif
    auto* settings = rex::AppInterfaces::Get<rex::ISettingsRegistry>();
    Require(settings != nullptr, "integrated settings registry");
    const std::pair<std::string_view, std::string> diagnostic[] = {
        {"gpu.xenos.async_shader_compilation", "false"},
        {"gpu.xenos.render_target_draw_clears", "false"},
        {"gpu.vulkan.diagnostic_sync_draw", "true"},
        {"gpu.xenos.readback_resolve", "full"},
        {"gpu.xenos.direct_host_resolve", "false"},
    };
    for (const auto& [name, value] : diagnostic)
        RequireResult(settings->SetText(rex::SettingLayer::kTitle, name, value), "integrated GPU settings");
    GuestLog("PASS SDK live graphics, audio and input drivers initialized");
    if (RunHomebrewIsoIfConfigured(root,*ui_control)) return 2;
    if (RunIsoDiagnosticIfConfigured()) return 1;
    CheckVfs();
    {
        rex::kernel::GuestAddressSpace memory;
        CheckGuestMemoryAndDispatch(memory);
    }
    CheckKernelProbe();
    g_live_sink.store(&sink, std::memory_order_release);
    try {
        RunSyntheticTitleProbe(root, window, *ui_control, *graphics_control);
        RunHomebrewTitleProbe(root, *ui_control);
    } catch (...) {
        g_live_sink.store(nullptr, std::memory_order_release);
        throw;
    }
    g_live_sink.store(nullptr, std::memory_order_release);
    Require(sink.audio_device_opened.load(std::memory_order_acquire), "SDL audio device open not observed");
    Require(sink.hid_initialized.load(std::memory_order_acquire), "SDL HID initialization not observed");
    GuestLog("ALL PASS synthetic disc streaming, XMA and runtime stability");
    return 0;
}
