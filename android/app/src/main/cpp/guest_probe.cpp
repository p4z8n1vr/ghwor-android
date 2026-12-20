// Asset-free SDK smoke test. The PPC function below is a synthetic fixture.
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
#include <rex/xenos/packet.h>
#include <rex/xenos/register.h>
#include "fake_title_context.h"

#include <rex/init.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/logging/logger.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <stdexcept>
#include <string>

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
    void Write(const rex::log::Message& m) override {
        if (m.text.find("Android Xenos Vulkan: vkQueuePresentKHR succeeded") !=
            std::string_view::npos) {
            xenos_presented.store(true, std::memory_order_relaxed);
        }
        __android_log_print(ANDROID_LOG_INFO, kTag, "SDK [%.*s] %.*s",
            static_cast<int>(m.category.size()), m.category.empty() ? "" : m.category.data(),
            static_cast<int>(m.text.size()), m.text.empty() ? "" : m.text.data());
    }
    void Flush() override {}
};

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
    memory.SystemHeapFree(allocation);
}

class ProbeAppInfo final : public rex::IModule, public rex::IAppInfo {
public:
    REX_MODULE_SERVES(rex::IAppInfo)
    std::string_view GetName() const override { return "android-runtime-probe"; }
    std::string_view GetAppName() const override { return "Runtime probe"; }
    const rex::AppSysRequirements& GetRequirements() const override { return requirements_; }
    rex::Result<void> Connect(rex::IInterfaceFactory&) override { return {}; }
    void Disconnect() override {}
    rex::Result<void> Init() override { return {}; }
    void Shutdown() override {}
    rex::IInterface* QueryInterface(std::string_view name, rex::u32 version) override {
        return rex::FindModuleInterface<rex::IAppInfo>(*this, name, version);
    }
private:
    rex::AppSysRequirements requirements_{};
};

struct ActiveDriver {
    std::unique_ptr<rex::IDriver> driver;
    ~ActiveDriver() { if (driver) driver->Shutdown(); }
};

// Reuse the SDK's synthetic title fixture, not a guest executable.
struct AttachedTitleGuard {
    rex::gpu::IXenosGraphicsDriver& graphics;
    ~AttachedTitleGuard() { graphics.DetachTitle(); }
};

struct PhysicalAllocationGuard {
    rex::kernel::GuestAddressSpace& memory;
    rex::u32 allocation;
    ~PhysicalAllocationGuard() { memory.SystemHeapFree(allocation); }
};

void CheckXenosRing(rex::gpu::IXenosGraphicsDriver& graphics,
                    rex::kernel::GuestAddressSpace& memory) {
    using namespace rex;
    GuestLog("START Xenos Vulkan command processor synthetic ring");
    const u32 allocation = memory.SystemHeapAlloc(0x2000, 0x1000,
                                                   kernel::kSystemHeapPhysical);
    Require(allocation != 0, "Xenos ring physical allocation");
    PhysicalAllocationGuard allocation_guard{memory, allocation};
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

    rex::test::FakeTitleContext title(memory);
    // Even a partially failed attachment must be cleaned up before title or
    // memory is destroyed.
    AttachedTitleGuard attached{graphics};
    RequireResult(graphics.AttachTitle(TitleInfo{}, title, title, title),
                  "Xenos Vulkan AttachTitle / command processor initialization");
    GuestLog("PASS Xenos Vulkan command processor initialized");

    graphics.InitializeRingBuffer(ring, 9); // 512 quadwords = 4096 bytes.
    graphics.EnableReadPointerWriteBack(writeback, 6);
    constexpr u32 swap = std::to_underlying(xenos::Endian::k8in32);
    u32 wptr = 0;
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
            put(ring + 4 * wptr++, word);
        }
        graphics.WriteRegister(std::to_underlying(xenos::Register::CP_RB_WPTR), wptr);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (get(writeback) != wptr && std::chrono::steady_clock::now() < deadline) {
            SDL_PumpEvents();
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
}

void CheckXenosVulkan(SDL_Window* window, LogcatSink& sink,
                     rex::kernel::GuestAddressSpace& memory) {
    GuestLog("START Xenos Vulkan driver probe");
    sink.xenos_presented.store(false, std::memory_order_relaxed);
    Require(window != nullptr, "missing SDL window for Xenos");
    Require(rex::AppInterfaces::Get<rex::gpu::IGraphicsSystem>() != nullptr,
            "graphics system unavailable");
    auto* module = rex::AppInterfaces::Get<rex::IDriverModule>();
    auto* context = rex::AppInterfaces::Get<rex::IDriverContext>();
    Require(module != nullptr && context != nullptr, "Xenos provider / driver context missing");
    const rex::DriverRegistration* selected = nullptr;
    for (const auto& reg : module->GetDrivers()) {
        if (reg.type == rex::DriverType::kGraphics && reg.family == rex::GraphicsFamily::kXenos &&
            reg.name == "vulkan") {
            selected = &reg;
            break;
        }
    }
    Require(selected != nullptr, "Xenos Vulkan driver registration missing");
    GuestLog("PASS Xenos Vulkan module registration");

    auto* native = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
    Require(native != nullptr, "SDL Android native window unavailable");
    ANativeWindow_acquire(native);
    // Kept alive until after driver shutdown. SDL still owns the original reference.
    std::unique_ptr<ANativeWindow, decltype(&ANativeWindow_release)> keep_window(
        native, &ANativeWindow_release);

    ActiveDriver active{selected->create()};
    Require(active.driver != nullptr, "Xenos Vulkan driver creation");
    RequireResult(active.driver->Initialize(*context), "Xenos Vulkan Initialize");
    auto* graphics = static_cast<rex::gpu::IGraphicsDriver*>(active.driver.get());
    Require(graphics->AsXenos() != nullptr, "selected driver is not Xenos");
    GuestLog("PASS Xenos Vulkan driver Initialize");

    rex::NativeWindow surface{};
    surface.type = rex::NativeWindow::Type::kAndroid;
    surface.window = native;
    surface.sdl = window;
    GuestLog("START Xenos Vulkan SetSurface (instance/device/provider/presenter)");
    RequireResult(graphics->SetSurface(surface), "Xenos Vulkan SetSurface");
    GuestLog("PASS Xenos Vulkan provider and presenter creation");

    int width = 0, height = 0;
    Require(SDL_GetWindowSizeInPixels(window, &width, &height) && width > 0 && height > 0,
            "Xenos Vulkan window size");
    graphics->ResizeSurface(static_cast<rex::u32>(width), static_cast<rex::u32>(height));

    // BeginPresent alone only proves the host attached. The presenter must log
    // a successful vkQueuePresentKHR before this test will report PASS.
    for (int i = 0; i < 3 && !sink.xenos_presented.load(std::memory_order_relaxed); ++i) {
        SDL_PumpEvents();
        if (graphics->BeginPresent()) {
            graphics->EndPresent();
        }
        SDL_Delay(16);
    }
    Require(sink.xenos_presented.load(std::memory_order_relaxed),
            "Xenos Vulkan: no successful vkQueuePresentKHR observed");
    GuestLog("PASS Xenos Vulkan swapchain presentation");
    CheckXenosRing(*graphics->AsXenos(), memory);
}
} // namespace

void RunGuestProbe(SDL_Window* window) {
    GuestLog("START ReXGlue guest probe");
    ProbeAppInfo app_info;
    ShutdownGuard shutdown;
    LogcatSink sink;
    auto sink_guard = rex::GetLogger().AddSink(sink);
    rex::Config config;
    config.code_modules = {&app_info};
    config.modules = {"rexfilesystem", "rexgpu", "rexgpu-xenos-vulkan"};
    RequireResult(rex::Init(config), "ReXGlue Init");
    GuestLog("PASS SDK module loader (filesystem, graphics, Xenos Vulkan)");
    CheckVfs();
    rex::kernel::GuestAddressSpace memory;
    CheckGuestMemoryAndDispatch(memory);
    CheckXenosVulkan(window, sink, memory);
    GuestLog("ALL PASS ReXGlue guest and Xenos ring probe");
}
