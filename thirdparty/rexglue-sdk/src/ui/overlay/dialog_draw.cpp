/**
 * @file        ui/overlay/dialog_draw.cpp
 * @brief       Drawing for the SDK's own dialogs in DialogStyle (see dialog_draw.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "ui/overlay/dialog_draw.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <rex/platform.h>

#include <imgui_internal.h>

#include <rex/ui/ui_system.h>

namespace rex::ui::dialog {

Painter::Painter(IUISystem& ui, ImDrawList* list, f32 scale, f32 alpha)
    : list_(list), scale_(scale), alpha_(alpha), style_(ui.GetStyle().dialog) {
  // Rasterized at the screen's pixels: ImGui's units are the window's logical pixels.
  const f32 density = ui.GetContentScale();
  for (size_t i = 0; i < fonts_.size(); ++i) {
    fonts_[i] = ui.GetDialogFont(static_cast<DialogFont>(i));
    if (fonts_[i]) {
      fonts_[i]->CurrentRasterizerDensity = density;
    }
  }
}

f32 Painter::ScaleFor(const ImGuiIO& io) {
  return std::max(0.5f, io.DisplaySize.y / 720.0f);
}

ImU32 Painter::Pack(Color color, f32 alpha) const {
  return ToImU32(color.WithAlpha(color.a * alpha * alpha_));
}

ImFont* Painter::FontOf(DialogFont font) const {
  ImFont* result = fonts_[static_cast<size_t>(font)];
  return result ? result : ImGui::GetFont();
}

f32 Painter::LineHeight(f32 em) const {
  return SizeOf(em);
}

f32 Painter::Measure(DialogFont font, f32 em, std::string_view text, f32 tracking) const {
  if (text.empty()) {
    return 0.0f;
  }
  const char* end = text.data() + text.size();
  f32 width = FontOf(font)->CalcTextSizeA(SizeOf(em), FLT_MAX, 0.0f, text.data(), end).x;
  if (tracking != 0.0f) {
    i32 count = 0;
    for (const char* p = text.data(); p < end;) {
      unsigned int c = 0;
      p += ImTextCharFromUtf8(&c, p, end);
      ++count;
    }
    width += tracking * em * scale_ * static_cast<f32>(std::max(0, count - 1));
  }
  return width;
}

void Painter::Text(DialogFont font, f32 em, ImVec2 pos, Color color, std::string_view text,
                   f32 tracking) const {
  if (text.empty()) {
    return;
  }
  ImFont* face = FontOf(font);
  const f32 size = SizeOf(em);
  const ImU32 packed = Pack(color);
  const char* end = text.data() + text.size();
  if (tracking == 0.0f) {
    list_->AddText(face, size, pos, packed, text.data(), end);
    return;
  }
  // Letter spacing: one character at a time.
  const f32 spacing = tracking * em * scale_;
  for (const char* p = text.data(); p < end;) {
    unsigned int c = 0;
    const char* next = p + ImTextCharFromUtf8(&c, p, end);
    list_->AddText(face, size, pos, packed, p, next);
    pos.x += face->CalcTextSizeA(size, FLT_MAX, 0.0f, p, next).x + spacing;
    p = next;
  }
}

f32 Painter::Paragraph(DialogFont font, f32 em, ImVec2 pos, f32 width, Color color,
                       std::string_view text, i32 max_lines, bool draw, f32 align) const {
  ImFont* face = FontOf(font);
  const f32 size = SizeOf(em);
  const f32 line_height = LineHeight(em);
  const char* p = text.data();
  const char* end = text.data() + text.size();
  i32 lines = 0;
  while (p < end) {
    const char* line_end = face->CalcWordWrapPosition(size, p, end, width);
    if (line_end <= p) {
      line_end = p + 1;
    }
    // A newline ends the line where it is.
    const auto* newline =
        static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(line_end - p)));
    if (newline) {
      line_end = newline;
    }
    const char* next = newline ? newline + 1 : line_end;
    while (next < end && *next == ' ') {
      ++next;
    }
    ++lines;
    const bool last = max_lines > 0 && lines == max_lines && next < end;
    if (draw) {
      std::string line =
          last ? Ellipsize(font, em, std::string_view(p, static_cast<size_t>(end - p)), width)
               : std::string(p, static_cast<size_t>(line_end - p));
      while (!line.empty() && line.back() == ' ') {
        line.pop_back();
      }
      const f32 room = width - Measure(font, em, line);
      Text(font, em,
           ImVec2(pos.x + std::max(0.0f, room) * align,
                  pos.y + line_height * static_cast<f32>(lines - 1)),
           color, line);
    }
    if (last) {
      break;
    }
    p = next;
  }
  return line_height * static_cast<f32>(lines);
}

std::string Painter::Ellipsize(DialogFont font, f32 em, std::string_view text, f32 width) const {
  // Only the first line counts.
  if (const size_t newline = text.find('\n'); newline != std::string_view::npos) {
    text = text.substr(0, newline);
  }
  if (Measure(font, em, text) <= width) {
    return std::string(text);
  }
  static constexpr std::string_view kEllipsis = "\xE2\x80\xA6";  // U+2026
  // The longest prefix, by whole characters, that fits with the ellipsis.
  std::string best;
  const char* end = text.data() + text.size();
  for (const char* p = text.data(); p < end;) {
    unsigned int c = 0;
    p += ImTextCharFromUtf8(&c, p, end);
    std::string candidate(text.data(), static_cast<size_t>(p - text.data()));
    while (!candidate.empty() && candidate.back() == ' ') {
      candidate.pop_back();
    }
    candidate += kEllipsis;
    if (Measure(font, em, candidate) > width) {
      break;
    }
    best = std::move(candidate);
  }
  return best.empty() ? std::string(kEllipsis) : best;
}

void Painter::Rect(ImVec2 min, ImVec2 max, Color color, f32 rounding_px) const {
  list_->AddRectFilled(min, max, Pack(color), Px(rounding_px));
}

void Painter::Border(ImVec2 min, ImVec2 max, Color color, f32 rounding_px) const {
  list_->AddRect(min, max, Pack(color), Px(rounding_px), 0, std::max(1.0f, Px(1.0f)));
}

void Painter::Shadow(ImVec2 min, ImVec2 max, f32 rounding_px) const {
  // Layers spreading out and down, fainter each time.
  constexpr i32 kLayers = 6;
  for (i32 i = kLayers; i >= 1; --i) {
    const f32 spread = Px(2.5f * static_cast<f32>(i));
    const f32 drop = Px(1.5f * static_cast<f32>(i));
    const f32 layer_alpha = 0.22f * (1.0f - static_cast<f32>(i - 1) / static_cast<f32>(kLayers));
    list_->AddRectFilled(ImVec2(min.x - spread, min.y - spread + drop),
                         ImVec2(max.x + spread, max.y + spread + drop),
                         Pack(style_.shadow, layer_alpha), Px(rounding_px) + spread);
  }
}

std::string FormatDate(u64 filetime, u32 language) {
  constexpr u64 kUnixEpoch = 116'444'736'000'000'000ULL;  // 1970-01-01 in FILETIME units (100 ns)
  if (filetime < kUnixEpoch) {
    return {};
  }
  const auto seconds = static_cast<std::time_t>((filetime - kUnixEpoch) / 10'000'000ULL);
  std::tm local = {};
#if REX_PLATFORM_WIN32
  if (localtime_s(&local, &seconds) != 0) {
    return {};
  }
#else
  if (!localtime_r(&seconds, &local)) {
    return {};
  }
#endif
  const int day = local.tm_mday;
  const int month = local.tm_mon + 1;
  const int year = local.tm_year + 1900;
  char text[32];
  switch (language) {
    case 1:  // English
      std::snprintf(text, sizeof(text), "%02d/%02d/%04d", month, day, year);
      break;
    case 2:   // Japanese
    case 7:   // Korean
    case 8:   // Traditional Chinese
    case 10:  // Simplified Chinese
    case 17:
      std::snprintf(text, sizeof(text), "%04d/%02d/%02d", year, month, day);
      break;
    case 3:   // German
    case 11:  // Polish
    case 12:  // Russian
      std::snprintf(text, sizeof(text), "%02d.%02d.%04d", day, month, year);
      break;
    default:
      std::snprintf(text, sizeof(text), "%02d/%02d/%04d", day, month, year);
      break;
  }
  return text;
}

}  // namespace rex::ui::dialog
