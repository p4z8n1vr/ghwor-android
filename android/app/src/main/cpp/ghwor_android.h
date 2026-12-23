#pragma once

#include <SDL3/SDL.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>

namespace rex::gpu { class IGraphicsControl; }
namespace rex::ui { class IUIControl; }

struct GhworDisc {
    std::filesystem::path path;
    // Keep the document provider's descriptor open until the title unloads.
    std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream{nullptr, SDL_CloseIO};
};

// No result means Android is closing. An empty path selects the runtime tests.
std::optional<GhworDisc> SelectGhworDisc(SDL_Window* window);
void RunGhworGame(const std::filesystem::path& iso, rex::ui::IUIControl& ui,
                  rex::gpu::IGraphicsControl& graphics, const std::atomic_bool& presented);
