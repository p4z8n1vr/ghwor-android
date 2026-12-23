// Keep the generated globals and PPC configuration inside libghwor.
#include "ghwor_init.h"
#include <android/log.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/memory/endian.h>
#include <array>
#include <stdexcept>

__attribute__((visibility("default")))
void RunGhworCodegenProbe(rex::kernel::GuestAddressSpace& memory, rex::u32 allocation,
                          rex::u32 stack) {
    using namespace rex::kernel;
    auto check = [](bool ok, const char* why) {
        if (!ok) throw std::runtime_error(why);
    };
    constexpr u32 entry = 0x822CB0A0;
    constexpr u32 leaf = 0x825E78F0;
    const auto& image = kPPCImageConfig;
    check(image.image_base == 0x82000000 && image.func_mappings &&
          image.recompiled_code && !image.recompiled_code().empty(), "GHWoR image layout");
    size_t count = 0;
    {
        FunctionDispatcher dispatcher(&memory);
        check(dispatcher.InitializeFunctionTable(image.code_base, image.code_size,
                  image.image_base, image.image_size, true, image.function_table_base),
              "GHWoR function table");
        for (auto* p = image.func_mappings; p->address; ++p) {
            check(p->host && dispatcher.SetFunction(static_cast<u32>(p->address), p->host),
                  "GHWoR function registration");
            ++count;
        }
        check(dispatcher.GetFunction(entry) == &xstart &&
              dispatcher.GetFunction(leaf) == &sub_825E78F0 &&
              dispatcher.GetFunction(0x827BE1B4) == &__imp__KeQuerySystemTime,
              "GHWoR entry, leaf or kernel import mismatch");

        // This leaf reads a big-endian word at offset 72 of a 76-byte record.
        // Exercise it with synthetic data without starting the title.
        auto* bytes = memory.TryTranslateVirtual<u8*>(allocation,
                                      kMemoryProtectRead | kMemoryProtectWrite);
        check(bytes != nullptr, "GHWoR guest heap");
        constexpr std::array<u32, 3> words{0x12345678, 0x80000001, 0xDEADBEEF};
        for (size_t i = 0; i < words.size(); ++i)
            rex::memory::store_and_swap<u32>(bytes + 76 * i + 72, words[i]);
        ThreadState thread(1, stack, 0, &memory, nullptr);
        for (size_t i = 0; i < words.size(); ++i) {
            u64 args[]{allocation, i};
            check(dispatcher.Execute(&thread, leaf, args, 2) == words[i],
                  "GHWoR recompiled record read");
        }
    }
    check(memory.DestroyFunctionTable(image.code_base), "release GHWoR function table");
    __android_log_print(ANDROID_LOG_INFO, "GHWOR",
        "PASS GHWOR ARM64 mappings=%zu entry=%08X leaf=%08X", count, entry, leaf);
}
