#include "ui/overlay/achievement_toast.h"
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

#include <rex/ui/style.h>

#include "ui/overlay/achievement_ui.h"
#include "ui/overlay/dialog_draw.h"
#include "ui/overlay/overlay_context.h"

namespace rex::ui {

AchievementToastDialog::AchievementToastDialog(const ModuleOverlayContext& context)
    : AchievementNotificationDialog(context),
      registry_(context.achievements),
      icon_cache_(context.achievements) {}

AchievementToastDialog::~AchievementToastDialog() {}

void AchievementToastDialog::Push(const Achievement& achievement) {
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.push_back({achievement, std::chrono::steady_clock::now()});
}

bool AchievementToastDialog::NeedsContinuousPaint() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !queue_.empty();
}

bool AchievementToastDialog::Draw(ImGuiIO& io) {
  const auto now = std::chrono::steady_clock::now();
  const u32 language = ui_.GetOverlayLanguage();

  PendingToast toast;
  f32 age = 0.0f;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    while (!queue_.empty()) {
      auto& visible_since = queue_.front().visible_since;
      if (!visible_since) {
        visible_since = now;
      }
      age = std::chrono::duration<f32>(now - *visible_since).count();
      if (age >= kDisplaySeconds) {
        queue_.pop_front();
      } else {
        break;
      }
    }
    if (queue_.empty()) {
      return true;
    }
    if (!queue_.front().localized) {
      if (registry_) {
        queue_.front().achievement =
            registry_->LocalizeAchievement(queue_.front().achievement, language);
      }
      queue_.front().localized = true;
    }
    toast = queue_.front();
  }
  const Achievement& info = toast.achievement;
  const AchievementTexts& texts = AchievementTextsFor(language);

  // In: slides down from above the screen and fades in. Out: fades while rising a little.
  f32 enter = std::min(1.0f, age / kEnterSeconds);
  enter = 1.0f - (1.0f - enter) * (1.0f - enter) * (1.0f - enter);  // ease out
  f32 alpha = std::min(1.0f, age / (kEnterSeconds * 0.6f));
  const f32 exit = std::clamp((age - (kDisplaySeconds - kExitSeconds)) / kExitSeconds, 0.0f, 1.0f);
  alpha *= 1.0f - exit;
  // The bar: the time left, from the end of the entry to the start of the exit.
  const f32 left =
      1.0f - std::clamp((age - kEnterSeconds) / (kDisplaySeconds - kEnterSeconds - kExitSeconds),
                        0.0f, 1.0f);

  const dialog::Painter p(ui_, ImGui::GetForegroundDrawList(), dialog::Painter::ScaleFor(io),
                          alpha);
  const DialogStyle& style = p.style();

  // The layout, in pixels of a 720-line screen.
  constexpr f32 kMargin = 20.0f;
  constexpr f32 kPad = 14.0f;
  constexpr f32 kIcon = 56.0f;
  constexpr f32 kGap = 14.0f;
  constexpr f32 kBar = 3.0f;
  constexpr f32 kHeaderEm = 11.0f;
  constexpr f32 kNameEm = 15.5f;
  constexpr f32 kTextEm = 12.5f;
  constexpr f32 kPillEm = 12.0f;
  const f32 width = std::min(p.Px(420.0f), io.DisplaySize.x - p.Px(32.0f));
  const f32 text_x = p.Px(kPad + kIcon + kGap);
  const f32 text_width = width - text_x - p.Px(kPad);

  // The gamerscore pill, on the header's line.
  const std::string score = std::to_string(info.gamerscore) + "G";
  const f32 pill_height = p.Px(18.0f);
  const f32 pill_width = p.Measure(DialogFont::kCondensedBold, kPillEm, score) + p.Px(16.0f);
  const f32 header_width = text_width - pill_width - p.Px(8.0f);

  const f32 header_height = std::max(p.LineHeight(kHeaderEm), pill_height);
  const f32 name_top = header_height + p.Px(3.0f);
  const f32 description_top = name_top + p.LineHeight(kNameEm) + p.Px(2.0f);
  const f32 description_height = p.Paragraph(DialogFont::kRegular, kTextEm, ImVec2(0, 0),
                                             text_width, style.muted, info.description, 2, false);
  const f32 content_height = std::max(p.Px(kIcon), description_top + description_height);
  const f32 height = p.Px(kPad) * 2.0f + content_height + p.Px(kBar + 6.0f);

  const f32 x0 = std::floor((io.DisplaySize.x - width) * 0.5f);
  const f32 y0 = std::floor(p.Px(kMargin) - (1.0f - enter) * (height + p.Px(kMargin + 12.0f)) -
                            exit * p.Px(10.0f));
  const ImVec2 min(x0, y0);
  const ImVec2 max(x0 + width, y0 + height);

  p.Shadow(min, max, style.rounding);
  p.Rect(min, max, style.background, style.rounding);
  p.Border(min, max, style.border, style.rounding);

  // The icon, or the gamerscore in its place.
  const ImVec2 icon_min(x0 + p.Px(kPad),
                        y0 + p.Px(kPad) + std::floor((content_height - p.Px(kIcon)) * 0.5f));
  const ImVec2 icon_max(icon_min.x + p.Px(kIcon), icon_min.y + p.Px(kIcon));
  if (ImTextureData* icon = icon_cache_.GetIcon(info)) {
    p.list()->AddImageRounded(icon->GetTexRef(), icon_min, icon_max, ImVec2(0, 0), ImVec2(1, 1),
                              p.Pack(colors::kWhite), p.Px(8.0f));
  } else {
    p.Rect(icon_min, icon_max, style.raised, 8.0f);
    const f32 score_width = p.Measure(DialogFont::kCondensedBold, 22.0f, score);
    p.Text(DialogFont::kCondensedBold, 22.0f,
           ImVec2(icon_min.x + (p.Px(kIcon) - score_width) * 0.5f,
                  icon_min.y + (p.Px(kIcon) - p.LineHeight(22.0f)) * 0.5f),
           style.accent, score);
  }
  p.Border(icon_min, icon_max, style.border, 8.0f);

  // The texts.
  const f32 tx = x0 + text_x;
  const f32 ty = y0 + p.Px(kPad);
  const std::string header =
      p.Ellipsize(DialogFont::kCondensedBold, kHeaderEm, texts.unlocked_header, header_width);
  p.Text(DialogFont::kCondensedBold, kHeaderEm,
         ImVec2(tx, ty + (header_height - p.LineHeight(kHeaderEm)) * 0.5f), style.accent, header,
         0.14f);
  const ImVec2 pill_min(x0 + width - p.Px(kPad) - pill_width,
                        ty + (header_height - pill_height) * 0.5f);
  const ImVec2 pill_max(pill_min.x + pill_width, pill_min.y + pill_height);
  p.Rect(pill_min, pill_max, style.accent, 9.0f);
  p.Text(DialogFont::kCondensedBold, kPillEm,
         ImVec2(pill_min.x + p.Px(8.0f), pill_min.y + (pill_height - p.LineHeight(kPillEm)) * 0.5f),
         style.on_accent, score);
  p.Text(DialogFont::kSemiBold, kNameEm, ImVec2(tx, ty + name_top), style.text,
         p.Ellipsize(DialogFont::kSemiBold, kNameEm, info.label, text_width));
  p.Paragraph(DialogFont::kRegular, kTextEm, ImVec2(tx, ty + description_top), text_width,
              style.muted, info.description, 2);

  // The time left.
  const ImVec2 bar_min(x0 + p.Px(kPad), y0 + height - p.Px(kPad * 0.5f + kBar));
  const ImVec2 bar_max(x0 + width - p.Px(kPad), bar_min.y + p.Px(kBar));
  p.Rect(bar_min, bar_max, style.raised, kBar * 0.5f);
  if (left > 0.0f) {
    p.Rect(bar_min, ImVec2(bar_min.x + (bar_max.x - bar_min.x) * left, bar_max.y), style.accent,
           kBar * 0.5f);
  }
  return true;
}

}  // namespace rex::ui
