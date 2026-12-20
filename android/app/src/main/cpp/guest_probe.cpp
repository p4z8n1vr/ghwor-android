// Asset-free SDK smoke test. The PPC function below is a synthetic fixture.
#include <android/log.h>

#include <rex/init.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/logging/logger.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>

#include <array>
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
    void Write(const rex::log::Message& m) override {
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
} // namespace

void RunGuestProbe() {
    GuestLog("START ReXGlue guest probe");
    ShutdownGuard shutdown;
    LogcatSink sink;
    auto sink_guard = rex::GetLogger().AddSink(sink);
    rex::Config config;
    config.modules = {"rexfilesystem"};
    RequireResult(rex::Init(config), "ReXGlue Init");
    GuestLog("PASS SDK module loader (rexfilesystem)");
    CheckVfs();
    CheckGuestMemoryAndDispatch();
    GuestLog("ALL PASS ReXGlue guest probe");
}
