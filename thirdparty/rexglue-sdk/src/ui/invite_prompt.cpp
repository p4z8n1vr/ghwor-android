/**
 * @file        ui/invite_prompt.cpp
 * @brief       Online play: the card for an invite received from a friend's title (see
 *              ui/invite_prompt.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, changes 92 and 96).
 */

#include "ui/invite_prompt.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include <imgui.h>

#include <rex/logging/log_category.h>
#include <rex/ui/style.h>
#include <rex/ui/ui_system.h>

#include "ui/overlay/dialog_draw.h"

namespace rex::ui {
namespace {

using Clock = std::chrono::steady_clock;

constexpr f32 kEnterSeconds = 0.4f;
constexpr f32 kExitSeconds = 0.45f;
/** After the hold: "Joining..." this long before the card goes. */
constexpr f32 kJoinedSeconds = 1.5f;

struct Texts {
  const char* title;
  const char* invites; /**< "{} invites you to play", {} for the name. */
  const char* hold;    /**< Before the button: "Hold". */
  const char* to_join; /**< After it: "to join". */
  const char* joining;
};

/** The texts for an XLanguage; the languages without texts get English. */
const Texts& TextsFor(u32 language) {
  static const Texts kEnglish = {"INVITE", "{} invites you to play", "Hold", "to join",
                                 "Joining..."};
  static const Texts kGerman = {"EINLADUNG", "{} lädt dich zum Spielen ein", "Halte",
                                "zum Beitreten", "Beitreten..."};
  static const Texts kFrench = {"INVITATION", "{} vous invite à jouer", "Maintenez",
                                "pour rejoindre", "Connexion..."};
  static const Texts kSpanish = {"INVITACIÓN", "{} te invita a jugar", "Mantén", "para unirte",
                                 "Uniéndote..."};
  static const Texts kItalian = {"INVITO", "{} ti invita a giocare", "Tieni premuto", "per unirti",
                                 "Ti stai unendo..."};
  static const Texts kPortuguese = {"CONVITE", "{} convida você para jogar", "Segure",
                                    "para entrar", "Entrando..."};
  switch (language) {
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

f32 Seconds(Clock::duration duration) {
  return std::chrono::duration<f32>(duration).count();
}

}  // namespace

/** The card, drawn with the overlays. Every hook runs on the UI thread. */
class InvitePrompt::Card final : public DialogBase {
 public:
  Card(InvitePrompt& owner, u32 language) : owner_(owner), texts_(TextsFor(language)) {}

  /** It moves while it shows (the slide, the time left), also while the title draws nothing. */
  bool NeedsContinuousPaint() const override { return shown_ || joining_; }

  void OnClose() override {
    owner_.card_added_ = false;
    {
      std::lock_guard lock(owner_.mutex_);
      owner_.open_ = false;
      owner_.held_since_ = {};
    }
    // An invite that came as this one went gets a card of its own.
    InvitePrompt& owner = owner_;
    owner.ui_.PostTask([&owner] { owner.OpenCard(); });
  }

  bool Draw(ImGuiIO& io) override {
    const Clock::time_point now = Clock::now();
    if (joining_) {
      const f32 joined = Seconds(now - joined_at_);
      if (joined >= kJoinedSeconds) {
        return false;
      }
      Paint(io, inviter_, 0.0f, 1.0f, joined);
      return true;
    }

    std::shared_ptr<MoveOnlyFunction<bool()>> condition;
    {
      std::lock_guard lock(owner_.mutex_);
      if (!owner_.answer_) {
        return false;
      }
      if (owner_.generation_ != generation_) {
        // A newer invite: the card starts again for it.
        generation_ = owner_.generation_;
        inviter_ = owner_.inviter_;
        shown_ = false;
      }
      condition = owner_.condition_;
    }
    if (!shown_) {
      // Unseen until the title allows it.
      if (condition && *condition && !(*condition)()) {
        return true;
      }
      std::lock_guard lock(owner_.mutex_);
      if (owner_.generation_ != generation_) {
        return true;
      }
      shown_ = true;
      shown_at_ = now;
      enter_since_ = {};
      owner_.open_ = true;
      owner_.held_since_ = {};
      REXUI_INFO("[invite_prompt] {} invites you to play (hold START to join)", inviter_);
    }

    // START on any controller (the host filter), or Enter on the keyboard.
    const bool enter = ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter);
    if (!enter) {
      enter_since_ = {};
    } else if (enter_since_ == Clock::time_point{}) {
      enter_since_ = now;
    }
    f32 hold = enter ? Seconds(now - enter_since_) : 0.0f;
    {
      std::lock_guard lock(owner_.mutex_);
      for (const Clock::time_point since : owner_.held_since_) {
        if (since != Clock::time_point{}) {
          hold = std::max(hold, Seconds(now - since));
        }
      }
    }
    const f32 age = Seconds(now - shown_at_);
    if (hold >= kHoldSeconds) {
      if (owner_.AnswerIf(generation_, true)) {
        REXUI_INFO("[invite_prompt] Joining");
        shown_ = false;
        joining_ = true;
        joined_at_ = now;
        Paint(io, inviter_, 0.0f, 1.0f, 0.0f);
      }
      return true;
    }
    if (age >= kShowSeconds) {
      if (owner_.AnswerIf(generation_, false)) {
        REXUI_INFO("[invite_prompt] Ignored");
      }
      return false;
    }
    Paint(io, inviter_, age, hold / kHoldSeconds, -1.0f);
    return true;
  }

 private:
  /**
   * Draws the card.
   *
   * @param age Seconds since it came up.
   * @param hold START's hold, 0 to 1.
   * @param joined Seconds since the hold joined, negative before.
   */
  void Paint(ImGuiIO& io, const std::string& inviter, f32 age, f32 hold, f32 joined) const {
    std::string message = texts_.invites;
    if (const size_t at = message.find("{}"); at != std::string::npos) {
      message.replace(at, 2, inviter);
    }

    // In: it slides down from above and fades in. Out (the time up, or after "Joining..."): it
    // fades, rising a little.
    const bool is_joined = joined >= 0.0f;
    const f32 shown_for = is_joined ? kJoinedSeconds : kShowSeconds;
    const f32 time = is_joined ? joined : age;
    f32 enter = is_joined ? 1.0f : std::min(1.0f, age / kEnterSeconds);
    enter = 1.0f - (1.0f - enter) * (1.0f - enter) * (1.0f - enter);
    const f32 exit = std::clamp((time - (shown_for - kExitSeconds)) / kExitSeconds, 0.0f, 1.0f);
    const f32 alpha =
        (is_joined ? 1.0f : std::min(1.0f, age / (kEnterSeconds * 0.6f))) * (1.0f - exit);
    const f32 left = is_joined
                         ? 0.0f
                         : 1.0f - std::clamp((age - kEnterSeconds) /
                                                 (kShowSeconds - kEnterSeconds - kExitSeconds),
                                             0.0f, 1.0f);

    const dialog::Painter p(owner_.ui_, ImGui::GetForegroundDrawList(),
                            dialog::Painter::ScaleFor(io), alpha);
    const DialogStyle& style = p.style();

    // The layout, in pixels of a 720-line screen.
    constexpr f32 kMargin = 20.0f;
    constexpr f32 kPad = 14.0f;
    constexpr f32 kBar = 3.0f;
    constexpr f32 kKeyEm = 12.0f;
    constexpr f32 kHeaderEm = 11.0f;
    constexpr f32 kNameEm = 15.5f;
    constexpr f32 kHintEm = 12.5f;
    const f32 width = std::min(p.Px(420.0f), io.DisplaySize.x - p.Px(32.0f));
    const f32 text_width = width - p.Px(kPad) * 2.0f;
    const f32 key_height = p.Px(20.0f);
    const f32 hint_height = std::max(p.LineHeight(kHintEm), key_height);
    const f32 height = p.Px(kPad) * 2.0f + p.LineHeight(kHeaderEm) + p.Px(3.0f) +
                       p.LineHeight(kNameEm) + p.Px(8.0f) + hint_height + p.Px(kBar + 6.0f);
    const f32 x0 = std::floor((io.DisplaySize.x - width) * 0.5f);
    const f32 y0 = std::floor(p.Px(kMargin) - (1.0f - enter) * (height + p.Px(kMargin + 12.0f)) -
                              exit * p.Px(10.0f));
    const ImVec2 min(x0, y0);
    const ImVec2 max(x0 + width, y0 + height);

    p.Shadow(min, max, style.rounding);
    p.Rect(min, max, style.background, style.rounding);
    p.Border(min, max, style.border, style.rounding);

    const f32 tx = x0 + p.Px(kPad);
    f32 ty = y0 + p.Px(kPad);
    p.Text(DialogFont::kCondensedBold, kHeaderEm, ImVec2(tx, ty), style.accent,
           p.Ellipsize(DialogFont::kCondensedBold, kHeaderEm, texts_.title, text_width), 0.14f);
    ty += p.LineHeight(kHeaderEm) + p.Px(3.0f);
    p.Text(DialogFont::kSemiBold, kNameEm, ImVec2(tx, ty), style.text,
           p.Ellipsize(DialogFont::kSemiBold, kNameEm, message, text_width));
    ty += p.LineHeight(kNameEm) + p.Px(8.0f);

    const f32 text_y = ty + (hint_height - p.LineHeight(kHintEm)) * 0.5f;
    if (is_joined) {
      p.Text(DialogFont::kSemiBold, kHintEm, ImVec2(tx, text_y), style.accent, texts_.joining);
    } else {
      // "Hold [START] to join": the key's pill fills as it is held.
      p.Text(DialogFont::kRegular, kHintEm, ImVec2(tx, text_y), style.muted, texts_.hold);
      const f32 key_x = tx + p.Measure(DialogFont::kRegular, kHintEm, texts_.hold) + p.Px(6.0f);
      constexpr const char* kKey = "START";
      const f32 key_width =
          p.Measure(DialogFont::kCondensedBold, kKeyEm, kKey, 0.08f) + p.Px(18.0f);
      const ImVec2 key_min(key_x, ty + (hint_height - key_height) * 0.5f);
      const ImVec2 key_max(key_min.x + key_width, key_min.y + key_height);
      p.Rect(key_min, key_max, style.raised, 10.0f);
      if (hold > 0.0f) {
        p.Rect(key_min, ImVec2(key_min.x + key_width * std::min(hold, 1.0f), key_max.y),
               style.accent, 10.0f);
      }
      p.Border(key_min, key_max, style.border, 10.0f);
      p.Text(DialogFont::kCondensedBold, kKeyEm,
             ImVec2(key_min.x + p.Px(9.0f), key_min.y + (key_height - p.LineHeight(kKeyEm)) * 0.5f),
             hold > 0.5f ? style.on_accent : style.text, kKey, 0.08f);
      p.Text(DialogFont::kRegular, kHintEm, ImVec2(key_max.x + p.Px(6.0f), text_y), style.muted,
             texts_.to_join);
    }

    // The time left.
    const ImVec2 bar_min(x0 + p.Px(kPad), y0 + height - p.Px(kPad * 0.5f + kBar));
    const ImVec2 bar_max(x0 + width - p.Px(kPad), bar_min.y + p.Px(kBar));
    p.Rect(bar_min, bar_max, style.raised, kBar * 0.5f);
    if (left > 0.0f) {
      p.Rect(bar_min, ImVec2(bar_min.x + (bar_max.x - bar_min.x) * left, bar_max.y), style.accent,
             kBar * 0.5f);
    }
  }

  InvitePrompt& owner_;
  const Texts& texts_;
  /** The invite drawn (InvitePrompt::generation_ when it was taken), and its inviter. */
  u64 generation_ = 0;
  std::string inviter_;
  bool shown_ = false;
  Clock::time_point shown_at_{};
  Clock::time_point enter_since_{};
  bool joining_ = false;
  Clock::time_point joined_at_{};
};

InvitePrompt::InvitePrompt(IUISystem& ui) : ui_(ui) {}

InvitePrompt::~InvitePrompt() {
  Answer(false);
}

void InvitePrompt::Attach() {
  attached_ = true;
  OpenCard();
}

void InvitePrompt::Detach() {
  attached_ = false;
  // The window's dialogs go with it, without closing: a next window adds its own.
  card_added_ = false;
  Answer(false);
}

void InvitePrompt::Show(std::string inviter, MoveOnlyFunction<void(bool)> answer) {
  MoveOnlyFunction<void(bool)> replaced;
  {
    std::lock_guard lock(mutex_);
    // A newer invite replaces the one not answered yet.
    replaced = std::move(answer_);
    inviter_ = std::move(inviter);
    answer_ = std::move(answer);
    ++generation_;
    open_ = false;
    held_since_ = {};
  }
  if (replaced) {
    replaced(false);
  }
  if (ui_.IsHeadless() || !ui_.HasWindow()) {
    REXUI_INFO("[invite_prompt] No window: the invite is ignored");
    Answer(false);
    return;
  }
  ui_.PostTask([this] { OpenCard(); });
}

void InvitePrompt::SetCondition(MoveOnlyFunction<bool()> condition) {
  std::lock_guard lock(mutex_);
  condition_ =
      condition ? std::make_shared<MoveOnlyFunction<bool()>>(std::move(condition)) : nullptr;
}

bool InvitePrompt::IsOpen() const {
  std::lock_guard lock(mutex_);
  return open_;
}

bool InvitePrompt::Filter(u32 user, const rex::hid::PadState& state, bool blocked) {
  if (user >= held_since_.size()) {
    return false;
  }
  std::lock_guard lock(mutex_);
  // Another dialog has the pads: its START is not the card's.
  if (!open_ || blocked || (state.buttons & rex::hid::kPadStart) == 0) {
    held_since_[user] = {};
    return false;
  }
  if (held_since_[user] == Clock::time_point{}) {
    held_since_[user] = Clock::now();
  }
  // The title reads the pad at rest while START is held, so it does not pause; the hold is judged
  // when the card is drawn.
  return true;
}

void InvitePrompt::OpenCard() {
  if (!attached_ || card_added_) {
    return;
  }
  {
    std::lock_guard lock(mutex_);
    if (!answer_) {
      return;
    }
  }
  card_added_ = true;
  ui_.AddDialog(std::make_unique<Card>(*this, ui_.GetOverlayLanguage()));
}

MoveOnlyFunction<void(bool)> InvitePrompt::TakeAnswerLocked() {
  MoveOnlyFunction<void(bool)> answer = std::move(answer_);
  answer_ = nullptr;
  open_ = false;
  held_since_ = {};
  return answer;
}

bool InvitePrompt::Answer(bool accept) {
  MoveOnlyFunction<void(bool)> answer;
  {
    std::lock_guard lock(mutex_);
    answer = TakeAnswerLocked();
  }
  if (!answer) {
    return false;
  }
  answer(accept);
  return true;
}

bool InvitePrompt::AnswerIf(u64 generation, bool accept) {
  MoveOnlyFunction<void(bool)> answer;
  {
    std::lock_guard lock(mutex_);
    if (generation_ != generation) {
      return false;
    }
    answer = TakeAnswerLocked();
  }
  if (!answer) {
    return false;
  }
  answer(accept);
  return true;
}

}  // namespace rex::ui
