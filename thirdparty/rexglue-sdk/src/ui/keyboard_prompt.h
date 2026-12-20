/**
 * @file        ui/keyboard_prompt.h
 * @brief       An on-screen keyboard for the text a title asks the console for (XamShowKeyboardUI)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#pragma once

#include <memory>
#include <string>

#include <rex/types.h>
#include <rex/ui/dialog.h>
#include <rex/ui/ui_system.h>

#include "ui/prompt.h"

namespace rex::hid {
class IInputSystem;
}  // namespace rex::hid

namespace rex::ui {

/** What the keyboard shows and starts with. */
struct KeyboardPromptParams {
  std::string title; /**< UTF-8, as the two below. */
  std::string description;
  std::string text; /**< The text it starts with. */
  /** The UTF-16 code units the title's buffer takes without its terminator; 0: no limit. */
  size_t max_units = 0;
};

/**
 * A title asks the console for a text (a character's or a band's name) with XamShowKeyboardUI,
 * and the console shows its keyboard, typed on with the controller. This is that keyboard: a card
 * in the dialogs' style (dialog::Painter, scaled with the screen's height) with the title and the
 * description, the text with its caret and how much of the title's buffer it fills, four rows of
 * ten keys in three sets (letters, capitals, symbols and accented letters) and a row of actions.
 * - The controller, every user's (IInputSystem::GetStateForUI, read while the UI block hides them
 *   from the title): the D-pad or the left stick moves over the keys (held, it repeats), A types
 * the one under the cursor, X erases, Y is a space, LB and RB move the caret, LT is shift, RT the
 *   symbols, Start accepts, B cancels. Every action is also a key of the last row, so a D-pad and
 *   one button (a guitar) are enough.
 * - The keyboard types: characters, Backspace, Delete, the arrows, Home, End, Enter, Escape.
 * - The mouse clicks the keys.
 * The UI system shows it in place of the text box prompt while ui.virtual_keyboard is on.
 */
class KeyboardPromptDialog final : public DialogBase {
 public:
  KeyboardPromptDialog(IUISystem& ui, rex::hid::IInputSystem* input, PromptConfig config,
                       PromptDone done);
  ~KeyboardPromptDialog() override;

  bool Draw(ImGuiIO& io) override;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
  PromptDone done_;
  bool closing_ = false;
};

}  // namespace rex::ui
