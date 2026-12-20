#include "ui/overlay/achievement_overlay.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

#include <rex/settings_registry.h>
#include <rex/ui/style.h>

#include "ui/overlay/achievement_ui.h"
#include "ui/overlay/dialog_draw.h"
#include "ui/overlay/overlay_context.h"

namespace rex::ui {

namespace {

/** A check mark in a square of a size at min. */
void DrawCheck(const dialog::Painter& p, ImVec2 min, f32 size, Color color) {
  const ImVec2 points[3] = {ImVec2(min.x + size * 0.08f, min.y + size * 0.55f),
                            ImVec2(min.x + size * 0.38f, min.y + size * 0.84f),
                            ImVec2(min.x + size * 0.94f, min.y + size * 0.18f)};
  p.list()->AddPolyline(points, 3, p.Pack(color), ImDrawFlags_None, std::max(1.0f, size * 0.16f));
}

/** The text of the key that toggles the list, F7 unless the player bound another. */
std::string CloseKey(ISettingsRegistry& settings) {
  if (auto setting = settings.Find("ui.bind.achievements")) {
    if (std::string text = (*setting)->GetText(); !text.empty()) {
      return text;
    }
  }
  return "F7";
}

}  // namespace

AchievementsOverlayDialog::AchievementsOverlayDialog(const ModuleOverlayContext& context)
    : context_(context) {}

AchievementsOverlayDialog::~AchievementsOverlayDialog() {}

ImTextureData* AchievementsOverlayDialog::GetIcon(const Achievement& achievement) {
  return icon_cache_ ? icon_cache_->GetIcon(achievement) : nullptr;
}

bool AchievementsOverlayDialog::Draw(ImGuiIO& io) {
  IUISystem& ui = context_.base.ui;
  const u32 language = ui.GetOverlayLanguage();
  const AchievementTexts& texts = AchievementTextsFor(language);

  IAchievementRegistry* source = context_.achievements;
  std::vector<Achievement> achievements;
  if (source) {
    if (!icon_cache_) {
      icon_cache_.emplace(source);
    }
    achievements = source->GetAchievements();
    if (language != localized_language_ || localized_.size() != achievements.size()) {
      localized_.clear();
      for (const Achievement& achievement : achievements) {
        localized_.push_back(source->LocalizeAchievement(achievement, language));
      }
      localized_language_ = language;
    }
  } else {
    icon_cache_.reset();
    localized_.clear();
    localized_language_ = 0;
  }

  int unlocked_count = 0;
  int total_gs = 0;
  int earned_gs = 0;
  for (const Achievement& a : achievements) {
    total_gs += static_cast<int>(a.gamerscore);
    if (a.unlocked) {
      ++unlocked_count;
      earned_gs += static_cast<int>(a.gamerscore);
    }
  }
  const int total_count = static_cast<int>(achievements.size());

  const f32 scale = dialog::Painter::ScaleFor(io);
  const dialog::Painter back(ui, ImGui::GetBackgroundDrawList(), scale);
  const DialogStyle& style = back.style();

  // The panel, in pixels of a 720-line screen.
  constexpr f32 kPad = 24.0f;
  constexpr f32 kRow = 76.0f;
  constexpr f32 kIcon = 52.0f;
  constexpr f32 kRight = 130.0f;
  const f32 width = std::min(back.Px(760.0f), io.DisplaySize.x - back.Px(48.0f));
  const f32 height = std::min(back.Px(640.0f), io.DisplaySize.y - back.Px(64.0f));
  const ImVec2 min(std::floor((io.DisplaySize.x - width) * 0.5f),
                   std::floor((io.DisplaySize.y - height) * 0.5f));
  const ImVec2 max(min.x + width, min.y + height);

  // The game dimmed behind it, the card.
  back.list()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, back.Pack(style.dim_background, 0.75f));
  back.Shadow(min, max, style.rounding);
  back.Rect(min, max, style.background, style.rounding);
  back.Border(min, max, style.border, style.rounding);

  ImGui::SetNextWindowPos(min, ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, back.Px(6.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, back.Px(3.0f));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ToImVec4(colors::kTransparent));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ToImVec4(style.raised));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ToImVec4(style.dim));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ToImVec4(style.muted));
  if (ImGui::Begin("##achievements_overlay", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoNav)) {
    const dialog::Painter p(ui, ImGui::GetWindowDrawList(), scale);

    // The header: the title, the key that closes the list, the totals and the progress.
    const f32 x = min.x + p.Px(kPad);
    const f32 right = max.x - p.Px(kPad);
    f32 y = min.y + p.Px(kPad - 4.0f);
    constexpr f32 kTitleEm = 26.0f;
    p.Text(DialogFont::kCondensedBold, kTitleEm, ImVec2(x, y), style.text, texts.title);
    const std::string key = CloseKey(context_.base.settings);
    const std::string hint = std::vformat(texts.close_hint, std::make_format_args(key));
    const f32 hint_width = p.Measure(DialogFont::kRegular, 12.0f, hint);
    p.Text(DialogFont::kRegular, 12.0f,
           ImVec2(right - hint_width, y + (p.LineHeight(kTitleEm) - p.LineHeight(12.0f)) * 0.5f),
           style.dim, hint);
    y += p.LineHeight(kTitleEm) + p.Px(10.0f);

    if (!source) {
      p.Text(DialogFont::kSemiBold, 15.0f, ImVec2(x, y), style.muted, texts.no_title);
    } else {
      // "7 / 30", "175 / 1000 G", then the progress bar and its percentage.
      constexpr f32 kBigEm = 22.0f;
      constexpr f32 kSmallEm = 16.0f;
      const f32 baseline_offset = p.LineHeight(kBigEm) - p.LineHeight(kSmallEm) - p.Px(1.5f);
      const auto pair = [&](f32 at, const std::string& big, const std::string& rest, Color color) {
        p.Text(DialogFont::kCondensedBold, kBigEm, ImVec2(at, y), color, big);
        at += p.Measure(DialogFont::kCondensedBold, kBigEm, big) + p.Px(4.0f);
        p.Text(DialogFont::kCondensedBold, kSmallEm, ImVec2(at, y + baseline_offset), style.dim,
               rest);
        return at + p.Measure(DialogFont::kCondensedBold, kSmallEm, rest);
      };
      f32 at =
          pair(x, std::to_string(unlocked_count), "/ " + std::to_string(total_count), style.text);
      at = pair(at + p.Px(28.0f), std::to_string(earned_gs), "/ " + std::to_string(total_gs) + " G",
                style.accent);
      const int percent =
          total_count > 0 ? static_cast<int>(std::lround(100.0 * unlocked_count / total_count)) : 0;
      const std::string percent_text = std::to_string(percent) + " %";
      const f32 percent_width = p.Measure(DialogFont::kSemiBold, 13.0f, percent_text);
      p.Text(DialogFont::kSemiBold, 13.0f,
             ImVec2(right - percent_width, y + (p.LineHeight(kBigEm) - p.LineHeight(13.0f)) * 0.5f),
             style.muted, percent_text);
      const f32 bar_left = at + p.Px(28.0f);
      const f32 bar_right = right - percent_width - p.Px(12.0f);
      if (bar_right - bar_left > p.Px(40.0f)) {
        const f32 bar_y = y + (p.LineHeight(kBigEm) - p.Px(6.0f)) * 0.5f;
        p.Rect(ImVec2(bar_left, bar_y), ImVec2(bar_right, bar_y + p.Px(6.0f)), style.raised, 3.0f);
        if (unlocked_count > 0 && total_count > 0) {
          const f32 fill = (bar_right - bar_left) * static_cast<f32>(unlocked_count) /
                           static_cast<f32>(total_count);
          p.Rect(ImVec2(bar_left, bar_y),
                 ImVec2(bar_left + std::max(fill, p.Px(6.0f)), bar_y + p.Px(6.0f)), style.accent,
                 3.0f);
        }
      }
      y += p.LineHeight(kBigEm) + p.Px(16.0f);
      p.list()->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), p.Pack(style.border),
                        std::max(1.0f, p.Px(1.0f)));

      // The list.
      const ImVec2 list_min(min.x + p.Px(kPad * 0.5f), y + p.Px(1.0f));
      const ImVec2 list_size(width - p.Px(kPad * 0.5f) - p.Px(8.0f),
                             max.y - list_min.y - p.Px(8.0f));
      ImGui::SetCursorScreenPos(list_min);
      if (ImGui::BeginChild("##achievement_list", list_size, ImGuiChildFlags_None,
                            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav)) {
        const dialog::Painter l(ui, ImGui::GetWindowDrawList(), scale);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const f32 row_height = l.Px(kRow);
        const f32 row_width = list_size.x - l.Px(kPad * 0.5f + 6.0f);
        const f32 clip_top = list_min.y;
        const f32 clip_bottom = list_min.y + list_size.y;
        for (size_t i = 0; i < achievements.size(); ++i) {
          const Achievement& state = achievements[i];
          const Achievement& a = i < localized_.size() ? localized_[i] : state;
          const ImVec2 row(origin.x, origin.y + row_height * static_cast<f32>(i));
          if (row.y + row_height < clip_top || row.y > clip_bottom) {
            continue;
          }
          const bool unlocked = state.unlocked;
          const bool hidden = !unlocked && IsSecretAchievement(a);
          if (i > 0) {
            l.list()->AddLine(ImVec2(row.x + l.Px(kPad * 0.5f), row.y),
                              ImVec2(row.x + row_width, row.y), l.Pack(style.border),
                              std::max(1.0f, l.Px(1.0f)));
          }

          // The icon, dimmed while locked.
          const ImVec2 icon_min(row.x + l.Px(kPad * 0.5f),
                                row.y + (row_height - l.Px(kIcon)) * 0.5f);
          const ImVec2 icon_max(icon_min.x + l.Px(kIcon), icon_min.y + l.Px(kIcon));
          ImTextureData* icon = hidden ? nullptr : GetIcon(a);
          if (icon) {
            const Color tint = unlocked ? colors::kWhite : Color::FromRGBA(0.38f, 0.38f, 0.40f);
            l.list()->AddImageRounded(icon->GetTexRef(), icon_min, icon_max, ImVec2(0, 0),
                                      ImVec2(1, 1), l.Pack(tint), l.Px(8.0f));
          } else {
            l.Rect(icon_min, icon_max, style.raised, 8.0f);
            const f32 mark = l.Measure(DialogFont::kCondensedBold, 24.0f, "?");
            l.Text(DialogFont::kCondensedBold, 24.0f,
                   ImVec2(icon_min.x + (l.Px(kIcon) - mark) * 0.5f,
                          icon_min.y + (l.Px(kIcon) - l.LineHeight(24.0f)) * 0.5f),
                   style.dim, "?");
          }
          l.Border(icon_min, icon_max, style.border, 8.0f);

          // The name and description.
          const f32 text_x = icon_max.x + l.Px(16.0f);
          const f32 text_width = row.x + row_width - l.Px(kRight) - text_x;
          constexpr f32 kNameEm = 15.0f;
          constexpr f32 kTextEm = 12.5f;
          const std::string name = hidden ? std::string(texts.secret) : a.label;
          const std::string description =
              hidden ? std::string(texts.secret_hint)
                     : (unlocked ? a.description : a.unachieved_description);
          const f32 description_height =
              l.Paragraph(DialogFont::kRegular, kTextEm, ImVec2(0, 0), text_width, style.muted,
                          description, 2, false);
          const f32 block = l.LineHeight(kNameEm) + l.Px(2.0f) + description_height;
          const f32 text_y = row.y + std::floor((row_height - block) * 0.5f);
          l.Text(DialogFont::kSemiBold, kNameEm, ImVec2(text_x, text_y),
                 unlocked ? style.text : style.muted,
                 l.Ellipsize(DialogFont::kSemiBold, kNameEm, name, text_width));
          l.Paragraph(DialogFont::kRegular, kTextEm,
                      ImVec2(text_x, text_y + l.LineHeight(kNameEm) + l.Px(2.0f)), text_width,
                      unlocked ? style.muted : style.dim, description, 2);

          // The gamerscore and the state: the unlock date, or "Locked".
          constexpr f32 kScoreEm = 17.0f;
          constexpr f32 kStateEm = 12.0f;
          const f32 column_right = row.x + row_width;
          const std::string score = std::to_string(a.gamerscore) + " G";
          const f32 score_y =
              row.y +
              (row_height - l.LineHeight(kScoreEm) - l.Px(2.0f) - l.LineHeight(kStateEm)) * 0.5f;
          l.Text(DialogFont::kCondensedBold, kScoreEm,
                 ImVec2(column_right - l.Measure(DialogFont::kCondensedBold, kScoreEm, score),
                        score_y),
                 unlocked ? style.accent : style.dim, score);
          const f32 state_y = score_y + l.LineHeight(kScoreEm) + l.Px(2.0f);
          if (unlocked) {
            std::string date = dialog::FormatDate(state.unlock_time, language);
            if (date.empty()) {
              date = texts.unlocked;
            }
            const f32 date_width = l.Measure(DialogFont::kSemiBold, kStateEm, date);
            const f32 check = l.Px(10.0f);
            const f32 date_x = column_right - date_width;
            l.Text(DialogFont::kSemiBold, kStateEm, ImVec2(date_x, state_y), style.success, date);
            DrawCheck(l,
                      ImVec2(date_x - check - l.Px(5.0f),
                             state_y + (l.LineHeight(kStateEm) - check) * 0.5f),
                      check, style.success);
          } else {
            l.Text(DialogFont::kSemiBold, kStateEm,
                   ImVec2(column_right - l.Measure(DialogFont::kSemiBold, kStateEm, texts.locked),
                          state_y),
                   style.dim, texts.locked);
          }
        }
        ImGui::Dummy(
            ImVec2(row_width, row_height * static_cast<f32>(achievements.size()) + l.Px(8.0f)));
      }
      ImGui::EndChild();
    }
  }
  ImGui::End();
  ImGui::PopStyleColor(4);
  ImGui::PopStyleVar(3);
  return true;
}

}  // namespace rex::ui
