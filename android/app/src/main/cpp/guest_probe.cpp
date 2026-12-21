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
#include <rex/xenos/ucode.h>
#include <rex/settings_registry.h>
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
#include <bit>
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
    std::atomic_bool xenos_draw_completed{false};
    void Write(const rex::log::Message& m) override {
        if (m.text.find("Android Xenos Vulkan: vkQueuePresentKHR succeeded") !=
            std::string_view::npos) {
            xenos_presented.store(true, std::memory_order_relaxed);
        }
        if (m.text.find("Xenos Vulkan diagnostic draw completed: vertices=3 pixel_shader=1 vertex_fetch0=1")
                != std::string_view::npos) {
            xenos_draw_completed.store(true, std::memory_order_release);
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
                    rex::kernel::GuestAddressSpace& memory, LogcatSink& sink) {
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

    // Only original test geometry and shaders; no executable or asset input.
    GuestLog("START Xenos synthetic triangle");
    sink.xenos_draw_completed.store(false, std::memory_order_relaxed);
    constexpr u32 kSide = 128;
    const u32 vertex_address = ring + 0x1200;
    const u32 completion = ring + 0x1140;
    put(completion, 0);
    constexpr std::array<float, 12> vertices{
        -0.65f, -0.55f, 0.5f, 1.0f,
         0.65f, -0.55f, 0.5f, 1.0f,
         0.00f,  0.65f, 0.5f, 1.0f};
    for (u32 i = 0; i < vertices.size(); ++i) {
        put(vertex_address + i * sizeof(float), std::bit_cast<u32>(vertices[i]));
    }

    // All register writes are emitted as Type 0 packets on the already tested
    // ring, rather than reaching inside the driver from the app.
    auto emit = [&](u32 word) {
        Require(wptr < 1024, "synthetic draw exceeds ring capacity");
        put(ring + 4 * wptr++, word);
    };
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

    // vf0 = 3 vertices, 4 float components each, in guest big endian memory.
    xenos::VertexFetch fetch{};
    fetch.type = xenos::FetchConstantType::kVertex;
    fetch.address = vertex_address >> 2;
    fetch.endian = xenos::Endian::k8in32;
    fetch.size = static_cast<u32>(vertices.size());
    reg(R::SHADER_CONSTANT_FETCH_00_0, fetch.dword_0);
    reg(R::SHADER_CONSTANT_FETCH_00_1, fetch.dword_1);
    // Pixel constant c0: an original teal color, straight RGBA.
    freg(R::SHADER_CONSTANT_256_X, 0.125f);
    freg(R::SHADER_CONSTANT_256_Y, 0.8f);
    freg(R::SHADER_CONSTANT_256_Z, 0.6f);
    freg(R::SHADER_CONSTANT_256_W, 1.f);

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
    xenos::reg::VGT_DRAW_INITIATOR draw{};
    draw.prim_type = xenos::PrimitiveType::kTriangleList;
    draw.source_select = xenos::SourceSelect::kAutoIndex;
    draw.num_indices = 3;
    emit(xenos::BuildPacketType3(xenos::PM4_DRAW_INDX_2, 1));
    emit(draw.value);
    emit(xenos::BuildPacketType3(xenos::PM4_EVENT_WRITE_SHD, 3));
    emit(0);
    emit(completion | swap);
    emit(0x7E570003u);
    graphics.WriteRegister(std::to_underlying(R::CP_RB_WPTR), wptr);
    const auto draw_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (get(writeback) != wptr && std::chrono::steady_clock::now() < draw_deadline) {
        SDL_PumpEvents();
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
    // Only this smoke test opts in to synchronous draws. Avoid placeholder
    // pipelines and clear substitution so a PASS demands a real draw.
    auto& settings = context->GetSettingsRegistry();
    RequireResult(settings.SetText(rex::SettingLayer::kTitle,
        "gpu.xenos.async_shader_compilation", "false"), "disable async shader compilation");
    RequireResult(settings.SetText(rex::SettingLayer::kTitle,
        "gpu.xenos.render_target_draw_clears", "false"), "disable clear substitution");
    RequireResult(settings.SetText(rex::SettingLayer::kTitle,
        "gpu.vulkan.diagnostic_sync_draw", "true"), "enable synchronized draw diagnostic");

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
    CheckXenosRing(*graphics->AsXenos(), memory, sink);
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
    GuestLog("ALL PASS ReXGlue guest and Xenos draw probe");
}
