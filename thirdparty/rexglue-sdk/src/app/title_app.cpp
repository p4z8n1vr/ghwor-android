/**
 * @remarks     Derived from Xenia's ui/windowed_app (Ben Vanik, 2020).
 */

#include <rex/app/title_app.h>

#include <filesystem>
#include <format>
#include <string>
#include <system_error>

#include <rex/platform.h>
#include <rex/platform/file.h>
#include <rex/platform/process.h>
#include <rex/string/text.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_exit.h>
#include <rex/apu/audio_system.h>
#include <rex/gpu/graphics_system.h>
#include <rex/hid/input_system.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/image.h>
#include <rex/xam/content_manager.h>
#include <rex/setting.h>
#include <rex/ui/ui_system.h>

#include "app/lifecycle.h"
#include "ui/ui_control.h"

#if REX_PLATFORM_WIN32
#include <objbase.h>
#include <shellapi.h>
#endif

namespace rex {
namespace app::detail {

#if REX_PLATFORM_WIN32
bool InitializeCOM() {
  return SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
}

void ShutdownCOM() {
  CoUninitialize();
}
#else
bool InitializeCOM() {
  return false;
}

void ShutdownCOM() {}
#endif

}  // namespace app::detail
}  // namespace rex

namespace rex::app {

namespace {

constexpr CLIAction kTitleActions[] = {
    {"achievements_cache_only",
     "Write the title's achievements for a launcher (the user data's achievements folder: "
     "<TITLEID>.info.toml and the icons) and quit without starting the title"},
    {"install_content",
     "Install an Xbox 360 content package (an STFS file: LIVE, PIRS or CON) as this title's "
     "downloadable content, extracted into the user data's content folder, and quit without "
     "starting the title"},
};

std::string ExitMessage(rex::kernel::TitleExitReason reason) {
  switch (reason) {
    case rex::kernel::TitleExitReason::kNormalExit:
      return "The title has exited.";
    case rex::kernel::TitleExitReason::kHardExit:
      return "The title returned to the dashboard.";
    case rex::kernel::TitleExitReason::kTitleDataError:
      return "The title could not read its data from the disc.";
    case rex::kernel::TitleExitReason::kBugCheck:
      return "The title stopped with a system error.";
  }
  return "The title has exited.";
}

}  // namespace

struct TitleApp::State {
  explicit State(const ppc::PPCImage& image) : runtime(image) {}

  rex::kernel::TitleRuntime runtime;
  ScopeGuard exit_guard;
  bool com_initialized = false;
  bool unloading = false;
  bool stopped = false;
  /** A command line action that runs instead of the title (GetActions). */
  enum class ToolAction : u8 { kNone, kAchievementsCache, kInstallContent };
  ToolAction tool_action = ToolAction::kNone;
  std::filesystem::path install_package; /**< --install_content's package. */
};

TitleApp::TitleApp(std::string_view app_name, const ppc::PPCImage& image)
    : App(app_name), state_(std::make_unique<State>(image)) {
  state_->com_initialized = ::rex::app::detail::InitializeCOM();
}

TitleApp::~TitleApp() {
  if (state_->com_initialized) {
    ::rex::app::detail::ShutdownCOM();
  }
}

rex::kernel::TitleRuntime& TitleApp::GetTitleRuntime() {
  return state_->runtime;
}

AppSysRequirements TitleApp::GetRequirements() const {
  AppSysRequirements needs;
  if (state_->tool_action != State::ToolAction::kNone) {
    return needs;
  }
  needs.graphics_family = GraphicsFamily::kXenos;
  needs.audio = true;
  needs.input = true;
  needs.ui = true;
  return needs;
}

std::span<const CLIAction> TitleApp::GetActions() const {
  return kTitleActions;
}

Result<void> TitleApp::OnAction(const CLIActionHit& hit) {
  const std::optional<std::string>& value = hit.option.value;
  if (hit.action.name == kTitleActions[0].name) {
    // --achievements_cache_only, or =true as a launcher passes it.
    if (value && (*value == "false" || *value == "0")) {
      return Ok();
    }
    state_->tool_action = State::ToolAction::kAchievementsCache;
  } else if (hit.action.name == kTitleActions[1].name) {
    if (!value || value->empty()) {
      return Err(ErrorCategory::kConfig,
                 "--install_content needs a package: --install_content=<file>");
    }
    state_->tool_action = State::ToolAction::kInstallContent;
    state_->install_package = rex::string::to_path(*value);
  } else {
    return App::OnAction(hit);
  }
  // No window, sound, controller or GPU, whatever the config file says: locked.
  REX_TRY_VOID(GetUI().GetSettings().driver.SetText(SettingLayer::kLock, "none"));
  REX_TRY_VOID(GetInput().GetSettings().drivers.SetText(SettingLayer::kLock, "none"));
  REX_TRY_VOID(GetAudio().GetSettings().driver.SetText(SettingLayer::kLock, "none"));
  REX_TRY_VOID(GetGraphics().GetSettings().driver.SetText(SettingLayer::kLock, "none"));
  return Ok();
}

void TitleApp::OnRun() {
  if (IsShutdownRequested()) {
    return;
  }
  while (RunFrame()) {}
}

Result<void> TitleApp::LaunchTitle() {
  if (IsShutdownRequested() || state_->unloading || state_->stopped) {
    return Ok();
  }
  const auto failure = [this](std::string_view message) {
    return Fail("title", Error(ErrorCategory::kRuntime, std::string(message)));
  };
  rex::kernel::TitleRuntime& title = state_->runtime;
  if (state_->tool_action != State::ToolAction::kNone) {
    // The executable loaded by a runtime in tool mode (no guest code, no guest thread), as the
    // rexglue tools do, then the action, then the app quits.
    const bool cache = state_->tool_action == State::ToolAction::kAchievementsCache;
    const std::string_view action = cache ? "achievements_cache_only" : "install_content";
    rex::kernel::TitleRuntime tool{ppc::PPCImage{}};
    Result<void> done = tool.Load();
    if (done && cache) {
      done = tool.WriteAchievementCache();
    } else if (done) {
      // As the title's own content, whichever title the package names: a title may read another
      // title's content.
      const std::string package = rex::string::PathToUTF8(state_->install_package);
      auto installed = tool.GetContentManager().InstallContent(
          state_->install_package, {.require_running_title = false, .as_running_title = true});
      if (installed) {
        REXLOG_INFO("install_content: {} installed for title {:08X}", package, tool.GetTitleID());
      } else {
        done = Err(installed.error());
      }
    }
    if (tool.IsLoaded()) {
      tool.Unload();
    }
    if (!done) {
      REXLOG_ERROR("{}: {}", action, done.error().GetDescription());
    }
    ::rex::app::RequestShutdown(done ? 0 : 1);
    return Ok();
  }
  auto source = CreateGameSource();
  if (!source) {
    return failure(source.error().message);
  }
  if (!*source) {
    const std::filesystem::path game_root = title.GetTitlePaths().game_root.Get();
    if (game_root.empty()) {
      return failure("--game_data_root was not provided");
    }
    // A folder with the game files, or a package or disc image file.
    std::error_code exists_ec;
    if (!std::filesystem::exists(game_root, exists_ec)) {
      if (exists_ec) {
        return failure(std::format("--game_data_root {} cannot be checked, {}",
                                   rex::string::PathToUTF8(game_root), exists_ec.message()));
      }
      return failure(
          std::format("--game_data_root {} does not exist", rex::string::PathToUTF8(game_root)));
    }
  }
  if (auto set = title.SetGameSource(*std::move(source)); !set) {
    return failure(set.error().message);
  }

  SetPhase(AppPhase::kTitleLaunch);
  const auto launched = [&]() -> Result<void> {
    if (auto loaded = title.Load(); !loaded) {
      return failure(loaded.error().message);
    }
    state_->exit_guard = title.OnTitleExit([this](rex::kernel::TitleExitReason reason) {
      GetUI().PostTask([this, reason] { OnTitleExit(reason); });
    });
    if (auto hooked = OnTitleLaunch(title); !hooked) {
      title.Unload();
      return Fail("OnTitleLaunch", hooked.error());
    }
    if (auto started = title.Launch(); !started) {
      title.Unload();
      return failure(started.error().message);
    }
    return Ok();
  }();
  SetPhase(launched ? AppPhase::kTitleRunning : AppPhase::kRunning);
  return launched;
}

void TitleApp::UnloadTitle() {
  state_->unloading = true;
  SetPhase(AppPhase::kTitleStop);
  GetUI().CancelPrompts();
  state_->runtime.Unload();
  SetPhase(AppPhase::kRunning);
  state_->unloading = false;
}

void TitleApp::RestartTitle() {
  if (IsShutdownRequested() || state_->unloading || state_->stopped) {
    return;
  }
  UnloadTitle();
  if (!LaunchTitle()) {
    ::rex::app::RequestShutdown(1);
  }
}

Result<std::shared_ptr<rex::filesystem::IFileSystemProvider>> TitleApp::CreateGameSource() {
  return std::shared_ptr<rex::filesystem::IFileSystemProvider>();
}

Result<void> TitleApp::OnTitleLaunch(rex::kernel::TitleRuntime&) {
  return Ok();
}

void TitleApp::OnTitleExit(rex::kernel::TitleExitReason reason) {
  if (state_->unloading || state_->stopped) {
    return;
  }
  if (IsShutdownRequested() || !GetUI().HasWindow()) {
    ::rex::app::RequestShutdown(0);
    return;
  }
  GetUI().ShowPrompt(
      {.title = "Title exited", .body = ExitMessage(reason), .buttons = {"Restart", "Exit"}},
      [this](const ui::PromptResult& result) {
        if (result.canceled) {
          return;
        }
        if (result.button == 0) {
          GetUI().PostTask([this] { RestartTitle(); });
        } else {
          ::rex::app::RequestShutdown(0);
        }
      });
}

void TitleApp::ReportError(std::string_view message) {
  App::ReportError(message);
  if (rex::ui::IUISystem* ui = FindUI(); ui && ui->HasWindow()) {
    ui->ShowMessage(MessageType::kError, GetName(), message);
    return;
  }
  if (!IsHeadlessRequested()) {
    ShowMessageBox(MessageType::kError, std::format("{}\n\n{}", GetName(), message));
  }
}

platform::CrashReporterOptions TitleApp::GetCrashOptions() {
  const rex::ui::IUISystem* ui = FindUI();
  return {.show_dialog = (ui && ui->HasWindow()) || !IsHeadlessRequested()};
}

void TitleApp::OnStop() {
  state_->stopped = true;
  if (rex::ui::IUISystem* ui = FindUI()) {
    GetControlFactory().Get<ui::IUIControl>()->EndFrameLoop();
    ui->CancelPrompts();
  }
  state_->runtime.Unload();
}

void TitleApp::OnRelease() {
  if (state_->com_initialized) {
    ::rex::app::detail::ShutdownCOM();
    state_->com_initialized = false;
  }
}

}  // namespace rex::app
