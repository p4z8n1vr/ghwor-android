/**
 * @file        ui/overlay/dialog_draw.h
 * @brief       Drawing for the SDK's own dialogs in DialogStyle: the quit prompt, the achievement
 *              toast and list (internal)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <string>
#include <string_view>

#include <imgui.h>

#include <rex/types.h>
#include <rex/ui/style.h>

namespace rex::ui {

class IUISystem;

namespace dialog {

/**
 * Draws on a draw list in DialogStyle, with a scale and a fade (alpha). The dialogs are laid out
 * in pixels of a 720-line screen (DialogStyle's sizes too) and scaled with the screen's height,
 * so that they cover the same part of it at any resolution. Text sizes are em sizes, as in CSS;
 * the fonts are rasterized at the screen's pixels (the content scale as their density). UI
 * thread, inside a dialog's Draw.
 */
class Painter {
 public:
  /**
   * @param ui The UI system, for the style, the fonts and the content scale.
   * @param list The draw list.
   * @param scale ImGui units per 720-line pixel (ScaleFor).
   * @param alpha The fade, multiplied into every color.
   */
  Painter(IUISystem& ui, ImDrawList* list, f32 scale, f32 alpha = 1.0f);

  /** The scale for a screen: its height over 720, at least 0.5. */
  static f32 ScaleFor(const ImGuiIO& io);

  f32 scale() const { return scale_; }
  f32 alpha() const { return alpha_; }
  void set_alpha(f32 alpha) { alpha_ = alpha; }
  const DialogStyle& style() const { return style_; }
  ImDrawList* list() const { return list_; }

  /** 720-line pixels to ImGui units. */
  f32 Px(f32 px) const { return px * scale_; }

  /** A color packed for ImGui, its alpha multiplied by alpha and the fade. */
  ImU32 Pack(Color color, f32 alpha = 1.0f) const;

  /** The height of one line of text (Barlow's line is 1.2 em). */
  f32 LineHeight(f32 em) const;

  /**
   * The width of one line.
   *
   * @param tracking The letter spacing in em, as CSS's letter-spacing.
   */
  f32 Measure(DialogFont font, f32 em, std::string_view text, f32 tracking = 0.0f) const;

  /** Draws one line with its top at pos. */
  void Text(DialogFont font, f32 em, ImVec2 pos, Color color, std::string_view text,
            f32 tracking = 0.0f) const;

  /**
   * Draws text wrapped at a width.
   *
   * @param max_lines The most lines, the last one ellipsized when cut; 0 for all.
   * @param draw False to measure only.
   * @param align Where each line sits in the room it leaves: 0 left, 0.5 centered.
   * @return The height.
   */
  f32 Paragraph(DialogFont font, f32 em, ImVec2 pos, f32 width, Color color, std::string_view text,
                i32 max_lines = 0, bool draw = true, f32 align = 0.0f) const;

  /** The first line of text cut to a width with an ellipsis. */
  std::string Ellipsize(DialogFont font, f32 em, std::string_view text, f32 width) const;

  void Rect(ImVec2 min, ImVec2 max, Color color, f32 rounding_px = 0.0f) const;
  void Border(ImVec2 min, ImVec2 max, Color color, f32 rounding_px = 0.0f) const;
  /** A soft shadow under a card. */
  void Shadow(ImVec2 min, ImVec2 max, f32 rounding_px) const;

 private:
  ImFont* FontOf(DialogFont font) const;
  f32 SizeOf(f32 em) const { return em * 1.2f * scale_; }

  ImDrawList* list_;
  f32 scale_;
  f32 alpha_;
  const DialogStyle& style_;
  std::array<ImFont*, static_cast<size_t>(DialogFont::kCount)> fonts_{};
};

/**
 * A date in a language's usual order, in the local time zone: 09/27/2026 in English, 27.09.2026 in
 * German, 2026/09/27 in Japanese.
 *
 * @param filetime The time in FILETIME units, as the unlocks keep it.
 * @param language The XLanguage.
 * @return The date, empty for a time before 1970.
 */
std::string FormatDate(u64 filetime, u32 language);

}  // namespace dialog

}  // namespace rex::ui
