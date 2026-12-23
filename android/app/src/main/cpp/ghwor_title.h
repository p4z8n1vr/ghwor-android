#pragma once

#include <rex/kernel/title_runtime.h>
#include <filesystem>
#include <memory>

// libghwor owns the game's generated symbols. Only pass the public SDK runtime
// across the library boundary, so libmain can keep its separate homebrew image.
__attribute__((visibility("default")))
std::unique_ptr<rex::kernel::TitleRuntime> LoadGhworTitle(const std::filesystem::path& iso);
