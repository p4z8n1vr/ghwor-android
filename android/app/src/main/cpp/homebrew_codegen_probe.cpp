// Runs actual ReXGlue output generated from original PPC machine code.
// Keep the generated configuration macros in this translation unit only.
#include "homebrew_init.h"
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
    constexpr u32 entry = 0x83001000;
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
        check(registered > 0 && dispatcher.GetFunction(entry) == &xstart,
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
