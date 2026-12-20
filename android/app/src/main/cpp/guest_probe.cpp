// Asset-free SDK smoke test. The PPC function below is a synthetic fixture.
#include <android/log.h>
#include <android/native_window.h>
#include <SDL3/SDL.h>

#include <rex/app_info.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/gpu/graphics_driver.h>
#include <rex/gpu/graphics_system.h>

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
#include <memory>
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

void CheckGuestMemoryAndDispatch() {
    using namespace rex::kernel;
    GuestLog("START GuestAddressSpace::Initialize");
    GuestAddressSpace memory;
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

void CheckXenosVulkan(SDL_Window* window, LogcatSink& sink) {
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
    CheckGuestMemoryAndDispatch();
    CheckXenosVulkan(window, sink);
    GuestLog("ALL PASS ReXGlue guest and Xenos probe");
}
