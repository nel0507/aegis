// loader/loader_ui.hpp — the Solis deck.
//
// Licence-key only. Two shells: a full-bleed activation screen while the key is
// unknown, and the Neverlose shell with sidebar navigation once it is. Pure
// rendering — every intent leaves as an Action and the workers in loader.cpp own
// the side effects.
//
// Layout rule for the whole file: the deck opens at 760x500 and can be dragged
// down to 620x420. Everything below is budgeted for 420 of height, and the
// auth screen drops its footer rather than overflow at that size.
#pragma once

// The deck does ImVec2 arithmetic. The macro must be defined before imgui.h is
// first included anywhere in the translation unit.
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif

#include "imgui.h"
#include "imgui_internal.h"

#include "loader_config.hpp"
#include "loader_state.hpp"
#include "nl_ui.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

namespace lui {

constexpr float kSidebarW = 170.0f;
constexpr float kTopbarH = 61.0f;

enum class Action {
  None,
  Authenticate,
  RetryInit,
  Launch,
  SignOut,
  ClearSavedKey,
  CopyHwid,
  CopyLog,
  ClearLog,
  OpenDataFolder,
  CloudUploadConfig,
  CloudDownloadConfig,
  Minimize,
  Close
};

struct Input {
  solis::Snapshot view;
  std::string *key = nullptr; // licence-key field binding
  solis::Settings *settings = nullptr;
  bool busy = false;
};

struct Output {
  Action action = Action::None;
  bool dragWindow = false;
  bool settingsChanged = false;
};

// ---------------------------------------------------------------------------
// Display faces
//
// nl_ui's brand face is 26 px, right for the payload's brand strip and too small
// for the activation wordmark. Stretching a rasterised glyph softens it, so the
// deck rasterises its own at the two sizes it actually draws.
// ---------------------------------------------------------------------------
inline ImFont *g_display = nullptr;
inline ImFont *g_heading = nullptr;

// ---------------------------------------------------------------------------
// Solis Deck Theme — Obsidian + Electric Violet + Chrome
//
// Applied after nl::ApplyStyle(false) in loader.cpp and ui_smoke.cpp so the
// standalone loader matches the chrome-and-violet ringed-S emblem without
// altering the in-game overlay's palette.
// ---------------------------------------------------------------------------
inline void ApplySolisDeckTheme() {
  nl::g_gui.accent_color = {0.565f, 0.376f, 0.976f, 1.00f}; // #9060F9 electric violet
  nl::g_gui.text = {0.965f, 0.973f, 1.000f, 1.00f};
  nl::g_gui.text_disabled = {0.560f, 0.592f, 0.695f, 1.00f};
  nl::g_gui.border = {0.720f, 0.760f, 0.980f, 0.090f};

  nl::g_gui.window_bg = {0.027f, 0.031f, 0.055f, 1.00f};      // #07080E deep obsidian
  nl::g_gui.group_box_bg = {0.045f, 0.053f, 0.090f, 1.00f};   // #0B0D17 elevated glass
  nl::g_gui.frame_inactive = {0.034f, 0.040f, 0.071f, 1.00f}; // #090A12 recessed input
  nl::g_gui.frame_active = {0.086f, 0.071f, 0.165f, 1.00f};   // #16122A violet-lit active
  nl::g_gui.button = {0.055f, 0.063f, 0.106f, 1.00f};
  nl::g_gui.button_hovered = {0.092f, 0.096f, 0.162f, 1.00f};
  nl::g_gui.button_active = {0.125f, 0.110f, 0.220f, 1.00f};

  ImGuiStyle &style = ImGui::GetStyle();
  style.WindowRounding = 10.0f;
  style.ChildRounding = 8.0f;
  style.FrameRounding = 6.0f;
  style.PopupRounding = 8.0f;

  ImVec4 *c = style.Colors;
  c[ImGuiCol_Text] = nl::g_gui.text.to_vec4(1.0f, false);
  c[ImGuiCol_TextDisabled] = nl::g_gui.text_disabled.to_vec4(1.0f, false);
  c[ImGuiCol_WindowBg] = nl::g_gui.window_bg.to_vec4(1.0f, false);
  c[ImGuiCol_PopupBg] = ImVec4(0.055f, 0.063f, 0.105f, 0.98f);
  c[ImGuiCol_Border] = nl::g_gui.border.to_vec4(1.0f, false);
  c[ImGuiCol_FrameBg] = nl::g_gui.frame_inactive.to_vec4(1.0f, false);
  c[ImGuiCol_FrameBgHovered] = nl::g_gui.frame_active.to_vec4(0.65f, false);
  c[ImGuiCol_FrameBgActive] = nl::g_gui.frame_active.to_vec4(1.0f, false);
  c[ImGuiCol_ScrollbarGrab] = nl::g_gui.accent_color.to_vec4(0.50f, false);
  c[ImGuiCol_ScrollbarGrabHovered] = nl::g_gui.accent_color.to_vec4(0.80f, false);
  c[ImGuiCol_ScrollbarGrabActive] = nl::g_gui.accent_color.to_vec4(1.00f, false);
  c[ImGuiCol_CheckMark] = nl::g_gui.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_Button] = nl::g_gui.button.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonHovered] = nl::g_gui.button_hovered.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonActive] = nl::g_gui.button_active.to_vec4(1.0f, false);
  c[ImGuiCol_Separator] = nl::g_gui.border.to_vec4(1.0f, false);
  c[ImGuiCol_TextSelectedBg] = nl::g_gui.accent_color.to_vec4(0.42f, false);
}

inline void LoadDeckFonts(ImGuiIO &io, float scale = 1.0f) {
  if (!(scale > 0.5f && scale < 4.0f))
    scale = 1.0f;

  ImFontConfig cfg;
  cfg.FontDataOwnedByAtlas = false;
  cfg.OversampleH = 2;
  cfg.OversampleV = 2;
  cfg.PixelSnapH = true;

  g_display = io.Fonts->AddFontFromMemoryTTF(
      const_cast<unsigned char *>(museo900_binary),
      static_cast<int>(sizeof(museo900_binary)), 40.0f * scale, &cfg);
  g_heading = io.Fonts->AddFontFromMemoryTTF(
      const_cast<unsigned char *>(museo900_binary),
      static_cast<int>(sizeof(museo900_binary)), 18.0f * scale, &cfg);
}

namespace detail {

inline float Gutter() { return 16.0f; }

inline float ContentWidth() { return ImGui::GetContentRegionAvail().x; }

// Truncate to fit a pixel budget. HWIDs are 40+ chars of SID and were being
// clipped mid-glyph by the frame edge.
inline std::string Fit(const std::string &text, float widthPx) {
  if (ImGui::CalcTextSize(text.c_str()).x <= widthPx)
    return text;
  std::string out = text;
  while (out.size() > 3 &&
         ImGui::CalcTextSize((out + "...").c_str()).x > widthPx)
    out.pop_back();
  return out + "...";
}

// SLS-7C41-90AE-2DD3-B186 -> SLS-****-****-****-B186
//
// The raw key is a credential and the deck never holds it: only the first and
// last groups stay legible, which is enough for a user to recognise which key
// they are on and useless to anyone reading over a shoulder.
inline std::string MaskKey(const std::string &key) {
  if (key.empty())
    return std::string();
  std::vector<std::string> parts;
  std::string cur;
  for (char c : key) {
    if (c == '-') {
      parts.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  parts.push_back(cur);

  if (parts.size() < 3) {
    if (key.size() <= 4)
      return std::string(key.size(), '*');
    return key.substr(0, 2) + std::string(key.size() - 4, '*') +
           key.substr(key.size() - 2);
  }
  for (size_t i = 1; i + 1 < parts.size(); ++i)
    parts[i] = std::string(parts[i].size(), '*');

  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i)
      out += '-';
    out += parts[i];
  }
  return out;
}

// Remaining licence time, formatted exactly like the dashboard's fmtDur so the
// two never disagree about a string. `skew` is serverNow - localNow: the expiry
// is a server timestamp, so subtracting the local clock alone made the deck
// drift away from the dashboard whenever the machine clock was off.
inline std::string Expiry(int64_t unixSec, int64_t skew) {
  if (unixSec <= 0)
    return "Lifetime";
  const int64_t now = static_cast<int64_t>(std::time(nullptr)) + skew;
  if (unixSec <= now)
    return "Expired";
  const int64_t rem = unixSec - now;
  const int64_t days = rem / 86400;
  const int64_t hours = (rem % 86400) / 3600;
  const int64_t mins = (rem % 3600) / 60;
  char buf[64];
  if (days > 0) {
    if (hours > 0)
      std::snprintf(buf, sizeof(buf), "%lldd %lldh",
                    static_cast<long long>(days),
                    static_cast<long long>(hours));
    else
      std::snprintf(buf, sizeof(buf), "%lldd", static_cast<long long>(days));
  } else if (hours > 0) {
    if (mins > 0)
      std::snprintf(buf, sizeof(buf), "%lldh %lldm",
                    static_cast<long long>(hours),
                    static_cast<long long>(mins));
    else
      std::snprintf(buf, sizeof(buf), "%lldh", static_cast<long long>(hours));
  } else {
    std::snprintf(buf, sizeof(buf), "%lldm", static_cast<long long>(mins));
  }
  return buf;
}

// ---------------------------------------------------------------------------
// Small drawing primitives
// ---------------------------------------------------------------------------

// Per-id animation clock. ImGui is immediate mode, so every eased value needs a
// home that outlives the frame; one map keyed by widget id is cheaper than a
// member on every call site.
inline float &Anim(ImGuiID id) {
  static std::unordered_map<ImGuiID, float> values;
  return values[id];
}

// Smooth hardware-interpolated rounded gradient rectangle via vertex recolor.
// Works cleanly over any background with full ImGui anti-aliasing and zero
// corner-mask artifacts.
inline void AddRoundedGradient(ImDrawList *draw, const ImVec2 &mn,
                               const ImVec2 &mx, float rounding, ImU32 colTL,
                               ImU32 colTR, ImU32 colBR, ImU32 colBL,
                               ImDrawFlags flags = ImDrawFlags_RoundCornersAll) {
  const int vtxStart = draw->VtxBuffer.Size;
  draw->AddRectFilled(mn, mx, IM_COL32(255, 255, 255, 255), rounding, flags);
  const int vtxEnd = draw->VtxBuffer.Size;
  const float invW = (mx.x > mn.x) ? 1.0f / (mx.x - mn.x) : 0.0f;
  const float invH = (mx.y > mn.y) ? 1.0f / (mx.y - mn.y) : 0.0f;
  const ImVec4 cTL = ImGui::ColorConvertU32ToFloat4(colTL);
  const ImVec4 cTR = ImGui::ColorConvertU32ToFloat4(colTR);
  const ImVec4 cBR = ImGui::ColorConvertU32ToFloat4(colBR);
  const ImVec4 cBL = ImGui::ColorConvertU32ToFloat4(colBL);
  for (int i = vtxStart; i < vtxEnd; ++i) {
    ImDrawVert &v = draw->VtxBuffer[i];
    const float u = ImClamp((v.pos.x - mn.x) * invW, 0.0f, 1.0f);
    const float t = ImClamp((v.pos.y - mn.y) * invH, 0.0f, 1.0f);
    const float rTop = cTL.x + (cTR.x - cTL.x) * u;
    const float gTop = cTL.y + (cTR.y - cTL.y) * u;
    const float bTop = cTL.z + (cTR.z - cTL.z) * u;
    const float aTop = cTL.w + (cTR.w - cTL.w) * u;
    const float rBot = cBL.x + (cBR.x - cBL.x) * u;
    const float gBot = cBL.y + (cBR.y - cBL.y) * u;
    const float bBot = cBL.z + (cBR.z - cBL.z) * u;
    const float aBot = cBL.w + (cBR.w - cBL.w) * u;
    const float aVert = ((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    v.col = ImGui::ColorConvertFloat4ToU32(
        ImVec4(rTop + (rBot - rTop) * t, gTop + (gBot - gTop) * t,
               bTop + (bBot - bTop) * t, (aTop + (aBot - aTop) * t) * aVert));
  }
}

// Horizontal luminous accent hairline (fades to transparent at both ends).
inline void AddShimmerLine(ImDrawList *draw, float x0, float x1, float y,
                           float alpha = 1.0f) {
  const float ga = ImGui::GetStyle().Alpha * alpha;
  const float mid = (x0 + x1) * 0.5f;
  const ImU32 cEdge = IM_COL32(139, 92, 246, 0);
  const ImU32 cMid =
      IM_COL32(196, 168, 255, static_cast<int>(155.0f * ga));
  draw->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(mid, y + 1.5f), cEdge,
                                cMid, cMid, cEdge);
  draw->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(x1, y + 1.5f), cMid,
                                cEdge, cEdge, cMid);
}

inline float TrackedWidth(const char *text, float tracking) {
  float w = 0.0f;
  for (const char *p = text; *p; ++p) {
    const char buf[2] = {*p, 0};
    w += ImGui::CalcTextSize(buf).x + tracking;
  }
  return w > 0.0f ? w - tracking : 0.0f;
}

inline void TrackedText(ImDrawList *draw, ImVec2 pos, ImU32 col, const char *text,
                        float tracking) {
  for (const char *p = text; *p; ++p) {
    const char buf[2] = {*p, 0};
    draw->AddText(pos, col, buf);
    pos.x += ImGui::CalcTextSize(buf).x + tracking;
  }
}

// Open arc on a faint track. The progress bar cannot show "working" for a stage
// that has no measurable progress, which is every stage before a byte arrives.
inline void Spinner(const ImVec2 &center, float radius, ImU32 col,
                    float thickness = 2.0f) {
  ImDrawList *draw = ImGui::GetWindowDrawList();
  draw->AddCircle(center, radius, IM_COL32(255, 255, 255, 22), 32, thickness);

  const float t = static_cast<float>(ImGui::GetTime());
  const float a0 = t * 5.2f;
  const float span = 4.4f;
  draw->PathClear();
  const int segs = 22;
  for (int i = 0; i <= segs; ++i) {
    const float a = a0 + span * (static_cast<float>(i) / segs);
    draw->PathLineTo(ImVec2(center.x + std::cos(a) * radius,
                            center.y + std::sin(a) * radius));
  }
  draw->PathStroke(col, 0, thickness);
}

// Determinable progress: gradient bar with a glowing leading edge.
inline void ProgressBar(const ImVec2 &p, float w, float h, float frac) {
  ImDrawList *draw = ImGui::GetWindowDrawList();
  const float r = h * 0.5f;
  draw->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                      nl::g_gui.frame_inactive.to_im_color(), r);
  draw->AddRect(p, ImVec2(p.x + w, p.y + h), nl::g_gui.border.to_im_color(), r);
  frac = ImClamp(frac, 0.0f, 1.0f);
  if (frac <= 0.0f)
    return;
  const float fw = ImMax(h, w * frac);
  const float ga = ImGui::GetStyle().Alpha;
  const ImU32 cL = IM_COL32(0x6D, 0x28, 0xD9, static_cast<int>(255 * ga));
  const ImU32 cR = IM_COL32(0xC0, 0x84, 0xFC, static_cast<int>(255 * ga));
  AddRoundedGradient(draw, p, ImVec2(p.x + fw, p.y + h), r, cL, cR, cR, cL);
  draw->AddRectFilled(ImVec2(p.x + fw - h * 0.8f, p.y),
                      ImVec2(p.x + fw, p.y + h),
                      IM_COL32(255, 255, 255, static_cast<int>(85 * ga)), r);
}

// Indeterminate progress: a luminous gradient segment sweeping the track.
inline void SweepBar(const ImVec2 &p, float w, float h) {
  ImDrawList *draw = ImGui::GetWindowDrawList();
  const float r = h * 0.5f;
  draw->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                      nl::g_gui.frame_inactive.to_im_color(), r);
  const float t = std::fmod(static_cast<float>(ImGui::GetTime()) * 0.62f, 1.0f);
  const float seg = ImMax(h * 2.0f, w * 0.34f);
  const float x = p.x - seg + (w + seg) * t;
  const float ga = ImGui::GetStyle().Alpha;
  const ImU32 cL = IM_COL32(0x7C, 0x3A, 0xED, static_cast<int>(235 * ga));
  const ImU32 cR = IM_COL32(0xC0, 0x84, 0xFC, static_cast<int>(235 * ga));
  draw->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
  AddRoundedGradient(draw, ImVec2(x, p.y), ImVec2(x + seg, p.y + h), r, cL, cR,
                     cR, cL);
  draw->PopClipRect();
}

inline bool TitleButton(const char *icon, const ImVec2 &pos, bool danger) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  const ImGuiID id = window->GetID(icon);
  const ImVec2 size(26.0f, 26.0f);
  const ImRect bb(pos, pos + size);
  ImGui::ItemSize(bb);
  ImGui::ItemAdd(bb, id);
  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  ImDrawList *draw = window->DrawList;
  if (hovered) {
    const ImU32 bg = danger ? IM_COL32(0xE0, 0x3B, 0x3B, held ? 220 : 150)
                            : nl::g_gui.frame_active.to_im_color(0.9f);
    draw->AddRectFilled(bb.Min, bb.Max, bg, 5.0f);
  }
  const ImVec2 ts = ImGui::CalcTextSize(icon);
  draw->AddText(bb.GetCenter() - ts * 0.5f,
                hovered ? nl::g_gui.text.to_im_color()
                        : nl::g_gui.text_disabled.to_im_color(),
                icon);
  return pressed;
}

inline void DrawTitleButtons(const ImVec2 &size, Output &out) {
  if (TitleButton(ICON_FA_WINDOW_MINIMIZE, ImVec2(size.x - 74.0f, 12.0f), false))
    out.action = Action::Minimize;
  if (TitleButton(ICON_FA_TIMES, ImVec2(size.x - 42.0f, 12.0f), true))
    out.action = Action::Close;
}

// Styled single-line input matching the deck's frames with optional leading
// glyph and animated violet focus ring.
inline bool Field(const char *id, const char *hint, std::string *value,
                  ImGuiInputTextFlags extra = 0, float width = -1.0f,
                  float padY = 11.0f, const char *leadingIcon = nullptr) {
  if (!value)
    return false;
  if (value->capacity() < 96)
    value->reserve(96);
  const float padX = leadingIcon ? 36.0f : 13.0f;
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, padY));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, nl::g_gui.frame_inactive.to_vec4());
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                        nl::g_gui.frame_active.to_vec4(0.55f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
                        nl::g_gui.frame_active.to_vec4(0.85f));
  ImGui::PushStyleColor(ImGuiCol_Border, nl::g_gui.border.to_vec4(1.6f));
  ImGui::SetNextItemWidth(width);
  const bool edited = ImGui::InputTextWithHint(
      id, hint, const_cast<char *>(value->c_str()),
      static_cast<size_t>(value->capacity() + 1),
      extra | ImGuiInputTextFlags_CallbackResize,
      [](ImGuiInputTextCallbackData *data) -> int {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
          auto *str = static_cast<std::string *>(data->UserData);
          str->resize(static_cast<size_t>(data->BufTextLen));
          data->Buf = const_cast<char *>(str->c_str());
        }
        return 0;
      },
      value);
  const ImVec2 mn = ImGui::GetItemRectMin();
  const ImVec2 mx = ImGui::GetItemRectMax();
  const bool active = ImGui::IsItemActive();
  const bool hovered = ImGui::IsItemHovered();
  ImDrawList *draw = ImGui::GetWindowDrawList();
  if (active) {
    draw->AddRect(mn - ImVec2(1.0f, 1.0f), mx + ImVec2(1.0f, 1.0f),
                  nl::g_gui.accent_color.to_im_color(0.26f), 8.0f, 0, 2.0f);
    draw->AddRect(mn, mx, nl::g_gui.accent_color.to_im_color(0.82f), 7.0f, 0,
                  1.2f);
  } else if (hovered) {
    draw->AddRect(mn, mx, nl::g_gui.accent_color.to_im_color(0.32f), 7.0f, 0,
                  1.0f);
  }
  if (leadingIcon) {
    const ImVec2 isz = ImGui::CalcTextSize(leadingIcon);
    const float cy = (mn.y + mx.y) * 0.5f;
    draw->AddText(ImVec2(mn.x + 13.0f, cy - isz.y * 0.5f),
                  active ? nl::g_gui.accent_color.to_im_color(0.95f)
                         : nl::g_gui.text_disabled.to_im_color(0.80f),
                  leadingIcon);
  }
  ImGui::PopStyleColor(4);
  ImGui::PopStyleVar(3);
  return edited;
}

// The deck's flagship call to action: violet-to-orchid hardware gradient,
// subtle outer aura when armed, specular top hairline, optional leading glyph.
inline bool PrimaryButton(const char *label, const ImVec2 &size,
                          bool enabled = true, const char *icon = nullptr) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiStyle &style = ImGui::GetStyle();
  const ImGuiID id = window->GetID(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, nullptr, false);
  const ImVec2 iconSize = icon ? ImGui::CalcTextSize(icon) : ImVec2(0.0f, 0.0f);
  const float gap = icon ? 8.0f : 0.0f;
  const ImVec2 pos = window->DC.CursorPos;
  const ImRect bb(pos, pos + size);
  ImGui::ItemSize(size, style.FramePadding.y);
  if (!ImGui::ItemAdd(bb, id))
    return false;

  bool hovered = false, held = false;
  const bool pressed =
      enabled && ImGui::ButtonBehavior(bb, id, &hovered, &held);

  float &h = Anim(id);
  h = ImLerp(h, enabled && (held && hovered) ? 1.0f
                 : enabled && hovered      ? 0.65f
                                           : 0.0f,
             nl::g_gui.AnimRate(0.20f));

  ImDrawList *draw = window->DrawList;
  const float r = 7.0f;
  const float ga = ImGui::GetStyle().Alpha;

  if (enabled) {
    // Soft ambient violet aura beneath the armed CTA.
    const int glowA = static_cast<int>((22.0f + 24.0f * h) * ga);
    draw->AddRect(bb.Min - ImVec2(1.5f, 1.5f), bb.Max + ImVec2(1.5f, 1.5f),
                  IM_COL32(156, 102, 255, glowA), r + 1.5f, 0, 2.5f);

    const ImU32 cTL = IM_COL32(0x6D, 0x28, 0xD9, static_cast<int>(248 * ga));
    const ImU32 cTR = IM_COL32(0x9D, 0x4E, 0xDD, static_cast<int>(248 * ga));
    const ImU32 cBR = IM_COL32(0x8B, 0x3D, 0xCF, static_cast<int>(248 * ga));
    const ImU32 cBL = IM_COL32(0x5B, 0x21, 0xB6, static_cast<int>(248 * ga));
    AddRoundedGradient(draw, bb.Min, bb.Max, r, cTL, cTR, cBR, cBL);

    if (h > 0.01f) {
      draw->AddRectFilled(
          bb.Min, bb.Max,
          IM_COL32(255, 255, 255, static_cast<int>(28.0f * h * ga)), r);
    }
    // Crisp specular glass edge along top.
    draw->AddRectFilled(
        ImVec2(bb.Min.x + 6.0f, bb.Min.y + 1.0f),
        ImVec2(bb.Max.x - 6.0f, bb.Min.y + 2.0f),
        IM_COL32(255, 255, 255, static_cast<int>((62.0f + 28.0f * h) * ga)),
        1.0f);
    draw->AddRect(bb.Min, bb.Max,
                  IM_COL32(216, 180, 254, static_cast<int>(92 * ga)), r);
  } else {
    const ImU32 cTop = IM_COL32(22, 25, 42, static_cast<int>(220 * ga));
    const ImU32 cBot = IM_COL32(16, 18, 32, static_cast<int>(220 * ga));
    AddRoundedGradient(draw, bb.Min, bb.Max, r, cTop, cTop, cBot, cBot);
    draw->AddRect(bb.Min, bb.Max, nl::g_gui.border.to_im_color(1.2f), r);
  }

  const float totalW = iconSize.x + gap + labelSize.x;
  const float startX = bb.GetCenter().x - totalW * 0.5f;
  const float cy = bb.GetCenter().y;
  const ImU32 txtCol =
      IM_COL32(255, 255, 255, static_cast<int>((enabled ? 255.0f : 112.0f) * ga));
  if (icon) {
    draw->AddText(ImVec2(startX, cy - iconSize.y * 0.5f), txtCol, icon);
  }
  draw->AddText(ImVec2(startX + iconSize.x + gap, cy - labelSize.y * 0.5f),
                txtCol, label);
  return pressed;
}

// Quiet secondary button: dark chip, hairline border, optional leading glyph.
inline bool GhostButton(const char *label, const char *icon, const ImVec2 &size) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return false;

  const ImGuiStyle &style = ImGui::GetStyle();
  const ImGuiID id = window->GetID(label);
  const char *labelEnd = ImGui::FindRenderedTextEnd(label);
  const ImVec2 labelSize = ImGui::CalcTextSize(label, labelEnd, false);
  const ImVec2 iconSize = icon ? ImGui::CalcTextSize(icon) : ImVec2(0.0f, 0.0f);
  const float gap = (icon && labelEnd > label) ? 7.0f : 0.0f;
  const ImVec2 pos = window->DC.CursorPos;
  const ImRect bb(pos, pos + size);
  ImGui::ItemSize(size, style.FramePadding.y);
  if (!ImGui::ItemAdd(bb, id))
    return false;

  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

  float &h = Anim(id);
  h = ImLerp(h, (held && hovered) ? 1.0f : (hovered ? 0.6f : 0.0f),
             nl::g_gui.AnimRate(0.20f));

  ImDrawList *draw = window->DrawList;
  draw->AddRectFilled(bb.Min, bb.Max,
                      hovered ? nl::g_gui.button_hovered.to_im_color()
                              : nl::g_gui.button.to_im_color(),
                      5.0f);
  draw->AddRect(bb.Min, bb.Max, nl::g_gui.border.to_im_color(1.8f), 5.0f);

  const float totalW = iconSize.x + gap + labelSize.x;
  const float startX = bb.GetCenter().x - totalW * 0.5f;
  const float cy = bb.GetCenter().y;
  if (icon) {
    draw->AddText(ImVec2(startX, cy - iconSize.y * 0.5f),
                  nl::g_gui.accent_color.to_im_color(0.9f), icon);
  }
  if (labelEnd > label) {
    draw->AddText(ImVec2(startX + iconSize.x + gap, cy - labelSize.y * 0.5f),
                  (hovered ? nl::g_gui.text : nl::g_gui.text_disabled)
                      .to_im_color(),
                  label, labelEnd);
  }
  (void)h;
  return pressed;
}

inline void ErrorText(const std::string &err) {
  if (err.empty())
    return;
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.42f, 0.44f, 1.0f));
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(err.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

inline void Row(const char *label, const std::string &value) {
  ImGui::TextDisabled("%s", label);
  ImGui::SameLine(112.0f);
  ImGui::TextUnformatted(value.c_str());
}

// A headline number: glass gradient card, glowing corner badge, accent trim.
inline void StatCard(const char *caption, const std::string &value,
                     const char *icon, const ImVec2 &size, bool accent) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  const ImVec2 p = window->DC.CursorPos;
  const ImRect bb(p, p + size);
  ImGui::ItemSize(bb);
  ImGui::ItemAdd(bb, 0);

  ImDrawList *draw = window->DrawList;
  const float ga = ImGui::GetStyle().Alpha;
  const ImU32 cTop = accent
                         ? IM_COL32(22, 18, 42, static_cast<int>(245 * ga))
                         : IM_COL32(16, 19, 32, static_cast<int>(240 * ga));
  const ImU32 cBot = IM_COL32(10, 12, 22, static_cast<int>(245 * ga));
  AddRoundedGradient(draw, bb.Min, bb.Max, 8.0f, cTop, cTop, cBot, cBot);
  draw->AddRect(bb.Min, bb.Max,
                accent ? nl::g_gui.accent_color.to_im_color(0.32f)
                       : nl::g_gui.border.to_im_color(1.25f),
                8.0f);
  if (accent) {
    draw->AddRectFilled(ImVec2(bb.Min.x + 12.0f, bb.Min.y),
                        ImVec2(bb.Max.x - 12.0f, bb.Min.y + 1.5f),
                        nl::g_gui.accent_color.to_im_color(0.75f), 1.0f);
  }

  draw->AddText(ImVec2(p.x + 14.0f, p.y + 12.0f),
                nl::g_gui.text_disabled.to_im_color(0.92f), caption);
  if (icon) {
    const float badgeSz = 24.0f;
    const ImVec2 bMin(bb.Max.x - badgeSz - 11.0f, p.y + 9.0f);
    const ImVec2 bMax(bMin.x + badgeSz, bMin.y + badgeSz);
    draw->AddRectFilled(bMin, bMax,
                        nl::g_gui.accent_color.to_im_color(accent ? 0.22f : 0.12f),
                        6.0f);
    draw->AddRect(bMin, bMax,
                  nl::g_gui.accent_color.to_im_color(accent ? 0.45f : 0.24f),
                  6.0f);
    const ImVec2 isz = ImGui::CalcTextSize(icon);
    draw->AddText(ImVec2((bMin.x + bMax.x - isz.x) * 0.5f,
                         (bMin.y + bMax.y - isz.y) * 0.5f),
                  accent ? IM_COL32(216, 180, 254, static_cast<int>(255 * ga))
                         : nl::g_gui.accent_color.to_im_color(0.88f),
                  icon);
  }

  ImFont *font = g_heading ? g_heading : ImGui::GetFont();
  const float sizePx = font->FontSize;
  draw->AddText(font, sizePx, ImVec2(p.x + 14.0f, bb.Max.y - sizePx - 11.0f),
                nl::g_gui.text.to_im_color(accent ? 1.0f : 0.94f),
                value.c_str());
}

// Status chip for the top bar: emerald for ready/injected, amber for waiting.
inline void StatusPill(ImDrawList *draw, const ImVec2 &rightCenter,
                       const char *text, bool good) {
  const ImVec2 ts = ImGui::CalcTextSize(text);
  const float h = 23.0f;
  const float w = ts.x + 30.0f;
  const ImVec2 mn(rightCenter.x - w, rightCenter.y - h * 0.5f);
  const ImVec2 mx(rightCenter.x, rightCenter.y + h * 0.5f);
  const ImU32 dot = good ? IM_COL32(0x34, 0xD3, 0x99, 255)
                         : IM_COL32(0xF5, 0x9E, 0x0B, 255);
  const ImU32 bg = good ? IM_COL32(0x10, 0xB9, 0x81, 28)
                        : IM_COL32(0xF5, 0x9E, 0x0B, 26);
  const ImU32 bd = good ? IM_COL32(0x34, 0xD3, 0x99, 88)
                        : IM_COL32(0xF5, 0x9E, 0x0B, 85);
  draw->AddRectFilled(mn, mx, bg, h * 0.5f);
  draw->AddRect(mn, mx, bd, h * 0.5f);
  draw->AddCircleFilled(ImVec2(mn.x + 12.0f, rightCenter.y), 3.2f, dot, 16);
  draw->AddText(ImVec2(mn.x + 20.0f, rightCenter.y - ts.y * 0.5f),
                good ? IM_COL32(0xD1, 0xFA, 0xE5, 240)
                     : IM_COL32(0xFE, 0xF3, 0xC7, 235),
                text);
}

} // namespace detail

// ---------------------------------------------------------------------------
// Activation shell
// ---------------------------------------------------------------------------
namespace detail {

inline void BeginAuthShell(const ImVec2 &size) {
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(size, ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::Begin("##solis_auth", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoScrollbar |
                   ImGuiWindowFlags_NoScrollWithMouse);
}

inline void EndAuthShell() {
  ImGui::End();
  ImGui::PopStyleVar();
}

inline void AuthBackdrop(const ImVec2 &size) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  ImDrawList *draw = window->DrawList;
  const ImVec2 pos = window->Pos;
  const float rounding = ImGui::GetStyle().WindowRounding;

  // Deep obsidian base with smooth hardware-interpolated violet aurora wash
  // along the top edge — zero stepped concentric banding.
  const ImU32 cTopL = IM_COL32(18, 12, 38, 255);
  const ImU32 cTopR = IM_COL32(28, 15, 52, 255);
  const ImU32 cBase = nl::g_gui.window_bg.to_im_color(1.0f, false);
  AddRoundedGradient(draw, pos, pos + size, rounding, cTopL, cTopR, cBase,
                     cBase);

  // Secondary focused violet glow behind the upper-center card using smooth
  // split vertex gradients (two meeting quads, completely band-free).
  const float midX = pos.x + size.x * 0.5f;
  const float glowH = size.y * 0.58f;
  const ImU32 cGlowCenter = IM_COL32(139, 92, 246, 36);
  const ImU32 cGlowZero = IM_COL32(139, 92, 246, 0);
  draw->AddRectFilledMultiColor(pos, ImVec2(midX, pos.y + glowH), cGlowZero,
                                cGlowCenter, cGlowZero, cGlowZero);
  draw->AddRectFilledMultiColor(ImVec2(midX, pos.y),
                                ImVec2(pos.x + size.x, pos.y + glowH),
                                cGlowCenter, cGlowZero, cGlowZero, cGlowZero);

  // Subtle architectural dot matrix across the upper backdrop.
  const float step = 28.0f;
  for (float gy = pos.y + 48.0f; gy < pos.y + size.y * 0.62f; gy += step) {
    const float fadeY =
        1.0f - ImClamp((gy - (pos.y + 48.0f)) / (size.y * 0.55f), 0.0f, 1.0f);
    const int a = static_cast<int>(20.0f * fadeY);
    if (a <= 2)
      continue;
    const ImU32 dotCol = IM_COL32(180, 165, 255, a);
    for (float gx = pos.x + 28.0f; gx < pos.x + size.x - 20.0f; gx += step)
      draw->AddRectFilled(ImVec2(gx, gy), ImVec2(gx + 1.5f, gy + 1.5f), dotCol);
  }

  // Top edge violet-chrome shimmer accent.
  AddShimmerLine(draw, pos.x + 36.0f, pos.x + size.x - 36.0f, pos.y + 1.0f,
                 1.0f);

  draw->AddRect(pos, pos + size, nl::g_gui.border.to_im_color(1.5f, false),
                rounding);
}

// What the panel says about the current stage, in the user's terms.
inline const char *StageHeadline(const solis::Snapshot &v) {
  switch (v.stage) {
  case solis::Stage::Connecting: return "Connecting to Solis";
  case solis::Stage::SelfUpdating: return "Updating the loader";
  case solis::Stage::Authenticating: return "Verifying your license";
  case solis::Stage::UpdatingPayload: return "Updating the client";
  case solis::Stage::ReadyToLaunch:
    return v.gameRunning ? "Ready to launch" : "Waiting for the game";
  case solis::Stage::Launching: return "Launching the client";
  case solis::Stage::Running: return "Client running";
  case solis::Stage::FatalError:
    return v.authed ? "Client sync failed" : "Connection problem";
  default: return "Awaiting license key";
  }
}

inline std::string StageDetail(const solis::Snapshot &v) {
  if (!v.errorMsg.empty())
    return v.errorMsg;
  switch (v.stage) {
  case solis::Stage::Connecting:
    return v.status.empty() ? "Contacting the auth server." : v.status;
  case solis::Stage::SelfUpdating:
    return v.status.empty() ? "Downloading a newer loader." : v.status;
  case solis::Stage::Authenticating:
    return "Checking the key and binding this machine.";
  case solis::Stage::UpdatingPayload:
    return v.status.empty() ? "Fetching client_runtime.exe." : v.status;
  case solis::Stage::ReadyToLaunch:
    return v.gameRunning
               ? std::string(loader_cfg::kTargetProcessA) +
                     " detected. The client injects on launch."
               : std::string("Start ") + loader_cfg::kTargetProcessA +
                     " to enable the launch button.";
  case solis::Stage::Running:
    return "Handed off to client_runtime.exe.";
  case solis::Stage::Launching:
    return v.status.empty() ? "Preparing the client process."
                            : v.status;
  case solis::Stage::FatalError:
    return v.retrySecondsLeft > 0
               ? "Retrying in " + std::to_string(v.retrySecondsLeft) + "s."
               : "Retry when the connection is back.";
  default:
    return "Enter your license key to continue.";
  }
}

inline bool StageIsGood(const solis::Snapshot &v) {
  return v.stage == solis::Stage::ReadyToLaunch ||
         v.stage == solis::Stage::Running;
}

// The activation screen. `slide` is the entrance offset from Render's page
// transition; the whole block moves and fades as one unit so the form never
// assembles itself piecemeal.
inline void AuthPage(Input &in, Output &out, const ImVec2 &size, float slide) {
  const solis::Snapshot &v = in.view;
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  ImDrawList *draw = window->DrawList;
  const ImVec2 wp = window->Pos;
  const float ga = ImGui::GetStyle().Alpha;

  const float cardOuterW = ImMin(444.0f, size.x - 64.0f);
  const float padX = 28.0f;
  const float cardW = cardOuterW - padX * 2.0f;
  const float cardX = wp.x + (size.x - cardOuterW) * 0.5f;
  const float x0 = cardX + padX;

  // The card is sized from the content, not the window. Everything below lays
  // out downward from `y`, so the height is the block's own height plus the
  // status zone that may appear under the form. A fixed card left 70 px of
  // empty glass under the checkbox in the idle state.
  auto wrappedH = [](const char *t, float w) {
    return t ? ImGui::CalcTextSize(t, nullptr, false, w).y : 0.0f;
  };
  float statusH = 0.0f;
  if (!v.restoringSession) {
    if (in.busy) {
      statusH = 20.0f;
    } else if (!v.errorMsg.empty()) {
      statusH = wrappedH(v.errorMsg.c_str(), cardW);
      if (v.hwidMismatch && !v.hwid.empty())
        statusH += 34.0f;
    } else if (v.retrySecondsLeft > 0) {
      statusH = 20.0f;
      if (!v.errorMsg.empty())
        statusH += wrappedH(v.errorMsg.c_str(), cardW) + 4.0f;
    } else if (v.stage == solis::Stage::FatalError) {
      statusH = 30.0f;
    }
  }
  const float contentBase = (size.y >= 470.0f) ? 232.0f : 216.0f;
  const float cardH = contentBase + statusH + (size.y >= 470.0f ? 28.0f : 24.0f);
  const float cardY =
      wp.y + ImMax(34.0f, (size.y - cardH) * 0.5f - (size.y >= 470.0f ? 4.0f : 0.0f)) +
      slide;

  // --- Frosted Obsidian Glass Card ----------------------------------------
  const ImVec2 cMin(cardX, cardY);
  const ImVec2 cMax(cardX + cardOuterW, cardY + cardH);
  // Subtle ambient drop glow behind card
  draw->AddRect(cMin - ImVec2(1.0f, 1.0f), cMax + ImVec2(1.0f, 1.0f),
                IM_COL32(139, 92, 246, static_cast<int>(28 * ga)), 13.0f, 0,
                2.0f);
  AddRoundedGradient(draw, cMin, cMax, 12.0f,
                     IM_COL32(17, 19, 34, static_cast<int>(238 * ga)),
                     IM_COL32(21, 18, 40, static_cast<int>(238 * ga)),
                     IM_COL32(11, 13, 24, static_cast<int>(244 * ga)),
                     IM_COL32(10, 12, 22, static_cast<int>(244 * ga)));
  draw->AddRect(cMin, cMax,
                IM_COL32(178, 168, 245, static_cast<int>(38 * ga)), 12.0f);
  AddShimmerLine(draw, cMin.x + 24.0f, cMax.x - 24.0f, cMin.y + 0.5f, 0.85f);

  float y = cardY + (size.y >= 470.0f ? 26.0f : 20.0f);

  const bool restoring = v.restoringSession;

  // --- Wordmark -----------------------------------------------------------
  // One image, alone, above the form. No emblem beside it and no tagline under
  // it: the card is the key field, and the mark is the only thing that has to
  // read before it.
  {
    const float markH = (size.y >= 470.0f) ? 42.0f : 36.0f;
    const float markW = (nl::g_gui.wordmark_aspect > 0.0f)
                            ? markH * nl::g_gui.wordmark_aspect
                            : 0.0f;
    if (markW > 0.0f && nl::g_gui.wordmark_tex != 0) {
      const ImVec2 markMin(x0 + (cardW - markW) * 0.5f, y);
      draw->AddImage(nl::g_gui.wordmark_tex, markMin,
                     markMin + ImVec2(markW, markH), ImVec2(0.0f, 0.0f),
                     ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, 255));
    } else if (nl::g_gui.logo_tex != 0) {
      // No wordmark bound: fall back to the emblem, centred, same slot.
      const ImVec2 c(x0 + cardW * 0.5f, y + markH * 0.5f);
      draw->AddImage(nl::g_gui.logo_tex, ImVec2(c.x - markH * 0.5f, y),
                     ImVec2(c.x + markH * 0.5f, y + markH));
    }
    y += markH + (size.y >= 470.0f ? 22.0f : 18.0f);
  }

  if (restoring) {
    const ImVec2 sc(x0 + cardW * 0.5f, y + 32.0f);
    Spinner(sc, 17.0f, nl::g_gui.accent_color.to_im_color(), 2.4f);
    const char *msg = "Restoring your session";
    const ImVec2 msz = ImGui::CalcTextSize(msg);
    draw->AddText(ImVec2(x0 + (cardW - msz.x) * 0.5f, y + 60.0f),
                  nl::g_gui.text.to_im_color(0.92f), msg);

    const std::string detail = StageDetail(v);
    const ImVec2 dsz = ImGui::CalcTextSize(detail.c_str());
    draw->AddText(ImVec2(x0 + (cardW - ImMin(dsz.x, cardW)) * 0.5f,
                         y + 82.0f),
                  nl::g_gui.text_disabled.to_im_color(),
                  Fit(detail, cardW).c_str());

    ImGui::SetCursorScreenPos(ImVec2(x0, y + 118.0f));
    if (GhostButton("Use a different key", ICON_FA_KEY,
                    ImVec2(cardW, 32.0f))) {
      out.action = Action::ClearSavedKey;
    }
  } else {
    // --- Key field (password-masked by default, paste-friendly) -----------
    static bool revealKey = false;
    if (!in.key || in.key->empty())
      revealKey = false;

    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    ImGui::PushStyleColor(ImGuiCol_Text, nl::g_gui.text_disabled.to_vec4(0.92f));
    ImGui::TextUnformatted("LICENSE KEY");
    ImGui::PopStyleColor();
    y += ImGui::GetTextLineHeight() + 5.0f;

    const float eyeW = 38.0f;
    const float fieldGap = 6.0f;
    const float fieldW = cardW - eyeW - fieldGap;
    ImGuiInputTextFlags keyFlags = ImGuiInputTextFlags_EnterReturnsTrue |
                                   ImGuiInputTextFlags_CharsUppercase |
                                   ImGuiInputTextFlags_CharsNoBlank;
    if (!revealKey)
      keyFlags |= ImGuiInputTextFlags_Password;

    ImGui::SetCursorScreenPos(ImVec2(x0, y));
    const bool submit = Field("##license", "Enter your license key", in.key,
                              keyFlags, fieldW, 13.0f, ICON_FA_KEY);
    const float fieldH =
        ImMax(38.0f, ImGui::GetItemRectMax().y - ImGui::GetItemRectMin().y);

    ImGui::SetCursorScreenPos(ImVec2(x0 + fieldW + fieldGap, y));
    if (GhostButton(revealKey ? ICON_FA_EYE_SLASH "##vis"
                              : ICON_FA_EYE "##vis",
                    nullptr, ImVec2(eyeW, fieldH))) {
      revealKey = !revealKey;
    }
    ImGui::SetItemTooltip(revealKey ? "Hide license key" : "Show license key");
    y += fieldH + 2.0f;

    // --- Activate ---------------------------------------------------------
    const bool ready = !in.busy && in.key && !in.key->empty();
    ImGui::SetCursorScreenPos(ImVec2(x0, y + 10.0f));
    if (PrimaryButton("ACTIVATE LICENSE", ImVec2(cardW, 42.0f), ready,
                      ICON_FA_BOLT)) {
      revealKey = false;
      out.action = Action::Authenticate;
    } else if (ready && submit) {
      revealKey = false;
      out.action = Action::Authenticate;
    }
    y += 52.0f;

    if (in.settings) {
      ImGui::SetCursorScreenPos(ImVec2(x0, y + 8.0f));
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
      ImGui::BeginChild("##remember", ImVec2(cardW, 20.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoScrollbar);
      if (nl::Checkbox("Remember this key on this PC",
                       &in.settings->rememberKey))
        out.settingsChanged = true;
      ImGui::EndChild();
      ImGui::PopStyleColor();
    }
    y += 28.0f;

    // --- Status zone ------------------------------------------------------
    const ImVec2 zone(x0, y + 6.0f);
    if (in.busy) {
      Spinner(ImVec2(zone.x + 8.0f, zone.y + 8.0f), 7.0f,
              nl::g_gui.accent_color.to_im_color(), 1.8f);
      draw->AddText(ImVec2(zone.x + 22.0f, zone.y + 1.0f),
                    nl::g_gui.text_disabled.to_im_color(),
                    Fit(v.status.empty() ? "Working..." : v.status,
                        cardW - 24.0f)
                        .c_str());
      if (v.stage == solis::Stage::UpdatingPayload)
        SweepBar(ImVec2(zone.x, zone.y + 20.0f), cardW, 4.0f);
    } else if (v.retrySecondsLeft > 0) {
      draw->AddCircleFilled(ImVec2(zone.x + 6.0f, zone.y + 8.0f), 3.5f,
                            IM_COL32(0xF5, 0x9E, 0x0B, 255), 16);
      char buf[128];
      std::snprintf(buf, sizeof(buf),
                    "Auth server unreachable - retrying in %ds",
                    v.retrySecondsLeft);
      draw->AddText(ImVec2(zone.x + 18.0f, zone.y + 1.0f),
                    IM_COL32(0xFB, 0xBF, 0x24, 240), buf);
      if (!v.errorMsg.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(zone.x, zone.y + 20.0f));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              nl::g_gui.text_disabled.to_vec4(0.85f));
        ImGui::PushTextWrapPos(x0 + cardW);
        ImGui::TextUnformatted(v.errorMsg.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
      }
    } else if (!v.errorMsg.empty()) {
      ImGui::SetCursorScreenPos(ImVec2(x0, zone.y));
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.45f, 0.48f, 1.0f));
      ImGui::PushTextWrapPos(x0 + cardW);
      ImGui::TextUnformatted(v.errorMsg.c_str());
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
      if (v.hwidMismatch && !v.hwid.empty()) {
        ImGui::SetCursorScreenPos(
            ImVec2(x0, ImGui::GetCursorScreenPos().y + 5.0f));
        if (GhostButton("Copy Machine ID", ICON_FA_COPY, ImVec2(164.0f, 25.0f)))
          out.action = Action::CopyHwid;
      }
    } else if (v.stage == solis::Stage::FatalError) {
      ImGui::SetCursorScreenPos(ImVec2(x0, zone.y));
      if (GhostButton("Retry now", ICON_FA_REDO, ImVec2(140.0f, 26.0f)))
        out.action = Action::RetryInit;
    }
  }

  // --- Footer -------------------------------------------------------------
  if (size.y >= 470.0f) {
    const float fy = wp.y + size.y - 26.0f;
    draw->AddLine(ImVec2(wp.x + 26.0f, fy - 12.0f),
                  ImVec2(wp.x + size.x - 26.0f, fy - 12.0f),
                  nl::g_gui.border.to_im_color(1.2f, false));
    char left[96];
    std::snprintf(left, sizeof(left), "SOLIS LOADER v%s",
                  loader_cfg::kLoaderVersion);
    draw->AddText(ImVec2(wp.x + 26.0f, fy),
                  nl::g_gui.text_disabled.to_im_color(0.78f), left);

    if (v.stage == solis::Stage::FatalError) {
      const char *rightLabel = "AUTH OFFLINE";
      const ImVec2 rsz = ImGui::CalcTextSize(rightLabel);
      const float rx = wp.x + size.x - 26.0f - rsz.x;
      draw->AddCircleFilled(ImVec2(rx - 10.0f, fy + rsz.y * 0.5f), 3.0f,
                            IM_COL32(0xF8, 0x71, 0x71, 235), 12);
      draw->AddText(ImVec2(rx, fy), nl::g_gui.text_disabled.to_im_color(0.78f),
                    rightLabel);
    }
  }
}

} // namespace detail

// ---------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------
inline void PageHome(Input &in, Output &out) {
  using namespace detail;
  const float w = ContentWidth();
  const solis::Snapshot &v = in.view;

  // --- Headline numbers ---------------------------------------------------
  const float gap = 10.0f;
  const float cardW = (w - gap) * 0.5f;
  const ImVec2 card(cardW, 58.0f);
  StatCard("EXPIRES", Expiry(v.expiryUnix, v.clockSkewSec), ICON_FA_CLOCK, card,
           true);
  ImGui::SameLine(0.0f, gap);
  StatCard("CLIENT", v.appVersion.empty() ? "-" : "v" + v.appVersion,
           ICON_FA_CUBE, card, false);

  ImGui::Dummy(ImVec2(0.0f, 4.0f));

  // --- Announcement banner ------------------------------------------------
  if (!v.announcementTitle.empty()) {
    const ImVec2 ap = ImGui::GetCursorScreenPos();
    constexpr float ah = 34.0f;
    const bool warn = (v.announcementLevel == "warning");
    ImDrawList *draw = ImGui::GetWindowDrawList();
    const ImU32 bg = warn ? IM_COL32(0xD8, 0xA4, 0x2A, 22)
                          : nl::g_gui.accent_color.to_im_color(0.11f);
    const ImU32 bd = warn ? IM_COL32(0xD8, 0xA4, 0x2A, 76)
                          : nl::g_gui.accent_color.to_im_color(0.35f);
    const ImU32 fg = warn ? IM_COL32(0xF0, 0xC0, 0x50, 240)
                          : nl::g_gui.accent_color.to_im_color();
    draw->AddRectFilled(ap, ap + ImVec2(w, ah), bg, 6.0f);
    draw->AddRect(ap, ap + ImVec2(w, ah), bd, 6.0f);

    const char *icon = warn ? ICON_FA_EXCLAMATION_TRIANGLE : ICON_FA_BULLHORN;
    const ImVec2 isz = ImGui::CalcTextSize(icon);
    draw->AddText(ImVec2(ap.x + 12.0f, ap.y + (ah - isz.y) * 0.5f), fg, icon);

    std::string line = v.announcementTitle;
    if (!v.announcementBody.empty()) {
      std::string oneLine = v.announcementBody;
      for (char &ch : oneLine)
        if (ch == '\r' || ch == '\n')
          ch = ' ';
      line += "  -  " + oneLine;
    }
    const float tx = ap.x + 12.0f + isz.x + 8.0f;
    draw->AddText(ImVec2(tx, ap.y + (ah - ImGui::GetTextLineHeight()) * 0.5f),
                  nl::g_gui.text.to_im_color(0.92f),
                  Fit(line, w - (tx - ap.x) - 12.0f).c_str());

    ImGui::SetCursorScreenPos(ap);
    ImGui::InvisibleButton("##ann_banner", ImVec2(w, ah));
    if (ImGui::IsItemHovered() && !v.announcementBody.empty()) {
      ImGui::BeginTooltip();
      ImGui::PushTextWrapPos(360.0f);
      ImGui::TextUnformatted(v.announcementTitle.c_str());
      ImGui::Separator();
      ImGui::TextUnformatted(v.announcementBody.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
    ImGui::SetCursorScreenPos(ImVec2(ap.x, ap.y + ah + 8.0f));
  }

  // --- Update banner ------------------------------------------------------
  // Only drawn when the server publishes a client build this machine does not
  // have yet. The dashboard is the only place a user finds out, so it goes above
  // the fold, tinted amber, never the accent: amber reads as "act", accent reads
  // as "good".
  if (v.updateAvailable && !v.latestVersion.empty()) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    constexpr float bh = 34.0f;
    ImDrawList *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, p + ImVec2(w, bh), IM_COL32(0xD8, 0xA4, 0x2A, 24),
                        6.0f);
    draw->AddRect(p, p + ImVec2(w, bh), IM_COL32(0xD8, 0xA4, 0x2A, 78), 6.0f);

    const ImVec2 isz = ImGui::CalcTextSize(ICON_FA_ARROW_UP);
    draw->AddText(ImVec2(p.x + 12.0f, p.y + (bh - isz.y) * 0.5f),
                  IM_COL32(0xF0, 0xC0, 0x50, 240), ICON_FA_ARROW_UP);

    char msg[128];
    std::snprintf(msg, sizeof(msg), "Client v%s is published - reconnect to sync",
                  v.latestVersion.c_str());
    draw->AddText(ImVec2(p.x + 12.0f + isz.x + 8.0f, p.y + (bh - isz.y) * 0.5f),
                  IM_COL32(0xF0, 0xC0, 0x50, 235), msg);

    if (!v.appVersion.empty()) {
      const std::string onDisk = "on disk v" + v.appVersion;
      const ImVec2 ds = ImGui::CalcTextSize(onDisk.c_str());
      draw->AddText(ImVec2(p.x + w - ds.x - 12.0f, p.y + (bh - ds.y) * 0.5f),
                    IM_COL32(0xF0, 0xC0, 0x50, 140), onDisk.c_str());
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + bh + 8.0f));
  }

  // --- Status panel -------------------------------------------------------
  constexpr float panelH = 116.0f;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImRect bb(p, p + ImVec2(w, panelH));
  ImDrawList *draw = ImGui::GetWindowDrawList();
  const float ga = ImGui::GetStyle().Alpha;
  const bool readyToGo =
      (v.stage == solis::Stage::ReadyToLaunch && v.gameRunning) ||
      v.stage == solis::Stage::Running;
  const bool good = StageIsGood(v);

  const ImU32 pTop =
      !v.errorMsg.empty()
          ? IM_COL32(34, 15, 22, static_cast<int>(242 * ga))
          : (readyToGo ? IM_COL32(14, 28, 28, static_cast<int>(242 * ga))
                       : IM_COL32(19, 17, 36, static_cast<int>(242 * ga)));
  const ImU32 pBot = IM_COL32(10, 12, 22, static_cast<int>(248 * ga));
  AddRoundedGradient(draw, bb.Min, bb.Max, 9.0f, pTop, pTop, pBot, pBot);
  draw->AddRect(bb.Min, bb.Max,
                readyToGo ? IM_COL32(52, 211, 153, static_cast<int>(72 * ga))
                          : nl::g_gui.border.to_im_color(1.35f),
                9.0f);
  if (readyToGo) {
    draw->AddRectFilled(ImVec2(bb.Min.x + 18.0f, bb.Min.y),
                        ImVec2(bb.Max.x - 18.0f, bb.Min.y + 1.5f),
                        IM_COL32(52, 211, 153, static_cast<int>(150 * ga)),
                        1.0f);
  }

  // Animated status beacon (emerald when game detected, amber while waiting).
  const ImU32 dotCol =
      !v.errorMsg.empty()
          ? IM_COL32(0xF8, 0x71, 0x71, 255)
          : (readyToGo ? IM_COL32(0x34, 0xD3, 0x99, 255)
                       : IM_COL32(0xF5, 0x9E, 0x0B, 255));
  if (v.errorMsg.empty()) {
    const float pulse =
        0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 2.8f);
    const ImU32 halo =
        readyToGo
            ? IM_COL32(0x34, 0xD3, 0x99, static_cast<int>(58.0f * pulse * ga))
            : IM_COL32(0xF5, 0x9E, 0x0B, static_cast<int>(52.0f * pulse * ga));
    draw->AddCircleFilled(ImVec2(bb.Min.x + 22.0f, bb.Min.y + 23.0f),
                          5.2f + 3.4f * pulse, halo, 20);
  }
  draw->AddCircleFilled(ImVec2(bb.Min.x + 22.0f, bb.Min.y + 23.0f), 4.5f,
                        dotCol, 20);

  ImFont *hf = g_heading ? g_heading : ImGui::GetFont();
  draw->AddText(hf, hf->FontSize, ImVec2(bb.Min.x + 36.0f, bb.Min.y + 12.0f),
                nl::g_gui.text.to_im_color(), StageHeadline(v));
  draw->AddText(ImVec2(bb.Min.x + 36.0f, bb.Min.y + 36.0f),
                nl::g_gui.text_disabled.to_im_color(),
                Fit(StageDetail(v), w - 54.0f).c_str());

  // Verified payload integrity pill in the top-right corner of the hero card.
  if (v.payloadVerified && !v.appVersion.empty()) {
    const char *vtag = "SHA-256 VERIFIED";
    const ImVec2 vsz = ImGui::CalcTextSize(vtag);
    const float pw = vsz.x + 18.0f;
    const float ph = 20.0f;
    const ImVec2 pm(bb.Max.x - pw - 14.0f, bb.Min.y + 13.0f);
    draw->AddRectFilled(pm, pm + ImVec2(pw, ph),
                        IM_COL32(139, 92, 246, static_cast<int>(28 * ga)),
                        ph * 0.5f);
    draw->AddRect(pm, pm + ImVec2(pw, ph),
                  IM_COL32(167, 139, 250, static_cast<int>(76 * ga)),
                  ph * 0.5f);
    draw->AddText(ImVec2(pm.x + 9.0f, pm.y + (ph - vsz.y) * 0.5f),
                  IM_COL32(216, 180, 254, static_cast<int>(230 * ga)), vtag);
  }
  (void)good;

  // The one control the page exists for.
  ImGui::SetCursorScreenPos(ImVec2(bb.Min.x + 16.0f, bb.Min.y + panelH - 50.0f));
  if (v.stage == solis::Stage::Running) {
    PrimaryButton("CLIENT RUNNING", ImVec2(w - 32.0f, 38.0f), false,
                  ICON_FA_CHECK_CIRCLE);
  } else if (v.stage == solis::Stage::ReadyToLaunch) {
    if (v.gameRunning) {
      if (PrimaryButton("LAUNCH CLIENT", ImVec2(w - 32.0f, 38.0f), true,
                        ICON_FA_PLAY))
        out.action = Action::Launch;
    } else {
      PrimaryButton("WAITING FOR THE GAME", ImVec2(w - 32.0f, 38.0f), false,
                    ICON_FA_CLOCK);
    }
  } else if (solis::StageIsBusy(v.stage)) {
    PrimaryButton("WORKING...", ImVec2(w - 32.0f, 38.0f), false);
    if (v.stage == solis::Stage::UpdatingPayload) {
      if (v.progress > 0.0f)
        ProgressBar(ImVec2(bb.Min.x + 16.0f, bb.Min.y + 56.0f), w - 32.0f, 5.0f,
                    v.progress);
      else
        SweepBar(ImVec2(bb.Min.x + 16.0f, bb.Min.y + 56.0f), w - 32.0f, 5.0f);
    }
  } else if (v.stage == solis::Stage::FatalError) {
    if (PrimaryButton(v.authed ? "RETRY DOWNLOAD" : "RECONNECT",
                      ImVec2(w - 32.0f, 38.0f), true, ICON_FA_REDO))
      out.action = Action::RetryInit;
  } else {
    PrimaryButton("PREPARING...", ImVec2(w - 32.0f, 38.0f), false);
  }

  // Consume the panel's own extent cleanly so parent scroll bounds are exact.
  ImGui::SetCursorScreenPos(ImVec2(bb.Min.x, bb.Max.y));
  ImGui::Dummy(ImVec2(0.0f, 4.0f));

  // --- Licence and machine ------------------------------------------------
  nl::BeginGroupBox("LICENSE", ImVec2(w, 90.0f));
  ImGui::TextDisabled("Key");
  ImGui::SameLine(112.0f);
  ImGui::TextUnformatted(v.licenseKey.empty() ? "-" : v.licenseKey.c_str());

  ImGui::TextDisabled("HWID");
  ImGui::SameLine(112.0f);
  ImGui::TextUnformatted(Fit(v.hwid, w - 224.0f).c_str());
  ImGui::SameLine();
  if (nl::Button("Copy", ImVec2(64.0f, 22.0f)))
    out.action = Action::CopyHwid;
  nl::EndGroupBox();

  // --- Release changelog --------------------------------------------------
  // Drawn directly inside the scrollable Home page (no nested child scroll)
  // so short updates appear completely above the fold and multi-update notes
  // scroll smoothly with the page scrollbar without clipping or overlap.
  if (!v.appChangelog.empty()) {
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    const std::string heading =
        v.appVersion.empty() ? "WHAT'S NEW"
                             : ("WHAT'S NEW  (v" + v.appVersion + ")");
    const float padX = 14.0f;
    const float padY = 11.0f;
    const float headH = 20.0f;
    const float wrapW = ImMax(120.0f, w - padX * 2.0f);
    const float textH =
        ImGui::CalcTextSize(v.appChangelog.c_str(), nullptr, false, wrapW).y;
    const float cardH = ImMax(54.0f, textH + padY * 2.0f);
    const float totalH = headH + cardH;

    const ImVec2 cp = ImGui::GetCursorScreenPos();
    const ImVec2 cardMin(cp.x, cp.y + headH);
    const ImVec2 cardMax(cp.x + w, cp.y + totalH);
    ImDrawList *cdraw = ImGui::GetWindowDrawList();
    cdraw->AddText(ImVec2(cp.x + 10.0f, cp.y + 1.0f),
                   ImGui::GetColorU32(ImGuiCol_Text, 0.52f), heading.c_str());
    cdraw->AddRectFilled(cardMin, cardMax,
                         nl::g_gui.group_box_bg.to_im_color(), 6.0f);
    cdraw->AddRect(cardMin, cardMax, nl::g_gui.border.to_im_color(), 6.0f);
    cdraw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                   ImVec2(cardMin.x + padX, cardMin.y + padY),
                   nl::g_gui.text.to_im_color(0.88f), v.appChangelog.c_str(),
                   nullptr, wrapW);
    ImGui::Dummy(ImVec2(w, totalH));
  }

  ErrorText(v.errorMsg);
  ImGui::Dummy(ImVec2(0.0f, 6.0f));
}

inline void PageSettings(Input &in, Output &out) {
  using namespace detail;
  const float w = ContentWidth();

  if (in.settings) {
    solis::Settings &s = *in.settings;
    nl::BeginGroupBox("STARTUP", ImVec2(w, 166.0f));
    if (nl::Checkbox("Remember this key on this PC", &s.rememberKey))
      out.settingsChanged = true;
    if (nl::Checkbox("Launch the client when the game starts", &s.autoLaunch))
      out.settingsChanged = true;
    if (nl::Checkbox("Close the loader after launch", &s.closeOnLaunch))
      out.settingsChanged = true;
    ImGui::Spacing();
    if (!in.view.savedKey)
      ImGui::BeginDisabled();
    if (nl::Button("Clear saved key", ImVec2(142.0f, 25.0f)))
      out.action = Action::ClearSavedKey;
    if (!in.view.savedKey)
      ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (in.view.savedKey) {
      ImGui::TextColored(ImVec4(0.20f, 0.83f, 0.60f, 0.95f),
                         "Saved securely on this PC");
    } else {
      ImGui::TextDisabled("No saved key on this PC");
    }
    nl::EndGroupBox();

    ImGui::Spacing();
    nl::BeginGroupBox("WINDOW", ImVec2(w, 100.0f));
    if (nl::Checkbox("Always on top", &s.alwaysOnTop))
      out.settingsChanged = true;
    if (nl::Button("Open data folder", ImVec2(160.0f, 26.0f)))
      out.action = Action::OpenDataFolder;
    nl::EndGroupBox();

    ImGui::Spacing();
  }

  nl::BeginGroupBox("CLOUD CONFIG", ImVec2(w, 108.0f));
  ImGui::TextDisabled("Sync solis.ini to your license so presets survive PC resets.");
  ImGui::Spacing();
  const bool cfgReady = !in.view.cloudConfigBusy && !in.busy;
  if (!cfgReady)
    ImGui::BeginDisabled();
  if (nl::Button("Backup to cloud", ImVec2(146.0f, 26.0f)))
    out.action = Action::CloudUploadConfig;
  ImGui::SameLine();
  if (nl::Button("Restore from cloud", ImVec2(156.0f, 26.0f)))
    out.action = Action::CloudDownloadConfig;
  if (!cfgReady)
    ImGui::EndDisabled();
  if (!in.view.cloudConfigStatus.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", in.view.cloudConfigStatus.c_str());
  }
  nl::EndGroupBox();

  ImGui::Spacing();

  nl::BeginGroupBox("BUILDS", ImVec2(w, 122.0f));
  Row("Loader", std::string("v") + loader_cfg::kLoaderVersion);
  Row("Client", in.view.appVersion.empty() ? "not installed"
                                           : "v" + in.view.appVersion);
  {
    const std::string pub =
        in.view.latestVersion.empty() ? "unknown" : "v" + in.view.latestVersion;
    Row("Published", in.view.updateAvailable ? pub + "  (update available)" : pub);
  }
  nl::EndGroupBox();
}

inline void PageActivity(Input &, Output &out) {
  using namespace detail;
  const float w = ContentWidth();

  if (nl::Button("Copy log", ImVec2(104.0f, 26.0f)))
    out.action = Action::CopyLog;
  ImGui::SameLine();
  if (nl::Button("Clear", ImVec2(76.0f, 26.0f)))
    out.action = Action::ClearLog;
  ImGui::SameLine();
  ImGui::TextDisabled("Everything this session did, newest last.");

  ImGui::Spacing();
  const float h = ImGui::GetContentRegionAvail().y;
  ImGui::PushStyleColor(ImGuiCol_ChildBg, nl::g_gui.group_box_bg.to_vec4());
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
  ImGui::BeginChild("##logview", ImVec2(-1.0f, h), ImGuiChildFlags_Border);
  const auto entries = solis::Log().Snapshot();
  if (entries.empty()) {
    ImGui::TextDisabled("No activity yet.");
  } else {
    for (const solis::LogEntry &e : entries) {
      const std::string stamp = solis::LogRing::Stamp(e.todMs);
      ImGui::TextDisabled("%s", stamp.c_str());
      ImGui::SameLine(76.0f);
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(e.text.c_str());
      ImGui::PopTextWrapPos();
    }
  }
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f)
    ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  (void)w;
}

// ---------------------------------------------------------------------------
// Launch overlay
//
// Clicking LAUNCH CLIENT used to swap a label and then sit there: the worker
// re-checks the session, spawns the payload and waits for its window, but the
// deck showed the same parked button through all three. This draws a blocking
// panel over the page for the whole of Stage::Launching, with the three real
// steps ticking off as the worker's progress crosses each threshold.
// ---------------------------------------------------------------------------
inline bool LaunchOverlayActive(const solis::Snapshot &v) {
  return v.stage == solis::Stage::Launching;
}

inline void LaunchOverlay(const solis::Snapshot &v, const ImVec2 &size,
                          double startedAt) {
  using namespace detail;
  if (!LaunchOverlayActive(v))
    return;

  // One clock per launch: alpha fades the panel in and the elapsed counter counts
  // from the same instant, so the number never starts before the panel is legible.
  const double now = ImGui::GetTime();
  const float age = static_cast<float>(ImMax(0.0, now - startedAt));
  const float alpha = ImMin(1.0f, age / 0.18f);

  const ImVec2 areaMin(kSidebarW, kTopbarH);
  const ImVec2 areaSize(ImMax(1.0f, size.x - kSidebarW),
                        ImMax(1.0f, size.y - kTopbarH));

  ImGui::SetNextWindowPos(areaMin);
  ImGui::SetNextWindowSize(areaSize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
  ImGui::Begin("##launch_overlay", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoScrollbar |
                   ImGuiWindowFlags_NoScrollWithMouse |
                   ImGuiWindowFlags_NoFocusOnAppearing);

  // Swallow every click aimed at the page underneath.
  ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
  ImGui::InvisibleButton("##block", areaSize);

  ImDrawList *draw = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetWindowPos();
  draw->AddRectFilled(p, p + areaSize,
                      IM_COL32(7, 8, 14, static_cast<int>(176 * alpha)));

  const float cardW = ImMin(372.0f, areaSize.x - 48.0f);
  const float cardH = 214.0f;
  const ImVec2 cMin(p.x + (areaSize.x - cardW) * 0.5f,
                    p.y + (areaSize.y - cardH) * 0.5f);
  const ImVec2 cMax = cMin + ImVec2(cardW, cardH);
  const int a = static_cast<int>(alpha * 255.0f);

  draw->AddRect(cMin - ImVec2(1.0f, 1.0f), cMax + ImVec2(1.0f, 1.0f),
                IM_COL32(139, 92, 246, static_cast<int>(a * 0.12f)), 13.0f, 0,
                2.0f);
  AddRoundedGradient(draw, cMin, cMax, 12.0f, IM_COL32(19, 20, 36, a),
                     IM_COL32(24, 20, 44, a), IM_COL32(11, 13, 24, a),
                     IM_COL32(10, 12, 22, a));
  draw->AddRect(cMin, cMax, IM_COL32(178, 168, 245, static_cast<int>(a * 0.16f)),
                12.0f);
  AddShimmerLine(draw, cMin.x + 22.0f, cMax.x - 22.0f, cMin.y + 0.5f, 0.85f);

  // Wordmark, small: the deck is already branded, this is a focused panel.
  {
    const float tw = TrackedWidth("SOLIS", 2.6f);
    TrackedText(draw, ImVec2(cMin.x + (cardW - tw) * 0.5f, cMin.y + 18.0f),
                nl::g_gui.text.to_im_color(alpha), "SOLIS", 2.6f);
  }

  // Spinner, then the tracked headline.
  Spinner(ImVec2(cMin.x + cardW * 0.5f, cMin.y + 64.0f), 12.0f,
          nl::g_gui.accent_color.to_im_color(alpha), 2.2f);
  {
    const char *head = "LAUNCHING";
    const float tw = TrackedWidth(head, 3.4f);
    TrackedText(draw, ImVec2(cMin.x + (cardW - tw) * 0.5f, cMin.y + 86.0f),
                nl::g_gui.text.to_im_color(0.96f * alpha), head, 3.4f);
  }

  // Live step text straight from the worker.
  const std::string status =
      v.status.empty() ? "Preparing the client process." : v.status;
  {
    const ImVec2 ss = ImGui::CalcTextSize(status.c_str());
    draw->AddText(ImVec2(cMin.x + (cardW - ImMin(ss.x, cardW - 36.0f)) * 0.5f,
                         cMin.y + 108.0f),
                  nl::g_gui.text_disabled.to_im_color(alpha),
                  Fit(status, cardW - 36.0f).c_str());
  }

  // Three steps, ticked by the worker's progress thresholds (0.35 / 0.65 / 0.95).
  {
    const char *labels[3] = {"Session verified", "Client started",
                             "Window detected"};
    const float thresholds[3] = {0.35f, 0.65f, 0.95f};
    float sy = cMin.y + 134.0f;
    for (int i = 0; i < 3; ++i) {
      const bool done = v.progress >= thresholds[i];
      const bool active = !done && (i == 0 || v.progress >= thresholds[i - 1]);
      const ImU32 col =
          done ? IM_COL32(52, 211, 153, static_cast<int>(235 * alpha))
               : active
                     ? nl::g_gui.accent_color.to_im_color(alpha)
                     : nl::g_gui.text_disabled.to_im_color(0.55f * alpha);
      const ImVec2 dot(cMin.x + 26.0f, sy + 6.0f);
      if (done) {
        draw->AddCircleFilled(dot, 5.0f, col, 16);
        draw->AddText(ImVec2(dot.x + 13.0f, sy - 1.0f), col, labels[i]);
      } else if (active) {
        draw->AddCircle(dot, 5.0f, col, 16, 1.4f);
        draw->AddText(ImVec2(dot.x + 13.0f, sy - 1.0f), col, labels[i]);
      } else {
        draw->AddCircle(dot, 4.0f,
                        nl::g_gui.text_disabled.to_im_color(0.30f * alpha), 16,
                        1.2f);
        draw->AddText(ImVec2(dot.x + 13.0f, sy - 1.0f),
                      nl::g_gui.text_disabled.to_im_color(0.45f * alpha),
                      labels[i]);
      }
      sy += 20.0f;
    }
  }

  // Elapsed, bottom-right: proof the panel is alive when a launch takes longer
  // than expected.
  {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1fs", age);
    const ImVec2 es = ImGui::CalcTextSize(buf);
    draw->AddText(ImVec2(cMax.x - es.x - 18.0f, cMin.y + 18.0f),
                  nl::g_gui.text_disabled.to_im_color(0.85f * alpha), buf);
  }

  // Anchored sweep: unmeasured progress reads as work in flight.
  SweepBar(ImVec2(cMin.x + 18.0f, cMax.y - 14.0f), cardW - 36.0f, 3.0f);

  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

// ---------------------------------------------------------------------------
// Deck
// ---------------------------------------------------------------------------
inline Output Render(Input &in, int &tab) {
  Output out;

  ImGuiIO &io = ImGui::GetIO();
  const ImVec2 size(io.DisplaySize.x, io.DisplaySize.y);

  // One transition clock for the whole deck: the activation-to-dashboard swap
  // and the sidebar page swaps animate from the same value, so the deck never
  // shows two half-finished fades at once.
  static int lastPage = -1;
  static bool lastAuthed = false;
  static float fade = 1.0f;

  // The launch overlay owns its own fade and elapsed timer, so it needs to know
  // the frame a launch began rather than reading a stale clock from the last one.
  static bool lastLaunching = false;
  static double launchStartedAt = 0.0;
  const bool launching = in.view.stage == solis::Stage::Launching;
  if (launching && !lastLaunching)
    launchStartedAt = ImGui::GetTime();
  lastLaunching = launching;

  const bool authed = in.view.authed;
  const int page = authed ? tab : -1;
  if (page != lastPage || authed != lastAuthed) {
    lastPage = page;
    lastAuthed = authed;
    fade = 0.0f;
  }
  fade = ImLerp(fade, 1.0f, nl::g_gui.AnimRate(0.16f));
  const float ease = fade * fade * (3.0f - 2.0f * fade); // smoothstep
  const float slide = (1.0f - ease) * 12.0f;

  in.busy = in.busy || solis::StageIsBusy(in.view.stage);

  if (!authed) {
    detail::BeginAuthShell(size);
    detail::AuthBackdrop(size);
    detail::DrawTitleButtons(size, out);

    ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
    ImGui::InvisibleButton("##authdrag", ImVec2(size.x - 84.0f, 34.0f));
    if (ImGui::IsItemActive() &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
      out.dragWindow = true;
      ImGui::ClearActiveID();
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);
    detail::AuthPage(in, out, size, slide);
    ImGui::PopStyleVar();

    detail::EndAuthShell();
    nl::DrawY2KCursor();
    return out;
  }

  // The shell's user card sits at the bottom of the 170 px sidebar. It carries the
  // Discord tag the key was claimed with and the licence counting down under it,
  // so the deck and the menu rail answer "whose licence, how long left" the same
  // way. Both fall back cleanly before the first heartbeat.
  const char *user = in.view.holder.empty() ? "Solis Client"
                                            : in.view.holder.c_str();
  std::string railMeta;
  if (in.view.authed && in.view.expiryUnix > 0)
    railMeta = nl::FormatRemaining(in.view.expiryUnix, in.view.clockSkewSec);

  // The shell draws its own chrome from absolute screen coordinates, so it has to
  // sit at the window origin. Without this the second window ImGui creates gets a
  // cascaded position and every hand-drawn topbar element is clipped away.
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  // The user card's state dot tracks the licence, not the connection: this branch
  // only runs with a validated key, so "Active" is always true here. The topbar
  // pill is what reports the connection stage.
  nl::BeginShell("##solis_shell", nullptr, size, "SOLIS", user, true,
                 nullptr, nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoScrollbar,
                 true, railMeta.empty() ? nullptr : railMeta.c_str());

  // Subtle ambient violet sheen across the dashboard topbar + top shimmer edge.
  {
    ImDrawList *sdraw = ImGui::GetWindowDrawList();
    const ImVec2 spos = ImGui::GetWindowPos();
    sdraw->AddRectFilledMultiColor(
        spos + ImVec2(kSidebarW + 1.0f, 0.0f),
        spos + ImVec2(size.x, kTopbarH),
        IM_COL32(139, 92, 246, 20), IM_COL32(139, 92, 246, 8),
        IM_COL32(139, 92, 246, 0), IM_COL32(139, 92, 246, 0));
    detail::AddShimmerLine(sdraw, spos.x + 28.0f, spos.x + size.x - 28.0f,
                           spos.y + 1.0f, 0.90f);
  }

  // Titlebar controls (frameless window owns its own chrome).
  detail::DrawTitleButtons(size, out);

  // Drag: any press on the header band moves the window. The band stops short
  // of the titlebar buttons so they keep their clicks.
  //
  // One hand-off per press. Handing the window to the OS move loop takes the
  // mouse away from ImGui: Windows consumes the button-up inside that loop, so
  // ImGui never records a release and stays convinced the left button is held
  // for the rest of the session - which is why every control stopped responding
  // after dragging the deck. Clearing the active id means the next frame cannot
  // re-arm the band from the same stale press.
  ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
  ImGui::InvisibleButton("##dragband", ImVec2(size.x - 84.0f, 34.0f));
  if (ImGui::IsItemActive() &&
      ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
    out.dragWindow = true;
    ImGui::ClearActiveID();
  }

  // Top bar: page title and a live state chip. Both are drawn, not laid out, so
  // they never shift the page body underneath.
  {
    static const char *kTitle[] = {"Home", "Settings", "Activity"};
    static const char *kSub[] = {
        "License, client build and launch state.",
        "Behaviour of this loader on this machine.",
        "Every stage, error and launch from this session."};
    const int idx = (tab >= 0 && tab < 3) ? tab : 0;

    ImDrawList *draw = ImGui::GetWindowDrawList();
    ImFont *hf = g_heading ? g_heading : ImGui::GetFont();
    draw->AddText(hf, hf->FontSize,
                  ImVec2(kSidebarW + 18.0f, 15.0f),
                  nl::g_gui.text.to_im_color(), kTitle[idx]);
    draw->AddText(ImVec2(kSidebarW + 18.0f, 38.0f),
                  nl::g_gui.text_disabled.to_im_color(), kSub[idx]);

    const char *pill = "CONNECTED";
    bool good = true;
    switch (in.view.stage) {
    case solis::Stage::Connecting:
      pill = "CONNECTING";
      good = false;
      break;
    case solis::Stage::SelfUpdating:
      pill = "UPDATING";
      good = false;
      break;
    case solis::Stage::Authenticating:
      pill = "VERIFYING";
      good = false;
      break;
    case solis::Stage::UpdatingPayload:
      pill = "SYNCING";
      good = false;
      break;
    case solis::Stage::Running:
      pill = "INJECTED";
      break;
    case solis::Stage::Launching:
      pill = "LAUNCHING";
      good = false;
      break;
    case solis::Stage::FatalError:
      pill = "OFFLINE";
      good = false;
      break;
    case solis::Stage::ReadyToLaunch:
      pill = in.view.gameRunning ? "READY" : "WAITING";
      good = in.view.gameRunning;
      break;
    default:
      break;
    }
    detail::StatusPill(draw, ImVec2(size.x - 92.0f, 30.0f), pill, good);
  }

  // Sidebar navigation. Reserve the exact height of the bottom-left user card
  // drawn by nl::BeginShell (70 px with expiry countdown, 52 px without) so
  // "Sign out" never overlaps the card divider.
  const float footerH = nl::ShellUserCardHeight(!railMeta.empty());
  const float navH = size.y - kTopbarH - footerH - 12.0f;
  ImGui::SetCursorPos(ImVec2(0.0f, kTopbarH + 12.0f));
  ImGui::BeginChild("##nav", ImVec2(kSidebarW, navH), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar);
  if (nl::Tab(ICON_FA_HOME, "Home", tab == 0))
    tab = 0;
  if (nl::Tab(ICON_FA_COG, "Settings", tab == 1))
    tab = 1;
  if (nl::Tab(ICON_FA_LIST, "Activity", tab == 2))
    tab = 2;

  // Sign out is pinned to the bottom of the rail, away from the pages it would
  // otherwise sit beside: it is the one control that ends the session.
  if (navH > 150.0f) {
    ImGui::SetCursorPosY(navH - 36.0f);
    if (nl::Tab(ICON_FA_POWER_OFF, "Sign out", false))
      out.action = Action::SignOut;
  }
  ImGui::EndChild();

  // Page body. No NoScrollbar here on purpose: at the minimum window size the
  // settings page is taller than the child, and a clipped child is not just
  // hidden - its widgets are outside the clip rect, so they never hit-test and
  // the toggles at the bottom simply stop accepting clicks.
  ImGui::SetCursorPos(
      ImVec2(kSidebarW + 18.0f, kTopbarH + 14.0f + slide));
  ImGui::BeginChild(
      "##page",
      ImVec2(size.x - kSidebarW - 36.0f, size.y - kTopbarH - 28.0f - slide),
      ImGuiChildFlags_None, ImGuiWindowFlags_None);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 6.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);

  switch (tab) {
  case 1:
    PageSettings(in, out);
    break;
  case 2:
    PageActivity(in, out);
    break;
  default:
    PageHome(in, out);
    break;
  }

  ImGui::PopStyleVar(2);
  ImGui::EndChild();

  nl::EndShell();

  // Drawn as its own top-level window after the shell so it paints over the page
  // child and captures the clicks that would otherwise reach the controls below.
  LaunchOverlay(in.view, size, launchStartedAt);

  nl::DrawY2KCursor();

  return out;
}

} // namespace lui
