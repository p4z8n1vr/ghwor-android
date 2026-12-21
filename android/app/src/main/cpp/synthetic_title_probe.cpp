// Asset-free integration fixture; no game executable or data is used.
#include <android/log.h>
#include <SDL3/SDL.h>
#include <atomic>
#include <bit>
#include <cmath>
#include <thread>
#include <initializer_list>
#include <functional>
#include <rex/apu/audio_system.h>
#include <rex/kernel/heap.h>
#include <rex/xam/input.h>
#include "gpu/graphics_control.h"
#include "ui/ui_control.h"
#include "kernel/test_access.h"
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <rex/init.h>
#include <rex/result.h>
#include <rex/settings_registry.h>
#include <rex/kernel/export.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/types/xex.h>
#include <rex/memory/endian.h>
#include <rex/ppc/context.h>
#include <rex/ppc/image.h>
#include <rex/ui/ui_system.h>
#include "pe/pe_image.h"

void RunIntegratedTitleGpuProbe(PPCContext& ctx, rex::u8* base,
                                rex::kernel::TitleRuntime& runtime,
                                const std::function<void(rex::u32)>& tick);

namespace {
using namespace rex;
using namespace rex::kernel;
constexpr u32 kBase = 0x82000000, kEntry = kBase + 0x1000;
constexpr u32 kClockThunk = kBase + 0x1100, kXamThunk = kBase + 0x1120;
constexpr u32 kClockSlot = kBase + 0x1180, kXamSlot = kBase + 0x1184;
constexpr u32 kMarker = kBase + 0x11C0, kMarkerValue = 0x53594E54;
constexpr u32 kTitle = 0x0A11CE01;
constexpr const char* kFilename = "synthetic-runtime-test.xex";
std::atomic_bool g_passed{false};
std::atomic_int g_calls{0};
constexpr u32 kAudioCallback = kBase + 0x1140;
constexpr u32 kFrameBytes = rex::apu::kAudioFrameSamples * sizeof(u32);
std::atomic<u32> g_audio_handle{0}, g_audio_frame{0}, g_audio_count{0};
std::atomic_bool g_audio_stop{false}, g_audio_failed{false};
std::atomic_int g_pad_request{0};
std::atomic_bool g_pad_failed{false};

void Log(const char* s) { __android_log_print(ANDROID_LOG_INFO, "GHWOR", "%s", s); }
void Check(bool ok, const char* s) { if (!ok) throw std::runtime_error(s); }
template<class T> void CheckResult(const Result<T>& r, const char* s) {
    if (!r) throw std::runtime_error(std::string(s) + ": " + r.error().message);
}
const ExportEntry& Export(ExportModule module, std::string_view name) {
    for (const auto& e : GetExports(module)) {
        if (e.name == name && e.type == ExportType::kFunction && e.fn) return e;
    }
    throw std::runtime_error("Missing synthetic import: " + std::string(name));
}
// Integrated synthetic runtime: use the guest ABI exports, not a second driver.
u32 CallLive(PPCContext& ctx, u8* base, ExportModule module, std::string_view name,
             std::initializer_list<u64> args) {
    PPCRegister* regs[]={&ctx.r3,&ctx.r4,&ctx.r5,&ctx.r6,&ctx.r7,&ctx.r8,&ctx.r9,&ctx.r10};
    Check(args.size()<=8,"integrated export arguments");
    for(auto* reg:regs) reg->u64=0;
    size_t i=0; for(auto arg:args) regs[i++]->u64=arg;
    Export(module,name).fn(ctx,base);
    return ctx.r3.u32;
}
REX_FUNC(SyntheticAudioCallback) {
    using namespace std::chrono_literals;
    try {
        const auto deadline=std::chrono::steady_clock::now()+1s;
        u32 handle=0;
        while (!(handle=g_audio_handle.load(std::memory_order_acquire)) &&
               !g_audio_stop.load() && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(1ms);
        if (g_audio_stop.load()) return;
        Check(handle!=0,"APU callback without render client handle");
        // An original quiet periodic tone, about 85 ms every second.
        const u32 frame=g_audio_frame.load()+(g_audio_count.load()%188>=16?kFrameBytes:0);
        Check(CallLive(ctx,base,ExportModule::kXboxkrnl,"XAudioSubmitRenderDriverFrame",
                       {handle,frame})==0,"APU render frame submit");
        ++g_audio_count;
    } catch(const std::exception& e) {
        g_audio_failed.store(true); Log(e.what());
    }
}
void StartLiveAudio(PPCContext& ctx,u8* base,TitleRuntime& runtime) {
    auto& guest=GetAddressSpace(runtime);
    const u32 frame=guest.SystemHeapAlloc(2*kFrameBytes,0x20);
    Check(frame!=0,"allocate synthetic audio samples");
    std::memset(base+frame,0,2*kFrameBytes);
    for(u32 channel=0;channel<2;++channel) {
        for(u32 i=0;i<rex::apu::kAudioChannelSamples;++i) {
            const float sample=0.06f*std::sin(12.566370614359172f*
                static_cast<float>(i)/rex::apu::kAudioChannelSamples);
            memory::store_and_swap<u32>(base+frame+
                (channel*rex::apu::kAudioChannelSamples+i)*sizeof(u32),std::bit_cast<u32>(sample));
        }
    }
    g_audio_frame.store(frame,std::memory_order_release);
    const u32 desc=ctx.r1.u32-0x100;
    memory::store_and_swap<u32>(base+desc,kAudioCallback);
    memory::store_and_swap<u32>(base+desc+4,0);
    memory::store_and_swap<u32>(base+desc+8,0);
    Check(CallLive(ctx,base,ExportModule::kXboxkrnl,"XAudioRegisterRenderDriverClient",
                   {desc,desc+8})==0,"register APU render driver client");
    const u32 handle=memory::load_and_swap<u32>(base+desc+8);
    Check((handle&0xFFFF0000u)==0x41550000u,"APU render client handle");
    g_audio_handle.store(handle,std::memory_order_release);
    Log("PASS live title APU render driver registration");
}
void FinishLiveAudio(PPCContext& ctx,u8* base) {
    using namespace std::chrono_literals;
    auto* audio=AppInterfaces::Get<rex::apu::IAudioSystem>();
    Check(audio!=nullptr,"audio system unavailable");
    const auto deadline=std::chrono::steady_clock::now()+3s;
    const u32 minimum=audio->GetQueuedFrames()+4;
    while(g_audio_count.load()<=minimum && !g_audio_failed.load() &&
          std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(5ms);
    Check(!g_audio_failed.load() && g_audio_count.load()>minimum &&
          audio->GetStats().open_streams>0,"APU callback refill/consumption");
    __android_log_print(ANDROID_LOG_INFO,"GHWOR","PASS live APU callback frames=%u",
                        g_audio_count.load());
    g_audio_stop.store(true);
    Check(CallLive(ctx,base,ExportModule::kXboxkrnl,"XAudioUnregisterRenderDriverClient",
                   {g_audio_handle.load()})==0,"unregister APU render driver client");
    Check(audio->GetStats().open_streams==0,"APU stream cleanup");
    Log("PASS live APU stream closed");
}
struct VirtualPad {
    SDL_JoystickID id=0;
    SDL_Joystick* joy=nullptr;
    int applied=0;
    ~VirtualPad() {
        if(joy) SDL_CloseJoystick(joy);
        if(id) SDL_DetachVirtualJoystick(id);
    }
    void Open() {
        SDL_VirtualJoystickDesc desc{};
        SDL_INIT_INTERFACE(&desc);
        desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
        desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1u;
        desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1u;
        desc.name="ReXGlue Runtime Probe";
        id=SDL_AttachVirtualJoystick(&desc);
        Check(id!=0,SDL_GetError());
        joy=SDL_OpenJoystick(id);
        Check(joy!=nullptr && SDL_IsGamepad(id),"virtual gamepad mapping");
        SDL_UpdateJoysticks();
        SDL_PumpEvents();
        Log("PASS SDL virtual gamepad attachment");
    }
    void Pump() {
        const int requested=g_pad_request.load();
        if(requested!=applied) {
            if(!SDL_SetJoystickVirtualButton(joy,SDL_GAMEPAD_BUTTON_SOUTH,requested==1)) {
                g_pad_failed.store(true); Log(SDL_GetError());
            }
            applied=requested;
        }
        SDL_UpdateJoysticks();
        SDL_PumpEvents();
    }
};
void CheckLiveInput(PPCContext& ctx,u8* base) {
    using namespace std::chrono_literals;
    const u32 addr=ctx.r1.u32-0x100;
    auto poll=[&](bool down) {
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(!g_pad_failed.load() && std::chrono::steady_clock::now()<deadline) {
            std::memset(base+addr,0,sizeof(rex::xam::X_INPUT_STATE));
            if(CallLive(ctx,base,ExportModule::kXAM,"XamInputGetState",
                        {0,rex::xam::kXInputFlagGamepad,addr})==0) {
                const auto* state=reinterpret_cast<const rex::xam::X_INPUT_STATE*>(base+addr);
                const bool a=(static_cast<u16>(state->gamepad.buttons)&rex::xam::kXInputGamepadA)!=0;
                if(a==down) return;
            }
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error(down?"XAM virtual A press not observed":"XAM virtual A release not observed");
    };
    poll(false);
    g_pad_request.store(1); poll(true);
    g_pad_request.store(2); poll(false);
    Log("PASS live SDL gamepad neutral/press/release through XamInputGetState");
}
// The guest polls a virtual controller between GPU frames while its APU
// callback continues independently on the SDK audio worker.
void RunRuntimeStability(PPCContext& ctx, u8* base, TitleRuntime& runtime) {
    using Clock=std::chrono::steady_clock;
    auto* audio=AppInterfaces::Get<rex::apu::IAudioSystem>();
    Check(audio!=nullptr,"stability audio system");
    Clock::time_point started{};
    u32 baseline=0, previous=0, transitions=0, requested=0;
    u64 underruns=0;
    bool expected_down=false, acknowledged=true;
    const u32 ptr=ctx.r1.u32-0x100;
    auto tick=[&](u32 frame) {
        Check(!g_audio_failed.load() && !g_pad_failed.load(),"stability audio/input callback failure");
        if(frame==0) {
            started=Clock::now();
            baseline=previous=g_audio_count.load();
            underruns=audio->GetStats().underruns;
        } else {
            std::memset(base+ptr,0,sizeof(rex::xam::X_INPUT_STATE));
            Check(CallLive(ctx,base,ExportModule::kXAM,"XamInputGetState",
                           {0,rex::xam::kXInputFlagGamepad,ptr})==0,
                  "stability virtual gamepad disconnected");
            const auto* state=reinterpret_cast<const rex::xam::X_INPUT_STATE*>(base+ptr);
            const bool down=(static_cast<u16>(state->gamepad.buttons)&rex::xam::kXInputGamepadA)!=0;
            if(!acknowledged && down==expected_down) {
                acknowledged=true; ++transitions;
            }
        }
        if(frame%15==0 && frame<180) {
            Check(acknowledged,"stability virtual gamepad transition missed");
            expected_down=!expected_down;
            acknowledged=false;
            ++requested;
            g_pad_request.store(expected_down?1:2);
        }
        if(frame && frame%30==0) {
            const u32 current=g_audio_count.load();
            const auto stats=audio->GetStats();
            Check(current>previous && stats.open_streams>0,"stability APU callbacks stalled");
            previous=current;
            __android_log_print(ANDROID_LOG_INFO,"GHWOR",
                "STABILITY APU/HID frame=%u callbacks=%u underruns=%llu input=%u/%u",
                frame,current-baseline,
                static_cast<unsigned long long>(stats.underruns-underruns),transitions,requested);
        }
        if(frame==180) {
            const double elapsed=std::chrono::duration<double>(Clock::now()-started).count();
            const u32 callbacks=g_audio_count.load()-baseline;
            Check(acknowledged && transitions==12 && requested==12,
                  "stability input transition count");
            // Liveness threshold, not a promise of exact audio timing.
            Check(elapsed>0 && callbacks/elapsed>=50.0,"stability audio callback rate too low");
            __android_log_print(ANDROID_LOG_INFO,"GHWOR",
                "PASS STABILITY APU/HID callbacks=%u callbacks_hz=%.1f input_transitions=%u "
                "underruns=%llu",callbacks,callbacks/elapsed,transitions,
                static_cast<unsigned long long>(audio->GetStats().underruns-underruns));
        }
    };
    RunIntegratedTitleGpuProbe(ctx,base,runtime,tick);
}
void BE32(std::vector<u8>& b, size_t at, u32 v) {
    Check(at <= b.size() && b.size()-at >= 4, "fixture BE32 bounds");
    for (size_t i=0; i<4; ++i) b[at+i] = static_cast<u8>(v >> (24-i*8));
}
void BE16(std::vector<u8>& b, size_t at, u16 v) {
    Check(at <= b.size() && b.size()-at >= 2, "fixture BE16 bounds");
    b[at] = static_cast<u8>(v >> 8); b[at+1] = static_cast<u8>(v);
}
void Append32(std::vector<u8>& b, u32 v) {
    size_t at=b.size(); b.resize(at+4,0); BE32(b,at,v);
}

// A blank PE32 with one original .text section, modeled on the SDK's
// synthetic title unit fixture. The program itself is the native PPCFunc below.
std::vector<u8> MakePE(u16 clock, u16 xam) {
    std::vector<u8> b(0x2000,0);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(b.data());
    dos->e_magic=IMAGE_DOS_SIGNATURE; dos->e_cblp=0x90; dos->e_lfanew=0x80;
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS32*>(b.data()+0x80);
    nt->Signature=IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine=IMAGE_FILE_MACHINE_POWERPCBE;
    nt->FileHeader.NumberOfSections=1;
    nt->FileHeader.SizeOfOptionalHeader=IMAGE_SIZEOF_NT_OPTIONAL_HEADER;
    nt->FileHeader.Characteristics=IMAGE_FILE_32BIT_MACHINE;
    nt->OptionalHeader.Magic=IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    nt->OptionalHeader.Subsystem=IMAGE_SUBSYSTEM_XBOX;
    nt->OptionalHeader.SizeOfHeaders=0x1000;
    nt->OptionalHeader.SizeOfImage=0x2000;
    nt->OptionalHeader.AddressOfEntryPoint=0x1000;
    nt->OptionalHeader.ImageBase=kBase;
    nt->OptionalHeader.SectionAlignment=0x1000;
    nt->OptionalHeader.FileAlignment=0x1000;
    auto* sec=reinterpret_cast<IMAGE_SECTION_HEADER*>(b.data()+0x80+24+
                                                       IMAGE_SIZEOF_NT_OPTIONAL_HEADER);
    std::memcpy(sec->Name,".text",5);
    sec->VirtualAddress=0x1000; sec->Misc.VirtualSize=0x1000;
    sec->SizeOfRawData=0x1000; sec->PointerToRawData=0x1000;
    sec->Characteristics=0x60000020;
    BE32(b,kClockSlot-kBase,clock); BE32(b,kClockThunk-kBase,0x01000000u | clock);
    BE32(b,kXamSlot-kBase,xam); BE32(b,kXamThunk-kBase,0x01000000u | xam);
    BE32(b,kMarker-kBase,kMarkerValue);
    return b;
}

// Minimal unsigned, unencrypted, uncompressed container for the synthetic PE.
// No game bytes or signing/decryption material are embedded in the fixture.
std::vector<u8> MakeXEX(u16 clock, u16 xam) {
    const auto pe=MakePE(clock,xam);
    constexpr u32 format=0x38, execution=0x40, imports=0x58;
    std::vector<u8> b(imports,0);
    BE32(b,0,0x58455832); BE32(b,4,kXEXModuleTitle); BE32(b,0x14,4);
    BE32(b,0x18,kXEXHeaderFileFormatInfo); BE32(b,0x1C,format);
    BE32(b,0x20,kXEXHeaderEntryPoint); BE32(b,0x24,kEntry);
    BE32(b,0x28,kXEXHeaderExecutionInfo); BE32(b,0x2C,execution);
    BE32(b,0x30,kXEXHeaderImportLibraries); BE32(b,0x34,imports);
    BE32(b,format,8); BE16(b,format+4,kXEXEncryptionNone);
    BE16(b,format+6,kXEXCompressionNone); BE32(b,execution+0xC,kTitle);
    std::vector<u8> names;
    for (std::string_view s : {std::string_view("xboxkrnl.exe"), std::string_view("xam.xex")}) {
        names.insert(names.end(),s.begin(),s.end()); names.push_back(0);
        while (names.size()%4) names.push_back(0);
    }
    std::vector<u8> libs;
    Append32(libs,0); Append32(libs,static_cast<u32>(names.size())); Append32(libs,2);
    libs.insert(libs.end(),names.begin(),names.end());
    auto append=[&](u16 index,u32 slot,u32 thunk) {
        size_t at=libs.size(); libs.resize(at+0x28,0);
        BE32(libs,at,0x30); BE16(libs,at+0x24,index); BE16(libs,at+0x26,2);
        Append32(libs,slot); Append32(libs,thunk);
    };
    append(0,kClockSlot,kClockThunk); append(1,kXamSlot,kXamThunk);
    BE32(libs,0,static_cast<u32>(libs.size())); b.insert(b.end(),libs.begin(),libs.end());
    while (b.size()%4) b.push_back(0);
    size_t sec=b.size(); BE32(b,0x10,static_cast<u32>(sec));
    b.resize(sec+0x184+0x18,0);
    BE32(b,sec+4,static_cast<u32>(pe.size()));
    BE32(b,sec+0x10C,kXEXImagePageSize4KB); BE32(b,sec+0x110,kBase);
    BE32(b,sec+0x180,1); BE32(b,sec+0x184,(2u<<4)|kXEXSectionCode);
    BE32(b,8,static_cast<u32>(b.size())); b.insert(b.end(),pe.begin(),pe.end());
    return b;
}

PPCFunc* Import(TitleRuntime& runtime,u8* base,u32 slot,u32 expected) {
    u32 addr=memory::load_and_swap<u32>(base+slot);
    Check(addr==expected,"XEX loader did not bind synthetic import value");
    auto fn=runtime.FindFunction(addr); CheckResult(fn,"resolve synthetic import");
    Check(*fn!=nullptr,"synthetic import routine missing"); return *fn;
}
REX_FUNC(SyntheticEntry) {
    ++g_calls;
    try {
        auto* runtime=GetProcessRuntime(); auto* state=ThreadState::Get();
        Check(runtime && state && state->GetRuntime()==runtime,"launch guest thread binding");
        Check(state->GetThreadID()!=0 && ctx.r1.u32 && ctx.r13.u32,"launch stack/PCR");
        Check(runtime->GetTitleID()==kTitle,"synthetic title ID");
        Check(memory::load_and_swap<u32>(base+kMarker)==kMarkerValue,"mapped XEX marker");
        auto* clock=Import(*runtime,base,kClockSlot,kClockThunk);
        auto* xam=Import(*runtime,base,kXamSlot,kXamThunk);
        const u32 addr=ctx.r1.u32-0x80;
        memory::store_and_swap<u64>(base+addr,0); ctx.r3.u64=addr; clock(ctx,base);
        Check(memory::load_and_swap<u64>(base+addr)!=0,"bound KeQuerySystemTime import");
        ctx.r3.u64=0; xam(ctx,base);
        Check(ctx.r3.u32==kTitle,"bound XamGetCurrentTitleId import");
        Log("PASS synthetic entry, XEX import slots, kernel clock and XAM title ID");
        StartLiveAudio(ctx,base,*runtime);
        CheckLiveInput(ctx,base);
        RunRuntimeStability(ctx,base,*runtime);
        FinishLiveAudio(ctx,base);
        g_passed.store(true,std::memory_order_release); ctx.r3.u64=0;
    } catch (const std::exception& e) {
        g_audio_stop.store(true); Log(e.what()); ctx.r3.u64=1;
    }
}
} // namespace

void RunSyntheticTitleProbe(const std::filesystem::path& private_root, SDL_Window* window,
                            rex::ui::IUIControl& ui_control,
                            rex::gpu::IGraphicsControl& graphics_control) {
    using namespace rex;
    using namespace rex::kernel;
    using namespace std::chrono_literals;
    Log("START integrated original synthetic title probe");
    VirtualPad pad;
    pad.Open();
    auto* ui=AppInterfaces::Get<rex::ui::IUISystem>();
    Check(ui && ui->IsUIThread() && ui->IsHeadless(),"synthetic launch must run on headless SDK UI thread");
    auto* settings=AppInterfaces::Get<ISettingsRegistry>();
    Check(settings!=nullptr,"synthetic title settings registry");
    const auto& clock=Export(ExportModule::kXboxkrnl,"KeQuerySystemTime");
    const auto& xam=Export(ExportModule::kXAM,"XamGetCurrentTitleId");
    const auto data=MakeXEX(clock.ordinal,xam.ordinal);
    const auto directory=private_root/"synthetic-title";
    std::filesystem::create_directories(directory);
    {
        std::ofstream file(directory/kFilename,std::ios::binary|std::ios::trunc);
        Check(file.good(),"open original synthetic fixture");
        file.write(reinterpret_cast<const char*>(data.data()),static_cast<std::streamsize>(data.size()));
        file.close(); Check(file.good(),"write original synthetic fixture");
    }
    CheckResult(settings->SetText(SettingLayer::kTitle,"title.game_root",directory.string()),"synthetic title root");
    CheckResult(settings->SetText(SettingLayer::kTitle,"title.entry",kFilename),"synthetic title entry");
    const PPCFuncMapping maps[]={{kEntry,&SyntheticEntry},{kClockThunk,clock.fn},{kXamThunk,xam.fn},{kAudioCallback,&SyntheticAudioCallback},{0,nullptr}};
    ppc::PPCImage image{};
    image.code_base=kEntry; image.code_size=0x1000; image.image_base=kBase;
    image.image_size=0x10000; image.func_mappings=maps;
    TitleRuntime runtime(image);
    {
        g_calls.store(0); g_passed.store(false);
        g_audio_handle.store(0); g_audio_frame.store(0); g_audio_count.store(0);
        g_audio_stop.store(false); g_audio_failed.store(false);
        g_pad_request.store(0); g_pad_failed.store(false);
        std::atomic_int reason{-1};
        Check(!runtime.IsLoaded() && GetProcessRuntime()==nullptr,"clean synthetic runtime");
        CheckResult(runtime.Load(),"load original synthetic XEX");
        Check(runtime.IsLoaded() && !runtime.IsRunning() && runtime.GetTitleID()==kTitle,"synthetic title identity");
        auto entry=runtime.FindFunction(kEntry); CheckResult(entry,"find synthetic entry");
        Check(*entry==&SyntheticEntry,"synthetic main entry mismatch");
        Log("PASS synthetic XEX loader and mapped title identity");
        auto exit_guard=runtime.OnTitleExit([&reason](TitleExitReason value) {
            reason.store(static_cast<int>(value),std::memory_order_release);
        });
        int last_width=0,last_height=0;
        auto resize=[&] {
            int width=0,height=0;
            if(SDL_GetWindowSizeInPixels(window,&width,&height) && width>0 && height>0 &&
               (width!=last_width || height!=last_height)) {
                last_width=width; last_height=height;
                graphics_control.OnSurfaceResized(static_cast<u32>(width),static_cast<u32>(height));
            }
        };
        resize();
        CheckResult(runtime.Launch(),"TitleRuntime::Launch synthetic title");
        const auto deadline=std::chrono::steady_clock::now()+240s;
        while (reason.load(std::memory_order_acquire)==-1 &&
               std::chrono::steady_clock::now()<deadline) {
            pad.Pump();
            resize();
            ui_control.ServePosts(2ms);
            SDL_Delay(5);
        }
        Check(reason.load(std::memory_order_acquire)==static_cast<int>(TitleExitReason::kNormalExit),
              "synthetic normal exit callback (240 second deadline)");
        Check(g_passed.load(std::memory_order_acquire) && g_calls.load()==1,"synthetic entry body failed");
        Log("PASS integrated TitleRuntime::Launch and normal exit callback");
        runtime.Unload();
        Check(!runtime.IsLoaded() && !runtime.IsRunning() && GetProcessRuntime()==nullptr,"unload after launch");
        Log("PASS integrated title unload");
    }
    CheckResult(settings->SetText(SettingLayer::kTitle,"title.entry",""),"reset fixture entry");
    CheckResult(settings->SetText(SettingLayer::kTitle,"title.game_root",""),"reset fixture root");
    Log("ALL PASS original synthetic title integrated runtime");
}
