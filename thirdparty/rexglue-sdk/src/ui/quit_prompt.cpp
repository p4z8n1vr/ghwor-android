/**
 * @file        ui/quit_prompt.cpp
 * @brief       A confirmation before quitting (see ui/quit_prompt.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "ui/quit_prompt.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

#include <imgui.h>

#include <rex/logging/log_category.h>
#include <rex/setting.h>
#include <rex/ui/style.h>
#include <rex/ui/ui_system.h>

#include "ui/overlay/dialog_draw.h"

namespace rex::ui {
namespace {

using Clock = std::chrono::steady_clock;

/**
 * The prompt counts as offered for this long after the title's last Offer: a few frames at 30 FPS,
 * so that a read of the pads between two offers still sees it.
 */
constexpr auto kOfferWindow = std::chrono::milliseconds(150);

struct Texts {
  const char* question;
  const char* quit;
  const char* cancel;
};

/**
 * The texts for an XLanguage. The dialog fonts have Latin and, on Windows, Japanese: the languages
 * they cannot draw (Korean, Chinese, Polish, Russian) get English.
 */
const Texts& TextsFor(u32 language) {
  static const Texts kEnglish = {"Are you sure you want to quit the game?", "Quit", "Cancel"};
  static const Texts kJapanese = {"ゲームを終了しますか？", "終了", "キャンセル"};
  static const Texts kGerman = {"Möchtest du das Spiel wirklich beenden?", "Beenden", "Abbrechen"};
  static const Texts kFrench = {"Voulez-vous vraiment quitter le jeu ?", "Quitter", "Annuler"};
  static const Texts kSpanish = {"¿Estás seguro de que quieres salir del juego?", "Salir",
                                 "Cancelar"};
  static const Texts kItalian = {"Vuoi davvero uscire dal gioco?", "Esci", "Annulla"};
  static const Texts kPortuguese = {"Tem certeza de que deseja sair do jogo?", "Sair", "Cancelar"};
  switch (language) {
    case 2:
      return kJapanese;
    case 3:
      return kGerman;
    case 4:
      return kFrench;
    case 5:
      return kSpanish;
    case 6:
      return kItalian;
    case 9:
      return kPortuguese;
    default:
      return kEnglish;
  }
}

}  // namespace

/** The dialog, drawn with the overlays. Every hook runs on the UI thread. */
class QuitPrompt::Dialog final : public DialogBase {
 public:
  Dialog(QuitPrompt& owner, u32 language) : owner_(owner), texts_(TextsFor(language)) {}

  /**
   * Drawn with the title's frames, not at the host's refresh rate: the title keeps running behind
   * the dialog.
   */
  bool NeedsContinuousPaint() const override { return false; }

  /** The title reads the pads at rest while the dialog shows. */
  bool WantsExclusiveInput() const override { return true; }

  void OnClose() override {
    {
      std::lock_guard lock(owner_.mutex_);
      owner_.open_ = false;
    }
    if (!accepted_) {
      REXUI_INFO("[quit_prompt] Cancelled");
    }
  }

  bool Draw(ImGuiIO& io) override {
    // The controller: a new press of A accepts, of B cancels (QuitPrompt::Filter).
    if (owner_.accept_.exchange(false)) {
      Accept();
    } else if (owner_.cancel_.exchange(false)) {
      cancelled_ = true;
    }
    // The keyboard: Enter accepts, Escape cancels.
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
      Accept();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      cancelled_ = true;
    }
    if (cancelled_ && !accepted_) {
      return false;
    }

    // DialogStyle, in Barlow, scaled with the screen's height. The layout in pixels of a 720-line
    // screen.
    constexpr f32 kPad = 28.0f;
    constexpr f32 kQuestionEm = 18.0f;
    constexpr f32 kChoiceHeight = 40.0f;
    constexpr f32 kGap = 12.0f;
    const f32 scale = dialog::Painter::ScaleFor(io);
    const dialog::Painter back(owner_.ui_, ImGui::GetBackgroundDrawList(), scale);
    const DialogStyle& style = back.style();
    const f32 max_text = std::min(back.Px(520.0f), io.DisplaySize.x - back.Px(96.0f));
    const f32 question_width =
        std::min(back.Measure(DialogFont::kSemiBold, kQuestionEm, texts_.question), max_text);
    const f32 question_height = back.Paragraph(DialogFont::kSemiBold, kQuestionEm, ImVec2(0, 0),
                                               max_text, style.text, texts_.question, 0, false);
    const f32 quit_width = ChoiceWidth(back, texts_.quit);
    const f32 cancel_width = ChoiceWidth(back, texts_.cancel);
    const f32 choices_width = quit_width + back.Px(kGap) + cancel_width;
    const f32 width =
        std::max({question_width, choices_width, back.Px(300.0f)}) + back.Px(kPad) * 2.0f;
    const f32 height =
        back.Px(kPad) * 2.0f + question_height + back.Px(22.0f) + back.Px(kChoiceHeight);
    const ImVec2 min(std::floor((io.DisplaySize.x - width) * 0.5f),
                     std::floor((io.DisplaySize.y - height) * 0.5f));
    const ImVec2 max(min.x + width, min.y + height);

    // The game dimmed behind the dialog, the card.
    back.list()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, back.Pack(style.dim_background));
    back.Shadow(min, max, style.rounding);
    back.Rect(min, max, style.background, style.rounding);
    back.Border(min, max, style.border, style.rounding);

    ImGui::SetNextWindowPos(min, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##quit_prompt", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoNav);
    const dialog::Painter p(owner_.ui_, ImGui::GetWindowDrawList(), scale);
    // The question, centered line by line.
    p.Paragraph(DialogFont::kSemiBold, kQuestionEm,
                ImVec2(min.x + (width - max_text) * 0.5f, min.y + p.Px(kPad)), max_text, style.text,
                texts_.question, 0, true, 0.5f);
    // The two choices, centered under the question.
    const f32 choice_y = max.y - p.Px(kPad) - p.Px(kChoiceHeight);
    const f32 choice_x = min.x + (width - choices_width) * 0.5f;
    ImGui::SetCursorScreenPos(ImVec2(choice_x, choice_y));
    if (Choice(p, "##quit", 'A', Color::FromRGBA(0.376f, 0.690f, 0.188f, 1.0f), texts_.quit,
               quit_width)) {
      Accept();
    }
    ImGui::SetCursorScreenPos(ImVec2(choice_x + quit_width + p.Px(kGap), choice_y));
    if (Choice(p, "##cancel", 'B', Color::FromRGBA(0.784f, 0.188f, 0.188f, 1.0f), texts_.cancel,
               cancel_width)) {
      cancelled_ = true;
    }
    ImGui::End();
    ImGui::PopStyleVar();
    // After an accept the dialog stays, and the title's input blocked, until the window closes.
    return accepted_ || !cancelled_;
  }

 private:
  void Accept() {
    if (accepted_ || cancelled_) {
      return;
    }
    accepted_ = true;
    REXUI_INFO("[quit_prompt] Quitting");
    if (owner_.close_) {
      owner_.close_();
    }
  }

  /**
   * A choice: a rounded button with the controller button as a colored disc with its letter, then
   * the label.
   */
  static f32 ChoiceWidth(const dialog::Painter& p, const char* label) {
    return p.Px(14.0f + 24.0f + 10.0f + 18.0f) + p.Measure(DialogFont::kSemiBold, 15.0f, label);
  }

  /** Draws a choice. Clickable. */
  static bool Choice(const dialog::Painter& p, const char* id, char letter, Color color,
                     const char* label, f32 width) {
    const DialogStyle& style = p.style();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(width, p.Px(40.0f));
    const bool clicked = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    p.Rect(origin, ImVec2(origin.x + size.x, origin.y + size.y),
           hovered ? style.hover : style.raised, 20.0f);
    const f32 disc = p.Px(24.0f);
    const ImVec2 center(origin.x + p.Px(14.0f) + disc * 0.5f, origin.y + size.y * 0.5f);
    p.list()->AddCircleFilled(center, disc * 0.5f, p.Pack(color));
    const char text[2] = {letter, 0};
    const f32 letter_width = p.Measure(DialogFont::kCondensedBold, 14.0f, text);
    p.Text(DialogFont::kCondensedBold, 14.0f,
           ImVec2(center.x - letter_width * 0.5f, center.y - p.LineHeight(14.0f) * 0.5f),
           colors::kWhite, text);
    p.Text(DialogFont::kSemiBold, 15.0f,
           ImVec2(origin.x + p.Px(14.0f) + disc + p.Px(10.0f),
                  origin.y + (size.y - p.LineHeight(15.0f)) * 0.5f),
           style.text, label);
    return clicked;
  }

  QuitPrompt& owner_;
  const Texts& texts_;
  bool accepted_ = false;
  bool cancelled_ = false;
};

QuitPrompt::QuitPrompt(IUISystem& ui, UISettings& settings) : ui_(ui), settings_(settings) {}

QuitPrompt::~QuitPrompt() = default;

void QuitPrompt::Attach(rex::hid::IInputSystem* input, MoveOnlyFunction<void()> close) {
  input_ = input;
  close_ = std::move(close);
}

void QuitPrompt::Detach() {
  input_ = nullptr;
  close_ = {};
  std::lock_guard lock(mutex_);
  open_ = false;
}

void QuitPrompt::Offer() {
  offered_at_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
}

void QuitPrompt::SetCondition(MoveOnlyFunction<bool()> condition) {
  std::lock_guard lock(mutex_);
  condition_ = std::move(condition);
}

bool QuitPrompt::IsOpen() const {
  std::lock_guard lock(mutex_);
  return open_;
}

bool QuitPrompt::Filter(u32 user, const rex::hid::PadState& state, bool blocked) {
  if (user >= buttons_.size()) {
    return false;
  }
  std::lock_guard lock(mutex_);
  const u16 pressed = static_cast<u16>(state.buttons & ~buttons_[user]);
  buttons_[user] = state.buttons;
  if (open_) {
    // The dialog's answer, taken by its next frame. The press of B that opened it is held already.
    if ((pressed & rex::hid::kPadA) != 0) {
      accept_.store(true);
    } else if ((pressed & rex::hid::kPadB) != 0) {
      cancel_.store(true);
    }
    // Until the dialog's block begins, the title must not see the pads either.
    return true;
  }
  // Another dialog or overlay has the pads: its B is not the title's.
  if (blocked || !(pressed & rex::hid::kPadB) || !settings_.quit_prompt.Get()) {
    return false;
  }
  const i64 offered_at = offered_at_.load(std::memory_order_relaxed);
  const bool offered =
      (offered_at != 0 &&
       Clock::now().time_since_epoch() - Clock::duration(offered_at) < kOfferWindow) ||
      (condition_ && condition_());
  if (!offered) {
    return false;
  }
  accept_.store(false);
  cancel_.store(false);
  open_ = true;
  ui_.PostTask([this] { OpenDialog(); });
  return true;
}

void QuitPrompt::OpenDialog() {
  if (!input_) {
    std::lock_guard lock(mutex_);
    open_ = false;
    return;
  }
  ui_.AddDialog(std::make_unique<Dialog>(*this, ui_.GetOverlayLanguage()));
  REXUI_INFO("[quit_prompt] Quit the game? (A: quit, B: cancel)");
}

}  // namespace rex::ui
