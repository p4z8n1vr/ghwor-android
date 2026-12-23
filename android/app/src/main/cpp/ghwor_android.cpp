#include "ghwor_android.h"
#include "ghwor_title.h"
#include "gpu/graphics_control.h"
#include "ui/ui_control.h"

#include <android/log.h>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>

namespace {
using namespace std::chrono_literals;
using Selection = std::promise<std::optional<std::string>>;

// Android delivers the result on its activity thread. The callback owns the
// promise even if SDL receives a quit request before the picker returns.
void SDLCALL OnDiscSelected(void* data, const char* const* files, int) {
    std::unique_ptr<Selection> result(static_cast<Selection*>(data));
    if (files) result->set_value(files[0] ? files[0] : "");
    else result->set_value(std::nullopt);
}

bool Closing(const SDL_Event& event) {
    return event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_TERMINATING ||
           event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
           (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_AC_BACK);
}
} // namespace

std::optional<GhworDisc> SelectGhworDisc(SDL_Window* window) {
    if (const char* external = SDL_GetAndroidExternalStoragePath()) {
        const std::filesystem::path dir(external);
        if (std::filesystem::exists(dir / "homebrew-iso-path.txt") ||
            std::filesystem::exists(dir / "iso-path.txt")) return GhworDisc{};
        if (std::filesystem::exists(dir / "GHWoR.iso"))
            return GhworDisc{.path = dir / "GHWoR.iso"};
    }

    auto result = std::make_unique<Selection>();
    auto selection = result->get_future();
    // Some document providers label ISO files as generic binary data.
    SDL_ShowOpenFileDialog(OnDiscSelected, result.release(), window, nullptr, 0, nullptr, false);
    while (selection.wait_for(10ms) != std::future_status::ready) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (Closing(event)) return std::nullopt;
        }
    }
    auto name = selection.get();
    if (!name) throw std::runtime_error("Cannot open the Android document picker");
    if (name->empty()) return GhworDisc{};

    GhworDisc disc;
    disc.stream.reset(SDL_IOFromFile(name->c_str(), "rb"));
    if (!disc.stream) throw std::runtime_error(SDL_GetError());
    auto fd = SDL_GetNumberProperty(SDL_GetIOProperties(disc.stream.get()),
                                    SDL_PROP_IOSTREAM_FILE_DESCRIPTOR_NUMBER, -1);
    if (fd < 0) throw std::runtime_error("Select a local ISO file on the device");
    disc.path = "/proc/self/fd/" + std::to_string(fd);
    return disc;
}

void RunGhworGame(const std::filesystem::path& iso, rex::ui::IUIControl& ui,
                  rex::gpu::IGraphicsControl& graphics, const std::atomic_bool& presented) {
    using namespace rex::kernel;
    __android_log_print(ANDROID_LOG_INFO, "GHWOR", "GHWoR opening disc");
    auto title = LoadGhworTitle(iso);
    __android_log_print(ANDROID_LOG_INFO, "GHWOR",
        "GHWoR loaded title=%08X entry=822CB0A0, disc data readable", title->GetTitleID());

    std::atomic_int reason{-1};
    auto guard = title->OnTitleExit([&reason](TitleExitReason value) {
        reason.store(static_cast<int>(value));
    });
    auto launch = title->Launch();
    if (!launch) throw std::runtime_error("Launch GHWoR: " + launch.error().message);
    __android_log_print(ANDROID_LOG_INFO, "GHWOR", "GHWoR main thread started");

    bool closing = false;
    bool first_frame = false;
    while (!closing && reason.load() == -1) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (Closing(event)) {
                closing = true;
                break;
            }
            if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED &&
                event.window.data1 > 0 && event.window.data2 > 0)
                graphics.OnSurfaceResized(event.window.data1, event.window.data2);
            if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND) title->SetAudioPaused(true);
            if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) title->SetAudioPaused(false);
        }
        if (!first_frame && presented.load(std::memory_order_acquire)) {
            first_frame = true;
            __android_log_print(ANDROID_LOG_INFO, "GHWOR", "GHWoR first guest frame presented");
        }
        if (!closing && !ui.ServePosts(4ms)) break;
    }

    title->Unload();
    const int result = reason.load();
    if (result != -1 && result != static_cast<int>(TitleExitReason::kNormalExit)) {
        auto name = GetTitleExitReasonName(static_cast<TitleExitReason>(result));
        throw std::runtime_error("GHWoR exited: " + std::string(name));
    }
    __android_log_print(ANDROID_LOG_INFO, "GHWOR", "GHWoR unloaded, guest frame presented=%d",
                        first_frame);
}
