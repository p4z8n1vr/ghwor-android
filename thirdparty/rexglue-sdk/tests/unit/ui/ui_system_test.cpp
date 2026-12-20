/**
 * @file        tests/unit/ui/ui_system_test.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "rex_test.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include <rex/hid/input_system.h>
#include <rex/platform/process.h>
#include <rex/platform/lock_order.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/logging/logger.h>
#include <rex/ui/ui_system.h>
#include <rex/overlay_renderer.h>
#include <rex/ui/dialog.h>
#include <rex/ui/ui_event.h>

#include "base/driver_context.h"
#include "ui_harness.h"

using rex::test_ui::g_ui;
using rex::test_ui::UIApp;

namespace {

class CountingListener final : public rex::ui::IUIEventListener {
 public:
  void OnUIEvent(const rex::ui::UIEvent&) override {}
  void OnInputEvent(rex::InputEvent& event) override {
    if (event.type == rex::InputEvent::Type::kKeyDown) {
      ++key_downs;
    }
    if (event.type == rex::InputEvent::Type::kWheel) {
      wheel_turns.push_back(event.scroll_y);
    }
  }
  int key_downs = 0;
  std::vector<rex::f32> wheel_turns;
};

class TextBoxDialog final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO&) override {
    ImGui::Begin("text box");
    ImGui::SetKeyboardFocusHere();
    ImGui::InputText("text", text_, sizeof(text_));
    ImGui::End();
    return true;
  }

 private:
  char text_[32] = {};
};

class ExclusiveDialog final : public rex::ui::DialogBase {
 public:
  bool wants = true;

  bool Draw(ImGuiIO&) override { return true; }

  bool WantsExclusiveInput() const override { return wants; }
};

class ClosingDialog final : public rex::ui::DialogBase {
 public:
  ClosingDialog(int& closed, int& destroyed) : closed_(closed), destroyed_(destroyed) {}
  ~ClosingDialog() override { ++destroyed_; }

  bool Draw(ImGuiIO&) override { return false; }
  void OnClose() override { ++closed_; }

 private:
  int& closed_;
  int& destroyed_;
};

class NullRenderer final : public rex::IOverlayRenderer {
 public:
  void RenderOverlays(ImDrawData& draw_data) override {
    for (ImTextureData* texture : *draw_data.Textures) {
      if (texture->Status == ImTextureStatus_WantDestroy) {
        texture->SetStatus(ImTextureStatus_Destroyed);
      } else if (texture->Status != ImTextureStatus_OK) {
        texture->SetTexID(static_cast<ImTextureID>(1));
        texture->SetStatus(ImTextureStatus_OK);
      }
    }
  }
};

void Frames(UIApp& app, rex::ui::IUISystem& ui, NullRenderer& renderer, int count) {
  for (int i = 0; i < count; ++i) {
    ui.DrawOverlays(renderer);
    app.Pump();
  }
}

void DeliverButton(rex::InputEvent::Type type) {
  rex::test_ui::DeliverMouseButton(type, rex::MouseButton::kLeft);
}

void RunWithCallerContext(ImGuiContext* caller) {
  ImGui::SetCurrentContext(caller);
  {
    UIApp app;
    REQUIRE(app.Start());
    rex::ui::IUISystem& ui = app.GetUI();
    CHECK(ImGui::GetCurrentContext() == caller);
    NullRenderer renderer;
    ui.ShowPrompt({.title = "Title", .body = "Body"}, [](const rex::ui::PromptResult&) {});
    Frames(app, ui, renderer, 3);
    REQUIRE(ui.HasDialogs());
    CHECK(ImGui::GetCurrentContext() == caller);
    DeliverButton(rex::InputEvent::Type::kButtonDown);
    app.Pump();
    CHECK(ImGui::GetCurrentContext() == caller);
    DeliverButton(rex::InputEvent::Type::kButtonUp);
    app.Pump();
    CHECK(ImGui::GetCurrentContext() == caller);
    ui.CancelPrompts();
    CHECK(ImGui::GetCurrentContext() == caller);
    app.Shutdown();
    CHECK(ImGui::GetCurrentContext() == caller);
  }
  ImGui::SetCurrentContext(nullptr);
}

void DeliverMotion(rex::i32 x, rex::i32 y, rex::f32 dx, rex::f32 dy) {
  rex::test_ui::Deliver([=](rex::ui::IUIEventListener& listener) {
    rex::InputEvent event{.type = rex::InputEvent::Type::kMotion,
                          .x = static_cast<rex::f32>(x),
                          .y = static_cast<rex::f32>(y),
                          .dx = dx,
                          .dy = dy};
    listener.OnInputEvent(event);
  });
}

}  // namespace

REX_TEST_CASE("API serves the UI system only while the app runs", "[ui]") {
  UIApp app;
  CHECK(REX_INTERFACE(rex::ui::IUISystem) == nullptr);
  REQUIRE(app.Start());
  CHECK(REX_INTERFACE(rex::ui::IUISystem) == &app.GetUI());
  app.Shutdown();
  CHECK(REX_INTERFACE(rex::ui::IUISystem) == nullptr);
}

REX_TEST_CASE("headless loop runs", "[ui]") {
  UIApp app(false);
  app.configure = [](rex::ui::IUISystem& ui) {
    CHECK(ui.GetSettings().video_mode_width.SetText(rex::SettingLayer::kTitle, "1920"));
    CHECK(ui.GetSettings().video_mode_height.SetText(rex::SettingLayer::kTitle, "1080"));
  };
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  CHECK(ui.IsHeadless());
  CHECK_FALSE(ui.HasWindow());
  CHECK_FALSE(ui.GetNativeWindow());
  int ran = 0;
  ui.PostTask([&ran] { ++ran; });
  CHECK(ran == 0);
  CHECK(app.Pump());
  CHECK(ran == 1);
  CHECK(ui.GetVideoMode().width == 1920);
  CHECK(ui.GetVideoMode().height == 1080);
  app.Shutdown();
}

namespace {

std::vector<std::string> g_platform_boxes;

void RecordPlatformBox(rex::MessageType, std::string_view message) {
  g_platform_boxes.emplace_back(message);
}

struct PlatformBoxScope {
  PlatformBoxScope() {
    g_platform_boxes.clear();
    previous = rex::detail::SetMessageBoxForTest(&RecordPlatformBox);
  }
  ~PlatformBoxScope() { rex::detail::SetMessageBoxForTest(previous); }

  rex::detail::MessageBoxFunction previous;
};

}  // namespace

REX_TEST_CASE("message box falls back to the platform box when headless", "[ui]") {
  PlatformBoxScope boxes;
  UIApp app(false);
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  REQUIRE(ui.IsHeadless());
  ui.ShowMessage(rex::MessageType::kError, "Title", "Body");
  CHECK(g_ui.boxes.empty());
  REQUIRE(g_platform_boxes.size() == 1);
  CHECK(g_platform_boxes[0] == "Title\n\nBody");
  rex::ui::ChoiceConfig choice;
  choice.title = "Title";
  choice.body = "Body";
  CHECK_FALSE(ui.ShowChoice(choice));
  CHECK(g_ui.boxes.empty());
  app.Shutdown();
}

REX_TEST_CASE("message box shows nothing when ui.driver is none", "[ui]") {
  PlatformBoxScope boxes;
  UIApp app(false);
  app.configure = [](rex::ui::IUISystem& ui) {
    CHECK(ui.GetSettings().driver.SetText(rex::SettingLayer::kTitle, "none"));
  };
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  REQUIRE(ui.IsHeadless());
  ui.ShowMessage(rex::MessageType::kError, "Title", "Body");
  CHECK(g_ui.boxes.empty());
  CHECK(g_platform_boxes.empty());
  app.Shutdown();
}

REX_TEST_CASE("prompt cancels with no window", "[ui]") {
  UIApp app(false);
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  int calls = 0;
  bool canceled = false;
  ui.ShowPrompt({.title = "Prompt", .body = "Body"}, [&](const rex::ui::PromptResult& result) {
    ++calls;
    canceled = result.canceled;
  });
  app.Pump();
  CHECK(calls == 1);
  CHECK(canceled);
  app.Shutdown();
}

REX_TEST_CASE("window settings apply live", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  REQUIRE(ui.HasWindow());
  CHECK(g_ui.fullscreen);
  const int before = g_ui.set_fullscreen_calls;
  REQUIRE(ui.GetSettings().fullscreen.SetText(rex::SettingLayer::kRuntime, "false"));
  app.Pump();
  CHECK(g_ui.set_fullscreen_calls == before + 1);
  CHECK_FALSE(g_ui.fullscreen);
  CHECK(g_ui.thread_of_last_call == std::this_thread::get_id());
  REQUIRE(ui.GetSettings().title.SetText(rex::SettingLayer::kRuntime, "Renamed"));
  app.Pump();
  CHECK(g_ui.title == "Renamed");
  app.Shutdown();
}

REX_TEST_CASE("events reach input and listeners", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  CountingListener listener;
  auto listener_guard = ui.AddEventListener(listener);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kA);
  app.Pump();
  CHECK(app.GetInput().IsKeyDown(rex::VirtualKey::kA));
  CHECK(listener.key_downs == 1);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kA);
  app.Pump();
  CHECK_FALSE(app.GetInput().IsKeyDown(rex::VirtualKey::kA));
  listener_guard.Reset();
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kB);
  app.Pump();
  CHECK(listener.key_downs == 1);
  app.Shutdown();
}

REX_TEST_CASE("dropping the guard unsubscribes the event listener", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  CountingListener listener;
  { auto listener_guard = app.GetUI().AddEventListener(listener); }
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kA);
  app.Pump();
  CHECK(listener.key_downs == 0);
  app.Shutdown();
}

REX_TEST_CASE("a wheel turn keeps its fraction for listeners and truncates for input", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  CountingListener listener;
  auto listener_guard = ui.AddEventListener(listener);
  rex::test_ui::DeliverWheelTurn(60.0f / 120.0f);
  app.Pump();
  CHECK(app.GetInput().TakeWheel() == 0);
  rex::test_ui::DeliverWheelTurn(1.0f);
  app.Pump();
  CHECK(app.GetInput().TakeWheel() == 1);
  rex::test_ui::DeliverWheelTurn(-60.0f / 120.0f);
  app.Pump();
  CHECK(app.GetInput().TakeWheel() == 0);
  rex::test_ui::DeliverWheelTurn(239.0f / 120.0f);
  app.Pump();
  CHECK(app.GetInput().TakeWheel() == 1);
  rex::test_ui::DeliverWheelTurn(-239.0f / 120.0f);
  app.Pump();
  CHECK(app.GetInput().TakeWheel() == -1);
  listener_guard.Reset();
  REQUIRE(listener.wheel_turns.size() == 5);
  CHECK(listener.wheel_turns[0] == 0.5f);
  CHECK(listener.wheel_turns[1] == 1.0f);
  CHECK(listener.wheel_turns[2] == -0.5f);
  CHECK(listener.wheel_turns[3] == 239.0f / 120.0f);
  CHECK(listener.wheel_turns[4] == -239.0f / 120.0f);
  app.Shutdown();
}

REX_TEST_CASE("a lost focus releases keys", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kC);
  app.Pump();
  REQUIRE(app.GetInput().IsKeyDown(rex::VirtualKey::kC));
  rex::test_ui::DeliverFocus(false);
  app.Pump();
  CHECK_FALSE(app.GetUI().IsFocused());
  CHECK_FALSE(app.GetInput().IsKeyDown(rex::VirtualKey::kC));
  rex::test_ui::DeliverFocus(true);
  app.Pump();
  CHECK(app.GetUI().IsFocused());
  app.Shutdown();
}

REX_TEST_CASE("the window state is current when listeners see an event", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  ui.ShowPrompt({.title = "Title", .body = "Body"}, [](const rex::ui::PromptResult&) {});
  struct StateListener final : rex::ui::IUIEventListener {
    void OnUIEvent(const rex::ui::UIEvent& event) override {
      if (event.GetType() == rex::ui::UIEvent::Type::kFocus) {
        focused_in_event = ui->IsFocused();
      } else if (event.GetType() == rex::ui::UIEvent::Type::kResize) {
        ui->DrawOverlays(*renderer);
        display_width = ui->GetImGuiIO().DisplaySize.x;
      }
    }
    void OnInputEvent(rex::InputEvent&) override {}
    rex::ui::IUISystem* ui = nullptr;
    NullRenderer* renderer = nullptr;
    bool focused_in_event = true;
    rex::f32 display_width = 0.0f;
  } listener;
  listener.ui = &ui;
  listener.renderer = &renderer;
  auto guard = ui.AddEventListener(listener);

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  CHECK_FALSE(listener.focused_in_event);
  rex::test_ui::DeliverFocus(true);
  app.Pump();
  CHECK(listener.focused_in_event);

  rex::test_ui::DeliverResize(800, 450);
  app.Pump();
  CHECK(listener.display_width == 800.0f);
  app.Shutdown();
}

REX_TEST_CASE("a post from another thread wakes the driver", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  const int before = g_ui.wake_calls;
  std::atomic<bool> posted{false};
  std::thread poster([&] { ui.PostTask([&posted] { posted = true; }); });
  poster.join();
  CHECK(g_ui.wake_calls > before);
  app.Pump();
  CHECK(posted.load());
  app.Shutdown();
}

REX_TEST_CASE("a locked pointer mode reports motion", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  app.GetInput().SetPointerMode(rex::PointerMode::kLocked);
  app.Pump();
  CHECK(g_ui.pointer_mode == rex::PointerMode::kLocked);
  DeliverMotion(100, 100, 5.0f, -3.0f);
  app.Pump();
  const rex::PointerDelta motion = app.GetInput().TakeMotion();
  CHECK(motion.dx == 5.0f);
  CHECK(motion.dy == -3.0f);
  app.GetInput().SetPointerMode(rex::PointerMode::kFree);
  app.Pump();
  CHECK(g_ui.pointer_mode == rex::PointerMode::kFree);
  app.Shutdown();
}

REX_TEST_CASE("an overlay with keyboard focus hides keys from the title", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  CountingListener listener;
  auto listener_guard = ui.AddEventListener(listener);
  TextBoxDialog dialog;
  auto dialog_guard = ui.AddDialog(dialog);
  NullRenderer renderer;
  for (int i = 0; i < 3; ++i) {
    ui.DrawOverlays(renderer);
    app.Pump();
  }
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kA);
  app.Pump();
  CHECK(listener.key_downs == 0);
  CHECK_FALSE(app.GetInput().IsKeyDown(rex::VirtualKey::kA));
  dialog_guard.Reset();
  ui.DrawOverlays(renderer);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kB);
  app.Pump();
  CHECK(listener.key_downs == 1);
  CHECK(app.GetInput().IsKeyDown(rex::VirtualKey::kB));
  listener_guard.Reset();
  app.Shutdown();
}

REX_TEST_CASE("an added dialog that wants exclusive input holds the input block", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  CHECK_FALSE(ui.IsExclusiveInputActive());
  ExclusiveDialog dialog;
  auto guard = ui.AddDialog(dialog);
  CHECK(ui.IsExclusiveInputActive());
  guard.Reset();
  CHECK_FALSE(ui.IsExclusiveInputActive());
  app.Shutdown();
}

REX_TEST_CASE("an added dialog releases the input block when it stops wanting exclusive input",
              "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  ExclusiveDialog dialog;
  auto guard = ui.AddDialog(dialog);
  REQUIRE(ui.IsExclusiveInputActive());
  dialog.wants = false;
  NullRenderer renderer;
  ui.DrawOverlays(renderer);
  CHECK_FALSE(ui.IsExclusiveInputActive());
  guard.Reset();
  app.Shutdown();
}

REX_TEST_CASE("a dropped dialog guard removes the dialog", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  TextBoxDialog dialog;
  {
    auto dialog_guard = ui.AddDialog(dialog);
    CHECK(ui.HasDialogs());
  }
  CHECK_FALSE(ui.HasDialogs());
  app.Shutdown();
}

REX_TEST_CASE("an old dialog guard does not remove a newer dialog at the same address", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  static_assert(sizeof(ClosingDialog) <= 256 && sizeof(TextBoxDialog) <= 256);
  alignas(std::max_align_t) unsigned char storage[256];
  int closed = 0;
  int destroyed = 0;
  auto* first = new (storage) ClosingDialog(closed, destroyed);
  rex::ScopeGuard old_guard = ui.AddDialog(*first);
  NullRenderer renderer;
  ui.DrawOverlays(renderer);
  REQUIRE_FALSE(ui.HasDialogs());
  first->~ClosingDialog();
  auto* second = new (storage) TextBoxDialog();
  REQUIRE(static_cast<void*>(second) == static_cast<void*>(first));
  rex::ScopeGuard new_guard = ui.AddDialog(*second);
  old_guard.Reset();
  CHECK(ui.HasDialogs());
  new_guard.Reset();
  CHECK_FALSE(ui.HasDialogs());
  second->~TextBoxDialog();
  app.Shutdown();
}

REX_TEST_CASE("a host-owned dialog is destroyed when it closes", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  int closed = 0;
  int destroyed = 0;
  ui.AddDialog(std::make_unique<ClosingDialog>(closed, destroyed));
  CHECK(ui.HasDialogs());
  NullRenderer renderer;
  for (int i = 0; i < 5 && ui.HasDialogs(); ++i) {
    ui.DrawOverlays(renderer);
    app.Pump();
  }
  CHECK_FALSE(ui.HasDialogs());
  CHECK(closed == 1);
  CHECK(destroyed == 1);
  app.Shutdown();
}

REX_TEST_CASE("a posted function that throws is logged and later work runs", "[ui]") {
  UIApp app(false);
  REQUIRE(app.Start());
  rex::log::LogCaptureSink sink;
  auto sink_guard = REX_LOGGER().AddSink(sink);
  bool later = false;
  app.GetUI().PostTask([] { throw std::runtime_error("pending function failed"); });
  app.GetUI().PostTask([&later] { later = true; });
  app.Pump();
  sink_guard.Reset();
  std::vector<rex::log::CapturedMessage> messages;
  sink.CopySince(0, messages);
  CHECK(std::ranges::any_of(messages, [](const rex::log::CapturedMessage& message) {
    return message.text.find("posted work failed, pending function failed") != std::string::npos;
  }));
  CHECK(later);
  app.Shutdown();
}

REX_TEST_CASE("a post to the UI thread from a worker returns while the UI thread is busy", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::IUIThread* ui = REX_INTERFACE(rex::IUIThread);
  REQUIRE(ui != nullptr);
  rex::AppDriverContext context(REX_SETTINGS(), REX_LOGGER());
  context.SetUI(ui);
  std::atomic<bool> ran{false};
  std::atomic<bool> returned{false};
  std::thread worker([&] {
    context.PostToUIThread([&ran] { ran = true; });
    returned = true;
  });
  worker.join();
  CHECK(returned.load());
  CHECK_FALSE(ran.load());
  app.Pump();
  CHECK(ran.load());
  context.SetUI(nullptr);
  app.Shutdown();
}

REX_TEST_CASE("RunSynchronous from a worker after Shutdown does not run and does not wait",
              "[ui]") {
  UIApp app(false);
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  app.Shutdown();
  bool ran = false;
  bool accepted = true;
  std::thread worker([&] { accepted = ui.RunSynchronous([&ran] { ran = true; }); });
  worker.join();
  CHECK_FALSE(accepted);
  CHECK_FALSE(ran);
}

REX_TEST_CASE("the preferred locales are empty without a window", "[ui]") {
  UIApp app(false);
  REQUIRE(app.Start());
  g_ui.locales = {{"ja", "JP"}};
  CHECK(app.GetUI().GetPreferredLocales().empty());
  app.Shutdown();
}

REX_TEST_CASE("a message from a worker thread returns without the UI thread running", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  std::thread worker([&] { ui.ShowMessage(rex::MessageType::kInfo, "Title", "Body"); });
  worker.join();
  CHECK(g_ui.boxes.size() == 1);
  app.Shutdown();
}

REX_TEST_CASE("a message from a worker thread without a window returns", "[ui]") {
  UIApp app(false);
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  std::thread worker([&] { ui.ShowMessage(rex::MessageType::kInfo, "Title", "Body"); });
  worker.join();
  CHECK(g_ui.boxes.empty());
  app.Shutdown();
}

REX_TEST_CASE("a prompt on an open window completes cancelled when the prompts are cancelled",
              "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  bool canceled = false;
  ui.ShowPrompt({.title = "Prompt", .body = "Body"}, [&](const rex::ui::PromptResult& result) {
    ++calls;
    canceled = result.canceled;
  });
  Frames(app, ui, renderer, 3);
  CHECK(ui.HasDialogs());
  CHECK(calls == 0);
  ui.CancelPrompts();
  CHECK(calls == 1);
  CHECK(canceled);
  app.Shutdown();
}

REX_TEST_CASE("a prompt pending at Shutdown completes cancelled", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  bool canceled = false;
  ui.ShowPrompt({.title = "Prompt", .body = "Body"}, [&](const rex::ui::PromptResult& result) {
    ++calls;
    canceled = result.canceled;
  });
  Frames(app, ui, renderer, 3);
  app.Shutdown();
  CHECK(calls == 1);
  CHECK(canceled);
}

REX_TEST_CASE("a text prompt returns the accepted text", "[ui]") {
  UIApp app;
  // The text box; the on-screen keyboard has a test of its own.
  app.configure = [](rex::ui::IUISystem& ui) {
    CHECK(ui.GetSettings().virtual_keyboard.SetText(rex::SettingLayer::kTitle, "false"));
  };
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  rex::ui::PromptResult answer;
  ui.ShowPrompt({.title = "Name", .text_input = true, .default_text = "abc"},
                [&](rex::ui::PromptResult result) {
                  ++calls;
                  answer = std::move(result);
                });
  Frames(app, ui, renderer, 4);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  REQUIRE(calls == 1);
  CHECK_FALSE(answer.canceled);
  CHECK(answer.button == 0);
  CHECK(answer.text == "abc");
  app.Shutdown();
}

REX_TEST_CASE("the on-screen keyboard takes typed text and Enter after its grace", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  rex::ui::PromptResult answer;
  ui.ShowPrompt({.title = "Name", .text_input = true, .default_text = "ab"},
                [&](rex::ui::PromptResult result) {
                  ++calls;
                  answer = std::move(result);
                });
  Frames(app, ui, renderer, 2);
  REQUIRE(ui.HasDialogs());
  // A key still held from the title's own menu is not taken for the first 200 ms.
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  CHECK(calls == 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  Frames(app, ui, renderer, 2);
  rex::test_ui::Deliver([](rex::ui::IUIEventListener& listener) {
    rex::InputEvent event{.type = rex::InputEvent::Type::kKeyChar, .character = u'c'};
    listener.OnInputEvent(event);
  });
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  REQUIRE(calls == 1);
  CHECK_FALSE(answer.canceled);
  CHECK(answer.text == "abc");
  app.Shutdown();
}

REX_TEST_CASE("the on-screen keyboard cancels on Escape", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  rex::ui::PromptResult answer;
  ui.ShowPrompt({.title = "Name", .text_input = true, .default_text = "ab"},
                [&](rex::ui::PromptResult result) {
                  ++calls;
                  answer = std::move(result);
                });
  Frames(app, ui, renderer, 2);
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kEscape);
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kEscape);
  app.Pump();
  Frames(app, ui, renderer, 2);
  REQUIRE(calls == 1);
  CHECK(answer.canceled);
  app.Shutdown();
}

REX_TEST_CASE("with no ImGui context current the window opens, takes input and closes",
              "[ui][imgui]") {
  RunWithCallerContext(nullptr);
}

REX_TEST_CASE("with another ImGui context current the window leaves it current", "[ui][imgui]") {
  ImGuiContext* caller = ImGui::CreateContext();
  RunWithCallerContext(caller);
  ImGui::DestroyContext(caller);
}

REX_TEST_CASE("Shutdown joins a worker that waits on the UI thread with a dialog open", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  ui.ShowPrompt({.title = "Prompt", .body = "Body"}, [](const rex::ui::PromptResult&) {});
  Frames(app, ui, renderer, 3);
  REQUIRE(ui.HasDialogs());
  std::atomic<bool> running{true};
  std::atomic<bool> entered{false};
  std::atomic<bool> finished{false};
  std::thread worker([&] {
    NullRenderer worker_renderer;
    while (running.load()) {
      entered = true;
      ui.DrawOverlays(worker_renderer);
    }
    finished = true;
  });
  while (!entered.load()) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  app.on_release = [&] {
    running = false;
    while (!finished.load() && app.GetUIControl()->ServePosts(std::chrono::milliseconds(2))) {}
    worker.join();
  };
  app.Shutdown();
  CHECK_FALSE(worker.joinable());
}

REX_TEST_CASE("a worker in RunSynchronous runs its work on the UI thread while Shutdown waits",
              "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  const std::thread::id ui_thread = std::this_thread::get_id();
  std::atomic<bool> entered{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> ran{false};
  std::thread::id ran_on;
  bool accepted = false;
  std::thread worker([&] {
    entered = true;
    accepted = ui.RunSynchronous([&] {
      ran_on = std::this_thread::get_id();
      ran = true;
    });
    finished = true;
  });
  while (!entered.load()) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  app.on_release = [&] {
    while (!finished.load() && app.GetUIControl()->ServePosts(std::chrono::milliseconds(2))) {}
    worker.join();
  };
  app.Shutdown();
  CHECK(accepted);
  CHECK(ran.load());
  CHECK(ran_on == ui_thread);
}

REX_TEST_CASE("RunSynchronous after the UI system stopped returns without running", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  app.Shutdown();
  bool ran = false;
  CHECK_FALSE(ui.RunSynchronous([&] { ran = true; }));
  CHECK_FALSE(ran);
  std::thread other([&] { CHECK_FALSE(ui.RunSynchronous([&] { ran = true; })); });
  other.join();
  CHECK_FALSE(ran);
}

REX_TEST_CASE("the UI starts without an input system and shows bindings as text", "[ui][bind]") {
  UIApp app;
  app.without_input = true;
  REQUIRE(app.Start());
  auto found = REX_SETTINGS().Find("ui.bind.console");
  REQUIRE(found);
  CHECK((*found)->GetText().empty());
  REQUIRE(REX_SETTINGS().SetText("ui.bind.console", "Ctrl+K"));
  CHECK((*found)->GetText() == "Ctrl+K");
  CHECK(app.Pump());
  app.Shutdown();
}

namespace {
std::atomic<int> g_change_violations{0};
void CountChangeViolation(rex::platform::LockRank, rex::platform::LockRank) {
  ++g_change_violations;
}
}  // namespace

REX_TEST_CASE("RunSynchronous inside a setting change function returns without running", "[ui]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::log::LogCaptureSink sink;
  auto sink_guard = REX_LOGGER().AddSink(sink);
  const rex::u64 since = sink.GetLatestSequence();
  g_change_violations = 0;
  auto previous = rex::platform::SetLockOrderHandler(&CountChangeViolation);
  bool armed = false;
  bool ran = false;
  bool accepted = true;
  {
    auto watch = ui.GetSettings().title.Bind([&](const std::string&) {
      if (armed) {
        accepted = ui.RunSynchronous([&] { ran = true; });
      }
    });
    armed = true;
    REQUIRE(ui.GetSettings().title.Set("refused inside a change call"));
  }
  rex::platform::SetLockOrderHandler(previous);
  sink_guard.Reset();
  std::vector<rex::log::CapturedMessage> lines;
  sink.CopySince(since, lines);
  int errors = 0;
  for (const auto& line : lines) {
    errors += line.level == rex::log::Level::kError &&
              line.text.find("setting change function") != std::string::npos;
  }
  CHECK(errors == 1);
  CHECK_FALSE(accepted);
  CHECK_FALSE(ran);
#ifndef REXGLUE_LOCK_RANK_CHECKS
  CHECK(g_change_violations == 0);
#else
  CHECK(g_change_violations == 1);
#endif
  CHECK(ui.RunSynchronous([&] { ran = true; }));
  CHECK(ran);
}

REX_TEST_CASE("the invite card joins when Enter is held, and blocks nothing", "[ui][online]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  bool joined = false;
  ui.ShowInvitePrompt("Friend", [&](bool accept) {
    ++calls;
    joined = accept;
  });
  Frames(app, ui, renderer, 3);
  REQUIRE(ui.IsInvitePromptOpen());
  CHECK_FALSE(ui.IsExclusiveInputActive());
  // A short press does not join.
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  CHECK(calls == 0);
  // Held for kHoldSeconds: it joins.
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kReturn);
  app.Pump();
  const auto held = std::chrono::steady_clock::now();
  while (calls == 0 && std::chrono::steady_clock::now() - held < std::chrono::seconds(5)) {
    Frames(app, ui, renderer, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  REQUIRE(calls == 1);
  CHECK(joined);
  CHECK(std::chrono::steady_clock::now() - held >= std::chrono::milliseconds(1900));
  CHECK_FALSE(ui.IsInvitePromptOpen());
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kReturn);
  app.Pump();
  Frames(app, ui, renderer, 2);
  app.Shutdown();
}

REX_TEST_CASE("the invite card takes START from the title while it shows, held it joins",
              "[ui][online]") {
  using namespace rex::test_input;
  UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::hid::IInputSystem& input = app.GetInput();
  NullRenderer renderer;
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(rex::hid::kPadStart);
  ++g_fake[0].revision;
  // No card: the title sees START.
  auto before = input.GetState(0);
  REQUIRE(before.has_value());
  CHECK((before->state.buttons & rex::hid::kPadStart) != 0);
  g_fake[0].states[1] = Buttons(0);
  REQUIRE(input.GetState(0).has_value());

  int calls = 0;
  bool joined = false;
  ui.ShowInvitePrompt("Friend", [&](bool accept) {
    ++calls;
    joined = accept;
  });
  Frames(app, ui, renderer, 3);
  REQUIRE(ui.IsInvitePromptOpen());
  // START held: the title reads the pad at rest, and the card counts the hold.
  g_fake[0].states[1] = Buttons(rex::hid::kPadStart | rex::hid::kPadA);
  const auto held = std::chrono::steady_clock::now();
  bool start_seen = false;
  while (calls == 0 && std::chrono::steady_clock::now() - held < std::chrono::seconds(5)) {
    auto reading = input.GetState(0);
    REQUIRE(reading.has_value());
    start_seen = start_seen || (reading->state.buttons & rex::hid::kPadStart) != 0;
    Frames(app, ui, renderer, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  REQUIRE(calls == 1);
  CHECK(joined);
  CHECK_FALSE(start_seen);
  CHECK(std::chrono::steady_clock::now() - held >= std::chrono::milliseconds(1900));
  app.Shutdown();
}

REX_TEST_CASE("the invite card waits for the title, a newer invite replaces an older",
              "[ui][online]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  std::atomic<bool> allowed = false;
  ui.SetInvitePromptCondition([&] { return allowed.load(); });
  std::vector<std::pair<int, bool>> answers;
  ui.ShowInvitePrompt("First", [&](bool accept) { answers.push_back({1, accept}); });
  Frames(app, ui, renderer, 3);
  // Waiting unseen.
  CHECK_FALSE(ui.IsInvitePromptOpen());
  ui.ShowInvitePrompt("Second", [&](bool accept) { answers.push_back({2, accept}); });
  REQUIRE(answers.size() == 1);
  CHECK(answers[0] == std::pair{1, false});
  allowed = true;
  Frames(app, ui, renderer, 3);
  REQUIRE(ui.IsInvitePromptOpen());
  CHECK_FALSE(ui.IsExclusiveInputActive());
  // A third while the card shows: the second is ignored, the card starts again.
  ui.ShowInvitePrompt("Third", [&](bool accept) { answers.push_back({3, accept}); });
  REQUIRE(answers.size() == 2);
  CHECK(answers[1] == std::pair{2, false});
  Frames(app, ui, renderer, 3);
  CHECK(ui.IsInvitePromptOpen());
  ui.SetInvitePromptCondition({});
  // Still unanswered when the app ends: ignored.
  app.Shutdown();
  REQUIRE(answers.size() == 3);
  CHECK(answers[2] == std::pair{3, false});
}

REX_TEST_CASE("an invite with no window is ignored at once", "[ui][online]") {
  UIApp app(false);
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  int calls = 0;
  bool joined = true;
  ui.ShowInvitePrompt("Friend", [&](bool accept) {
    ++calls;
    joined = accept;
  });
  CHECK(calls == 1);
  CHECK_FALSE(joined);
  app.Shutdown();
}

REX_TEST_CASE("an invite still waiting at Shutdown is ignored", "[ui][online]") {
  UIApp app;
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  NullRenderer renderer;
  int calls = 0;
  bool joined = true;
  ui.ShowInvitePrompt("Friend", [&](bool accept) {
    ++calls;
    joined = accept;
  });
  Frames(app, ui, renderer, 3);
  REQUIRE(ui.IsInvitePromptOpen());
  app.Shutdown();
  CHECK(calls == 1);
  CHECK_FALSE(joined);
}

namespace {

using GameMenuClock = std::chrono::steady_clock;

rex::ui::GameMenuPage TitledPage() {
  rex::ui::GameMenuPage page;
  page.title = "Menu";
  return page;
}

// The fake pad of user 0, at rest, read once.
void GameMenuPad(rex::hid::IInputSystem& input) {
  using namespace rex::test_input;
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(0);
  ++g_fake[0].revision;
  REQUIRE(input.GetState(0).has_value());
}

// Holds BACK, reading the pad as a title does, until the menu opens; then lets it go.
// @return Whether the title saw BACK meanwhile.
bool HoldGameMenuOpen(UIApp& app, rex::ui::IUISystem& ui, rex::hid::IInputSystem& input,
                      NullRenderer& renderer) {
  using namespace rex::test_input;
  g_fake[0].states[1] = Buttons(rex::hid::kPadBack);
  bool back_seen = false;
  const auto held = GameMenuClock::now();
  while (!ui.IsGameMenuOpen() && GameMenuClock::now() - held < std::chrono::seconds(5)) {
    auto reading = input.GetState(0);
    REQUIRE(reading.has_value());
    back_seen = back_seen || (reading->state.buttons & rex::hid::kPadBack) != 0;
    Frames(app, ui, renderer, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  REQUIRE(ui.IsGameMenuOpen());
  CHECK(GameMenuClock::now() - held >= std::chrono::milliseconds(250));
  Frames(app, ui, renderer, 3);
  g_fake[0].states[1] = Buttons(0);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 1);
  return back_seen;
}

// A press of a button on user 0's pad as the title reads it, then the panel's frames.
void GameMenuPress(UIApp& app, rex::ui::IUISystem& ui, rex::hid::IInputSystem& input,
                   NullRenderer& renderer, rex::u16 button) {
  using namespace rex::test_input;
  g_fake[0].states[1] = Buttons(button);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 2);
  g_fake[0].states[1] = Buttons(0);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 1);
}

}  // namespace

REX_TEST_CASE("the game menu's button let go early reaches the title when let go",
              "[ui][game_menu]") {
  using namespace rex::test_input;
  UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::hid::IInputSystem& input = app.GetInput();
  NullRenderer renderer;
  GameMenuPad(input);
  rex::ui::GameMenuConfig config;
  config.build = [](rex::u32) { return TitledPage(); };
  config.hold_seconds = 0.5f;
  ui.SetGameMenu(std::move(config));

  // Held: hidden from the title.
  g_fake[0].states[1] = Buttons(rex::hid::kPadBack);
  auto pressed = input.GetState(0);
  REQUIRE(pressed.has_value());
  CHECK(pressed->state.buttons == 0);
  Frames(app, ui, renderer, 2);
  CHECK(input.GetState(0)->state.buttons == 0);
  // Let go before the time: the title reads it pressed, a new packet, then released.
  g_fake[0].states[1] = Buttons(0);
  auto handed = input.GetState(0);
  REQUIRE(handed.has_value());
  CHECK(handed->state.buttons == rex::hid::kPadBack);
  CHECK(handed->packet != pressed->packet);
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  (void)input.GetState(0);
  (void)input.GetState(0);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 2);
  CHECK_FALSE(ui.IsGameMenuOpen());
  CHECK_FALSE(ui.IsExclusiveInputActive());
  app.Shutdown();
}

REX_TEST_CASE("the game menu opens when its button is held, and B closes it", "[ui][game_menu]") {
  using namespace rex::test_input;
  UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::hid::IInputSystem& input = app.GetInput();
  NullRenderer renderer;
  GameMenuPad(input);
  int built = 0;
  int closed = 0;
  rex::ui::GameMenuConfig config;
  config.build = [&](rex::u32) {
    ++built;
    return TitledPage();
  };
  config.closed = [&] { ++closed; };
  config.hold_seconds = 0.3f;
  ui.SetGameMenu(std::move(config));

  CHECK_FALSE(HoldGameMenuOpen(app, ui, input, renderer));
  CHECK(built == 1);
  CHECK(ui.IsExclusiveInputActive());
  // B closes it; the title never sees that B either.
  g_fake[0].states[1] = Buttons(rex::hid::kPadB);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 3);
  CHECK_FALSE(ui.IsGameMenuOpen());
  CHECK_FALSE(ui.IsExclusiveInputActive());
  CHECK(closed == 1);
  CHECK(input.GetState(0)->state.buttons == 0);
  g_fake[0].states[1] = Buttons(0);
  (void)input.GetState(0);
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  app.Shutdown();
}

REX_TEST_CASE("the game menu's button is the title's where the condition says no",
              "[ui][game_menu]") {
  using namespace rex::test_input;
  UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::hid::IInputSystem& input = app.GetInput();
  NullRenderer renderer;
  GameMenuPad(input);
  std::atomic<bool> allowed = false;
  rex::ui::GameMenuConfig config;
  config.build = [](rex::u32) { return TitledPage(); };
  config.condition = [&] { return allowed.load(); };
  config.hold_seconds = 0.3f;
  ui.SetGameMenu(std::move(config));

  g_fake[0].states[1] = Buttons(rex::hid::kPadBack);
  const auto held = GameMenuClock::now();
  while (GameMenuClock::now() - held < std::chrono::milliseconds(450)) {
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadBack);
    Frames(app, ui, renderer, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK_FALSE(ui.IsGameMenuOpen());
  g_fake[0].states[1] = Buttons(0);
  CHECK(input.GetState(0)->state.buttons == 0);

  // Allowed when the press begins, then no more during the hold: no menu, the button hidden
  // until let go and not handed back.
  allowed = true;
  g_fake[0].states[1] = Buttons(rex::hid::kPadBack);
  CHECK(input.GetState(0)->state.buttons == 0);
  Frames(app, ui, renderer, 1);
  allowed = false;
  const auto changed = GameMenuClock::now();
  while (GameMenuClock::now() - changed < std::chrono::milliseconds(450)) {
    CHECK(input.GetState(0)->state.buttons == 0);
    Frames(app, ui, renderer, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  CHECK_FALSE(ui.IsGameMenuOpen());
  g_fake[0].states[1] = Buttons(0);
  CHECK(input.GetState(0)->state.buttons == 0);
  CHECK(input.GetState(0)->state.buttons == 0);

  // ui.game_menu false: the same.
  allowed = true;
  REQUIRE(ui.GetSettings().game_menu.Set(false));
  g_fake[0].states[1] = Buttons(rex::hid::kPadBack);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadBack);
  g_fake[0].states[1] = Buttons(0);
  (void)input.GetState(0);
  CHECK_FALSE(ui.IsGameMenuOpen());
  app.Shutdown();
}

REX_TEST_CASE("the game menu's rows change with the D-pad and A", "[ui][game_menu]") {
  UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::ui::IUISystem& ui = app.GetUI();
  rex::hid::IInputSystem& input = app.GetInput();
  NullRenderer renderer;
  GameMenuPad(input);
  int value = 1;
  bool on = false;
  int pressed = 0;
  rex::ui::GameMenuConfig config;
  config.build = [&](rex::u32) {
    using Row = rex::ui::GameMenuRow;
    rex::ui::GameMenuPage page;
    page.title = "Menu";
    Row note;
    note.kind = Row::Kind::kNote;
    note.label = "A note the cursor skips";
    page.rows.push_back(std::move(note));
    Row choice;
    choice.kind = Row::Kind::kChoice;
    choice.label = "Size";
    choice.values = {"80 %", "100 %", "120 %"};
    choice.get = [&] { return value; };
    choice.set = [&](rex::i32 index) { value = index; };
    page.rows.push_back(std::move(choice));
    Row hidden;
    hidden.kind = Row::Kind::kButton;
    hidden.label = "Hidden";
    hidden.shown = [] { return false; };
    hidden.press = [&] { pressed += 100; };
    page.rows.push_back(std::move(hidden));
    Row toggle;
    toggle.kind = Row::Kind::kSwitch;
    toggle.label = "Switch";
    toggle.get = [&] { return on ? 1 : 0; };
    toggle.set = [&](rex::i32 state) { on = state != 0; };
    page.rows.push_back(std::move(toggle));
    Row button;
    button.kind = Row::Kind::kButton;
    button.label = "Reset";
    button.press = [&] { ++pressed; };
    page.rows.push_back(std::move(button));
    return page;
  };
  config.hold_seconds = 0.3f;
  ui.SetGameMenu(std::move(config));
  CHECK_FALSE(HoldGameMenuOpen(app, ui, input, renderer));

  // The cursor on the first row it can choose: the choice. Right steps, not past the end.
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadRight);
  CHECK(value == 2);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadRight);
  CHECK(value == 2);
  // A holds it: down and up change it (a guitar's strum bar) and B lets it go without closing.
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadA);
  CHECK(value == 2);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  CHECK(value == 1);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  CHECK(value == 0);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadUp);
  CHECK(value == 1);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadB);
  CHECK(ui.IsGameMenuOpen());
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadLeft);
  CHECK(value == 0);
  // Down: the switch (the hidden row skipped). A turns it over, left turns it off.
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadA);
  CHECK(on);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadLeft);
  CHECK_FALSE(on);
  // Down: the button; down again goes around to the choice, held by A and let go by A.
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadA);
  CHECK(pressed == 1);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadA);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadUp);
  CHECK(value == 1);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadA);
  GameMenuPress(app, ui, input, renderer, rex::hid::kPadDPadDown);
  CHECK(value == 1);
  CHECK(ui.IsGameMenuOpen());
  // The menu removed: the panel closes.
  ui.SetGameMenu({});
  Frames(app, ui, renderer, 2);
  CHECK_FALSE(ui.IsGameMenuOpen());
  app.Shutdown();
}
