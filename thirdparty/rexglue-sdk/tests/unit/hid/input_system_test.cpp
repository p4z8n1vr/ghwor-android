/**
 * @file        tests/unit/hid/input_system_test.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "rex_test.h"

#include "input_harness.h"
#include "../ui/ui_harness.h"

#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rex/input_keys.h>
#include <rex/hid/binding.h>
#include <rex/logging/logger.h>
#include <rex/settings_registry.h>

using namespace rex::test_input;

namespace {

constexpr rex::hid::KeystrokeSource kAllSources =
    rex::hid::KeystrokeSource::kPad | rex::hid::KeystrokeSource::kKeyboard;

class WarningSink final : public rex::log::ILogSink {
 public:
  void Write(const rex::log::Message& message) override {
    std::lock_guard lock(mutex_);
    lines_.emplace_back(message.text);
  }

  void Flush() override {}

  std::vector<std::string> Take() {
    std::lock_guard lock(mutex_);
    return std::exchange(lines_, {});
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> lines_;
};

}  // namespace

REX_TEST_CASE("missing input driver keeps the others", "[hid]") {
  Run("nosuch,fake_a,fake_b", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    g_fake[1].devices = {MakePad(7, 1)};
    g_fake[1].states[7] = Buttons(rex::hid::kPadB);
    auto first = input.GetState(0);
    REQUIRE(first.has_value());
    CHECK(first->state.buttons == rex::hid::kPadA);
    auto second = input.GetState(1);
    REQUIRE(second.has_value());
    CHECK(second->state.buttons == rex::hid::kPadB);
  });
}

REX_TEST_CASE("one pad seen by two drivers appears once", "[hid]") {
  Run("fake_a,fake_b", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    g_fake[1].devices = {MakePad(7, 0)};
    g_fake[1].states[7] = Buttons(rex::hid::kPadB);
    auto first = input.GetState(0);
    REQUIRE(first.has_value());
    CHECK(first->state.buttons == rex::hid::kPadA);
    CHECK_FALSE(input.GetState(1).has_value());
    CHECK(input.GetState(1).error().category == rex::ErrorCategory::kNotFound);
  });
}

REX_TEST_CASE("a pad of the driver listed first wins", "[hid]") {
  Run("fake_b,fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    g_fake[1].devices = {MakePad(7, 0)};
    g_fake[1].states[7] = Buttons(rex::hid::kPadB);
    auto reading = input.GetState(0);
    REQUIRE(reading.has_value());
    CHECK(reading->state.buttons == rex::hid::kPadB);
  });
}

REX_TEST_CASE("two pads with ids reversed against the slots keep their users", "[hid]") {
  Run("fake_a,fake_b", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 1), MakePad(2, 0)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadB);
    g_fake[0].states[2] = Buttons(rex::hid::kPadA);
    g_fake[1].devices = {MakePad(5, 0), MakePad(6, 1)};
    g_fake[1].states[5] = Buttons(rex::hid::kPadX);
    g_fake[1].states[6] = Buttons(rex::hid::kPadY);
    auto user0 = input.GetState(0);
    auto user1 = input.GetState(1);
    REQUIRE(user0.has_value());
    REQUIRE(user1.has_value());
    CHECK(user0->state.buttons == rex::hid::kPadA);
    CHECK(user1->state.buttons == rex::hid::kPadB);
    CHECK_FALSE(input.GetState(2).has_value());
  });
}

REX_TEST_CASE("guide masked when off", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadGuide | rex::hid::kPadA);
    auto masked = input.GetState(0);
    REQUIRE(masked.has_value());
    CHECK(masked->state.buttons == rex::hid::kPadA);
    auto caps = input.GetCapabilities(0);
    REQUIRE(caps.has_value());
    CHECK((caps->supported.buttons & rex::hid::kPadGuide) == 0);

    REQUIRE(input.GetSettings().guide_button.Set(true));
    auto shown = input.GetState(0);
    REQUIRE(shown.has_value());
    CHECK(shown->state.buttons == (rex::hid::kPadGuide | rex::hid::kPadA));
    CHECK((input.GetCapabilities(0)->supported.buttons & rex::hid::kPadGuide) != 0);
  });
}

REX_TEST_CASE("keystrokes respect the UI block", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    CHECK_FALSE(input.GetKeystroke(0, kAllSources).has_value());

    input.AcquireUIBlock();
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    CHECK_FALSE(input.GetKeystroke(0, kAllSources).has_value());
    CHECK(input.GetState(0)->state.buttons == 0);

    input.ReleaseUIBlock();
    CHECK_FALSE(input.GetKeystroke(0, kAllSources).has_value());
    CHECK(input.GetState(0)->state.buttons == 0);

    g_fake[0].states[1] = Buttons(0);
    CHECK_FALSE(input.GetKeystroke(0, kAllSources).has_value());
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    auto pressed = input.GetKeystroke(0, kAllSources);
    REQUIRE(pressed.has_value());
    CHECK((pressed->flags & 0x0001) != 0);
    CHECK(pressed->user == 0);
  });
}

REX_TEST_CASE("a dialog reads the user's own pad through the UI block", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    // The idle pad is no controller.
    CHECK_FALSE(input.GetStateForUI(0).has_value());
    g_fake[0].devices = {MakePad(1, 0)};
    ++g_fake[0].revision;
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    input.AcquireUIBlock();
    CHECK(input.GetState(0)->state.buttons == 0);
    auto read = input.GetStateForUI(0);
    REQUIRE(read.has_value());
    CHECK(read->buttons == rex::hid::kPadA);
    CHECK_FALSE(input.GetStateForUI(1).has_value());
    input.ReleaseUIBlock();
  });
}

REX_TEST_CASE("a host input filter takes a read and hides the buttons held", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    bool take = false;
    u16 seen = 0;
    auto guard =
        input.SetHostInputFilter([&](u32 user, const rex::hid::PadState& state, bool blocked) {
          CHECK(user == 0);
          CHECK_FALSE(blocked);
          seen = state.buttons;
          return take;
        });
    CHECK(input.GetState(0)->state.buttons == 0);

    take = true;
    g_fake[0].states[1] = Buttons(rex::hid::kPadB);
    CHECK(input.GetState(0)->state.buttons == 0);
    CHECK(seen == rex::hid::kPadB);

    take = false;
    CHECK(input.GetState(0)->state.buttons == 0);
    CHECK(seen == rex::hid::kPadB);
    g_fake[0].states[1] = Buttons(0);
    CHECK(input.GetState(0)->state.buttons == 0);
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);

    guard.Reset();
    take = true;
    seen = 0;
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
    CHECK(seen == 0);
  });
}

REX_TEST_CASE("a host input filter sees the pad while a UI block is held", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    bool was_blocked = false;
    u16 seen = 0;
    auto guard = input.SetHostInputFilter([&](u32, const rex::hid::PadState& state, bool blocked) {
      was_blocked = blocked;
      seen = state.buttons;
      return true;
    });
    input.AcquireUIBlock();
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    CHECK(input.GetState(0)->state.buttons == 0);
    CHECK(was_blocked);
    CHECK(seen == rex::hid::kPadA);

    guard.Reset();
    input.ReleaseUIBlock();
    CHECK(input.GetState(0)->state.buttons == 0);
    g_fake[0].states[1] = Buttons(0);
    CHECK(input.GetState(0)->state.buttons == 0);
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  });
}

REX_TEST_CASE("a host input filter hides a button until released and hands a press back", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    rex::hid::IInputSystem::HostFilterResult verdict;
    auto guard = input.SetHostInputFilter(
        [&](u32, const rex::hid::PadState&, bool) { return verdict; });
    const u32 rest = input.GetState(0)->packet;

    // BACK hidden, A still the title's.
    verdict.hide = rex::hid::kPadBack;
    g_fake[0].states[1] = Buttons(rex::hid::kPadBack | rex::hid::kPadA);
    auto held = input.GetState(0);
    REQUIRE(held.has_value());
    CHECK(held->state.buttons == rex::hid::kPadA);
    // Hidden until released, whatever the filter says next.
    verdict = {};
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
    g_fake[0].states[1] = Buttons(0);
    auto released = input.GetState(0);
    CHECK(released->state.buttons == 0);

    // Handed back: pressed in the read, with a new packet number.
    verdict.add = rex::hid::kPadBack;
    auto handed = input.GetState(0);
    REQUIRE(handed.has_value());
    CHECK(handed->state.buttons == rex::hid::kPadBack);
    CHECK(handed->packet != released->packet);
    CHECK(handed->packet != rest);
    verdict = {};
    auto after = input.GetState(0);
    CHECK(after->state.buttons == 0);
    CHECK(after->packet != handed->packet);

    // A UI block wins over the press handed back.
    verdict.add = rex::hid::kPadBack;
    input.AcquireUIBlock();
    CHECK(input.GetState(0)->state.buttons == 0);
    input.ReleaseUIBlock();
  });
}

REX_TEST_CASE("any user takes a keystroke from the user that has one", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1), MakePad(3, 2)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].states[2] = Buttons(0);
    g_fake[0].states[3] = Buttons(rex::hid::kPadStart);
    auto stroke = input.GetKeystroke(rex::hid::IInputSystem::kAnyUser, kAllSources);
    REQUIRE(stroke.has_value());
    CHECK(stroke->user == 2);
  });
}

REX_TEST_CASE("packet never goes back", "[hid]") {
  Run("fake_a,fake_b", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, -1)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    g_fake[1].devices = {MakePad(7, -1)};
    g_fake[1].states[7] = Buttons(rex::hid::kPadA);
    const u32 first = input.GetState(0)->packet;
    CHECK(input.GetState(0)->packet == first);

    g_fake[0].devices.clear();
    g_fake[0].states.clear();
    g_fake[0].revision++;
    const u32 second = input.GetState(0)->packet;
    CHECK(second > first);

    g_fake[0].devices = {MakePad(1, -1)};
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    g_fake[0].revision++;
    g_fake[1].devices.clear();
    g_fake[1].states.clear();
    g_fake[1].revision++;
    CHECK(input.GetState(0)->packet > second);
  });
}

REX_TEST_CASE("unplug sends one disconnect", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    std::vector<std::pair<u32, bool>> events;
    auto watch = input.OnConnectionChange(
        [&](u32 user, bool connected) { events.emplace_back(user, connected); });
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    REQUIRE(events.size() == 1);
    CHECK(events[0] == std::pair<u32, bool>{0, true});

    g_fake[0].devices.clear();
    g_fake[0].states.clear();
    g_fake[0].revision++;
    REQUIRE(input.GetState(0).has_value());
    REQUIRE(input.GetState(0).has_value());
    REQUIRE(events.size() == 2);
    CHECK(events[1] == std::pair<u32, bool>{0, false});
  });
}

REX_TEST_CASE("idle pad answers user 0", "[hid]") {
  Run("none", [](rex::hid::IInputSystem& input) {
    auto reading = input.GetState(0);
    REQUIRE(reading.has_value());
    CHECK(reading->state.buttons == 0);
    CHECK(reading->state.thumb_lx == 0);
    CHECK_FALSE(input.GetState(1).has_value());
    CHECK_FALSE(input.GetPadInfo(0).has_value());
    CHECK(input.GetCapabilities(0).has_value());
    CHECK(input.SetVibration(0, {}).has_value());
  });
}

REX_TEST_CASE("connection callback holds no lock", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    bool answered = false;
    auto watch = input.OnConnectionChange([&](u32 user, bool) {
      [[maybe_unused]] auto polled = input.GetState(user);
      answered = true;
    });
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    CHECK(answered);
  });
}

REX_TEST_CASE("a destroyed watch gets no more calls", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    int calls = 0;
    {
      auto watch = input.OnConnectionChange([&](u32, bool) { ++calls; });
    }
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    CHECK(calls == 0);
  });
}

REX_TEST_CASE("vibration follows the setting", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    rex::hid::PadVibration motors;
    motors.left_motor = 100;
    motors.right_motor = 200;
    REQUIRE(input.SetVibration(0, motors).has_value());
    REQUIRE(g_fake[0].vibrations.size() == 1);
    CHECK(g_fake[0].vibrations[0].left_motor == 100);

    REQUIRE(input.GetSettings().vibration.Set(false));
    REQUIRE(input.SetVibration(0, motors).has_value());
    CHECK(g_fake[0].vibrations.back().left_motor == 0);
  });
}

REX_TEST_CASE("API serves the input system only while the app runs", "[hid]") {
  g_fake = {};
  InputApp app("none");
  CHECK(REX_INTERFACE(rex::hid::IInputSystem) == nullptr);
  REQUIRE(app.Start());
  CHECK(REX_INTERFACE(rex::hid::IInputSystem) == &app.GetInput());
  app.Finish();
  CHECK(REX_INTERFACE(rex::hid::IInputSystem) == nullptr);
}

REX_TEST_CASE("keyboard and mouse feed a pad when enabled", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kW);
  app.Pump();
  CHECK(input.IsKeyDown(rex::VirtualKey::kW));
  auto reading = input.GetState(0);
  REQUIRE(reading.has_value());
  CHECK(reading->state.thumb_ly == INT16_MAX);

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  CHECK_FALSE(input.IsKeyDown(rex::VirtualKey::kW));
  CHECK(input.GetState(0)->state.thumb_ly == 0);
  app.Shutdown();
}

REX_TEST_CASE("an unfocused window makes a pad neutral and drops its presses by default", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  CHECK_FALSE(input.GetSettings().background_input.Get());
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  CHECK(*input.TakePadPresses(0) == rex::hid::kPadA);

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  CHECK(input.GetState(0)->state.buttons == 0);
  g_fake[0].presses[1] = rex::hid::kPadB;
  g_fake[0].states[1] = Buttons(rex::hid::kPadA | rex::hid::kPadX);
  CHECK(*input.TakePadPresses(0) == 0);
  CHECK(input.GetState(0)->state.buttons == 0);
  app.Shutdown();
}

REX_TEST_CASE("an unfocused window keeps a pad while background_input is on", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().background_input.Set(true));
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(0);
  REQUIRE(input.TakePadPresses(0).has_value());

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  g_fake[0].presses[1] = rex::hid::kPadB;
  CHECK(*input.TakePadPresses(0) == (rex::hid::kPadA | rex::hid::kPadB));
  app.Shutdown();
}

REX_TEST_CASE("a pad button held through a focus return reads held immediately", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(0);
  REQUIRE(input.GetState(0).has_value());

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  CHECK(input.GetState(0)->state.buttons == 0);

  rex::test_ui::DeliverFocus(true);
  app.Pump();
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  app.Shutdown();
}

REX_TEST_CASE("an unfocused window drops the keyboard while background_input is on", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(input.GetSettings().background_input.Set(true));
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kW);
  app.Pump();
  CHECK(input.GetState(0)->state.thumb_ly == INT16_MAX);

  rex::test_ui::DeliverFocus(false);
  app.Pump();
  CHECK(input.GetState(0)->state.thumb_ly == 0);
  app.Shutdown();
}

REX_TEST_CASE("hid.sdl.background_events writes hid.background_input", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    REQUIRE(REX_SETTINGS().SetText("hid.sdl.background_events", "true").has_value());
    CHECK(input.GetSettings().background_input.Get());
    REQUIRE(REX_SETTINGS().SetText("hid.sdl.background_events", "false").has_value());
    CHECK_FALSE(input.GetSettings().background_input.Get());
  });
}

REX_TEST_CASE("an overlay that asks for exclusive input blocks the pad before any event", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  rex::hid::IInputSystem& input = app.GetInput();
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  app.GetUI().ShowOverlay("console", true);
  CHECK(input.GetState(0)->state.buttons == 0);
  app.GetUI().ShowOverlay("console", false);
  CHECK(input.GetState(0)->state.buttons == 0);
  g_fake[0].states[1] = Buttons(0);
  CHECK(input.GetState(0)->state.buttons == 0);
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  app.Shutdown();
}

REX_TEST_CASE("a passive overlay leaves the pad to the title", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "fake_a";
  REQUIRE(app.Start());
  g_fake[0].devices = {MakePad(1, 0)};
  g_fake[0].states[1] = Buttons(rex::hid::kPadA);
  rex::hid::IInputSystem& input = app.GetInput();
  app.GetUI().ShowOverlay("debug", true);
  CHECK(input.GetState(0)->state.buttons == rex::hid::kPadA);
  app.GetUI().ShowOverlay("debug", false);
  app.Shutdown();
}

REX_TEST_CASE("a pointer move without focus keeps the position and the moved flag", "[hid]") {
  Run("none", [](rex::hid::IInputSystem& input) {
    using Type = rex::InputEvent::Type;
    rex::InputEvent first{.type = Type::kMotion, .x = 10.0f, .y = 20.0f};
    input.OnInputEvent(first);
    CHECK(input.TakePointerMoved());
    rex::InputEvent lost{.type = Type::kFocusLost};
    input.OnInputEvent(lost);

    rex::InputEvent away{.type = Type::kMotion, .x = 50.0f, .y = 60.0f, .dx = 40.0f, .dy = 40.0f};
    input.OnInputEvent(away);
    rex::PointerState pointer = input.GetPointer();
    CHECK(pointer.x == 10.0f);
    CHECK(pointer.y == 20.0f);
    CHECK_FALSE(pointer.has_position);
    CHECK_FALSE(input.TakePointerMoved());

    rex::InputEvent gained{.type = Type::kFocusGained};
    input.OnInputEvent(gained);
    rex::InputEvent back{.type = Type::kMotion, .x = 70.0f, .y = 80.0f, .dx = 20.0f, .dy = 20.0f};
    input.OnInputEvent(back);
    pointer = input.GetPointer();
    CHECK(pointer.x == 70.0f);
    CHECK(pointer.y == 80.0f);
    CHECK(pointer.has_position);
    CHECK(input.TakePointerMoved());
  });
}

REX_TEST_CASE("a wheel turn without focus is not counted", "[hid]") {
  Run("none", [](rex::hid::IInputSystem& input) {
    using Type = rex::InputEvent::Type;
    rex::InputEvent lost{.type = Type::kFocusLost};
    input.OnInputEvent(lost);
    rex::InputEvent turn{.type = Type::kWheel, .scroll_y = 2.0f};
    input.OnInputEvent(turn);
    CHECK(input.TakeWheel() == 0);

    rex::InputEvent gained{.type = Type::kFocusGained};
    input.OnInputEvent(gained);
    turn.scroll_y = 1.0f;
    input.OnInputEvent(turn);
    CHECK(input.TakeWheel() == 1);
  });
}

REX_TEST_CASE("dropping the guard removes the pointer mode listener", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  int calls = 0;
  {
    auto listener_guard = input.SetPointerModeListener([&] { ++calls; });
    input.SetPointerMode(rex::PointerMode::kLocked);
    CHECK(calls == 1);
  }
  input.SetPointerMode(rex::PointerMode::kFree);
  CHECK(calls == 1);
  app.Shutdown();
}

REX_TEST_CASE("the pointer mode to apply is free while the UI block is held", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  input.SetPointerMode(rex::PointerMode::kLocked);
  REQUIRE(input.GetPointerModeToApply() == rex::PointerMode::kLocked);
  int calls = 0;
  auto listener_guard = input.SetPointerModeListener([&] { ++calls; });
  input.AcquireUIBlock();
  CHECK(calls == 1);
  CHECK(input.GetPointerModeToApply() == rex::PointerMode::kFree);
  input.ReleaseUIBlock();
  CHECK(calls == 2);
  CHECK(input.GetPointerModeToApply() == rex::PointerMode::kLocked);
  listener_guard.Reset();
  app.Shutdown();
}

REX_TEST_CASE("an old guard does not clear a newer pointer mode listener", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  int first_calls = 0;
  int second_calls = 0;
  auto first = input.SetPointerModeListener([&] { ++first_calls; });
  auto second = input.SetPointerModeListener([&] { ++second_calls; });
  first.Reset();
  input.SetPointerMode(rex::PointerMode::kLocked);
  CHECK(first_calls == 0);
  CHECK(second_calls == 1);
  second.Reset();
  app.Shutdown();
}

REX_TEST_CASE("a bad key binding warns and keeps the previous keys", "[hid][keybind]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  WarningSink sink;
  auto sink_guard = REX_LOGGER().AddSink(sink);
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_lstick_up",
                                 "Space,NoSuchKey"));
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kW);
  app.Pump();
  REX_LOGGER().Flush();
  sink_guard.Reset();

  const std::vector<std::string> lines = sink.Take();
  size_t warned = 0;
  for (const std::string& line : lines) {
    if (line.find("keybind_lstick_up") != std::string::npos &&
        line.find("NoSuchKey") != std::string::npos) {
      ++warned;
    }
  }
  CHECK(warned == 1);
  auto reading = input.GetState(0);
  REQUIRE(reading.has_value());
  CHECK(reading->state.thumb_ly == INT16_MAX);
  app.Shutdown();
}

REX_TEST_CASE("a key binding written at run time moves the pad stick", "[hid][keybind]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_lstick_up", "Shift+G"));
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kW);
  app.Pump();
  CHECK(input.GetState(0)->state.thumb_ly == 0);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kShift);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kG);
  app.Pump();
  CHECK(input.GetState(0)->state.thumb_ly == INT16_MAX);
  app.Shutdown();
}

REX_TEST_CASE("a pad keystroke stays queued while only the keyboard is asked for", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1), MakePad(3, 2)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].states[2] = Buttons(0);
    g_fake[0].states[3] = Buttons(rex::hid::kPadStart);
    CHECK_FALSE(
        input.GetKeystroke(rex::hid::IInputSystem::kAnyUser, rex::hid::KeystrokeSource::kKeyboard)
            .has_value());
    auto stroke =
        input.GetKeystroke(rex::hid::IInputSystem::kAnyUser, rex::hid::KeystrokeSource::kPad);
    REQUIRE(stroke.has_value());
    CHECK(stroke->user == 2);
  });
}

REX_TEST_CASE("a keyboard keystroke stays queued while only the pad is asked for", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_passthrough.Set(true));
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kW);
  app.Pump();
  CHECK_FALSE(input.GetKeystroke(0, rex::hid::KeystrokeSource::kPad).has_value());
  auto stroke = input.GetKeystroke(0, rex::hid::KeystrokeSource::kKeyboard);
  REQUIRE(stroke.has_value());
  CHECK(stroke->virtual_key != 0);
  CHECK_FALSE(input.GetKeystroke(0, kAllSources).has_value());
  app.Shutdown();
}

REX_TEST_CASE("a pad press between two reads is kept once", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.TakePadPresses(0).has_value());

    g_fake[0].presses[1] = rex::hid::kPadA;
    auto pressed = input.TakePadPresses(0);
    REQUIRE(pressed.has_value());
    CHECK(*pressed == rex::hid::kPadA);
    CHECK(*input.TakePadPresses(0) == 0);
    CHECK_FALSE(input.TakePadPresses(1).has_value());
  });
}

REX_TEST_CASE("a held pad button is one press", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.TakePadPresses(0).has_value());

    g_fake[0].states[1] = Buttons(rex::hid::kPadB);
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadB);
    CHECK(*input.TakePadPresses(0) == 0);
    REQUIRE(input.GetState(0).has_value());
    CHECK(*input.TakePadPresses(0) == 0);

    g_fake[0].states[1] = Buttons(0);
    CHECK(*input.TakePadPresses(0) == 0);
    g_fake[0].states[1] = Buttons(rex::hid::kPadB);
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadB);
  });
}

REX_TEST_CASE("a press seen by a state read is still taken", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    g_fake[0].states[1] = Buttons(rex::hid::kPadX);
    REQUIRE(input.GetState(0).has_value());
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadX);
  });
}

REX_TEST_CASE("pad presses are dropped while a UI block is held", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    REQUIRE(input.TakePadPresses(0).has_value());

    input.AcquireUIBlock();
    g_fake[0].presses[1] = rex::hid::kPadA;
    CHECK(*input.TakePadPresses(0) == 0);
    g_fake[0].states[1] = Buttons(rex::hid::kPadB);
    CHECK(*input.TakePadPresses(0) == 0);

    input.ReleaseUIBlock();
    CHECK(*input.TakePadPresses(0) == 0);
    g_fake[0].presses[1] = rex::hid::kPadY;
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadY);
  });
}

REX_TEST_CASE("pad presses mask guide when off", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].presses[1] = rex::hid::kPadGuide | rex::hid::kPadA;
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadA);
    REQUIRE(input.GetSettings().guide_button.Set(true));
    g_fake[0].presses[1] = rex::hid::kPadGuide;
    CHECK(*input.TakePadPresses(0) == rex::hid::kPadGuide);
  });
}

REX_TEST_CASE("shared pads send every pad press to user 0", "[hid]") {
  Run(
      "fake_a",
      [](rex::hid::IInputSystem& input) {
        g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1)};
        g_fake[0].states[1] = Buttons(0);
        g_fake[0].states[2] = Buttons(0);
        g_fake[0].presses[2] = rex::hid::kPadStart;
        CHECK(*input.TakePadPresses(0) == rex::hid::kPadStart);
        CHECK_FALSE(input.TakePadPresses(1).has_value());
      },
      true);
}

REX_TEST_CASE("a keyboard tap between two reads is a pad press", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(input.TakePadPresses(0).has_value());

  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kSpace);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kSpace);
  app.Pump();
  CHECK(*input.TakePadPresses(0) == rex::hid::kPadA);
  CHECK(*input.TakePadPresses(0) == 0);
  app.Shutdown();
}

REX_TEST_CASE("a keyboard tap source presses the tap target once its window ends", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  rex::hid::InputSettings& settings = input.GetSettings();
  REQUIRE(settings.mnk_mode.Set(true));
  REQUIRE(settings.mnk_tap_target.Set("dpad_down"));
  REQUIRE(settings.mnk_tap_sources.Set("a,b"));
  REQUIRE(settings.mnk_tap_window_ms.Set(20));
  REQUIRE(settings.mnk_tap_hold_ms.Set(30));
  REQUIRE(input.GetState(0).has_value());

  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kSpace);
  app.Pump();
  // Within the window: A alone, the strum to come.
  auto first = input.GetState(0);
  REQUIRE(first.has_value());
  CHECK((first->state.buttons & rex::hid::kPadA) != 0);
  CHECK((first->state.buttons & rex::hid::kPadDPadDown) == 0);

  std::this_thread::sleep_for(std::chrono::milliseconds(25));
  auto strum = input.GetState(0);
  REQUIRE(strum.has_value());
  CHECK((strum->state.buttons & (rex::hid::kPadA | rex::hid::kPadDPadDown)) ==
        (rex::hid::kPadA | rex::hid::kPadDPadDown));

  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  auto held = input.GetState(0);
  REQUIRE(held.has_value());
  CHECK((held->state.buttons & rex::hid::kPadDPadDown) == 0);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kSpace);
  app.Pump();
  app.Shutdown();
}

namespace {
bool g_tap_gate_open = false;
bool TapGate() {
  return g_tap_gate_open;
}
}  // namespace

REX_TEST_CASE("a closed tap gate leaves the keyboard's pad as it is", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  rex::hid::InputSettings& settings = input.GetSettings();
  REQUIRE(settings.mnk_mode.Set(true));
  REQUIRE(settings.mnk_tap_target.Set("dpad_down"));
  REQUIRE(settings.mnk_tap_sources.Set("a"));
  REQUIRE(settings.mnk_tap_window_ms.Set(0));
  g_tap_gate_open = false;
  input.SetTapGate(&TapGate);

  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kSpace);
  app.Pump();
  auto closed = input.GetState(0);
  REQUIRE(closed.has_value());
  CHECK((closed->state.buttons & rex::hid::kPadDPadDown) == 0);
  // Opened with A held: not a new press, no strum.
  g_tap_gate_open = true;
  auto opened = input.GetState(0);
  REQUIRE(opened.has_value());
  CHECK((opened->state.buttons & rex::hid::kPadDPadDown) == 0);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kSpace);
  app.Pump();
  REQUIRE(input.GetState(0).has_value());
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kSpace);
  app.Pump();
  auto pressed = input.GetState(0);
  REQUIRE(pressed.has_value());
  CHECK((pressed->state.buttons & rex::hid::kPadDPadDown) != 0);
  input.SetTapGate(nullptr);
  app.Shutdown();
}

REX_TEST_CASE("a press on another user's pad in the primary press window makes it user 0's",
              "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].states[2] = Buttons(0);
    REQUIRE(input.GetState(0).has_value());
    REQUIRE(input.GetState(1).has_value());
    CHECK(input.UserHasDevice(1));
    CHECK_FALSE(input.UserHasDevice(2));

    // Closed: a press stays with its user.
    g_fake[0].states[2] = Buttons(rex::hid::kPadStart);
    CHECK(input.GetState(1)->state.buttons == rex::hid::kPadStart);
    g_fake[0].states[2] = Buttons(0);
    REQUIRE(input.GetState(1).has_value());

    bool changed = false;
    rex::ScopeGuard watch = input.OnConnectionChange([&](u32, bool) { changed = true; });
    input.SetPrimaryPressWindow(true);
    REQUIRE(input.GetState(0).has_value());
    REQUIRE(input.GetState(1).has_value());
    g_fake[0].states[2] = Buttons(rex::hid::kPadStart);
    // The read that saw the press sees the pad at rest; user 0 now reads that pad.
    CHECK(input.GetState(1)->state.buttons == 0);
    CHECK(changed);
    CHECK(input.GetState(0)->state.buttons == rex::hid::kPadStart);
    g_fake[0].states[1] = Buttons(rex::hid::kPadA);
    CHECK(input.GetState(1)->state.buttons == rex::hid::kPadA);
    input.SetPrimaryPressWindow(false);
  });
}

REX_TEST_CASE("a button held when the primary press window opens is not a press", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].states[2] = Buttons(rex::hid::kPadA);
    REQUIRE(input.GetState(1).has_value());
    input.SetPrimaryPressWindow(true);
    CHECK(input.GetState(1)->state.buttons == rex::hid::kPadA);
    CHECK(input.GetState(0)->state.buttons == 0);
    input.SetPrimaryPressWindow(false);
  });
}

REX_TEST_CASE("hid.guitar_subtype changes a guitar's subtype and leaves a gamepad's", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1)};
    g_fake[0].states[1] = Buttons(0);
    g_fake[0].states[2] = Buttons(0);
    g_fake[0].subtypes[2] = 0x06;
    rex::hid::InputSettings& settings = input.GetSettings();
    CHECK(input.GetCapabilities(1)->subtype == 0x06);
    REQUIRE(settings.guitar_subtype.Set(7));
    CHECK(input.GetCapabilities(1)->subtype == 0x07);
    CHECK(input.GetCapabilities(0)->subtype == 0x01);
    // A gamepad made a guitar by gamepad_subtype is not changed again.
    REQUIRE(settings.gamepad_subtype.Set(6));
    CHECK(input.GetCapabilities(0)->subtype == 0x06);
    REQUIRE(settings.gamepad_subtype.Set(0));
    REQUIRE(settings.guitar_subtype.Set(0));
    g_fake[0].subtypes.clear();
  });
}

REX_TEST_CASE("hid.gamepad_device_subtypes gives particular pads their own kind", "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1), MakePad(3, 2)};
    g_fake[0].devices[0].identity.guid = "030000005e0400008e02000000007200";
    g_fake[0].devices[1].identity.guid = "030000005e0400008e02000000007200";
    g_fake[0].devices[1].identity.serial = "AB:CD";
    g_fake[0].devices[2].identity.guid = "0300000000000000000000000000beef";
    for (u64 id = 1; id <= 3; ++id) {
      g_fake[0].states[id] = Buttons(0);
    }
    rex::hid::InputSettings& settings = input.GetSettings();
    REQUIRE(settings.gamepad_subtype.Set(6));
    // A serial number wins over the GUID two pads of one model share; 1 keeps a gamepad.
    REQUIRE(settings.gamepad_device_subtypes.Set(
        "030000005e0400008e02000000007200=8:1, ab:cd=1, keyboard=8"));
    auto first = input.GetCapabilities(0);
    auto second = input.GetCapabilities(1);
    auto third = input.GetCapabilities(2);
    REQUIRE((first && second && third));
    CHECK(first->subtype == 8);
    CHECK(first->flags == 1);
    CHECK(second->subtype == 1);
    CHECK(third->subtype == 6);
    REQUIRE(settings.gamepad_device_subtypes.Set(""));
    REQUIRE(settings.gamepad_subtype.Set(0));
  });
}

REX_TEST_CASE("a gamepad played as a guitar rests its whammy bar and strums with its frets",
              "[hid]") {
  Run("fake_a", [](rex::hid::IInputSystem& input) {
    g_fake[0].devices = {MakePad(1, 0)};
    g_fake[0].states[1] = Buttons(0);
    rex::hid::InputSettings& settings = input.GetSettings();
    REQUIRE(settings.gamepad_whammy_rest.Set(true));
    // A plain gamepad keeps its stick.
    CHECK(input.GetState(0)->state.thumb_rx == 0);
    REQUIRE(settings.gamepad_subtype.Set(6));
    // Reported as a guitar: centred is the bar at rest, either side all the way is pressed.
    CHECK(input.GetState(0)->state.thumb_rx == INT16_MIN);
    g_fake[0].states[1].thumb_rx = -32768;
    CHECK(input.GetState(0)->state.thumb_rx == INT16_MAX);
    g_fake[0].states[1].thumb_rx = 1000;
    CHECK(input.GetState(0)->state.thumb_rx == INT16_MIN);
    g_fake[0].states[1].thumb_rx = 0;

    REQUIRE(settings.gamepad_tap_target.Set("dpad_down"));
    REQUIRE(settings.gamepad_tap_sources.Set("a,b"));
    REQUIRE(settings.mnk_tap_window_ms.Set(0));
    g_fake[0].states[1].buttons = rex::hid::kPadA;
    CHECK(input.GetState(0)->state.buttons == (rex::hid::kPadA | rex::hid::kPadDPadDown));
    REQUIRE(settings.gamepad_tap_target.Set(""));
    REQUIRE(settings.mnk_tap_window_ms.Set(20));
    REQUIRE(settings.gamepad_subtype.Set(0));
    REQUIRE(settings.gamepad_whammy_rest.Set(false));
  });
}

REX_TEST_CASE("a pad resting off centre does not take a shared user from the one in play",
              "[hid]") {
  Run(
      "fake_a",
      [](rex::hid::IInputSystem& input) {
        g_fake[0].devices = {MakePad(1, 0), MakePad(2, 1)};
        g_fake[0].states[1] = Buttons(0);
        // A whammy bar at rest: past the dead zone at every read.
        g_fake[0].states[2] = Buttons(0);
        g_fake[0].states[2].thumb_rx = INT16_MIN;
        g_fake[0].subtypes[2] = 0x06;
        REQUIRE(input.GetState(0).has_value());
        g_fake[0].states[1] = Buttons(rex::hid::kPadA);
        REQUIRE(input.GetState(0).has_value());
        // The pad pressed answers (its kind, a gamepad), not the guitar at rest.
        CHECK(input.GetCapabilities(0)->subtype == 0x01);
        REQUIRE(input.GetState(0).has_value());
        CHECK(input.GetCapabilities(0)->subtype == 0x01);
        CHECK_FALSE(input.TakeDeviceKindChange(0));
        // The guitar played: it answers, and the title is told its kind changed, once.
        g_fake[0].states[2].buttons = rex::hid::kPadA;
        REQUIRE(input.GetState(0).has_value());
        CHECK(input.TakeDeviceKindChange(0));
        CHECK_FALSE(input.TakeDeviceKindChange(0));
        CHECK(input.GetCapabilities(0)->subtype == 0x06);
        g_fake[0].subtypes.clear();
      },
      true);
}

REX_TEST_CASE("a modifier key bound alone plays its control and leaves the others", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_back", "LAlt"));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_dpad_down", "Down"));
  REQUIRE(input.GetState(0).has_value());
  using rex::InputEvent;
  using rex::VirtualKey;
  // Left Alt held: Back, and Down still the D-pad (the left Alt is no modifier now).
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyDown, VirtualKey::kMenu, false,
                           VirtualKey::kLMenu);
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyDown, VirtualKey::kDown);
  app.Pump();
  auto held = input.GetState(0);
  REQUIRE(held.has_value());
  CHECK((held->state.buttons & rex::hid::kPadBack) != 0);
  CHECK((held->state.buttons & rex::hid::kPadDPadDown) != 0);
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyUp, VirtualKey::kMenu, false, VirtualKey::kLMenu);
  app.Pump();
  // The right Alt is still a modifier: Alt+Down is no bind.
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyDown, VirtualKey::kMenu, false,
                           VirtualKey::kRMenu);
  app.Pump();
  auto right = input.GetState(0);
  REQUIRE(right.has_value());
  CHECK((right->state.buttons & rex::hid::kPadBack) == 0);
  CHECK((right->state.buttons & rex::hid::kPadDPadDown) == 0);
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyUp, VirtualKey::kMenu, false, VirtualKey::kRMenu);
  rex::test_ui::DeliverKey(InputEvent::Type::kKeyUp, VirtualKey::kDown);
  app.Pump();
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_back", "Backspace"));
  app.Shutdown();
}

REX_TEST_CASE("a key the keyboard's pad plays is reported to the host's binds", "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_a", "F7"));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_back", "LAlt"));
  REQUIRE(input.GetState(0).has_value());
  CHECK_FALSE(input.PlaysKey(rex::VirtualKey::kF7));
  REQUIRE(input.GetSettings().mnk_mode.Set(true));
  REQUIRE(input.GetState(0).has_value());
  CHECK(input.PlaysKey(rex::VirtualKey::kF7));
  CHECK(input.PlaysKey(rex::VirtualKey::kMenu));
  CHECK_FALSE(input.PlaysKey(rex::VirtualKey::kF3));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_a", "Semicolon,Space"));
  REQUIRE(REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "hid.keybind_back", "Backspace"));
  app.Shutdown();
}

namespace {
bool g_song_gate_open = false;
bool SongGate() {
  return g_song_gate_open;
}
}  // namespace

REX_TEST_CASE(
    "the keyboard on Guitar Hero III's layout plays its frets where that layout reads them",
    "[hid]") {
  rex::test_ui::UIApp app;
  app.input_drivers = "none";
  REQUIRE(app.Start());
  rex::hid::IInputSystem& input = app.GetInput();
  rex::hid::InputSettings& settings = input.GetSettings();
  REQUIRE(settings.mnk_mode.Set(true));
  REQUIRE(settings.gamepad_subtype.Set(6));
  REQUIRE(input.GetState(0).has_value());
  CHECK_FALSE(input.PlaysGh3Layout(0));
  REQUIRE(settings.keyboard_guitar_layout.Set("gh3"));
  // The keyboard pressed: it is the device in the player's hands.
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyDown, rex::VirtualKey::kSpace);
  app.Pump();
  REQUIRE(input.GetState(0).has_value());
  CHECK(input.PlaysGh3Layout(0));
  // The menus: the pad's controls.
  g_song_gate_open = false;
  input.SetTapGate(&SongGate);
  auto menu = input.GetState(0);
  REQUIRE(menu.has_value());
  CHECK(menu->state.buttons == rex::hid::kPadA);
  CHECK(menu->state.left_trigger == 0);
  // A song: A's key is the green fret, on LT.
  g_song_gate_open = true;
  auto song = input.GetState(0);
  REQUIRE(song.has_value());
  CHECK(song->state.buttons == 0);
  CHECK(song->state.left_trigger == 0xFF);
  rex::test_ui::DeliverKey(rex::InputEvent::Type::kKeyUp, rex::VirtualKey::kSpace);
  app.Pump();
  input.SetTapGate(nullptr);
  REQUIRE(settings.keyboard_guitar_layout.Set(""));
  REQUIRE(settings.gamepad_subtype.Set(0));
  app.Shutdown();
}
