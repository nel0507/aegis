#pragma once

// Neverlose-inspired ImGui UI system adapted for ImGui 1.91 + DX11 overlay.
// Visual tokens, widget geometry, animations, and typography match the
// Neverlose reference implementation while keeping third_party/imgui clean.

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "imgui.h"
#include "imgui_internal.h"

#include "nl_fonts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

namespace nl {

struct Color {
  float r, g, b, a;

  ImU32 to_im_color(float alpha = 1.0f, bool use_gl_alpha = true) const {
    const float ga = use_gl_alpha ? ImGui::GetStyle().Alpha : 1.0f;
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * ga * alpha));
  }

  ImVec4 to_vec4(float alpha = 1.0f, bool use_gl_alpha = true) const {
    const float ga = use_gl_alpha ? ImGui::GetStyle().Alpha : 1.0f;
    return ImVec4(r, g, b, a * ga * alpha);
  }
};

struct GuiState {
  float m_anim = 1.0f;
  int m_tab = 0;
  int m_subtab[12] = {};

  // Neverlose exact palette (kept slightly above pure 0,0,0 for ColorKey
  // safety)
  Color accent_color = {0.30f, 0.49f, 1.00f, 1.00f};

  Color text = {1.00f, 1.00f, 1.00f, 1.00f};
  Color text_disabled = {0.51f, 0.52f, 0.56f, 1.00f};

  Color border = {1.00f, 1.00f, 1.00f, 0.055f};

  Color frame_inactive = {0.023f, 0.039f, 0.070f, 1.00f};
  Color frame_active = {0.043f, 0.070f, 0.137f, 1.00f};

  Color button = {0.031f, 0.035f, 0.058f, 1.00f};
  Color button_hovered = {0.050f, 0.054f, 0.078f, 1.00f};
  Color button_active = {0.070f, 0.074f, 0.098f, 1.00f};

  Color group_box_bg = {0.019f, 0.035f, 0.062f, 1.00f};
  Color window_bg = {0.020f, 0.027f, 0.047f, 1.00f};

  ImFont *ui_font = nullptr;
  ImFont *logo_font = nullptr;
  ImTextureID logo_tex = 0;
  // Wordmark artwork (solis_wordmark.hpp). When bound, the shell draws this
  // instead of the rasterised brand text: the render is already the brand, and
  // stretching a font over 138 px never matched it.
  ImTextureID wordmark_tex = 0;
  float wordmark_aspect = 0.0f;
  // UI scale, set by the host at startup. The cursor is drawn in ImGui units,
  // so it has to know how many device pixels a style unit became.
  float ui_scale = 1.0f;

  float AnimRate(float base60) const {
    const float dt = ImClamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f);
    return 1.0f - std::pow(1.0f - base60, dt * 60.0f);
  }
};

inline GuiState g_gui;

inline void ApplyStyle(bool useDComp) {
  ImGuiStyle &style = ImGui::GetStyle();
  style.WindowPadding = ImVec2(0.0f, 0.0f);
  style.FramePadding = ImVec2(8.0f, 5.0f);
  style.ItemSpacing = ImVec2(8.0f, 8.0f);
  style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
  style.ScrollbarSize = 5.0f;
  style.ScrollbarRounding = 4.0f;
  style.WindowRounding = 7.0f;
  style.ChildRounding = 6.0f;
  style.FrameRounding = 3.0f;
  style.GrabRounding = 4.0f;
  style.PopupRounding = 6.0f;
  style.WindowBorderSize = 1.0f;
  style.FrameBorderSize = 0.0f;
  style.PopupBorderSize = 1.0f;

  ImVec4 *c = style.Colors;
  const float winAlpha = useDComp ? 0.96f : 1.00f;
  c[ImGuiCol_Text] = g_gui.text.to_vec4(1.0f, false);
  c[ImGuiCol_TextDisabled] = g_gui.text_disabled.to_vec4(1.0f, false);
  c[ImGuiCol_WindowBg] =
      ImVec4(g_gui.window_bg.r, g_gui.window_bg.g, g_gui.window_bg.b, winAlpha);
  c[ImGuiCol_ChildBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
  c[ImGuiCol_PopupBg] = g_gui.frame_inactive.to_vec4(0.96f, false);
  c[ImGuiCol_Border] = g_gui.border.to_vec4(1.0f, false);
  c[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
  c[ImGuiCol_FrameBg] = g_gui.frame_inactive.to_vec4(1.0f, false);
  c[ImGuiCol_FrameBgHovered] = g_gui.frame_active.to_vec4(0.6f, false);
  c[ImGuiCol_FrameBgActive] = g_gui.frame_active.to_vec4(1.0f, false);
  c[ImGuiCol_TitleBg] = g_gui.window_bg.to_vec4(1.0f, false);
  c[ImGuiCol_TitleBgActive] = g_gui.window_bg.to_vec4(1.0f, false);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0.02f, 0.02f, 0.02f, 0.0f);
  c[ImGuiCol_ScrollbarGrab] = g_gui.accent_color.to_vec4(0.55f, false);
  c[ImGuiCol_ScrollbarGrabHovered] = g_gui.accent_color.to_vec4(0.85f, false);
  c[ImGuiCol_ScrollbarGrabActive] = g_gui.accent_color.to_vec4(1.00f, false);
  c[ImGuiCol_CheckMark] = g_gui.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_SliderGrab] = g_gui.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_SliderGrabActive] = g_gui.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_Button] = g_gui.button.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonHovered] = g_gui.button_hovered.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonActive] = g_gui.button_active.to_vec4(1.0f, false);
  c[ImGuiCol_Header] = g_gui.frame_active.to_vec4(0.65f, false);
  c[ImGuiCol_HeaderHovered] = g_gui.frame_active.to_vec4(0.85f, false);
  c[ImGuiCol_HeaderActive] = g_gui.frame_active.to_vec4(1.00f, false);
  c[ImGuiCol_Separator] = g_gui.border.to_vec4(1.0f, false);
  c[ImGuiCol_TextSelectedBg] = g_gui.accent_color.to_vec4(0.45f, false);
}

// `scale` is the display DPI factor. The overlay always runs at 1.0; the
// standalone loader passes the monitor's scale so the deck is not tiny on a
// 4K screen and not blurry on a 125 % laptop.
inline void LoadFonts(ImGuiIO &io, float scale = 1.0f) {
  if (!(scale > 0.5f && scale < 4.0f))
    scale = 1.0f;

  ImFontConfig baseCfg;
  baseCfg.FontDataOwnedByAtlas = false;
  baseCfg.OversampleH = 2;
  baseCfg.OversampleV = 2;
  baseCfg.PixelSnapH = true;

  g_gui.ui_font = io.Fonts->AddFontFromMemoryTTF(
      const_cast<unsigned char *>(museo500_binary),
      static_cast<int>(sizeof(museo500_binary)), 14.0f * scale, &baseCfg);

  static const ImWchar iconRanges[] = {ICON_MIN_FA, ICON_MAX_FA, 0};
  ImFontConfig iconCfg;
  iconCfg.FontDataOwnedByAtlas = false;
  iconCfg.MergeMode = true;
  iconCfg.PixelSnapH = true;
  iconCfg.GlyphMinAdvanceX = 14.0f * scale;
  io.Fonts->AddFontFromMemoryTTF(
      const_cast<unsigned char *>(font_awesome_binary),
      static_cast<int>(sizeof(font_awesome_binary)), 12.5f * scale, &iconCfg,
      iconRanges);

  ImFontConfig logoCfg;
  logoCfg.FontDataOwnedByAtlas = false;
  logoCfg.OversampleH = 2;
  logoCfg.OversampleV = 2;
  logoCfg.PixelSnapH = true;
  g_gui.logo_font = io.Fonts->AddFontFromMemoryTTF(
      const_cast<unsigned char *>(museo900_binary),
      static_cast<int>(sizeof(museo900_binary)), 26.0f * scale, &logoCfg);

  if (g_gui.ui_font)
    io.FontDefault = g_gui.ui_font;
}

inline void AddRectFilledMultiColorRounded(
    ImDrawList *draw, const ImVec2 &p_min, const ImVec2 &p_max, ImU32 bg_color,
    ImU32 col_upr_left, ImU32 col_upr_right, ImU32 col_bot_right,
    ImU32 col_bot_left, float rounding,
    ImDrawFlags rounding_corners = ImDrawFlags_RoundCornersAll) {
  if ((rounding_corners & ImDrawFlags_RoundCornersMask_) == 0)
    rounding_corners = ImDrawFlags_RoundCornersAll;
  const bool topBoth = (rounding_corners & ImDrawFlags_RoundCornersTop) ==
                       ImDrawFlags_RoundCornersTop;
  const bool botBoth = (rounding_corners & ImDrawFlags_RoundCornersBottom) ==
                       ImDrawFlags_RoundCornersBottom;
  const bool leftBoth = (rounding_corners & ImDrawFlags_RoundCornersLeft) ==
                        ImDrawFlags_RoundCornersLeft;
  const bool rightBoth = (rounding_corners & ImDrawFlags_RoundCornersRight) ==
                         ImDrawFlags_RoundCornersRight;
  rounding = ImMin(
      rounding,
      ImFabs(p_max.x - p_min.x) * ((topBoth || botBoth) ? 0.5f : 1.0f) - 1.0f);
  rounding = ImMin(rounding, ImFabs(p_max.y - p_min.y) *
                                     ((leftBoth || rightBoth) ? 0.5f : 1.0f) -
                                 1.0f);

  if (rounding <= 0.0f) {
    draw->AddRectFilledMultiColor(p_min, p_max, col_upr_left, col_upr_right,
                                  col_bot_right, col_bot_left);
    return;
  }

  const float r_tl =
      (rounding_corners & ImDrawFlags_RoundCornersTopLeft) ? rounding : 0.0f;
  const float r_tr =
      (rounding_corners & ImDrawFlags_RoundCornersTopRight) ? rounding : 0.0f;
  const float r_br = (rounding_corners & ImDrawFlags_RoundCornersBottomRight)
                         ? rounding
                         : 0.0f;
  const float r_bl =
      (rounding_corners & ImDrawFlags_RoundCornersBottomLeft) ? rounding : 0.0f;

  const ImVec2 uv = draw->_Data->TexUvWhitePixel;
  draw->PrimReserve(6, 4);
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx));
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx + 1));
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx + 2));
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx));
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx + 2));
  draw->PrimWriteIdx(static_cast<ImDrawIdx>(draw->_VtxCurrentIdx + 3));
  draw->PrimWriteVtx(p_min, uv, col_upr_left);
  draw->PrimWriteVtx(ImVec2(p_max.x, p_min.y), uv, col_upr_right);
  draw->PrimWriteVtx(p_max, uv, col_bot_right);
  draw->PrimWriteVtx(ImVec2(p_min.x, p_max.y), uv, col_bot_left);

  if (r_tl > 0.0f) {
    draw->PathLineTo(p_min);
    draw->PathArcTo(ImVec2(p_min.x + r_tl, p_min.y + r_tl), r_tl, 4.820f,
                    3.100f);
    draw->PathFillConvex(bg_color);
  }
  if (r_tr > 0.0f) {
    draw->PathLineTo(ImVec2(p_max.x, p_min.y));
    draw->PathArcTo(ImVec2(p_max.x - r_tr, p_min.y + r_tr), r_tr, 6.340f,
                    4.620f);
    draw->PathFillConvex(bg_color);
  }
  if (r_br > 0.0f) {
    draw->PathLineTo(p_max);
    draw->PathArcTo(ImVec2(p_max.x - r_br, p_max.y - r_br), r_br, 7.960f,
                    6.240f);
    draw->PathFillConvex(bg_color);
  }
  if (r_bl > 0.0f) {
    draw->PathLineTo(ImVec2(p_min.x, p_max.y));
    draw->PathArcTo(ImVec2(p_min.x + r_bl, p_max.y - r_bl), r_bl, 9.500f,
                    7.770f);
    draw->PathFillConvex(bg_color);
  }
}

inline void RenderCircleForHorizontalBar(ImDrawList *draw, ImVec2 pos,
                                         ImU32 color, float alpha) {
  const ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
  draw->AddCircleFilled(pos, 6.0f,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(
                            c.x, c.y, c.z, alpha * ImGui::GetStyle().Alpha)),
                        24);
  draw->AddCircle(
      pos, 6.0f,
      ImGui::ColorConvertFloat4ToU32(
          ImVec4(1.0f, 1.0f, 1.0f, 0.85f * alpha * ImGui::GetStyle().Alpha)),
      24, 1.2f);
}

inline void GroupTitle(const char *name) {
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 0.45f));
  ImGui::TextUnformatted(name);
  ImGui::PopStyleColor();
}

inline bool Tab(const char *icon, const char *label, bool selected) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  const ImGuiID id = window->GetID(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, nullptr, true);

  const ImVec2 pos = window->DC.CursorPos;
  ImDrawList *draw = window->DrawList;

  const ImRect bb(pos, pos + ImVec2(ImGui::GetWindowWidth(), 30.0f));
  ImGui::ItemAdd(bb, id);
  ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  const float target = selected ? 1.0f : (hovered ? 0.35f : 0.0f);
  anim = ImLerp(anim, target, g_gui.AnimRate(0.14f));

  if (anim > 0.01f) {
    draw->AddRectFilled(bb.Min, bb.Max,
                        g_gui.frame_active.to_im_color(0.55f * anim), 5.0f);
  }
  if (selected) {
    draw->AddRectFilled(ImVec2(bb.Min.x, bb.Min.y + 6.0f),
                        ImVec2(bb.Min.x + 2.5f, bb.Max.y - 6.0f),
                        g_gui.accent_color.to_im_color(), 2.0f);
    // Y2K chrome: a bright top edge over the lifted pill, fading to nothing
    // across the width, so the active row reads as glass rather than a fill.
    const ImU32 hi = IM_COL32(255, 255, 255, static_cast<int>(70 * anim));
    const ImU32 lo = IM_COL32(255, 255, 255, 0);
    draw->AddRectFilledMultiColor(ImVec2(bb.Min.x + 8.0f, bb.Min.y + 1.0f),
                                  ImVec2(bb.Max.x - 8.0f, bb.Min.y + 2.0f), hi,
                                  lo, lo, hi);
    draw->AddRectFilledMultiColor(
        ImVec2(bb.Min.x + 8.0f, bb.Max.y - 2.0f),
        ImVec2(bb.Max.x - 8.0f, bb.Max.y - 1.0f), lo,
        IM_COL32(196, 132, 255, static_cast<int>(44 * anim)),
        IM_COL32(196, 132, 255, static_cast<int>(44 * anim)), lo);
  }

  const ImU32 iconCol = g_gui.accent_color.to_im_color(selected ? 1.0f : 0.85f);
  const ImU32 txtCol = (selected || hovered) ? g_gui.text.to_im_color()
                                             : g_gui.text.to_im_color(0.78f);
  draw->AddText(ImVec2(bb.Min.x + 12.0f, bb.GetCenter().y - labelSize.y * 0.5f),
                iconCol, icon);
  draw->AddText(ImVec2(bb.Min.x + 36.0f, bb.GetCenter().y - labelSize.y * 0.5f),
                txtCol, label);

  return pressed;
}

inline bool Subtab(const char *label, bool selected, int count,
                   ImDrawFlags flags) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  const ImGuiID id = window->GetID(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, nullptr, true);

  const ImVec2 pos = window->DC.CursorPos;
  ImDrawList *draw = window->DrawList;

  const float cellW =
      (count > 0) ? (ImGui::GetWindowWidth() / static_cast<float>(count))
                  : ImGui::GetWindowWidth();
  const ImRect bb(pos, pos + ImVec2(cellW, ImGui::GetWindowHeight()));
  ImGui::ItemAdd(bb, id);
  ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  anim = ImLerp(anim, selected ? 1.0f : (hovered ? 0.3f : 0.0f),
                g_gui.AnimRate(0.14f));

  if (anim > 0.01f) {
    draw->AddRectFilled(bb.Min, bb.Max,
                        g_gui.frame_active.to_im_color(0.85f * anim), 4.0f,
                        flags);
  }

  draw->AddText(bb.GetCenter() - labelSize * 0.5f,
                selected ? g_gui.text.to_im_color()
                         : (hovered ? g_gui.text.to_im_color(0.8f)
                                    : g_gui.text_disabled.to_im_color()),
                label);

  return pressed;
}

inline void BeginGroupBox(const char *name, const ImVec2 &size_arg) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  const ImVec2 pos = window->DC.CursorPos;

  char outerName[128];
  std::snprintf(outerName, sizeof(outerName), "%s.main", name);
  ImGui::BeginChild(outerName, size_arg, ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar);

  const ImVec2 actualSz = ImGui::GetWindowSize();
  ImDrawList *dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(pos + ImVec2(0.0f, 20.0f), pos + actualSz,
                    g_gui.group_box_bg.to_im_color(), 6.0f);
  dl->AddRect(pos + ImVec2(0.0f, 20.0f), pos + actualSz,
              g_gui.border.to_im_color(), 6.0f);
  dl->AddText(pos + ImVec2(10.0f, 1.0f),
              ImGui::GetColorU32(ImGuiCol_Text, 0.52f), name);

  ImGui::SetCursorPos(ImVec2(12.0f, 21.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 10.0f));
  const float innerW = ImMax(1.0f, actualSz.x - 24.0f);
  const float innerH = ImMax(1.0f, actualSz.y - 22.0f);
  ImGui::BeginChild(name, ImVec2(innerW, innerH),
                    ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_None);

  ImGui::BeginGroup();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                      ImGui::GetStyle().Alpha * g_gui.m_anim);
}

inline void EndGroupBox() {
  ImGui::PopStyleVar(2);
  ImGui::EndGroup();
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::EndChild();
}

inline void Separator() {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return;
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = window->DC.CursorPos;
  const ImRect bb(p, p + ImVec2(w, 2.0f));
  ImGui::ItemSize(ImVec2(w, 2.0f));
  if (!ImGui::ItemAdd(bb, 0))
    return;
  window->DrawList->AddLine(ImVec2(p.x, p.y + 1.0f),
                            ImVec2(p.x + w, p.y + 1.0f),
                            g_gui.border.to_im_color());
}

inline bool Button(const char *label, const ImVec2 &size_arg = ImVec2(0, 0),
                   bool active = false) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiContext &g = *GImGui;
  const ImGuiStyle &style = g.Style;
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const ImVec2 pos = window->DC.CursorPos;
  const ImVec2 size =
      ImGui::CalcItemSize(size_arg, labelSize.x + style.FramePadding.x * 2.0f,
                          labelSize.y + style.FramePadding.y * 2.0f);

  const ImRect bb(pos, pos + size);
  ImGui::ItemSize(size, style.FramePadding.y);
  if (!ImGui::ItemAdd(bb, id))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  static std::unordered_map<ImGuiID, float> hoverAnim;
  float &h = hoverAnim[id];
  h = ImLerp(
      h, (held && hovered) ? 1.0f : (active ? 0.85f : (hovered ? 0.55f : 0.0f)),
      g_gui.AnimRate(0.18f));

  const ImU32 bgCol =
      (held && hovered)
          ? g_gui.button_active.to_im_color()
          : (active ? g_gui.frame_active.to_im_color()
                    : (hovered ? g_gui.button_hovered.to_im_color()
                               : g_gui.button.to_im_color()));
  ImGui::RenderNavHighlight(bb, id);
  window->DrawList->AddRectFilled(bb.Min, bb.Max, bgCol, 4.0f);
  if (h > 0.01f && !(held && hovered) && !active) {
    window->DrawList->AddRectFilled(
        bb.Min, bb.Max, g_gui.frame_active.to_im_color(0.28f * h), 4.0f);
  }
  const ImU32 borderCol = active ? g_gui.accent_color.to_im_color(0.75f)
                                 : g_gui.border.to_im_color();
  window->DrawList->AddRect(bb.Min, bb.Max, borderCol, 4.0f);

  const ImU32 txtCol = (hovered || active) ? g_gui.text.to_im_color()
                                           : g_gui.text_disabled.to_im_color();
  window->DrawList->AddText(bb.GetCenter() - labelSize * 0.5f, txtCol, label,
                            labelEnd);

  return pressed;
}

inline bool Checkbox(const char *label, bool *v) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  ImDrawList *draw = window->DrawList;
  const ImGuiContext &g = *GImGui;
  const ImGuiStyle &style = g.Style;
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 pillSize(30.0f, 17.0f);
  const float rowH = ImMax(pillSize.y, labelSize.y);

  const ImVec2 pos = window->DC.CursorPos;
  const float pillY = pos.y + (rowH - pillSize.y) * 0.5f;
  const ImRect frame_bb(ImVec2(pos.x + w - pillSize.x, pillY),
                        ImVec2(pos.x + w, pillY + pillSize.y));
  const ImRect total_bb(pos, ImVec2(pos.x + w, pos.y + rowH));

  ImGui::ItemSize(total_bb, style.FramePadding.y);
  if (!ImGui::ItemAdd(total_bb, id, &frame_bb))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(total_bb, id, &hovered, &held);
  if (pressed) {
    *v = !(*v);
    ImGui::MarkItemEdited(id);
  }

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  anim = ImLerp(anim, *v ? 1.0f : 0.0f, g_gui.AnimRate(0.18f));

  const ImU32 labelCol = (*v || hovered) ? g_gui.text.to_im_color()
                                         : g_gui.text_disabled.to_im_color();
  draw->AddText(
      ImVec2(total_bb.Min.x, frame_bb.GetCenter().y - labelSize.y * 0.5f),
      labelCol, label, labelEnd);

  draw->AddRectFilled(frame_bb.Min, frame_bb.Max,
                      g_gui.frame_inactive.to_im_color(), 10.0f);
  if (anim > 0.01f) {
    draw->AddRectFilled(frame_bb.Min, frame_bb.Max,
                        g_gui.frame_active.to_im_color(anim), 10.0f);
  }
  draw->AddRect(frame_bb.Min, frame_bb.Max, g_gui.border.to_im_color(), 10.0f);

  const ImU32 knobCol =
      *v ? g_gui.accent_color.to_im_color() : g_gui.text_disabled.to_im_color();
  draw->AddCircleFilled(
      ImVec2(frame_bb.Min.x + 8.5f + (13.0f * anim), frame_bb.GetCenter().y),
      6.5f, knobCol, 24);

  return pressed;
}

inline bool SliderScalar(const char *label, ImGuiDataType data_type,
                         void *p_data, const void *p_min, const void *p_max,
                         const char *format) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  ImGuiContext &g = *GImGui;
  const ImGuiStyle &style = g.Style;
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const float numBoxW = 48.0f;
  const float trackW = ImClamp(w * 0.34f, 68.0f, 102.0f);
  const float rowH = ImMax(18.0f, labelSize.y + 2.0f);
  const ImVec2 pos = window->DC.CursorPos;

  const ImRect total_bb(pos, pos + ImVec2(w, rowH));
  const ImRect number_bb(ImVec2(pos.x + w - numBoxW, pos.y + 1.0f),
                         ImVec2(pos.x + w, pos.y + rowH - 1.0f));
  const float trackMinX = number_bb.Min.x - 8.0f - trackW;
  const float trackMaxX = number_bb.Min.x - 8.0f;
  const float trackMidY = pos.y + rowH * 0.5f;
  const ImRect frame_bb(ImVec2(trackMinX, trackMidY - 2.0f),
                        ImVec2(trackMaxX, trackMidY + 2.0f));
  const ImRect hit_bb(ImVec2(trackMinX - 4.0f, pos.y),
                      ImVec2(trackMaxX + 4.0f, pos.y + rowH));

  ImGui::ItemSize(total_bb, style.FramePadding.y);
  if (!ImGui::ItemAdd(total_bb, id, &hit_bb))
    return false;

  if (!format)
    format = ImGui::DataTypeGetInfo(data_type)->PrintFmt;

  const bool hovered =
      ImGui::ItemHoverable(hit_bb, id, g.LastItemData.ItemFlags);
  const bool clicked =
      hovered && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, id);
  if (clicked) {
    ImGui::SetActiveID(id, window);
    ImGui::SetFocusID(id, window);
    ImGui::FocusWindow(window);
    g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
  }

  ImRect grab_bb;
  const bool value_changed =
      ImGui::SliderBehavior(hit_bb, id, data_type, p_data, p_min, p_max, format,
                            ImGuiSliderFlags_None, &grab_bb);
  if (value_changed)
    ImGui::MarkItemEdited(id);

  float rawFrac = 0.0f;
  if (frame_bb.GetWidth() > 1.0f) {
    const float grabCenter = (grab_bb.Min.x + grab_bb.Max.x) * 0.5f;
    rawFrac =
        ImClamp((grabCenter - hit_bb.Min.x) / hit_bb.GetWidth(), 0.0f, 1.0f);
  }
  const float targetPx = rawFrac * frame_bb.GetWidth();

  static std::unordered_map<ImGuiID, float> values;
  auto it = values.find(id);
  if (it == values.end()) {
    values.emplace(id, targetPx);
    it = values.find(id);
  } else {
    it->second = ImLerp(it->second, targetPx, g_gui.AnimRate(0.28f));
  }
  const float fillPx = ImClamp(it->second, 0.0f, frame_bb.GetWidth());

  char value_buf[64];
  const char *value_buf_end =
      value_buf + ImGui::DataTypeFormatString(value_buf,
                                              IM_ARRAYSIZE(value_buf),
                                              data_type, p_data, format);
  const ImVec2 valSize = ImGui::CalcTextSize(value_buf, value_buf_end);

  ImDrawList *draw = window->DrawList;
  const ImU32 lblCol = (hovered || g.ActiveId == id)
                           ? g_gui.text.to_im_color()
                           : g_gui.text_disabled.to_im_color();
  draw->AddText(ImVec2(total_bb.Min.x, trackMidY - labelSize.y * 0.5f), lblCol,
                label, labelEnd);

  draw->AddRectFilled(frame_bb.Min, frame_bb.Max,
                      g_gui.frame_active.to_im_color(), 5.0f);
  if (fillPx > 0.5f) {
    draw->AddRectFilled(frame_bb.Min,
                        ImVec2(frame_bb.Min.x + fillPx, frame_bb.Max.y),
                        g_gui.accent_color.to_im_color(), 5.0f);
  }
  draw->AddCircleFilled(ImVec2(frame_bb.Min.x + fillPx, trackMidY), 5.5f,
                        g_gui.accent_color.to_im_color(), 24);

  draw->AddRectFilled(number_bb.Min, number_bb.Max,
                      g_gui.frame_inactive.to_im_color(), 4.0f);
  draw->AddRect(number_bb.Min, number_bb.Max, g_gui.border.to_im_color(), 4.0f);

  if (ImGui::IsMouseHoveringRect(number_bb.Min, number_bb.Max) &&
      valSize.x > number_bb.GetWidth() - 4.0f) {
    ImGui::GetForegroundDrawList()->AddText(
        ImVec2(number_bb.GetCenter().x - valSize.x * 0.5f,
               number_bb.GetCenter().y - valSize.y * 0.5f),
        g_gui.text.to_im_color(), value_buf, value_buf_end);
  } else {
    ImGui::PushClipRect(number_bb.Min + ImVec2(2.0f, 0.0f),
                        number_bb.Max - ImVec2(2.0f, 0.0f), true);
    const float tx = (valSize.x <= number_bb.GetWidth() - 4.0f)
                         ? (number_bb.GetCenter().x - valSize.x * 0.5f)
                         : (number_bb.Min.x + 3.0f);
    draw->AddText(ImVec2(tx, number_bb.GetCenter().y - valSize.y * 0.5f),
                  g_gui.text.to_im_color(), value_buf, value_buf_end);
    ImGui::PopClipRect();
  }

  return value_changed;
}

inline bool SliderFloat(const char *label, float *v, float v_min, float v_max,
                        const char *format = "%.2f") {
  return SliderScalar(label, ImGuiDataType_Float, v, &v_min, &v_max, format);
}

inline bool SliderInt(const char *label, int *v, int v_min, int v_max,
                      const char *format = "%d") {
  return SliderScalar(label, ImGuiDataType_S32, v, &v_min, &v_max, format);
}

inline bool Selectable(const char *label, bool selected) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiContext &g = *GImGui;
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const float h = labelSize.y + g.Style.FramePadding.y * 1.2f;
  const ImVec2 pos = window->DC.CursorPos;
  const ImRect bb(pos, pos + ImVec2(w, h));

  ImGui::ItemSize(bb);
  if (!ImGui::ItemAdd(bb, id))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  const float target = selected ? 0.85f : (hovered ? 0.45f : 0.0f);
  anim = ImLerp(anim, target, g_gui.AnimRate(0.18f));

  if (anim > 0.01f) {
    window->DrawList->AddRectFilled(bb.Min, bb.Max,
                                    g_gui.frame_active.to_im_color(anim), 4.0f);
  }
  const ImU32 txtCol = selected ? g_gui.text.to_im_color()
                                : (hovered ? g_gui.text.to_im_color(0.85f)
                                           : g_gui.text_disabled.to_im_color());
  window->DrawList->AddText(
      ImVec2(bb.Min.x + 6.0f, bb.GetCenter().y - labelSize.y * 0.5f), txtCol,
      label, labelEnd);

  if (pressed && (window->Flags & ImGuiWindowFlags_Popup))
    ImGui::CloseCurrentPopup();

  return pressed;
}

inline bool BeginCombo(const char *label, const char *preview_value,
                       ImGuiComboFlags flags = 0) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  ImGuiContext &g = *GImGui;
  const ImGuiNextWindowDataFlags backupFlags = g.NextWindowData.Flags;
  g.NextWindowData.ClearFlags();

  const ImGuiStyle &style = g.Style;
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const float boxW = ImClamp(w * 0.54f, 105.0f, 136.0f);
  const float boxH = labelSize.y + style.FramePadding.y * 1.4f;
  const ImVec2 pos = window->DC.CursorPos;

  const ImRect bb(ImVec2(pos.x + w - boxW, pos.y),
                  ImVec2(pos.x + w, pos.y + boxH));
  const ImRect total_bb(pos, ImVec2(pos.x + w, pos.y + boxH));

  ImGui::ItemSize(total_bb, style.FramePadding.y);
  if (!ImGui::ItemAdd(total_bb, id, &bb))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
  const ImGuiID popup_id = ImHashStr("##ComboPopup", 0, id);
  bool popup_open = ImGui::IsPopupOpen(popup_id, ImGuiPopupFlags_None);
  if (pressed && !popup_open) {
    ImGui::OpenPopupEx(popup_id, ImGuiPopupFlags_None);
    popup_open = true;
  }

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  anim = ImLerp(anim,
                (popup_open ? 0.85f
                 : hovered  ? 0.50f
                            : 0.0f),
                g_gui.AnimRate(0.16f));

  ImDrawList *draw = window->DrawList;
  draw->AddRectFilled(bb.Min, bb.Max, g_gui.frame_inactive.to_im_color(), 3.0f);
  if (anim > 0.01f) {
    draw->AddRectFilled(bb.Min, bb.Max, g_gui.frame_active.to_im_color(anim),
                        3.0f);
  }

  if (preview_value != nullptr && !(flags & ImGuiComboFlags_NoPreview)) {
    const ImVec2 pSize = ImGui::CalcTextSize(preview_value);
    ImGui::PushClipRect(bb.Min + ImVec2(6.0f, 0.0f),
                        bb.Max - ImVec2(18.0f, 0.0f), true);
    draw->AddText(ImVec2(bb.Min.x + 7.0f, bb.GetCenter().y - pSize.y * 0.5f),
                  popup_open || hovered ? g_gui.text.to_im_color()
                                        : g_gui.text_disabled.to_im_color(),
                  preview_value);
    ImGui::PopClipRect();
    if (pSize.x > bb.GetWidth() - 22.0f) {
      draw->AddRectFilledMultiColor(ImVec2(bb.Max.x - 40.0f, bb.Min.y + 1.0f),
                                    ImVec2(bb.Max.x - 16.0f, bb.Max.y - 1.0f),
                                    g_gui.frame_inactive.to_im_color(0.0f),
                                    g_gui.frame_inactive.to_im_color(1.0f),
                                    g_gui.frame_inactive.to_im_color(1.0f),
                                    g_gui.frame_inactive.to_im_color(0.0f));
    }
  }

  draw->AddRect(bb.Min, bb.Max, g_gui.border.to_im_color(), 3.0f);
  ImGui::RenderArrow(draw, ImVec2(bb.Max.x - 14.0f, bb.GetCenter().y - 4.5f),
                     g_gui.text.to_im_color(), ImGuiDir_Down, 0.85f);

  draw->AddText(ImVec2(total_bb.Min.x, bb.GetCenter().y - labelSize.y * 0.5f),
                (hovered || popup_open) ? g_gui.text.to_im_color()
                                        : g_gui.text_disabled.to_im_color(),
                label, labelEnd);

  if (!popup_open)
    return false;

  g.NextWindowData.Flags = backupFlags;
  ImGui::SetNextWindowSizeConstraints(ImVec2(bb.GetWidth(), 0.0f),
                                      ImVec2(bb.GetWidth(), 220.0f));
  ImGui::SetNextWindowPos(ImVec2(bb.Min.x, bb.Max.y + 3.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, g_gui.frame_inactive.to_vec4(0.97f));
  const bool ret = ImGui::BeginPopupEx(
      popup_id, ImGuiWindowFlags_AlwaysAutoResize |
                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
  return ret;
}

inline void EndCombo() { ImGui::EndPopup(); }

inline bool Combo(const char *label, int *current_item,
                  const char *const items[], int items_count) {
  const char *preview = (*current_item >= 0 && *current_item < items_count)
                            ? items[*current_item]
                            : "";
  bool changed = false;
  if (BeginCombo(label, preview)) {
    for (int i = 0; i < items_count; ++i) {
      const bool sel = (i == *current_item);
      if (Selectable(items[i], sel)) {
        *current_item = i;
        changed = true;
      }
      if (sel)
        ImGui::SetItemDefaultFocus();
    }
    EndCombo();
  }
  return changed;
}

inline bool InputText(const char *label, char *buf, size_t buf_size,
                      ImGuiInputTextFlags flags = 0) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiStyle &style = ImGui::GetStyle();
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const float boxW = ImClamp(w * 0.54f, 105.0f, 136.0f);
  const float boxH = labelSize.y + style.FramePadding.y * 1.4f;
  const ImVec2 pos = window->DC.CursorPos;

  const ImRect frame_bb(ImVec2(pos.x + w - boxW, pos.y),
                        ImVec2(pos.x + w, pos.y + boxH));
  const ImRect total_bb(pos, ImVec2(pos.x + w, pos.y + boxH));

  // Draw label on left, then render native InputText positioned cleanly inside
  // frame_bb so cursor, selection, and keyboard editing stay 100% native.
  ImGui::SetCursorScreenPos(frame_bb.Min);
  ImGui::PushID(label);
  ImGui::SetNextItemWidth(boxW);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 3.5f));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, g_gui.frame_inactive.to_vec4());
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                        g_gui.frame_active.to_vec4(0.5f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
                        g_gui.frame_active.to_vec4(0.85f));
  ImGui::PushStyleColor(ImGuiCol_Border, g_gui.border.to_vec4());
  const bool changed = ImGui::InputText("##nl_input", buf, buf_size, flags);
  const bool active = ImGui::IsItemActive();
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PopStyleColor(4);
  ImGui::PopStyleVar(3);
  ImGui::PopID();

  window->DrawList->AddText(
      ImVec2(total_bb.Min.x, frame_bb.GetCenter().y - labelSize.y * 0.5f),
      (active || hovered) ? g_gui.text.to_im_color()
                          : g_gui.text_disabled.to_im_color(),
      label, labelEnd);

  return changed;
}

inline bool ColorPickerPopup(const char *popupId, float col[4],
                             bool showAlpha = true) {
  bool changed = false;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 12.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, g_gui.frame_inactive.to_vec4(0.98f));

  if (ImGui::BeginPopup(popupId)) {
    ImGuiWindow *win = ImGui::GetCurrentWindow();
    ImDrawList *dl = win->DrawList;
    const float svSize = 156.0f;
    const float barH = 12.0f;
    const float gap = 10.0f;

    float h = 0.0f, s = 0.0f, v = 0.0f;
    ImGui::ColorConvertRGBtoHSV(col[0], col[1], col[2], h, s, v);

    // Keep persistent hue per popup id so grayscale/black picks don't snap hue
    // back to red.
    static std::unordered_map<ImGuiID, float> hueMemory;
    const ImGuiID pid = win->GetID("##sv_hue");
    if (s > 1.0e-4f)
      hueMemory[pid] = h;
    else if (hueMemory.count(pid))
      h = hueMemory[pid];

    const ImVec2 p0 = win->DC.CursorPos;
    const ImRect svRect(p0, p0 + ImVec2(svSize, svSize));
    ImGui::InvisibleButton("##nl_sv", ImVec2(svSize, svSize));
    if (ImGui::IsItemActive()) {
      const ImVec2 mp = ImGui::GetIO().MousePos;
      s = ImClamp((mp.x - svRect.Min.x) / svSize, 0.0f, 1.0f);
      v = ImClamp(1.0f - (mp.y - svRect.Min.y) / svSize, 0.0f, 1.0f);
      ImGui::ColorConvertHSVtoRGB(h, s, v, col[0], col[1], col[2]);
      changed = true;
    }

    float hr = 0.0f, hg = 0.0f, hb = 0.0f;
    ImGui::ColorConvertHSVtoRGB(h, 1.0f, 1.0f, hr, hg, hb);
    const ImU32 hueCol =
        ImGui::ColorConvertFloat4ToU32(ImVec4(hr, hg, hb, 1.0f));
    const ImU32 colWhite = IM_COL32(255, 255, 255, 255);
    const ImU32 colBlack = IM_COL32(0, 0, 0, 255);

    AddRectFilledMultiColorRounded(dl, svRect.Min, svRect.Max,
                                   g_gui.frame_inactive.to_im_color(), colWhite,
                                   hueCol, hueCol, colWhite, 4.0f);
    AddRectFilledMultiColorRounded(dl, svRect.Min, svRect.Max,
                                   g_gui.frame_inactive.to_im_color(), 0, 0,
                                   colBlack, colBlack, 4.0f);
    dl->AddRect(svRect.Min, svRect.Max, g_gui.border.to_im_color(), 4.0f);

    const ImVec2 svKnob(ImClamp(svRect.Min.x + s * svSize, svRect.Min.x + 2.0f,
                                svRect.Max.x - 2.0f),
                        ImClamp(svRect.Min.y + (1.0f - v) * svSize,
                                svRect.Min.y + 2.0f, svRect.Max.y - 2.0f));
    dl->AddCircle(svKnob + ImVec2(1.0f, 1.0f), 4.5f, IM_COL32(0, 0, 0, 90), 20);
    dl->AddCircle(svKnob, 4.5f, colWhite, 20, 1.4f);

    // Hue bar
    ImGui::SetCursorScreenPos(ImVec2(p0.x, svRect.Max.y + gap));
    const ImVec2 h0 = win->DC.CursorPos;
    const ImRect hRect(h0, h0 + ImVec2(svSize, barH));
    ImGui::InvisibleButton("##nl_hue", ImVec2(svSize, barH));
    if (ImGui::IsItemActive()) {
      h = ImClamp((ImGui::GetIO().MousePos.x - hRect.Min.x) / svSize, 0.0f,
                  0.999f);
      hueMemory[pid] = h;
      ImGui::ColorConvertHSVtoRGB(h, s, v, col[0], col[1], col[2]);
      changed = true;
    }

    static const ImU32 kHues[7] = {
        IM_COL32(255, 0, 0, 255), IM_COL32(255, 255, 0, 255),
        IM_COL32(0, 255, 0, 255), IM_COL32(0, 255, 255, 255),
        IM_COL32(0, 0, 255, 255), IM_COL32(255, 0, 255, 255),
        IM_COL32(255, 0, 0, 255)};
    const float segW = svSize / 6.0f;
    AddRectFilledMultiColorRounded(dl, ImVec2(hRect.Min.x, hRect.Min.y),
                                   ImVec2(hRect.Min.x + segW, hRect.Max.y),
                                   g_gui.frame_inactive.to_im_color(), kHues[0],
                                   kHues[1], kHues[1], kHues[0], 4.0f,
                                   ImDrawFlags_RoundCornersLeft);
    for (int i = 1; i < 5; ++i) {
      dl->AddRectFilledMultiColor(
          ImVec2(hRect.Min.x + static_cast<float>(i) * segW, hRect.Min.y),
          ImVec2(hRect.Min.x + static_cast<float>(i + 1) * segW, hRect.Max.y),
          kHues[i], kHues[i + 1], kHues[i + 1], kHues[i]);
    }
    AddRectFilledMultiColorRounded(
        dl, ImVec2(hRect.Min.x + 5.0f * segW, hRect.Min.y),
        ImVec2(hRect.Max.x, hRect.Max.y), g_gui.frame_inactive.to_im_color(),
        kHues[5], kHues[6], kHues[6], kHues[5], 4.0f,
        ImDrawFlags_RoundCornersRight);

    RenderCircleForHorizontalBar(
        dl, ImVec2(hRect.Min.x + h * svSize, hRect.GetCenter().y), hueCol,
        1.0f);

    if (showAlpha) {
      ImGui::SetCursorScreenPos(ImVec2(p0.x, hRect.Max.y + gap));
      const ImVec2 a0 = win->DC.CursorPos;
      const ImRect aRect(a0, a0 + ImVec2(svSize, barH));
      ImGui::InvisibleButton("##nl_alpha", ImVec2(svSize, barH));
      if (ImGui::IsItemActive()) {
        col[3] = ImClamp((ImGui::GetIO().MousePos.x - aRect.Min.x) / svSize,
                         0.0f, 1.0f);
        changed = true;
      }

      dl->AddRectFilled(aRect.Min, aRect.Max, IM_COL32(18, 22, 32, 255), 3.0f);
      const ImU32 cZero =
          ImGui::ColorConvertFloat4ToU32(ImVec4(col[0], col[1], col[2], 0.0f));
      const ImU32 cFull =
          ImGui::ColorConvertFloat4ToU32(ImVec4(col[0], col[1], col[2], 1.0f));
      AddRectFilledMultiColorRounded(dl, aRect.Min, aRect.Max,
                                     g_gui.frame_inactive.to_im_color(), cZero,
                                     cFull, cFull, cZero, 3.0f);
      dl->AddRect(aRect.Min, aRect.Max, g_gui.border.to_im_color(), 3.0f);

      RenderCircleForHorizontalBar(
          dl, ImVec2(aRect.Min.x + col[3] * svSize, aRect.GetCenter().y), cFull,
          1.0f);
    }

    ImGui::EndPopup();
  }

  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
  return changed;
}

inline bool ColorEdit4(const char *label, float col[4], bool showAlpha = true) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiStyle &style = ImGui::GetStyle();
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const float swatchSz = 18.0f;
  const float rowH = ImMax(swatchSz, labelSize.y);
  const ImVec2 pos = window->DC.CursorPos;

  const ImRect bb(
      ImVec2(pos.x + w - swatchSz, pos.y + (rowH - swatchSz) * 0.5f),
      ImVec2(pos.x + w, pos.y + (rowH - swatchSz) * 0.5f + swatchSz));
  const ImRect total_bb(pos, pos + ImVec2(w, rowH));

  ImGui::ItemSize(total_bb, style.FramePadding.y);
  if (!ImGui::ItemAdd(total_bb, id, &bb))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  char popupName[48];
  std::snprintf(popupName, sizeof(popupName), "##nlcol_%08X", id);
  if (pressed) {
    ImGui::OpenPopup(popupName);
    ImGui::SetNextWindowPos(bb.GetBL() + ImVec2(-140.0f, 4.0f));
  }

  ImDrawList *dl = window->DrawList;
  const ImU32 swatchCol = ImGui::ColorConvertFloat4ToU32(
      ImVec4(col[0], col[1], col[2], showAlpha ? col[3] : 1.0f));
  dl->AddCircleFilled(bb.GetCenter(), swatchSz * 0.5f - 1.0f,
                      IM_COL32(16, 20, 30, 255), 24);
  dl->AddCircleFilled(bb.GetCenter(), swatchSz * 0.5f - 1.0f, swatchCol, 24);
  dl->AddCircle(bb.GetCenter(), swatchSz * 0.5f,
                hovered ? g_gui.text.to_im_color(0.75f)
                        : g_gui.border.to_im_color(1.8f),
                24, 1.2f);

  if (labelEnd > label) {
    dl->AddText(ImVec2(total_bb.Min.x, bb.GetCenter().y - labelSize.y * 0.5f),
                hovered ? g_gui.text.to_im_color()
                        : g_gui.text_disabled.to_im_color(),
                label, labelEnd);
  }

  return ColorPickerPopup(popupName, col, showAlpha);
}

// Inline checkbox row with an adjacent circular color swatch to its left.
inline bool CheckboxWithColor(const char *label, bool *v, float col[4],
                              const char *colId, bool showAlpha = true) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiStyle &style = ImGui::GetStyle();
  const ImGuiID id = window->GetID(label);
  const ImGuiID cid = window->GetID(colId);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);

  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 pillSize(30.0f, 17.0f);
  const float swatchSz = 16.0f;
  const float rowH = ImMax(pillSize.y, labelSize.y);
  const ImVec2 pos = window->DC.CursorPos;

  const ImRect pillBB(
      ImVec2(pos.x + w - pillSize.x, pos.y + (rowH - pillSize.y) * 0.5f),
      ImVec2(pos.x + w, pos.y + (rowH - pillSize.y) * 0.5f + pillSize.y));
  const ImRect swatchBB(
      ImVec2(pillBB.Min.x - 8.0f - swatchSz, pos.y + (rowH - swatchSz) * 0.5f),
      ImVec2(pillBB.Min.x - 8.0f, pos.y + (rowH - swatchSz) * 0.5f + swatchSz));
  const ImRect labelHitBB(pos, ImVec2(swatchBB.Min.x - 4.0f, pos.y + rowH));
  const ImRect totalBB(pos, ImVec2(pos.x + w, pos.y + rowH));

  ImGui::ItemSize(totalBB, style.FramePadding.y);
  if (!ImGui::ItemAdd(totalBB, id))
    return false;

  bool cHov = false, cHeld = false;
  const bool cPress = ImGui::ButtonBehavior(swatchBB, cid, &cHov, &cHeld);

  bool bHov = false, bHeld = false;
  bool pressed = false;
  if (!cHov && !cPress) {
    const ImRect toggleHit(ImVec2(pos.x, pos.y),
                           ImVec2(pos.x + w, pos.y + rowH));
    pressed = ImGui::ButtonBehavior(toggleHit, id, &bHov, &bHeld);
    if (pressed) {
      *v = !(*v);
      ImGui::MarkItemEdited(id);
    }
  }
  (void)labelHitBB;

  static std::unordered_map<ImGuiID, float> values;
  float &anim = values[id];
  anim = ImLerp(anim, *v ? 1.0f : 0.0f, g_gui.AnimRate(0.18f));

  ImDrawList *dl = window->DrawList;
  dl->AddText(ImVec2(totalBB.Min.x, pillBB.GetCenter().y - labelSize.y * 0.5f),
              (*v || bHov) ? g_gui.text.to_im_color()
                           : g_gui.text_disabled.to_im_color(),
              label, labelEnd);

  // Swatch circle
  const ImU32 swatchCol = ImGui::ColorConvertFloat4ToU32(
      ImVec4(col[0], col[1], col[2], showAlpha ? col[3] : 1.0f));
  dl->AddCircleFilled(swatchBB.GetCenter(), swatchSz * 0.5f - 1.0f,
                      IM_COL32(16, 20, 30, 255), 24);
  dl->AddCircleFilled(swatchBB.GetCenter(), swatchSz * 0.5f - 1.0f, swatchCol,
                      24);
  dl->AddCircle(swatchBB.GetCenter(), swatchSz * 0.5f,
                cHov ? g_gui.text.to_im_color(0.75f)
                     : g_gui.border.to_im_color(1.8f),
                24, 1.2f);

  char popupName[48];
  std::snprintf(popupName, sizeof(popupName), "##nlcc_%08X", cid);
  if (cPress) {
    ImGui::OpenPopup(popupName);
    ImGui::SetNextWindowPos(swatchBB.GetBL() + ImVec2(-140.0f, 4.0f));
  }
  ColorPickerPopup(popupName, col, showAlpha);

  // Pill toggle
  dl->AddRectFilled(pillBB.Min, pillBB.Max, g_gui.frame_inactive.to_im_color(),
                    10.0f);
  if (anim > 0.01f) {
    dl->AddRectFilled(pillBB.Min, pillBB.Max,
                      g_gui.frame_active.to_im_color(anim), 10.0f);
  }
  dl->AddRect(pillBB.Min, pillBB.Max, g_gui.border.to_im_color(), 10.0f);
  dl->AddCircleFilled(
      ImVec2(pillBB.Min.x + 8.5f + (13.0f * anim), pillBB.GetCenter().y), 6.5f,
      *v ? g_gui.accent_color.to_im_color() : g_gui.text_disabled.to_im_color(),
      24);

  return pressed;
}

// ---------------------------------------------------------------------------
// Licence countdown
//
// One formatter for the loader footer and the menu rail card, so both count the
// same way and neither drifts. `skew` is serverNow - localNow: expiry is an
// absolute server stamp, so a machine clock that is off would otherwise tick a
// different number than the dashboard shows. The seconds field is deliberate —
// this is the one place the exact remaining time is visible, and a number that
// moves every second reads as a live licence rather than a static label.
//
//   >= 1 day  ->  "13d 04:12:33"
//   <  1 day  ->  "04:12:33"
//   expired   ->  "Expired"
//   no expiry ->  "Lifetime"
// ---------------------------------------------------------------------------
inline std::string FormatRemaining(int64_t expiryUnix, int64_t skew) {
  if (expiryUnix <= 0)
    return "Lifetime";
  const int64_t now = static_cast<int64_t>(std::time(nullptr)) + skew;
  const int64_t rem = expiryUnix - now;
  if (rem <= 0)
    return "Expired";
  const int64_t days = rem / 86400;
  const int64_t hours = (rem % 86400) / 3600;
  const int64_t mins = (rem % 3600) / 60;
  const int64_t secs = rem % 60;
  char buf[48];
  if (days > 0)
    std::snprintf(buf, sizeof(buf), "%lldd %02lld:%02lld:%02lld",
                  static_cast<long long>(days), static_cast<long long>(hours),
                  static_cast<long long>(mins), static_cast<long long>(secs));
  else
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld",
                  static_cast<long long>(hours), static_cast<long long>(mins),
                  static_cast<long long>(secs));
  return buf;
}

// Shortens a label to fit a pixel budget, with a real ellipsis rather than a
// hard clip. The rail card is 118 px of text room and a Discord tag has no
// length limit we control, so this is the difference between a tidy card and
// characters running under the window edge.
inline std::string FitText(const std::string &text, float maxWidth) {
  if (text.empty() || ImGui::CalcTextSize(text.c_str()).x <= maxWidth)
    return text;
  const char *ellipsis = "...";
  const float ellW = ImGui::CalcTextSize(ellipsis).x;
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    std::string next = out + text[i];
    if (ImGui::CalcTextSize(next.c_str()).x + ellW > maxWidth)
      break;
    out = next;
  }
  return out + ellipsis;
}

inline float ShellUserCardHeight(bool hasMeta) {
  return hasMeta ? 70.0f : 52.0f;
}

inline void BeginShell(const char *winName, bool *open, const ImVec2 &size,
                       const char *brandText, const char *userName,
                       bool activeState, bool *masterEnabled,
                       const char *masterTooltip,
                       ImGuiWindowFlags extraFlags = 0, bool lockSize = false,
                       const char *userMeta = nullptr) {
  ImGui::SetNextWindowSize(size, lockSize ? ImGuiCond_Always : ImGuiCond_Once);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::Begin(winName, open,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   extraFlags);

  ImGuiWindow *window = ImGui::GetCurrentWindow();
  ImDrawList *draw = window->DrawList;
  const ImVec2 pos = window->Pos;
  const ImVec2 wsize = window->Size;
  const float rounding = ImGui::GetStyle().WindowRounding;

  g_gui.m_anim = ImLerp(g_gui.m_anim, 1.0f, g_gui.AnimRate(0.11f));

  // Sidebar + topbar + content backdrop matching Neverlose split geometry
  draw->AddRectFilled(pos, pos + ImVec2(170.0f, wsize.y),
                      g_gui.window_bg.to_im_color(0.95f, true), rounding,
                      ImDrawFlags_RoundCornersLeft);
  draw->AddRectFilled(pos + ImVec2(170.0f, 0.0f), pos + ImVec2(wsize.x, 60.0f),
                      g_gui.window_bg.to_im_color(0.97f, true), rounding,
                      ImDrawFlags_RoundCornersTopRight);
  draw->AddRectFilled(pos + ImVec2(170.0f, 60.0f), pos + ImVec2(wsize.x, 61.0f),
                      g_gui.border.to_im_color(1.4f, true));
  draw->AddRectFilled(pos + ImVec2(170.0f, 61.0f), pos + wsize,
                      g_gui.window_bg.to_im_color(0.99f, true), rounding,
                      ImDrawFlags_RoundCornersBottomRight);
  draw->AddLine(pos + ImVec2(170.0f, 0.0f), pos + ImVec2(170.0f, wsize.y),
                g_gui.border.to_im_color(1.2f, true));
  draw->AddRect(pos, pos + wsize, g_gui.border.to_im_color(1.4f, true),
                rounding);

  // Y2K chrome frame: a white lift along the top edge, and a holographic band
  // running violet -> cyan -> magenta across the topbar. Three stops, two
  // quads, so the blend stays smooth without a gradient texture.
  draw->AddLine(pos + ImVec2(rounding, 1.0f),
                pos + ImVec2(wsize.x - rounding, 1.0f),
                IM_COL32(255, 255, 255, 30));
  {
    const float bx0 = pos.x + 171.0f;
    const float bx1 = pos.x + wsize.x - rounding;
    const float by0 = pos.y + 2.0f;
    const float by1 = pos.y + 3.4f;
    const float mid = bx0 + (bx1 - bx0) * 0.46f;
    draw->AddRectFilledMultiColor(
        ImVec2(bx0, by0), ImVec2(mid, by1), IM_COL32(139, 92, 246, 120),
        IM_COL32(0, 240, 255, 54), IM_COL32(0, 240, 255, 54),
        IM_COL32(139, 92, 246, 120));
    draw->AddRectFilledMultiColor(
        ImVec2(mid, by0), ImVec2(bx1, by1), IM_COL32(0, 240, 255, 54),
        IM_COL32(255, 0, 200, 104), IM_COL32(255, 0, 200, 104),
        IM_COL32(0, 240, 255, 54));
  }

  // Brand header: the wordmark render, or the legacy logo+text lockup when no
  // wordmark texture has been bound. The wordmark is 5:1, so it spans the rail
  // width instead of trying to sit beside an icon.
  const int imgAlpha =
      static_cast<int>(ImClamp(ImGui::GetStyle().Alpha, 0.0f, 1.0f) * 255.0f);
  if (g_gui.wordmark_tex != 0 && g_gui.wordmark_aspect > 0.0f) {
    const float markW = 134.0f;
    const float markH = markW / g_gui.wordmark_aspect;
    const ImVec2 markMin(pos.x + (170.0f - markW) * 0.5f,
                         pos.y + 30.0f - markH * 0.5f);
    draw->AddImage(g_gui.wordmark_tex, markMin, markMin + ImVec2(markW, markH),
                   ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                   IM_COL32(255, 255, 255, imgAlpha));
  } else {
    ImFont *brandFont = g_gui.logo_font ? g_gui.logo_font : ImGui::GetFont();
    const ImVec2 brandSz =
        brandFont->CalcTextSizeA(brandFont->FontSize, FLT_MAX, 0.0f, brandText);
    if (g_gui.logo_tex != 0) {
      const float iconSz = 32.0f;
      const float gap = 8.0f;
      const float totalW = iconSz + gap + brandSz.x;
      const float startX = pos.x + (170.0f - totalW) * 0.5f;
      const ImVec2 iconMin(startX, pos.y + 14.0f);
      const ImVec2 iconMax(startX + iconSz, pos.y + 14.0f + iconSz);
      draw->AddImage(g_gui.logo_tex, iconMin, iconMax, ImVec2(0.0f, 0.0f),
                     ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, imgAlpha));
      const float brandX = startX + iconSz + gap;
      const float brandY = pos.y + 14.0f + (iconSz - brandSz.y) * 0.5f;
      draw->AddText(brandFont, brandFont->FontSize,
                    ImVec2(brandX + 1.5f, brandY),
                    g_gui.accent_color.to_im_color(), brandText);
      draw->AddText(brandFont, brandFont->FontSize, ImVec2(brandX, brandY),
                    g_gui.text.to_im_color(), brandText);
    } else {
      const float brandX = pos.x + (170.0f - brandSz.x) * 0.5f;
      const float brandY = pos.y + 18.0f;
      draw->AddText(brandFont, brandFont->FontSize,
                    ImVec2(brandX + 1.5f, brandY),
                    g_gui.accent_color.to_im_color(), brandText);
      draw->AddText(brandFont, brandFont->FontSize, ImVec2(brandX, brandY),
                    g_gui.text.to_im_color(), brandText);
    }
  }

  // Bottom-left user status card
  //
  // The rail is 170 px wide and the text column has 118 px of room. Three lines
  // (name, state, countdown) are 15 px apart and the avatar is centred on that
  // block rather than on the card, which is what made the old layout read as
  // misaligned: a 30 px avatar centred on a 66 px card sat low against a text
  // block that started at the divider and ran past it.
  const float cardH = ShellUserCardHeight(userMeta != nullptr);
  const float textX = 52.0f;
  const float textW = 170.0f - textX - 8.0f;
  draw->AddLine(pos + ImVec2(0.0f, wsize.y - cardH),
                pos + ImVec2(170.0f, wsize.y - cardH),
                g_gui.border.to_im_color(1.4f, true));

  const float lineH = 15.0f;
  const int lineCount = userMeta ? 3 : 2;
  const float blockH = lineH * static_cast<float>(lineCount);
  const float blockTop =
      pos.y + wsize.y - cardH + (cardH - blockH) * 0.5f + 1.0f;
  const ImVec2 avatarCenter(pos.x + 30.0f, blockTop + blockH * 0.5f - 1.0f);
  if (g_gui.logo_tex != 0) {
    const ImVec2 avMin(avatarCenter.x - 15.0f, avatarCenter.y - 15.0f);
    const ImVec2 avMax(avatarCenter.x + 15.0f, avatarCenter.y + 15.0f);
    draw->AddImage(g_gui.logo_tex, avMin, avMax, ImVec2(0.0f, 0.0f),
                   ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, imgAlpha));
  } else {
    draw->AddCircleFilled(avatarCenter, 14.0f, g_gui.frame_active.to_im_color(),
                          24);
    draw->AddCircle(avatarCenter, 14.0f, g_gui.accent_color.to_im_color(0.85f),
                    24, 1.3f);
    const ImVec2 avIconSz = ImGui::CalcTextSize(ICON_FA_USER_SHIELD);
    draw->AddText(avatarCenter - avIconSz * 0.5f,
                  g_gui.accent_color.to_im_color(), ICON_FA_USER_SHIELD);
  }

  const std::string shownName = FitText(userName ? userName : "", textW);
  const float nameY = blockTop;
  const float stateY = blockTop + lineH;
  const float metaY = blockTop + lineH * 2.0f;
  draw->AddText(ImVec2(pos.x + textX, nameY), g_gui.text.to_im_color(),
                shownName.c_str());
  draw->AddText(ImVec2(pos.x + textX, stateY),
                g_gui.text_disabled.to_im_color(), "State: ");
  const ImVec2 stLabelSz = ImGui::CalcTextSize("State: ");
  draw->AddText(
      ImVec2(pos.x + textX + stLabelSz.x, stateY),
      activeState ? g_gui.accent_color.to_im_color()
                  : g_gui.text_disabled.to_im_color(),
      activeState ? "Active" : "Paused");
  if (userMeta)
    draw->AddText(ImVec2(pos.x + textX, metaY),
                  g_gui.text_disabled.to_im_color(0.95f),
                  FitText(userMeta, textW).c_str());

  // Top-right master toggle pill
  if (masterEnabled) {
    ImGui::SetCursorPos(ImVec2(wsize.x - 118.0f, 18.0f));
    ImGui::BeginChild("##master_slot", ImVec2(102.0f, 24.0f),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    Checkbox("Overlay", masterEnabled);
    if (masterTooltip)
      ImGui::SetItemTooltip("%s", masterTooltip);
    ImGui::EndChild();
  }
}

inline void EndShell() {
  ImGui::End();
  ImGui::PopStyleVar();
}

// ---------------------------------------------------------------------------
// Y2K cursor
//
// The OS arrow is hidden for the whole frame and this is drawn in its place, on
// the foreground list so it sits over the launch overlay too. Chrome body: a
// near-white left facet over a lilac body, black outline, magenta and cyan
// ghosts one pixel off each side, and a four-point sparkle by the shoulder.
// The hotspot is the tip, which is why every offset is relative to MousePos.
// ---------------------------------------------------------------------------
inline void DrawY2KCursor(float scale = 0.0f) {
  ImGuiIO &io = ImGui::GetIO();
  ImGui::SetMouseCursor(ImGuiMouseCursor_None);

  const ImVec2 p = io.MousePos;
  if (io.MousePos.x < 0.0f || io.MousePos.y < 0.0f)
    return;

  const float s = (scale > 0.0f) ? scale : g_gui.ui_scale;
  ImDrawList *dl = ImGui::GetForegroundDrawList();
  const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
  const ImVec2 at(p.x, p.y + (down ? 1.0f : 0.0f));

  auto P = [&](float x, float y) { return ImVec2(at.x + x * s, at.y + y * s); };

  // Pointer silhouette, hotspot at the origin.
  const ImVec2 arrow[7] = {P(0.0f, 0.0f),  P(0.0f, 17.0f), P(4.2f, 13.1f),
                           P(6.9f, 19.4f), P(9.6f, 18.2f), P(6.9f, 12.0f),
                           P(11.8f, 12.0f)};
  const ImVec2 facet[3] = {P(0.0f, 0.0f), P(0.0f, 16.6f), P(4.0f, 12.6f)};

  // Chromatic ghosts, then a soft drop shadow.
  ImVec2 magenta[7], cyan[7], shadow[7];
  for (int i = 0; i < 7; ++i) {
    magenta[i] = ImVec2(arrow[i].x - 1.25f * s, arrow[i].y + 0.9f * s);
    cyan[i] = ImVec2(arrow[i].x + 1.25f * s, arrow[i].y + 0.9f * s);
    shadow[i] = ImVec2(arrow[i].x + 1.6f * s, arrow[i].y + 2.2f * s);
  }
  dl->AddConvexPolyFilled(shadow, 7, IM_COL32(0, 0, 0, 70));
  dl->AddConvexPolyFilled(magenta, 7, IM_COL32(255, 0, 200, 130));
  dl->AddConvexPolyFilled(cyan, 7, IM_COL32(0, 240, 255, 130));

  // Body, then the lit facet, then the outline on top of both.
  const ImU32 body =
      down ? IM_COL32(196, 194, 224, 255) : IM_COL32(214, 214, 238, 255);
  dl->AddConvexPolyFilled(arrow, 7, body);
  dl->AddConvexPolyFilled(facet, 3, IM_COL32(252, 252, 255, 255));
  dl->AddPolyline(arrow, 7, IM_COL32(12, 10, 24, 255), ImDrawFlags_Closed,
                  1.25f * s);
  dl->AddPolyline(facet, 3, IM_COL32(12, 10, 24, 96), ImDrawFlags_Closed,
                  0.9f * s);

  // Sparkle at the shoulder — the one piece that says Y2K rather than 1995.
  const ImVec2 sp = P(12.6f, 3.4f);
  const float r = 3.6f * s;
  dl->AddLine(ImVec2(sp.x - r, sp.y), ImVec2(sp.x + r, sp.y),
              IM_COL32(255, 255, 255, 210), 1.0f * s);
  dl->AddLine(ImVec2(sp.x, sp.y - r), ImVec2(sp.x, sp.y + r),
              IM_COL32(255, 255, 255, 210), 1.0f * s);
  dl->AddCircleFilled(sp, 1.5f * s, IM_COL32(255, 214, 255, 235), 12);
}

} // namespace nl
