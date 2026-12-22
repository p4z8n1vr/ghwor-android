// Asset-free integration fixture; no game executable or data is used.
#include <android/log.h>
#include <SDL3/SDL.h>
#include <atomic>
#include <algorithm>
#include <array>
#include <iterator>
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

// An original, sparse disc-image fixture: one synthetic XEX and a patterned
// payload starting beyond 4 GiB. The image has no game assets.
constexpr u32 kDiscSector = 2048;
constexpr u32 kPayloadSector = 0x200001;
constexpr u64 kPayloadOffset = u64{kPayloadSector} * kDiscSector;
constexpr u32 kPayloadBytes = 32u * 1024u * 1024u + 317u;
constexpr u32 kReadChunk = 512u * 1024u;
constexpr const char* kPayloadName = "payload.bin";

u8 PayloadByte(u64 offset) {
    return static_cast<u8>((offset ^ (offset >> 13)) * 0x9E3779B1u ^
                          (offset >> 8) ^ (offset >> 19));
}

struct ProbeDiscCleanup {
    std::filesystem::path path;
    ~ProbeDiscCleanup() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
};

void WriteSyntheticDisc(const std::filesystem::path& path, const std::vector<u8>& xex) {
    Check(std::filesystem::space(path.parent_path()).available >= 64ull * 1024 * 1024,
          "need 64 MiB free for sparse disc probe");
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    Check(file.good(), "open synthetic GDFX fixture");
    auto write_at = [&](u64 where, const u8* bytes, size_t size) {
        file.seekp(static_cast<std::streamoff>(where), std::ios::beg);
        Check(file.good(), "synthetic disc seek");
        file.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(size));
        Check(file.good(), "synthetic disc write");
    };
    auto le16 = [](u8* dst, u16 v) {
        dst[0] = static_cast<u8>(v); dst[1] = static_cast<u8>(v >> 8);
    };
    auto le32 = [](u8* dst, u32 v) {
        for (u32 i=0; i<4; ++i) dst[i]=static_cast<u8>(v >> (8*i));
    };
    std::array<u8,kDiscSector> descriptor{}, table{};
    constexpr std::string_view magic="MICROSOFT*XBOX*MEDIA";
    std::memcpy(descriptor.data(),magic.data(),magic.size());
    std::memcpy(descriptor.data()+kDiscSector-magic.size(),magic.data(),magic.size());
    le32(descriptor.data()+20,33);  // root table sector
    le32(descriptor.data()+24,kDiscSector);
    auto entry = [&](u32 at, u16 left, u32 sector, u32 bytes, std::string_view name) {
        Check(name.size()<=255 && at+14+name.size()<=table.size(),"GDFX entry bounds");
        auto* e=table.data()+at;
        le16(e,left);
        le16(e+2,0);
        le32(e+4,sector);
        le32(e+8,bytes);
        e[12]=0x20;
        e[13]=static_cast<u8>(name.size());
        std::memcpy(e+14,name.data(),name.size());
    };
    // The second entry sorts before the root entry. Links are in 4-byte units.
    const u32 second=static_cast<u32>((14+std::strlen(kFilename)+3)&~size_t{3});
    Check(xex.size()<kPayloadOffset-34*kDiscSector,"synthetic XEX too large");
    entry(0,static_cast<u16>(second/4),34,static_cast<u32>(xex.size()),kFilename);
    entry(second,0,kPayloadSector,kPayloadBytes,kPayloadName);
    write_at(32ull*kDiscSector,descriptor.data(),descriptor.size());
    write_at(33ull*kDiscSector,table.data(),table.size());
    write_at(34ull*kDiscSector,xex.data(),xex.size());
    // Seeking creates a hole rather than writing 4 GiB of zeros.
    std::vector<u8> chunk(kReadChunk);
    for(u64 offset=0;offset<kPayloadBytes;offset+=chunk.size()) {
        const size_t count=static_cast<size_t>(std::min<u64>(chunk.size(),kPayloadBytes-offset));
        for(size_t i=0;i<count;++i) chunk[i]=PayloadByte(offset+i);
        write_at(kPayloadOffset+offset,chunk.data(),count);
    }
    file.close(); Check(file.good(),"close synthetic disc fixture");
    Check(std::filesystem::file_size(path)==kPayloadOffset+kPayloadBytes,"synthetic disc logical size");
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS STREAM sparse GDFX image bytes=%llu payload_offset=%llu payload_bytes=%u",
        static_cast<unsigned long long>(kPayloadOffset+kPayloadBytes),
        static_cast<unsigned long long>(kPayloadOffset),kPayloadBytes);
}

// Execute file I/O through the same Xbox kernel exports used by titles.
void ProbeDiscRead(PPCContext& ctx,u8* base,TitleRuntime& runtime) {
    const auto started=std::chrono::steady_clock::now();
    auto& guest=GetAddressSpace(runtime);
    const u32 control=guest.SystemHeapAlloc(0x1000,0x1000);
    const u32 buffer=guest.SystemHeapAlloc(kReadChunk,0x1000);
    Check(control && buffer,"STREAM guest buffers");
    const u32 handle_out=control, ansi=control+0x10, attrs=control+0x20,
              iosb=control+0x30, position=control+0x40, path_addr=control+0x100;
    std::memset(base+control,0,0x1000);
    constexpr std::string_view name="game:\\PAYLOAD.BIN";
    std::memcpy(base+path_addr,name.data(),name.size());
    auto store32=[&](u32 at,u32 value){memory::store_and_swap<u32>(base+at,value);};
    memory::store_and_swap<u16>(base+ansi,static_cast<u16>(name.size()));
    memory::store_and_swap<u16>(base+ansi+2,static_cast<u16>(name.size()+1));
    store32(ansi+4,path_addr);
    store32(attrs,0xFFFFFFFDu);  // ObDosDevices
    store32(attrs+4,ansi);
    store32(attrs+8,0x40);
    auto call=[&](std::string_view fn,std::initializer_list<u64> args) {
        return CallLive(ctx,base,ExportModule::kXboxkrnl,fn,args);
    };
    const u32 open_status=call("NtOpenFile",{handle_out,0x80100000u,attrs,iosb,1,0x60});
    if(open_status) __android_log_print(ANDROID_LOG_ERROR,"GHWOR","STREAM NtOpenFile=%08x",open_status);
    Check(open_status==0,"STREAM NtOpenFile on synthetic disc");
    const u32 handle=memory::load_and_swap<u32>(base+handle_out);
    Check(handle && handle!=0xFFFFFFFFu,"STREAM guest file handle");
    auto read=[&](u64 offset,u32 requested,bool sequential) {
        const u32 expected=static_cast<u32>(std::min<u64>(requested,kPayloadBytes-offset));
        store32(iosb,0xFFFFFFFFu); store32(iosb+4,0xFFFFFFFFu);
        std::memset(base+buffer,0xA5,requested);
        memory::store_and_swap<u64>(base+position,offset);
        const u32 status=call("NtReadFile",{handle,0,0,0,iosb,buffer,requested,sequential?0:position});
        const u32 bytes=memory::load_and_swap<u32>(base+iosb+4);
        if(status || bytes!=expected) {
            __android_log_print(ANDROID_LOG_ERROR,"GHWOR",
                "STREAM read offset=%llu status=%08x bytes=%u expected=%u",
                static_cast<unsigned long long>(offset),status,bytes,expected);
            throw std::runtime_error("STREAM read length/status mismatch");
        }
        for(u32 i=0;i<bytes;++i)
            Check(base[buffer+i]==PayloadByte(offset+i),"STREAM payload byte mismatch");
        for(u32 i=bytes;i<requested;++i)
            Check(base[buffer+i]==0xA5,"STREAM short read overwrote tail");
    };
    for(u64 offset=0;offset<kPayloadBytes;offset+=kReadChunk) read(offset,kReadChunk,true);
    // Test EOF at the sequential file position and explicitly seek backwards.
    const u32 eof=call("NtReadFile",{handle,0,0,0,iosb,buffer,64,0});
    Check(eof==0xC0000011u,"STREAM expected end-of-file status");
    constexpr std::array<u64,6> offsets{123,0x1FFFF0,0x700001,0x1000003,0x1F00000,kPayloadBytes-137};
    for(auto offset:offsets) read(offset,4096,false);
    Check(call("NtClose",{handle})==0,"STREAM close guest file");
    guest.SystemHeapFree(buffer); guest.SystemHeapFree(control);
    const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS STREAM NtReadFile sequential=%u random_reads=%zu EOF=1 verified_MiB_s=%.2f",
        kPayloadBytes,offsets.size(),double(kPayloadBytes)/(1024*1024)/seconds);
}

// Original XMA2 silence packets, one 512-sample subframe per encoded frame.
// Header/tiling/DRC/transform fields are emitted explicitly; all spectral
// coefficients are absent. This exercises an actual decoder, not a PCM stub.
void WriteSilentXmaPacket(u8* packet,bool stereo,u32 frames) {
    std::memset(packet,0,2048);
    packet[0]=static_cast<u8>(frames<<2);
    packet[2]=1;  // XMA2 metadata, first frame begins at bit 32.
    u32 bit=32;
    auto append=[&](u32 value,u32 count) {
        Check(bit+count<=2048u*8,"XMA synthetic packet bounds");
        for(u32 i=count;i>0;--i,++bit)
            if((value>>(i-1))&1u) packet[bit/8]|=static_cast<u8>(1u<<(7-bit%8));
    };
    const u32 length=stereo?36:31;
    for(u32 f=0;f<frames;++f) {
        const u32 start=bit;
        append(length,15);
        append(1,1); // fixed channel layout
        append(0,1); // maximum subframe length (512 samples)
        if(stereo) append(0,1); // no frame postprocessing
        append(0,8); // DRC
        append(0,1); // no trim
        append(0,1); // no extended subframe header
        append(0,1); // reserved
        if(stereo) append(2,3); // channel transform header 010 (identity)
        append(0,stereo?2:1); // no transmitted coefficients
        append(0,1); // padding
        append(f+1<frames?1:0,1);
        Check(bit-start==length,"XMA frame length invariant");
    }
}

void ProbeXmaDecode(PPCContext& ctx,u8* base,TitleRuntime& runtime,bool stereo) {
    auto& guest=GetAddressSpace(runtime);
    const u32 input=guest.SystemHeapAlloc(4096,4096,kSystemHeapPhysical);
    const u32 output=guest.SystemHeapAlloc(8192,4096,kSystemHeapPhysical);
    const u32 control=guest.SystemHeapAlloc(4096,4096);
    Check(input && output && control,"XMA guest buffers");
    auto* in=guest.TranslatePhysical<u8*>(guest.GetPhysicalAddress(input));
    auto* out=guest.TranslatePhysical<u8*>(guest.GetPhysicalAddress(output));
    Check(in && out,"XMA physical translation");
    const u32 frames_per_packet=stereo?2:3;
    WriteSilentXmaPacket(in,stereo,frames_per_packet);
    WriteSilentXmaPacket(in+2048,stereo,frames_per_packet);
    std::memset(out,0xA5,8192);
    std::memset(base+control,0,4096);
    auto call=[&](std::string_view fn,std::initializer_list<u64> args) {
        return CallLive(ctx,base,ExportModule::kXboxkrnl,fn,args);
    };
    auto ok=[&](std::string_view fn,std::initializer_list<u64> args) {
        const auto status=call(fn,args);
        if(status) {
            __android_log_print(ANDROID_LOG_ERROR,"GHWOR","XMA %.*s status=%08x",
                int(fn.size()),fn.data(),status);
            throw std::runtime_error("XMA kernel export failed: "+std::string(fn));
        }
    };
    ok("XMACreateContext",{control});
    const u32 context=memory::load_and_swap<u32>(base+control);
    Check(context!=0,"XMA allocated context");
    // XMA_CONTEXT_INIT: eleven BE32 fields followed by twelve zero loop bytes.
    const u32 init=control+0x20;
    const u32 values[]={input,1,input+2048,1,32,output,31,0,
                        stereo?8u:4u,stereo?1u:0u,3u};
    for(u32 n=0;n<std::size(values);++n)
        memory::store_and_swap<u32>(base+init+4*n,values[n]);
    ok("XMAInitializeContext",{context,init});
    ok("XMASetInputBuffer0Valid",{context});
    ok("XMASetInputBuffer1Valid",{context});
    ok("XMASetOutputBufferValid",{context});

    const auto start=std::chrono::steady_clock::now();
    ok("XMAEnableContext",{context});
    // The SDK's kick processes the context inline or on its worker. Locking
    // with wait=1 ensures inspection occurs only after the decode finishes.
    ok("XMADisableContext",{context,1});
    const u32 valid0=call("XMAIsInputBuffer0Valid",{context});
    const u32 valid1=call("XMAIsInputBuffer1Valid",{context});
    const u32 write_blocks=call("XMAGetOutputBufferWriteOffset",{context});
    const u32 read_blocks=call("XMAGetOutputBufferReadOffset",{context});
    const auto* context_bytes=guest.TranslateVirtual<const u8*>(context);
    const u32 error=(memory::load_and_swap<u32>(context_bytes+8)>>26)&31u;
    // This SDK holds a frame of carry for its 192-sample padding compensation.
    // Six mono or four stereo frames yield five mono or three stereo PCM frames.
    const u32 expected=(2*frames_per_packet-1)*512*(stereo?2u:1u)*2;
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "XMA decode channels=%u input_valid=%u/%u read=%u write=%u error=%u expected_pcm=%u",
        stereo?2u:1u,valid0,valid1,read_blocks,write_blocks,error,expected);
    Check(!valid0 && !valid1 && !error,"XMA input consumption or decoder error");
    Check(read_blocks==0 && write_blocks*256==expected,"XMA decoded PCM size mismatch");
    for(u32 i=0;i<expected;++i) Check(out[i]==0,"XMA decoded silence is not zero");
    for(u32 i=expected;i<8192;++i) Check(out[i]==0xA5,"XMA output beyond decoded PCM");
    ok("XMASetOutputBufferReadOffset",{context,write_blocks});
    Check(call("XMAGetOutputBufferReadOffset",{context})==write_blocks,"XMA output read offset");
    ok("XMAReleaseContext",{context});
    guest.SystemHeapFree(control); guest.SystemHeapFree(output); guest.SystemHeapFree(input);
    const double elapsed=std::chrono::duration<double,std::milli>(
        std::chrono::steady_clock::now()-start).count();
    __android_log_print(ANDROID_LOG_INFO,"GHWOR",
        "PASS XMA channels=%u rate=48000 packets=2 encoded_frames=%u pcm_bytes=%u elapsed_ms=%.2f",
        stereo?2u:1u,frames_per_packet*2,expected,elapsed);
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
        ProbeDiscRead(ctx,base,*runtime);
        ProbeXmaDecode(ctx,base,*runtime,false);
        ProbeXmaDecode(ctx,base,*runtime,true);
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
    ProbeDiscCleanup disc{directory/"runtime-stream-probe.iso"};
    WriteSyntheticDisc(disc.path,data);
    CheckResult(settings->SetText(SettingLayer::kTitle,"title.game_root",disc.path.string()),"synthetic GDFX title root");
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
        Log("PASS STREAM synthetic XEX loaded directly from GDFX disc image");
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
