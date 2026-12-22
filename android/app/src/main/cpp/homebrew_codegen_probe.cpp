// Runs actual ReXGlue output generated from original PPC machine code.
// Keep the generated configuration macros in this translation unit only.
#include "homebrew_init.h"
#include "homebrew_fixture.h"
#include "kernel/test_access.h"
#include "ui/ui_control.h"
#include <SDL3/SDL.h>
#include <rex/init.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/settings_registry.h>
#include <rex/kernel/title_runtime.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <android/log.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/memory/endian.h>
#include <array>
#include <stdexcept>

void RunHomebrewCodegenProbe(rex::kernel::GuestAddressSpace& memory,
                           rex::u32 allocation, rex::u32 stack) {
    using namespace rex;
    using namespace rex::kernel;
    auto check = [](bool ok, const char* why) {
        if (!ok) throw std::runtime_error(why);
    };
    constexpr u32 entry = kHomebrewSum;
    const auto& image = kPPCImageConfig;
    check(image.image_base == 0x83000000 && image.code_base == entry,
          "homebrew codegen image layout mismatch");
    auto* bytes = memory.TryTranslateVirtual<u8*>(allocation,
                             kMemoryProtectRead | kMemoryProtectWrite);
    check(bytes != nullptr, "homebrew guest heap unavailable");
    {
        FunctionDispatcher dispatcher(&memory);
        check(dispatcher.InitializeFunctionTable(image.code_base, image.code_size,
                 image.image_base, image.image_size, true, image.function_table_base),
              "homebrew generated function table");
        // Register the actual code generator's mapping, not any handwritten PPCFunc.
        size_t registered = 0;
        for (auto* p = image.func_mappings; p && p->address; ++p) {
            check(dispatcher.SetFunction(static_cast<u32>(p->address), p->host),
                  "homebrew generated function registration");
            ++registered;
        }
        check(registered > 0 && dispatcher.GetFunction(entry) == &homebrew_sum,
              "homebrew generated entrypoint not found");
        ThreadState thread(1, stack, 0, &memory, nullptr);
        thread.GetContext()->r3.u64 = 0x1234;
        struct Case { u32 count, initial, expected; };
        constexpr std::array<Case,5> cases{{{0,7,0}, {1,7,7}, {5,7,65},
                                           {17,2,442}, {100,11,15950}}};
        for (const auto& c : cases) {
            rex::memory::store_and_swap<u32>(bytes, c.initial);
            rex::memory::store_and_swap<u32>(bytes+4, 0xDEADBEEFu);
            u64 args[]{c.count, allocation, allocation+4};
            auto actual = dispatcher.Execute(&thread, entry, args, 3);
            check(actual == c.expected, "homebrew generated PPC return mismatch");
            check(rex::memory::load_and_swap<u32>(bytes+4) == c.expected,
                  "homebrew generated PPC guest store mismatch");
            check(rex::memory::load_and_swap<u32>(bytes) == c.initial,
                  "homebrew generated PPC input memory modified");
            check(thread.GetContext()->r3.u64 == 0x1234 &&
                  thread.GetContext()->r1.u64 == stack, "homebrew PPC context restore");
            __android_log_print(ANDROID_LOG_INFO,"GHWOR",
                "PASS CODEGEN PPC n=%u input=%u result=%u guest_store=%u",
                c.count,c.initial,static_cast<u32>(actual),c.expected);
        }
        __android_log_print(ANDROID_LOG_INFO,"GHWOR",
            "PASS CODEGEN ARM64 actual generated PPC entry=%08X functions=%zu cases=%zu",
            entry,registered,cases.size());
    }
    check(memory.DestroyFunctionTable(entry), "release homebrew function table");
}

// Use the exact original XEX from codegen, and the actual generated PPCImage.
// No handwritten PPC entrypoint or replacement kernel import.
static void RunHomebrewTitleProbeImpl(const std::filesystem::path& private_root,
                           rex::ui::IUIControl& ui,const std::filesystem::path& iso) {
    using namespace rex;
    using namespace rex::kernel;
    using namespace std::chrono_literals;
    auto check=[](bool ok,const char* why) {
        if(!ok) throw std::runtime_error(why);
    };
    auto require=[](const auto& result,const char* why) {
        if(!result) throw std::runtime_error(std::string(why)+": "+result.error().message);
    };
    auto log=[](const char* text) {
        __android_log_print(ANDROID_LOG_INFO,"GHWOR","%s",text);
    };
    log("START HOMEBREW actual generated TitleRuntime launch");
    auto* settings=AppInterfaces::Get<ISettingsRegistry>();
    check(settings!=nullptr,"homebrew title settings");
    const auto directory=private_root/"homebrew-codegen";
    const auto path=directory/"homebrew.xex";
    std::vector<u8> bytes(kHomebrewFixtureSize,0);
    for(const auto& b:kHomebrewFixtureBytes) bytes[b.offset]=b.value;
    // In ISO mode, ensure every executable byte matches this APK's original
    // codegen fixture. Never launch another executable with these mappings.
    if (!iso.empty()) {
        using namespace rex::filesystem;
        check(std::filesystem::is_regular_file(iso),"homebrew ISO inaccessible");
        auto* factory=AppInterfaces::Get<IFileSystemFactory>();
        check(factory!=nullptr,"homebrew ISO filesystem factory");
        auto fs=factory->Create();
        check(bool(fs),"homebrew ISO filesystem");
        MountEntry mount{};
        mount.path="\\Device\\HomebrewIso";
        mount.type=ProviderType::kDiscImage;
        mount.source=iso;
        mount.flags=MountFlags::kNone;
        require(fs->Mount(mount),"mount homebrew ISO read-only");
        {
            auto opened=fs->Open(mount.path+"\\default.xex",{.require_file=true});
            require(opened,"open homebrew ISO default.xex");
            check(opened->file->GetInfo().size==bytes.size(),"homebrew ISO executable size mismatch");
            std::vector<u8> actual(bytes.size());
            auto read=opened->file->Read(actual,0);
            require(read,"read homebrew ISO executable");
            check(*read==actual.size() && actual==bytes,
                  "homebrew ISO executable does not match compiled original program");
        }
        require(fs->Unmount(mount.path),"unmount homebrew ISO validation");
        log("PASS HOMEBREW ISO exact executable match");
    } else {
        std::filesystem::create_directories(directory);
        std::ofstream out(path,std::ios::binary|std::ios::trunc);
        check(out.good(),"create embedded original homebrew XEX");
        out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        out.close();
        check(out.good(),"write embedded original homebrew XEX");
    }
    require(settings->SetText(SettingLayer::kTitle,"title.game_root",
                              iso.empty()?directory.string():iso.string()),"homebrew root");
    require(settings->SetText(SettingLayer::kTitle,"title.entry",
                              iso.empty()?"homebrew.xex":"default.xex"),"homebrew entry");
    {
        TitleRuntime runtime(kPPCImageConfig);
        std::atomic_int reason{-1};
        check(!runtime.IsLoaded() && GetProcessRuntime()==nullptr,"clean homebrew runtime");
        require(runtime.Load(),"load original generated homebrew XEX");
        check(runtime.IsLoaded() && runtime.GetTitleID()==kHomebrewTitleId,"homebrew title identity");
        auto entry=runtime.FindFunction(kHomebrewEntry);
        auto sum=runtime.FindFunction(kHomebrewSum);
        auto clock=runtime.FindFunction(kHomebrewClockThunk);
        require(entry,"resolve generated entry");
        require(sum,"resolve generated sum");
        require(clock,"resolve generated kernel import");
        check(*entry==&xstart && *sum==&homebrew_sum && *clock==&__imp__KeQuerySystemTime,
              "homebrew generated registration mismatch");
        auto& guest=GetAddressSpace(runtime);
        auto* data=guest.TryTranslateVirtual<u8*>(kHomebrewData,kMemoryProtectRead|kMemoryProtectWrite);
        check(data!=nullptr,"homebrew writable image data");
        check(memory::load_and_swap<u32>(data)==7 &&
              memory::load_and_swap<u32>(data+4)==0xDEADBEEF &&
              memory::load_and_swap<u32>(data+8)==0xDEADBEEF &&
              memory::load_and_swap<u32>(data+12)==0 &&
              memory::load_and_swap<u64>(data+16)==0,"homebrew initial image data");
        check(memory::load_and_swap<u32>(data+(kHomebrewClockSlot-kHomebrewData))==kHomebrewClockThunk,
              "homebrew XEX import slot not bound");
        log("PASS HOMEBREW mapped generated entry, leaf and kernel import");
        if(!iso.empty()) log("PASS HOMEBREW ISO TitleRuntime loaded directly from disc");
        auto guard=runtime.OnTitleExit([&reason](TitleExitReason value) {
            reason.store(static_cast<int>(value),std::memory_order_release);
        });
        require(runtime.Launch(),"launch actual generated homebrew");
        const auto deadline=std::chrono::steady_clock::now()+30s;
        while(reason.load(std::memory_order_acquire)==-1 &&
              std::chrono::steady_clock::now()<deadline) {
            ui.ServePosts(2ms);
            SDL_Delay(5);
        }
        check(reason.load(std::memory_order_acquire)==static_cast<int>(TitleExitReason::kNormalExit),
              "homebrew did not exit normally");
        // Normal exit is necessary but not sufficient: the generated guest
        // must have actually finished the call chain and written all results.
        const u32 stored=memory::load_and_swap<u32>(data+4);
        const u32 returned=memory::load_and_swap<u32>(data+8);
        const u32 done=memory::load_and_swap<u32>(data+12);
        const u64 stamp=memory::load_and_swap<u64>(data+16);
        check(stored==65 && returned==65 && done==0x600DCAFE && stamp!=0,
              "homebrew generated call chain, return or kernel clock failed");
        __android_log_print(ANDROID_LOG_INFO,"GHWOR",
            "PASS HOMEBREW native guest entry=%08X leaf=%08X result=%u guest_store=%u clock=%llu marker=%08X",
            kHomebrewEntry,kHomebrewSum,returned,stored,
            static_cast<unsigned long long>(stamp),done);
        runtime.Unload();
        check(!runtime.IsLoaded() && !runtime.IsRunning() && GetProcessRuntime()==nullptr,
              "homebrew unload incomplete");
        log("PASS HOMEBREW normal exit and TitleRuntime unload");
    }
    require(settings->SetText(SettingLayer::kTitle,"title.entry",""),"reset homebrew entry");
    require(settings->SetText(SettingLayer::kTitle,"title.game_root",""),"reset homebrew root");
    if(iso.empty()) std::filesystem::remove(path);
}

void RunHomebrewTitleProbe(const std::filesystem::path& private_root,
                           rex::ui::IUIControl& ui) {
    RunHomebrewTitleProbeImpl(private_root,ui,{});
}

bool RunHomebrewIsoIfConfigured(const std::filesystem::path& private_root,
                               rex::ui::IUIControl& ui) {
    const char* external=SDL_GetAndroidExternalStoragePath();
    if(!external) return false;
    const auto config=std::filesystem::path(external)/"homebrew-iso-path.txt";
    if(!std::filesystem::exists(config)) return false;
    std::ifstream input(config);
    std::string path;
    if(!std::getline(input,path)) throw std::runtime_error("homebrew ISO path unreadable");
    if(!path.empty() && path.back()=='\r') path.pop_back();
    if(path.empty() || path.front()!='/') throw std::runtime_error("homebrew ISO path must be absolute");
    RunHomebrewTitleProbeImpl(private_root,ui,std::filesystem::path(path));
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "ALL PASS HOMEBREW ISO native boot, kernel import, normal exit and unload");
    return true;
}
