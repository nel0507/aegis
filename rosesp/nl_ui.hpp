// projects/rosesp/nl_ui.hpp - AEGIS ESP Modern Animated Crimson Obsidian ImGui UI
#pragma once

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "imgui.h"
#include "imgui_internal.h"
#include "nl_fonts.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

// FontAwesome solid icon range and glyphs
#define NL_ICON_MIN_FA 0xf000
#define NL_ICON_MAX_FA 0xf976

#define NL_ICON_BOLT           u8"\uf0e7"
#define NL_ICON_BULLSEYE       u8"\uf140"
#define NL_ICON_CAMERA         u8"\uf030"
#define NL_ICON_CHECK          u8"\uf00c"
#define NL_ICON_COG            u8"\uf013"
#define NL_ICON_COMPASS        u8"\uf14e"
#define NL_ICON_CROSSHAIRS     u8"\uf05b"
#define NL_ICON_EYE            u8"\uf06e"
#define NL_ICON_HAMMER         u8"\uf6e3"
#define NL_ICON_INFO_CIRCLE    u8"\uf05a"
#define NL_ICON_LOCATION_ARROW u8"\uf124"
#define NL_ICON_PAINT_BRUSH    u8"\uf1fc"
#define NL_ICON_PALETTE        u8"\uf53f"
#define NL_ICON_SAVE           u8"\uf0c7"
#define NL_ICON_SHIELD_ALT     u8"\uf3ed"
#define NL_ICON_SLIDERS_H      u8"\uf1de"
#define NL_ICON_SYNC           u8"\uf021"
#define NL_ICON_TIMES          u8"\uf00d"
#define NL_ICON_UNDO           u8"\uf0e2"
#define NL_ICON_USER           u8"\uf007"
#define NL_ICON_USER_FRIENDS   u8"\uf500"
#define NL_ICON_USERS          u8"\uf0c0"

namespace nl {

struct ColorT {
    float r, g, b, a;

    ImU32 to_u32(float alpha = 1.0f, bool use_style_alpha = true) const
    {
        const float sa = use_style_alpha ? ImGui::GetStyle().Alpha : 1.0f;
        return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * sa * alpha));
    }

    ImVec4 to_vec4(float alpha = 1.0f, bool use_style_alpha = true) const
    {
        const float sa = use_style_alpha ? ImGui::GetStyle().Alpha : 1.0f;
        return ImVec4(r, g, b, a * sa * alpha);
    }
};

struct State {
    float anim = 1.0f;
    float openAnim = 0.0f;
    int tab = 0;

    // Sliding rail animation state (sidebar tab pill + top subtab bar)
    float tabRailY = 0.0f;
    float tabRailTargetY = 0.0f;
    bool  tabRailPrimed = false;

    float subRailX = 0.0f;
    float subRailW = 0.0f;
    float subRailTargetX = 0.0f;
    float subRailTargetW = 0.0f;
    bool  subRailPrimed = false;

    ImFont* bodyFont = nullptr;
    ImFont* titleFont = nullptr;
    ID3D11ShaderResourceView* logoSrv = nullptr;

    // AEGIS ESP Modern Crimson Obsidian palette (all RGB channels > 0 so
    // LWA_COLORKEY RGB(0,0,0) never punches transparent holes in the shell).
    ColorT accent_color   = { 0.937f, 0.137f, 0.235f, 1.00f }; // #EF233C Molten Crimson
    ColorT accent_bright  = { 1.000f, 0.290f, 0.390f, 1.00f }; // #FF4A63 Hot Scarlet
    ColorT accent_deep    = { 0.540f, 0.055f, 0.125f, 1.00f }; // #8A0E20 Deep Ruby
    ColorT emerald        = { 0.145f, 0.855f, 0.545f, 1.00f }; // #25DA8B Live Active Dot

    ColorT text           = { 0.976f, 0.980f, 0.988f, 1.00f }; // #F9FAFC Crisp White
    ColorT text_disabled  = { 0.565f, 0.535f, 0.575f, 1.00f }; // #908893 Muted Ash
    ColorT border         = { 1.000f, 0.840f, 0.865f, 0.090f };
    ColorT border_accent  = { 0.937f, 0.137f, 0.235f, 0.580f };

    ColorT frame_inactive = { 0.095f, 0.068f, 0.082f, 1.00f }; // #181115
    ColorT frame_active   = { 0.205f, 0.075f, 0.108f, 1.00f }; // #34131B

    ColorT button         = { 0.086f, 0.062f, 0.076f, 1.00f }; // #161013
    ColorT button_hovered = { 0.155f, 0.080f, 0.102f, 1.00f }; // #27141A
    ColorT button_active  = { 0.245f, 0.085f, 0.118f, 1.00f }; // #3E161E

    ColorT group_box_bg   = { 0.066f, 0.050f, 0.061f, 1.00f }; // #110D0F
    ColorT group_hdr_bg   = { 0.094f, 0.064f, 0.078f, 1.00f }; // #181014

    ColorT sidebar_bg     = { 0.056f, 0.043f, 0.053f, 1.00f }; // #0E0B0D
    ColorT header_bg      = { 0.064f, 0.048f, 0.059f, 1.00f }; // #100C0F
    ColorT body_bg        = { 0.042f, 0.034f, 0.043f, 1.00f }; // #0B090B
};

inline State g_state;

inline float SmoothLerp(float cur, float target, float speed60)
{
    const float dt = ImClamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f);
    const float k = 1.0f - std::exp(-speed60 * 60.0f * dt);
    return ImLerp(cur, target, ImClamp(k, 0.0f, 1.0f));
}

inline float EaseOutCubic(float t)
{
    const float c = ImClamp(t, 0.0f, 1.0f);
    const float inv = 1.0f - c;
    return 1.0f - inv * inv * inv;
}

inline ImU32 LerpColorU32(const ColorT& a, const ColorT& b, float t, float alpha = 1.0f)
{
    const float k = ImClamp(t, 0.0f, 1.0f);
    const float sa = ImGui::GetStyle().Alpha;
    return ImGui::ColorConvertFloat4ToU32(ImVec4(
        ImLerp(a.r, b.r, k),
        ImLerp(a.g, b.g, k),
        ImLerp(a.b, b.b, k),
        ImLerp(a.a, b.a, k) * sa * alpha));
}

inline void InitFontsAndStyle(ImGuiIO& io)
{
    const auto& museo500 = nl_fonts::Get_museo500_binary();
    const auto& faSolid  = nl_fonts::Get_font_awesome_binary();
    const auto& museo900 = nl_fonts::Get_museo900_binary();

    ImFontConfig baseCfg{};
    baseCfg.FontDataOwnedByAtlas = false;
    g_state.bodyFont = io.Fonts->AddFontFromMemoryTTF(
        const_cast<unsigned char*>(museo500.data()), static_cast<int>(museo500.size()), 14.0f, &baseCfg);

    static const ImWchar iconRanges[] = { NL_ICON_MIN_FA, NL_ICON_MAX_FA, 0 };
    ImFontConfig iconCfg{};
    iconCfg.MergeMode = true;
    iconCfg.PixelSnapH = true;
    iconCfg.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(
        const_cast<unsigned char*>(faSolid.data()), static_cast<int>(faSolid.size()), 13.0f,
        &iconCfg, iconRanges);

    ImFontConfig titleCfg{};
    titleCfg.FontDataOwnedByAtlas = false;
    g_state.titleFont = io.Fonts->AddFontFromMemoryTTF(
        const_cast<unsigned char*>(museo900.data()), static_cast<int>(museo900.size()), 21.0f, &titleCfg);

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.Alpha = 1.0f;
    style.WindowPadding = ImVec2(8.0f, 8.0f);
    style.WindowRounding = 12.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildRounding = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.PopupRounding = 8.0f;
    style.PopupBorderSize = 1.0f;
    style.FramePadding = ImVec2(5.0f, 3.0f);
    style.FrameRounding = 5.0f;
    style.FrameBorderSize = 0.0f;
    style.ItemSpacing = ImVec2(8.0f, 4.0f);
    style.ItemInnerSpacing = ImVec2(4.0f, 4.0f);
    style.ScrollbarSize = 4.0f;
    style.ScrollbarRounding = 12.0f;
    style.GrabMinSize = 0.0f;
    style.GrabRounding = 4.0f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text]                 = g_state.text.to_vec4(1.0f, false);
    c[ImGuiCol_TextDisabled]         = g_state.text_disabled.to_vec4(1.0f, false);
    c[ImGuiCol_WindowBg]             = g_state.body_bg.to_vec4(1.0f, false);
    c[ImGuiCol_ChildBg]              = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_PopupBg]              = g_state.group_hdr_bg.to_vec4(1.0f, false);
    c[ImGuiCol_Border]               = g_state.border.to_vec4(1.0f, false);
    c[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg]              = g_state.frame_inactive.to_vec4(1.0f, false);
    c[ImGuiCol_FrameBgHovered]       = g_state.frame_active.to_vec4(1.0f, false);
    c[ImGuiCol_FrameBgActive]        = g_state.frame_active.to_vec4(1.0f, false);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab]        = g_state.accent_color.to_vec4(0.75f, false);
    c[ImGuiCol_ScrollbarGrabHovered] = g_state.accent_bright.to_vec4(0.95f, false);
    c[ImGuiCol_ScrollbarGrabActive]  = g_state.accent_bright.to_vec4(1.0f, false);
    c[ImGuiCol_CheckMark]            = g_state.accent_bright.to_vec4(1.0f, false);
    c[ImGuiCol_SliderGrab]           = g_state.accent_bright.to_vec4(1.0f, false);
    c[ImGuiCol_SliderGrabActive]     = g_state.accent_bright.to_vec4(1.0f, false);
    c[ImGuiCol_Button]               = g_state.button.to_vec4(1.0f, false);
    c[ImGuiCol_ButtonHovered]        = g_state.button_hovered.to_vec4(1.0f, false);
    c[ImGuiCol_ButtonActive]         = g_state.button_active.to_vec4(1.0f, false);
    c[ImGuiCol_Header]               = g_state.frame_active.to_vec4(0.85f, false);
    c[ImGuiCol_HeaderHovered]        = g_state.frame_active.to_vec4(1.0f, false);
    c[ImGuiCol_HeaderActive]         = g_state.accent_color.to_vec4(0.55f, false);
    c[ImGuiCol_Separator]            = g_state.border.to_vec4(1.0f, false);
    c[ImGuiCol_TextSelectedBg]       = g_state.accent_color.to_vec4(0.55f, false);
}

inline void DrawAegisEmblem(ImDrawList* draw, const ImVec2& center, float size, float animTime)
{
    const float r = size * 0.5f;
    const ImVec2 tl(center.x - r, center.y - r);
    const ImVec2 br(center.x + r, center.y + r);

    // Soft breathing crimson aura + animated orbital halo arc
    const float pulse = 0.5f + 0.5f * std::sin(animTime * 2.6f);
    draw->AddCircleFilled(center, r + 6.0f + pulse * 2.5f, g_state.accent_color.to_u32(0.11f + 0.05f * pulse), 28);

    const float orbitA = animTime * 2.1f;
    draw->PathClear();
    draw->PathArcTo(center, r + 3.6f, orbitA, orbitA + 1.85f, 24);
    draw->PathStroke(g_state.accent_bright.to_u32(0.85f), 0, 1.5f);

    draw->AddRectFilled(tl, br, IM_COL32(28, 16, 22, 255), size * 0.24f);
    draw->AddRect(tl, br, IM_COL32(244, 63, 94, 85), size * 0.24f, 0, 1.1f);

    const float pad = size * 0.14f;
    const ImVec2 logoTl(tl.x + pad, tl.y + pad);
    const ImVec2 logoBr(br.x - pad, br.y - pad);
    const float logoSz = size - pad * 2.0f;

    if (g_state.logoSrv) {
        draw->AddImage(reinterpret_cast<ImTextureID>(g_state.logoSrv), logoTl, logoBr);
    } else {
        // Faceted crimson 'A' vector fallback matching the new Aegis brand mark.
        auto pt = [&](float nx, float ny) -> ImVec2 {
            return ImVec2(logoTl.x + nx * logoSz, logoTl.y + ny * logoSz);
        };
        ImVec2 leftArm[4]  = { pt(0.48f, 0.11f), pt(0.48f, 0.25f), pt(0.23f, 0.75f), pt(0.08f, 0.89f) };
        ImVec2 leftIn[4]   = { pt(0.48f, 0.25f), pt(0.48f, 0.42f), pt(0.37f, 0.64f), pt(0.23f, 0.75f) };
        ImVec2 bar[4]      = { pt(0.23f, 0.75f), pt(0.37f, 0.64f), pt(0.69f, 0.57f), pt(0.28f, 0.80f) };
        ImVec2 rightTop[4] = { pt(0.52f, 0.11f), pt(0.76f, 0.53f), pt(0.70f, 0.55f), pt(0.52f, 0.25f) };
        ImVec2 rightBot[4] = { pt(0.77f, 0.57f), pt(0.92f, 0.89f), pt(0.75f, 0.89f), pt(0.65f, 0.72f) };
        draw->AddConvexPolyFilled(leftArm, 4, IM_COL32(235, 24, 52, 255));
        draw->AddConvexPolyFilled(leftIn, 4, IM_COL32(128, 10, 28, 255));
        draw->AddConvexPolyFilled(bar, 4, IM_COL32(215, 20, 48, 255));
        draw->AddConvexPolyFilled(rightTop, 4, IM_COL32(235, 24, 52, 255));
        draw->AddConvexPolyFilled(rightBot, 4, IM_COL32(196, 16, 42, 255));
    }

    // Crimson emblem status dot, top right.
    draw->AddCircleFilled(ImVec2(center.x + r * 0.62f, center.y - r * 0.62f),
                          size * 0.09f, IM_COL32(244, 63, 94, 255));
}

// Truncates to fit a pixel width, appending an ellipsis. Static buffer: the
// caller consumes the result in the same draw pass that produced it.
inline const char* FitTextToWidth(const char* text, float maxW)
{
    static char out[128];
    if (!text || !text[0]) return "";
    std::snprintf(out, sizeof(out), "%s", text);
    if (maxW <= 0.0f) return out;
    if (ImGui::CalcTextSize(out).x <= maxW) return out;

    const size_t len = std::strlen(text);
    size_t keep = len > 0 ? len - 1 : 0;
    for (;;) {
        std::snprintf(out, sizeof(out), "%.*s...", static_cast<int>(keep), text);
        if (keep == 0 || ImGui::CalcTextSize(out).x <= maxW) break;
        --keep;
    }
    return out;
}

inline void DrawWindowShell(ImDrawList* draw, const ImVec2& pos, const ImVec2& size,
                            const char* brandText, const char* statusLabel, const char* statusValue,
                            const char* holderName, const char* licenceText,
                            bool isVipPlan = false)
{
    const float rounding = ImGui::GetStyle().WindowRounding;
    const float sidebarW = 194.0f;
    const float headerH = 62.0f;
    const float t = static_cast<float>(ImGui::GetTime());

    // Three-zone Crimson Obsidian shell: sidebar, top header bar, main content canvas
    draw->AddRectFilled(pos, pos + ImVec2(sidebarW, size.y),
                        g_state.sidebar_bg.to_u32(), rounding, ImDrawFlags_RoundCornersLeft);
    draw->AddRectFilled(pos + ImVec2(sidebarW, 0.0f), pos + ImVec2(size.x, headerH),
                        g_state.header_bg.to_u32(), rounding, ImDrawFlags_RoundCornersTopRight);
    draw->AddRectFilled(pos + ImVec2(sidebarW, headerH), pos + size,
                        g_state.body_bg.to_u32(), rounding, ImDrawFlags_RoundCornersBottomRight);

    draw->PushClipRect(pos, pos + size, true);

    // Subtle architectural micro-dot grid in the main canvas
    const ImU32 gridDotCol = g_state.text.to_u32(0.032f);
    for (float gx = pos.x + sidebarW + 18.0f; gx < pos.x + size.x - 10.0f; gx += 22.0f) {
        for (float gy = pos.y + headerH + 18.0f; gy < pos.y + size.y - 10.0f; gy += 22.0f) {
            draw->AddRectFilled(ImVec2(gx, gy), ImVec2(gx + 1.5f, gy + 1.5f), gridDotCol);
        }
    }

    // Breathing ambient crimson aurora wash inside sidebar & header
    const float breath = 0.85f + 0.15f * std::sin(t * 1.8f);
    const ImU32 glowTopL = g_state.accent_color.to_u32(0.18f * breath);
    const ImU32 glowTopR = g_state.accent_deep.to_u32(0.09f * breath);
    const ImU32 glowZero = g_state.accent_color.to_u32(0.0f);
    draw->AddRectFilledMultiColor(
        pos, pos + ImVec2(sidebarW, 130.0f),
        glowTopL, glowTopR, glowZero, glowZero);
    draw->AddRectFilledMultiColor(
        pos + ImVec2(sidebarW, 0.0f), pos + ImVec2(size.x, headerH + 80.0f),
        glowTopR, glowZero, glowZero, glowZero);

    // Signature crimson laser rim + continuous travelling shimmer beam along the top edge
    const float barInset = 18.0f;
    const float midX = pos.x + size.x * 0.5f;
    draw->AddRectFilledMultiColor(
        ImVec2(pos.x + barInset, pos.y),
        ImVec2(midX, pos.y + 2.0f),
        g_state.accent_deep.to_u32(0.18f), g_state.accent_color.to_u32(0.85f),
        g_state.accent_color.to_u32(0.85f), g_state.accent_deep.to_u32(0.18f));
    draw->AddRectFilledMultiColor(
        ImVec2(midX, pos.y),
        ImVec2(pos.x + size.x - barInset, pos.y + 2.0f),
        g_state.accent_color.to_u32(0.85f), g_state.accent_deep.to_u32(0.18f),
        g_state.accent_deep.to_u32(0.18f), g_state.accent_color.to_u32(0.85f));

    const float sweepW = 140.0f;
    const float sweepX = pos.x - sweepW + std::fmod(t * 190.0f, size.x + sweepW * 2.0f);
    draw->AddRectFilledMultiColor(
        ImVec2(sweepX, pos.y), ImVec2(sweepX + sweepW * 0.5f, pos.y + 2.4f),
        g_state.accent_bright.to_u32(0.0f), g_state.text.to_u32(0.85f),
        g_state.text.to_u32(0.85f), g_state.accent_bright.to_u32(0.0f));
    draw->AddRectFilledMultiColor(
        ImVec2(sweepX + sweepW * 0.5f, pos.y), ImVec2(sweepX + sweepW, pos.y + 2.4f),
        g_state.text.to_u32(0.85f), g_state.accent_bright.to_u32(0.0f),
        g_state.accent_bright.to_u32(0.0f), g_state.text.to_u32(0.85f));
    draw->PopClipRect();

    // Subtle interior dividers & crisp crimson-tinted outer border
    const ImU32 divCol = g_state.border.to_u32();
    draw->AddLine(pos + ImVec2(sidebarW, 2.0f), pos + ImVec2(sidebarW, size.y - 2.0f), divCol);
    draw->AddLine(pos + ImVec2(sidebarW, headerH), pos + ImVec2(size.x - 1.0f, headerH), divCol);
    draw->AddRect(pos, pos + size, g_state.border_accent.to_u32(0.42f), rounding, ImDrawFlags_RoundCornersAll, 1.0f);

    // Brand Lockup: animated Aegis shield emblem + dual-tone "AEGIS ESP" wordmark
    DrawAegisEmblem(draw, pos + ImVec2(32.0f, 34.0f), 28.0f, t);

    ImFont* tf = g_state.titleFont ? g_state.titleFont : ImGui::GetFont();
    const float tSize = tf->FontSize;
    const char* spacePos = brandText ? std::strchr(brandText, ' ') : nullptr;
    const ImVec2 brandPos = pos + ImVec2(55.0f, 16.0f);
    if (spacePos) {
        const std::string firstWord(brandText, static_cast<size_t>(spacePos - brandText));
        const char* secondWord = spacePos + 1;
        const ImVec2 w1Sz = tf->CalcTextSizeA(tSize, FLT_MAX, 0.0f, firstWord.c_str());
        draw->AddText(tf, tSize, brandPos + ImVec2(1.0f, 1.0f), g_state.accent_deep.to_u32(0.85f), firstWord.c_str());
        draw->AddText(tf, tSize, brandPos, g_state.text.to_u32(), firstWord.c_str());

        const ImVec2 w2Pos(brandPos.x + w1Sz.x + 5.0f, brandPos.y);
        draw->AddText(tf, tSize, w2Pos + ImVec2(0.0f, 1.0f), g_state.accent_deep.to_u32(0.90f), secondWord);
        draw->AddText(tf, tSize, w2Pos, g_state.accent_bright.to_u32(), secondWord);
    } else if (brandText) {
        draw->AddText(tf, tSize, brandPos + ImVec2(1.0f, 0.0f), g_state.accent_color.to_u32(), brandText);
        draw->AddText(tf, tSize, brandPos, g_state.text.to_u32(), brandText);
    }

    // Crisp micro edition pill under brand lockup (reflects active subscription plan)
    const char* planPill = isVipPlan ? "VIP EDITION" : "STANDARD SUITE";
    const ImVec2 pillSz = ImGui::CalcTextSize(planPill);
    const ImVec2 tagMin = pos + ImVec2(55.0f, 39.0f);
    const ImVec2 tagMax = tagMin + ImVec2(pillSz.x + 14.0f, 16.0f);
    if (isVipPlan) {
        draw->AddRectFilled(tagMin, tagMax, IM_COL32(62, 42, 12, 220), 8.0f);
        draw->AddRect(tagMin, tagMax, IM_COL32(245, 158, 11, 145), 8.0f);
        draw->AddText(tagMin + ImVec2(7.0f, 1.0f), IM_COL32(252, 211, 77, 255), planPill);
    } else {
        draw->AddRectFilled(tagMin, tagMax, g_state.frame_active.to_u32(0.70f), 8.0f);
        draw->AddRect(tagMin, tagMax, g_state.border_accent.to_u32(0.45f), 8.0f);
        draw->AddText(tagMin + ImVec2(7.0f, 1.0f), g_state.accent_bright.to_u32(0.92f), planPill);
    }

    // Telemetry strip along the bottom of the main pane, aligned with the
    // sidebar footer card so it never collides with header subtabs, the menu
    // hotkey pill, or the close button on any plan or tab width.
    if (statusValue && statusValue[0]) {
        const float sLeft = pos.x + sidebarW + 16.0f;
        const float sRight = pos.x + size.x - 16.0f;
        const ImVec2 vSz = ImGui::CalcTextSize(statusValue);
        const float vy = pos.y + size.y - 28.0f + (16.0f - vSz.y) * 0.5f;
        const float vx = (std::max)(sLeft + 14.0f, sRight - vSz.x);
        draw->PushClipRect(ImVec2(sLeft, pos.y + size.y - 32.0f), ImVec2(sRight + 2.0f, pos.y + size.y - 8.0f), true);
        if (statusLabel && statusLabel[0]) {
            const ImVec2 lSz = ImGui::CalcTextSize(statusLabel);
            draw->AddText(ImVec2(vx - lSz.x - 10.0f, vy), g_state.text.to_u32(0.82f), statusLabel);
        }
        draw->AddCircleFilled(ImVec2(vx - 10.0f, vy + vSz.y * 0.5f + 0.5f), 2.8f,
                              g_state.accent_bright.to_u32(0.85f), 12);
        draw->AddText(ImVec2(vx, vy), g_state.text_disabled.to_u32(0.92f), statusValue);
        draw->PopClipRect();
    }

    // Sidebar bottom identity card: account name on the first row, live
    // licence countdown on the second. Both come from the loader through the
    // inherited environment block and are display-only - the feature gate
    // reads the ECDSA plan claim, never these strings.
    const ImVec2 footMin = pos + ImVec2(12.0f, size.y - 58.0f);
    const ImVec2 footMax = pos + ImVec2(sidebarW - 12.0f, size.y - 12.0f);
    draw->AddRectFilled(footMin, footMax, g_state.group_box_bg.to_u32(), 8.0f);
    draw->AddRect(footMin, footMax, g_state.border.to_u32(), 8.0f);

    const float innerL = footMin.x + 11.0f;
    const float innerR = footMax.x - 11.0f;

    // Expanding dual-ring live crimson pulse beacon
    const ImVec2 dotPos(innerL + 4.0f, footMin.y + 14.0f);
    const float wave = std::fmod(t * 0.85f, 1.0f);
    draw->AddCircle(dotPos, 3.6f + wave * 6.0f, g_state.accent_bright.to_u32((1.0f - wave) * 0.60f), 20, 1.2f);
    draw->AddCircleFilled(dotPos, 3.3f, g_state.accent_bright.to_u32(), 20);

    // Row 1: account name, clipped to the card so a long Discord handle can
    // never spill over the border.
    const float nameX = innerL + 14.0f;
    const char* nameTxt = (holderName && holderName[0]) ? holderName
                                                        : (brandText ? brandText : "AEGIS ESP");
    draw->AddText(ImVec2(nameX, footMin.y + 6.0f), g_state.text.to_u32(),
                  FitTextToWidth(nameTxt, innerR - nameX));

    // Row 2: license countdown, crimson while it runs.
    const char* licTxt = (licenceText && licenceText[0]) ? licenceText : "--";
    draw->AddText(ImVec2(innerL, footMin.y + 25.0f), g_state.text_disabled.to_u32(), "LICENSE");
    const float licLblW = ImGui::CalcTextSize("LICENSE").x;
    const float licX = innerL + licLblW + 7.0f;
    draw->AddText(ImVec2(licX, footMin.y + 25.0f), g_state.accent_bright.to_u32(0.92f),
                  FitTextToWidth(licTxt, innerR - licX));

    // Subtle animated heartbeat activity line along bottom edge of footer card
    const float lineW = footMax.x - footMin.x - 16.0f;
    const float lineX = footMin.x + 8.0f;
    const float lineY = footMax.y - 4.0f;
    draw->AddRectFilled(ImVec2(lineX, lineY), ImVec2(lineX + lineW, lineY + 1.6f), g_state.frame_inactive.to_u32(), 1.0f);
    const float scanPos = std::fmod(t * 75.0f, lineW + 44.0f) - 44.0f;
    const float segL = ImClamp(lineX + scanPos, lineX, lineX + lineW);
    const float segR = ImClamp(lineX + scanPos + 44.0f, lineX, lineX + lineW);
    if (segR > segL) {
        draw->AddRectFilledMultiColor(
            ImVec2(segL, lineY), ImVec2(segR, lineY + 1.8f),
            g_state.accent_color.to_u32(0.0f), g_state.accent_bright.to_u32(0.95f),
            g_state.accent_bright.to_u32(0.95f), g_state.accent_color.to_u32(0.0f));
    }
}

inline void GroupTitle(const char* name)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return;

    const ImVec2 pos = window->DC.CursorPos;
    ImDrawList* draw = window->DrawList;
    draw->AddRectFilled(ImVec2(pos.x + 6.0f, pos.y + 3.0f),
                        ImVec2(pos.x + 8.5f, pos.y + 11.0f),
                        g_state.accent_color.to_u32(0.90f), 1.5f);

    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.88f, 0.90f, 0.48f));
    ImGui::TextUnformatted(name);
    ImGui::PopStyleColor();
}

inline bool Tab(const char* icon, const char* label, bool selected, bool activeDot = false)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiID id = window->GetID(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, nullptr, true);
    const ImVec2 pos = window->DC.CursorPos;
    ImDrawList* draw = window->DrawList;

    const ImRect bb(pos, pos + ImVec2(ImGui::GetWindowWidth(), 34.0f));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> values;
    float& anim = values[id];
    anim = SmoothLerp(anim, selected ? 1.0f : (hovered ? 0.42f : 0.0f), 0.14f);

    if (selected) {
        g_state.tabRailTargetY = bb.Min.y + 6.0f;
        if (!g_state.tabRailPrimed) {
            g_state.tabRailY = g_state.tabRailTargetY;
            g_state.tabRailPrimed = true;
        }
    }

    if (anim > 0.005f) {
        draw->AddRectFilled(bb.Min, bb.Max, g_state.frame_active.to_u32(0.75f * anim), 7.0f);
        draw->PushClipRect(bb.Min, bb.Max, true);
        draw->AddRectFilledMultiColor(
            bb.Min, bb.Max,
            g_state.accent_color.to_u32(0.26f * anim), g_state.accent_color.to_u32(0.02f * anim),
            g_state.accent_color.to_u32(0.02f * anim), g_state.accent_color.to_u32(0.26f * anim));
        draw->PopClipRect();

        if (selected) {
            draw->AddRect(bb.Min, bb.Max, g_state.border_accent.to_u32(0.55f * anim), 7.0f);
        }
    }

    // Subtle rightward text nudge on hover/select for tactile responsiveness
    const float nudgeX = 2.5f * anim;
    draw->AddText(ImVec2(bb.Min.x + 14.0f + nudgeX * 0.5f, bb.GetCenter().y - label_size.y * 0.5f),
                  selected ? g_state.accent_bright.to_u32()
                           : (hovered ? g_state.accent_color.to_u32(0.95f) : g_state.accent_color.to_u32(0.68f)),
                  icon);
    draw->AddText(ImVec2(bb.Min.x + 38.0f + nudgeX, bb.GetCenter().y - label_size.y * 0.5f),
                  selected ? g_state.text.to_u32()
                           : (hovered ? g_state.text.to_u32(0.90f) : g_state.text_disabled.to_u32()),
                  label);

    if (activeDot) {
        const float t = static_cast<float>(ImGui::GetTime());
        const float glow = 0.65f + 0.35f * std::sin(t * 4.2f);
        const ImVec2 dotPos(bb.Max.x - 13.0f, bb.GetCenter().y);
        draw->AddCircleFilled(dotPos, 6.0f, g_state.emerald.to_u32(0.24f * glow), 16);
        draw->AddCircleFilled(dotPos, 2.9f, g_state.emerald.to_u32(0.98f), 16);
    }

    return pressed;
}

// Call once at the end of the sidebar child to draw the smoothly gliding vertical crimson rail
inline void DrawSidebarTabRail()
{
    if (!g_state.tabRailPrimed)
        return;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window)
        return;
    g_state.tabRailY = SmoothLerp(g_state.tabRailY, g_state.tabRailTargetY, 0.22f);
    ImDrawList* draw = window->DrawList;
    const float railX = window->Pos.x + 1.5f;
    const float railH = 22.0f;
    draw->AddRectFilled(ImVec2(railX - 1.0f, g_state.tabRailY - 1.0f),
                        ImVec2(railX + 5.5f, g_state.tabRailY + railH + 1.0f),
                        g_state.accent_color.to_u32(0.32f), 3.0f);
    draw->AddRectFilled(ImVec2(railX, g_state.tabRailY),
                        ImVec2(railX + 3.2f, g_state.tabRailY + railH),
                        g_state.accent_bright.to_u32(), 2.0f);
}

inline bool Subtab(const char* label, bool selected, int count, ImDrawFlags flags)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiID id = window->GetID(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, nullptr, true);
    const ImVec2 pos = window->DC.CursorPos;
    ImDrawList* draw = window->DrawList;

    const float tabW = ImGui::GetWindowWidth() / static_cast<float>(count > 0 ? count : 1);
    const ImRect bb(pos, pos + ImVec2(tabW, ImGui::GetWindowHeight()));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> values;
    float& anim = values[id];
    anim = SmoothLerp(anim, selected ? 1.0f : (hovered ? 0.35f : 0.0f), 0.14f);

    if (selected) {
        g_state.subRailTargetX = bb.Min.x;
        g_state.subRailTargetW = bb.GetWidth();
        if (!g_state.subRailPrimed) {
            g_state.subRailX = g_state.subRailTargetX;
            g_state.subRailW = g_state.subRailTargetW;
            g_state.subRailPrimed = true;
        }
    }

    if (anim > 0.005f) {
        draw->AddRectFilled(bb.Min, bb.Max, g_state.frame_active.to_u32(0.90f * anim), 5.0f, flags);
    }

    draw->AddText(bb.GetCenter() - label_size * 0.5f,
                  selected ? g_state.text.to_u32()
                           : (hovered ? g_state.text.to_u32(0.88f) : g_state.text_disabled.to_u32()),
                  label);

    return pressed;
}

// Call once at the end of the subtab child to glide the crimson indicator horizontally
inline void DrawSubtabRail()
{
    if (!g_state.subRailPrimed)
        return;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window)
        return;
    g_state.subRailX = SmoothLerp(g_state.subRailX, g_state.subRailTargetX, 0.22f);
    g_state.subRailW = SmoothLerp(g_state.subRailW, g_state.subRailTargetW, 0.22f);
    const float inset = 10.0f;
    const float y = window->Pos.y + window->Size.y - 2.4f;
    window->DrawList->AddRectFilled(
        ImVec2(g_state.subRailX + inset, y),
        ImVec2(g_state.subRailX + g_state.subRailW - inset, y + 2.4f),
        g_state.accent_bright.to_u32(), 1.5f);
}

inline void GroupBox(const char* name, ImVec2 size_arg)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 pos = window->DC.CursorPos;

    std::string outerName(name);
    outerName += ".main";
    ImGui::BeginChild(outerName.c_str(), size_arg, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float hdrH = 32.0f;
    const ImVec2 cardMin = pos;
    const ImVec2 cardMax = pos + size_arg;

    // Hover-illuminated card rim animation
    const ImGuiID cardId = ImHashStr(outerName.c_str());
    const bool cardHovered = ImGui::IsMouseHoveringRect(cardMin, cardMax, false);
    static std::unordered_map<ImGuiID, float> cardHov;
    float& hAnim = cardHov[cardId];
    hAnim = SmoothLerp(hAnim, cardHovered ? 1.0f : 0.0f, 0.12f);

    // Elevated obsidian card + crisp header strip
    dl->AddRectFilled(cardMin, cardMax, g_state.group_box_bg.to_u32(), 10.0f);
    dl->AddRectFilled(cardMin, ImVec2(cardMax.x, cardMin.y + hdrH),
                      g_state.group_hdr_bg.to_u32(), 10.0f, ImDrawFlags_RoundCornersTop);

    // Specular crimson gradient highlight across top border (brightens on card hover)
    const float midX = cardMin.x + size_arg.x * 0.5f;
    dl->AddLine(ImVec2(cardMin.x + 14.0f, cardMin.y + 0.5f),
                ImVec2(midX, cardMin.y + 0.5f), g_state.accent_bright.to_u32(0.45f + 0.45f * hAnim), 1.3f);
    dl->AddLine(ImVec2(midX, cardMin.y + 0.5f),
                ImVec2(cardMax.x - 14.0f, cardMin.y + 0.5f), g_state.accent_deep.to_u32(0.30f + 0.35f * hAnim), 1.3f);

    dl->AddLine(ImVec2(cardMin.x + 1.0f, cardMin.y + hdrH),
                ImVec2(cardMax.x - 1.0f, cardMin.y + hdrH), g_state.border.to_u32());
    dl->AddRect(cardMin, cardMax,
                LerpColorU32(g_state.border, g_state.border_accent, hAnim * 0.65f), 10.0f);

    // Crimson pill accent bar + crisp header label
    dl->AddRectFilled(ImVec2(cardMin.x + 11.0f, cardMin.y + 8.0f),
                      ImVec2(cardMin.x + 14.0f, cardMin.y + hdrH - 8.0f),
                      g_state.accent_bright.to_u32(), 1.5f);
    const ImVec2 txtSz = ImGui::CalcTextSize(name);
    dl->AddText(ImVec2(cardMin.x + 22.0f, cardMin.y + (hdrH - txtSz.y) * 0.5f),
                g_state.text.to_u32(0.92f + 0.08f * hAnim), name);

    ImGui::SetCursorPos(ImVec2(13.0f, hdrH + 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 10.0f));
    ImGui::BeginChild(name, ImVec2(size_arg.x - 26.0f, size_arg.y - hdrH - 4.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_AlwaysUseWindowPadding);

    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, EaseOutCubic(g_state.anim));
}

inline void EndGroupBox()
{
    ImGui::PopStyleVar(2);
    ImGui::EndGroup();
    ImGui::EndChild();
    ImGui::PopStyleVar(1);
    ImGui::EndChild();
}

inline void Separator()
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return;

    const ImVec2 pos = window->DC.CursorPos;
    const float w = ImGui::GetContentRegionAvail().x;
    window->DrawList->AddLine(ImVec2(pos.x, pos.y + 1.0f), ImVec2(pos.x + w, pos.y + 1.0f),
                              g_state.border.to_u32());
    ImGui::ItemSize(ImVec2(w, 2.0f));
}

inline bool Button(const char* label, const ImVec2& size_arg = ImVec2(0.0f, 0.0f), bool accent = false)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const ImVec2 pos = window->DC.CursorPos;
    const ImVec2 size = ImGui::CalcItemSize(
        size_arg,
        label_size.x + style.FramePadding.x * 2.0f + 12.0f,
        label_size.y + style.FramePadding.y * 2.0f + 4.0f);

    const ImRect bb(pos, pos + size);
    ImGui::ItemSize(size, style.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> hovAnims;
    float& hov = hovAnims[id];
    hov = SmoothLerp(hov, hovered ? 1.0f : 0.0f, 0.16f);

    ImDrawList* draw = window->DrawList;
    const float t = static_cast<float>(ImGui::GetTime());

    if (accent) {
        const ImU32 cL = (held && hovered) ? g_state.accent_deep.to_u32() : g_state.accent_color.to_u32(0.88f + 0.12f * hov);
        const ImU32 cR = (held && hovered) ? g_state.accent_deep.to_u32() : g_state.accent_deep.to_u32(0.92f + 0.08f * hov);
        draw->AddRectFilled(bb.Min, bb.Max, cL, 6.0f);
        draw->PushClipRect(bb.Min, bb.Max, true);
        draw->AddRectFilledMultiColor(bb.Min, bb.Max, cL, cR, cR, cL);
        // Animated light sheen sweep on hovered accent button
        if (hov > 0.05f) {
            const float sx = bb.Min.x - 42.0f + std::fmod(t * 170.0f, bb.GetWidth() + 84.0f);
            draw->AddRectFilledMultiColor(
                ImVec2(sx, bb.Min.y), ImVec2(sx + 42.0f, bb.Max.y),
                g_state.text.to_u32(0.0f), g_state.text.to_u32(0.22f * hov),
                g_state.text.to_u32(0.22f * hov), g_state.text.to_u32(0.0f));
        }
        draw->PopClipRect();
        draw->AddRect(bb.Min, bb.Max, g_state.accent_bright.to_u32(0.80f), 6.0f);
    } else {
        const ImU32 bgCol = (held && hovered)
            ? g_state.button_active.to_u32()
            : LerpColorU32(g_state.button, g_state.button_hovered, hov);
        draw->AddRectFilled(bb.Min, bb.Max, bgCol, 6.0f);
        if (hov > 0.05f) {
            draw->PushClipRect(bb.Min, bb.Max, true);
            const float sx = bb.Min.x - 36.0f + std::fmod(t * 150.0f, bb.GetWidth() + 72.0f);
            draw->AddRectFilledMultiColor(
                ImVec2(sx, bb.Min.y), ImVec2(sx + 36.0f, bb.Max.y),
                g_state.accent_bright.to_u32(0.0f), g_state.accent_bright.to_u32(0.14f * hov),
                g_state.accent_bright.to_u32(0.14f * hov), g_state.accent_bright.to_u32(0.0f));
            draw->PopClipRect();
        }
        draw->AddRect(bb.Min, bb.Max, LerpColorU32(g_state.border, g_state.border_accent, hov), 6.0f);
    }

    const ImU32 textCol = (accent || hov > 0.25f) ? g_state.text.to_u32() : g_state.text.to_u32(0.82f);
    draw->AddText(bb.GetCenter() - label_size * 0.5f, textCol, label, label_end);

    return pressed;
}

inline bool Checkbox(const char* label, bool* v)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    ImDrawList* draw = window->DrawList;
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pillSize(36.0f, 19.0f);
    const ImVec2 pos = window->DC.CursorPos;
    const float rowH = ImMax(pillSize.y, label_size.y);

    const ImRect frame_bb(pos + ImVec2(w - pillSize.x, (rowH - pillSize.y) * 0.5f),
                          pos + ImVec2(w, (rowH + pillSize.y) * 0.5f));
    const ImRect total_bb(pos, pos + ImVec2(w, rowH));
    ImGui::ItemSize(total_bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(total_bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(total_bb, id, &hovered, &held);
    if (pressed) {
        *v = !(*v);
        ImGui::MarkItemEdited(id);
    }

    static std::unordered_map<ImGuiID, float> toggleAnims;
    static std::unordered_map<ImGuiID, float> hoverAnims;
    auto it = toggleAnims.find(id);
    if (it == toggleAnims.end())
        it = toggleAnims.emplace(id, *v ? 1.0f : 0.0f).first;
    it->second = SmoothLerp(it->second, *v ? 1.0f : 0.0f, 0.18f);
    float& hAnim = hoverAnims[id];
    hAnim = SmoothLerp(hAnim, hovered ? 1.0f : 0.0f, 0.16f);

    // Subtle full-row hover highlight backdrop
    if (hAnim > 0.01f) {
        draw->AddRectFilled(total_bb.Min - ImVec2(4.0f, 2.0f), total_bb.Max + ImVec2(4.0f, 2.0f),
                            g_state.frame_active.to_u32(0.28f * hAnim), 5.0f);
    }

    draw->AddText(ImVec2(total_bb.Min.x, frame_bb.GetCenter().y - label_size.y * 0.5f),
                  *v ? g_state.text.to_u32()
                     : LerpColorU32(g_state.text_disabled, g_state.text, hAnim * 0.75f),
                  label, label_end);

    // Smooth color-interpolated toggle track
    draw->AddRectFilled(frame_bb.Min, frame_bb.Max,
                        LerpColorU32(g_state.frame_inactive, g_state.accent_color, it->second), 10.0f);
    draw->AddRect(frame_bb.Min, frame_bb.Max,
                  LerpColorU32(g_state.border, g_state.accent_bright, ImMax(it->second * 0.75f, hAnim * 0.45f)), 10.0f);

    // Elastic knob pill stretch mid-transition + crimson glow halo when ON
    const float knobX = frame_bb.Min.x + 9.5f + 17.0f * it->second;
    const float cy = frame_bb.GetCenter().y;
    const float stretch = 1.0f + 0.32f * std::sin(3.1415926f * it->second);
    const float kr = 6.3f;

    if (it->second > 0.05f) {
        draw->AddCircleFilled(ImVec2(knobX, cy), kr + 2.8f, g_state.accent_bright.to_u32(0.24f * it->second), 24);
    }
    draw->AddRectFilled(
        ImVec2(knobX - kr * stretch, cy - kr),
        ImVec2(knobX + kr * stretch, cy + kr),
        LerpColorU32(g_state.text_disabled, g_state.text, it->second),
        kr);

    return pressed;
}

inline bool SliderScalar(const char* label, ImGuiDataType data_type, void* p_data,
                         const void* p_min, const void* p_max, const char* format,
                         ImGuiSliderFlags flags = 0)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    ImGuiContext& g = *GImGui;
    const ImGuiStyle& style = g.Style;
    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = window->DC.CursorPos;
    const float rowH = ImMax(20.0f, label_size.y + 2.0f);

    const float valW = 50.0f;
    const float trackW = 90.0f;
    const float gap = 8.0f;
    const float trackRight = w - valW - gap;
    const float trackLeft = trackRight - trackW;
    const float midY = pos.y + rowH * 0.5f;

    const ImRect frame_bb(ImVec2(pos.x + trackLeft, midY - 2.6f),
                          ImVec2(pos.x + trackRight, midY + 2.6f));
    const ImRect hit_bb(ImVec2(pos.x + trackLeft - 4.0f, pos.y),
                        ImVec2(pos.x + trackRight + 4.0f, pos.y + rowH));
    const ImRect number_bb(ImVec2(pos.x + w - valW, pos.y),
                           ImVec2(pos.x + w, pos.y + rowH));
    const ImRect total_bb(pos, pos + ImVec2(w, rowH));

    ImGui::ItemSize(total_bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(total_bb, id, &hit_bb))
        return false;

    if (!format)
        format = ImGui::DataTypeGetInfo(data_type)->PrintFmt;

    const bool hovered = ImGui::ItemHoverable(hit_bb, id, g.LastItemData.ItemFlags);
    const bool clicked = hovered && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, id);
    if (clicked) {
        ImGui::SetActiveID(id, window);
        ImGui::SetFocusID(id, window);
        ImGui::FocusWindow(window);
        g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
    }

    ImRect grab_bb;
    const bool value_changed = ImGui::SliderBehavior(
        hit_bb, id, data_type, p_data, p_min, p_max, format, flags, &grab_bb);
    if (value_changed)
        ImGui::MarkItemEdited(id);

    float frac = 0.0f;
    if (data_type == ImGuiDataType_Float) {
        const float v = *static_cast<const float*>(p_data);
        const float mn = *static_cast<const float*>(p_min);
        const float mx = *static_cast<const float*>(p_max);
        frac = (mx > mn) ? ImSaturate((v - mn) / (mx - mn)) : 0.0f;
    } else if (data_type == ImGuiDataType_S32) {
        const int v = *static_cast<const int*>(p_data);
        const int mn = *static_cast<const int*>(p_min);
        const int mx = *static_cast<const int*>(p_max);
        frac = (mx > mn) ? ImSaturate(static_cast<float>(v - mn) / static_cast<float>(mx - mn)) : 0.0f;
    }

    static std::unordered_map<ImGuiID, float> values;
    static std::unordered_map<ImGuiID, float> focusAnims;
    auto it = values.find(id);
    if (it == values.end())
        it = values.emplace(id, frac * frame_bb.GetWidth()).first;
    it->second = SmoothLerp(it->second, frac * frame_bb.GetWidth(), 0.20f);

    const bool active = (g.ActiveId == id);
    float& fAnim = focusAnims[id];
    fAnim = SmoothLerp(fAnim, (hovered || active) ? 1.0f : 0.0f, 0.18f);

    char value_buf[64]{};
    const char* value_buf_end = value_buf + ImGui::DataTypeFormatString(
        value_buf, IM_ARRAYSIZE(value_buf), data_type, p_data, format);

    ImDrawList* draw = window->DrawList;
    draw->AddText(ImVec2(total_bb.Min.x, midY - label_size.y * 0.5f),
                  LerpColorU32(g_state.text_disabled, g_state.text, fAnim * 0.95f),
                  label, label_end);

    draw->AddRectFilled(frame_bb.Min, frame_bb.Max, g_state.frame_inactive.to_u32(), 5.0f);
    if (it->second > 0.5f) {
        const ImVec2 fillMax(frame_bb.Min.x + it->second, frame_bb.Max.y);
        draw->AddRectFilled(frame_bb.Min, fillMax, g_state.accent_color.to_u32(), 5.0f);
        draw->PushClipRect(frame_bb.Min, fillMax, true);
        draw->AddRectFilledMultiColor(
            frame_bb.Min, fillMax,
            g_state.accent_deep.to_u32(), g_state.accent_bright.to_u32(),
            g_state.accent_bright.to_u32(), g_state.accent_deep.to_u32());
        draw->PopClipRect();
    }

    // Smoothly expanding dual-ring thumb knob with crimson halo on hover/drag
    const float knobX = ImClamp(frame_bb.Min.x + it->second, frame_bb.Min.x, frame_bb.Max.x);
    const float outerR = 5.2f + 1.5f * fAnim;
    if (fAnim > 0.02f) {
        draw->AddCircleFilled(ImVec2(knobX, midY), outerR + 3.2f * fAnim, g_state.accent_color.to_u32(0.28f * fAnim), 24);
    }
    draw->AddCircleFilled(ImVec2(knobX, midY), outerR, g_state.accent_bright.to_u32(), 24);
    draw->AddCircleFilled(ImVec2(knobX, midY), outerR * 0.48f, g_state.text.to_u32(), 20);

    draw->AddRectFilled(number_bb.Min, number_bb.Max,
                        LerpColorU32(g_state.frame_inactive, g_state.frame_active, fAnim * 0.65f), 5.0f);
    draw->AddRect(number_bb.Min, number_bb.Max,
                  LerpColorU32(g_state.border, g_state.border_accent, fAnim), 5.0f);

    const ImVec2 valSz = ImGui::CalcTextSize(value_buf, value_buf_end);
    const bool hoverNum = ImGui::IsMouseHoveringRect(number_bb.Min, number_bb.Max);
    if (hoverNum && valSz.x > number_bb.GetWidth() - 4.0f) {
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        const ImVec2 tipMin(number_bb.GetCenter().x - valSz.x * 0.5f - 4.0f, number_bb.Min.y - 1.0f);
        const ImVec2 tipMax(number_bb.GetCenter().x + valSz.x * 0.5f + 4.0f, number_bb.Max.y + 1.0f);
        fg->AddRectFilled(tipMin, tipMax, g_state.group_hdr_bg.to_u32(), 5.0f);
        fg->AddRect(tipMin, tipMax, g_state.border_accent.to_u32(), 5.0f);
        fg->AddText(ImVec2(number_bb.GetCenter().x - valSz.x * 0.5f, midY - valSz.y * 0.5f),
                    g_state.text.to_u32(), value_buf, value_buf_end);
    } else {
        draw->PushClipRect(number_bb.Min + ImVec2(2.0f, 0.0f), number_bb.Max - ImVec2(2.0f, 0.0f), true);
        const float tx = (valSz.x <= number_bb.GetWidth() - 4.0f)
            ? (number_bb.GetCenter().x - valSz.x * 0.5f)
            : (number_bb.Min.x + 3.0f);
        draw->AddText(ImVec2(tx, midY - valSz.y * 0.5f), g_state.text.to_u32(), value_buf, value_buf_end);
        draw->PopClipRect();
    }

    return value_changed;
}

inline bool SliderFloat(const char* label, float* v, float v_min, float v_max,
                        const char* format = "%.2f", ImGuiSliderFlags flags = 0)
{
    return SliderScalar(label, ImGuiDataType_Float, v, &v_min, &v_max, format, flags);
}

inline bool SliderInt(const char* label, int* v, int v_min, int v_max,
                      const char* format = "%d", ImGuiSliderFlags flags = 0)
{
    return SliderScalar(label, ImGuiDataType_S32, v, &v_min, &v_max, format, flags);
}

inline bool Selectable(const char* label, bool selected)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);
    const ImVec2 pos = window->DC.CursorPos;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImRect bb(pos, pos + ImVec2(w, label_size.y + 7.0f));

    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> values;
    float& anim = values[id];
    anim = SmoothLerp(anim, selected ? 1.0f : (hovered ? 0.50f : 0.0f), 0.16f);

    if (anim > 0.005f)
        window->DrawList->AddRectFilled(bb.Min, bb.Max, g_state.frame_active.to_u32(0.85f * anim), 5.0f);

    if (selected) {
        window->DrawList->AddCircleFilled(ImVec2(bb.Min.x + 7.0f, bb.GetCenter().y), 2.5f,
                                          g_state.accent_bright.to_u32(), 12);
    }

    window->DrawList->AddText(
        ImVec2(bb.Min.x + (selected ? 15.0f : 7.0f + 2.0f * anim), bb.GetCenter().y - label_size.y * 0.5f),
        selected ? g_state.text.to_u32()
                 : LerpColorU32(g_state.text_disabled, g_state.text, anim * 0.85f),
        label, label_end);

    if (pressed && (window->Flags & ImGuiWindowFlags_Popup))
        ImGui::CloseCurrentPopup();

    return pressed;
}

inline bool Combo(const char* label, int* current_item, const char* const items[], int items_count)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    ImGuiContext& g = *GImGui;
    const ImGuiStyle& style = g.Style;
    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 boxSz(134.0f, label_size.y + style.FramePadding.y * 2.0f + 3.0f);
    const ImVec2 pos = window->DC.CursorPos;

    const ImRect bb(pos + ImVec2(w - boxSz.x, 0.0f), pos + ImVec2(w, boxSz.y));
    const ImRect total_bb(pos, bb.Max);

    ImGui::ItemSize(total_bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(total_bb, id, &bb))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    const ImGuiID popup_id = ImHashStr("##NLComboPopup", 0, id);
    bool popup_open = ImGui::IsPopupOpen(popup_id, ImGuiPopupFlags_None);
    if (pressed && !popup_open) {
        ImGui::OpenPopupEx(popup_id, ImGuiPopupFlags_None);
        popup_open = true;
    }

    static std::unordered_map<ImGuiID, float> hovAnims;
    static std::unordered_map<ImGuiID, float> openAnims;
    float& anim = hovAnims[id];
    float& oAnim = openAnims[id];
    anim = SmoothLerp(anim, (popup_open || hovered) ? 1.0f : 0.0f, 0.14f);
    oAnim = SmoothLerp(oAnim, popup_open ? 1.0f : 0.0f, 0.18f);

    ImDrawList* draw = window->DrawList;
    draw->AddRectFilled(bb.Min, bb.Max,
                        LerpColorU32(g_state.frame_inactive, g_state.frame_active, anim * 0.85f), 5.0f);
    draw->AddRect(bb.Min, bb.Max, LerpColorU32(g_state.border, g_state.border_accent, anim), 5.0f);

    const char* preview = (*current_item >= 0 && *current_item < items_count) ? items[*current_item] : "";
    const ImVec2 prevSz = ImGui::CalcTextSize(preview);
    draw->PushClipRect(bb.Min + ImVec2(6.0f, 0.0f), bb.Max - ImVec2(20.0f, 0.0f), true);
    draw->AddText(ImVec2(bb.Min.x + 8.0f, bb.GetCenter().y - prevSz.y * 0.5f),
                  LerpColorU32(g_state.text_disabled, g_state.text, 0.55f + 0.45f * anim), preview);
    draw->PopClipRect();

    // Animated rotating chevron arrow (rotates smoothly 180 deg on open)
    const ImVec2 cCenter(bb.Max.x - 11.0f, bb.GetCenter().y);
    const float ang = oAnim * 3.1415926f;
    const float ca = std::cos(ang), sa = std::sin(ang);
    auto rotPt = [&](float lx, float ly) -> ImVec2 {
        return ImVec2(cCenter.x + lx * ca - ly * sa, cCenter.y + lx * sa + ly * ca);
    };
    const ImU32 chevCol = LerpColorU32(g_state.text_disabled, g_state.accent_bright, ImMax(oAnim, anim * 0.6f));
    draw->AddLine(rotPt(-3.6f, -1.6f), rotPt(0.0f, 2.0f), chevCol, 1.5f);
    draw->AddLine(rotPt(0.0f, 2.0f), rotPt(3.6f, -1.6f), chevCol, 1.5f);

    draw->AddText(ImVec2(total_bb.Min.x, bb.GetCenter().y - label_size.y * 0.5f),
                  LerpColorU32(g_state.text_disabled, g_state.text, anim * 0.95f),
                  label, label_end);

    bool value_changed = false;
    if (popup_open) {
        ImGui::SetNextWindowPos(ImVec2(bb.Min.x, bb.Max.y + 4.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(bb.GetWidth(), 0.0f), ImVec2(bb.GetWidth() + 44.0f, 220.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, g_state.group_hdr_bg.to_vec4(1.0f, false));
        ImGui::PushStyleColor(ImGuiCol_Border, g_state.border_accent.to_vec4(0.85f, false));

        if (ImGui::BeginPopupEx(popup_id,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_Popup |
                                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
            for (int i = 0; i < items_count; ++i) {
                const bool isSel = (*current_item == i);
                if (Selectable(items[i], isSel)) {
                    if (*current_item != i) {
                        *current_item = i;
                        value_changed = true;
                    }
                }
            }
            ImGui::EndPopup();
        }

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
    }

    return value_changed;
}

inline bool InputText(const char* label, char* buf, size_t buf_size, const char* hint = nullptr)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const bool hasLabel = (label != label_end);
    const float w = ImGui::GetContentRegionAvail().x;

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 4.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, g_state.frame_inactive.to_vec4());
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, g_state.frame_active.to_vec4());
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, g_state.frame_active.to_vec4());
    ImGui::PushStyleColor(ImGuiCol_Border, g_state.border_accent.to_vec4(0.65f));

    bool changed = false;
    if (hasLabel) {
        const ImVec2 lblSz = ImGui::CalcTextSize(label, label_end, true);
        const ImVec2 startPos = window->DC.CursorPos;
        const float boxW = 134.0f;
        window->DrawList->AddText(
            ImVec2(startPos.x, startPos.y + 4.0f),
            g_state.text_disabled.to_u32(), label, label_end);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax(lblSz.x + 8.0f, w - boxW));
        ImGui::SetNextItemWidth(boxW);
        std::string hiddenId = std::string("##nl_in_") + label;
        changed = hint ? ImGui::InputTextWithHint(hiddenId.c_str(), hint, buf, buf_size)
                       : ImGui::InputText(hiddenId.c_str(), buf, buf_size);
    } else {
        ImGui::SetNextItemWidth(w);
        changed = hint ? ImGui::InputTextWithHint(label, hint, buf, buf_size)
                       : ImGui::InputText(label, buf, buf_size);
    }

    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
    return changed;
}

inline bool ColorEdit4(const char* label, float col[4])
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiID id = window->GetID(label);
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const float w = ImGui::GetContentRegionAvail().x;
    const float swatchSz = 19.0f;
    const float rowH = ImMax(swatchSz, label_size.y);
    const ImVec2 pos = window->DC.CursorPos;

    const ImRect swatch_bb(pos + ImVec2(w - swatchSz, (rowH - swatchSz) * 0.5f),
                           pos + ImVec2(w, (rowH + swatchSz) * 0.5f));
    const ImRect total_bb(pos, pos + ImVec2(w, rowH));

    ImGui::ItemSize(total_bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(total_bb, id, &swatch_bb))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(swatch_bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> hAnims;
    float& hAnim = hAnims[id];
    hAnim = SmoothLerp(hAnim, hovered ? 1.0f : 0.0f, 0.18f);

    ImDrawList* draw = window->DrawList;
    if (label != label_end) {
        draw->AddText(ImVec2(total_bb.Min.x, swatch_bb.GetCenter().y - label_size.y * 0.5f),
                      LerpColorU32(g_state.text_disabled, g_state.text, hAnim * 0.95f),
                      label, label_end);
    }

    const ImU32 swatchCol = ImGui::ColorConvertFloat4ToU32(ImVec4(col[0], col[1], col[2], 1.0f));
    const float r = swatchSz * 0.5f + 0.8f * hAnim;
    if (hAnim > 0.02f) {
        draw->AddCircleFilled(swatch_bb.GetCenter(), r + 3.0f * hAnim, g_state.accent_color.to_u32(0.28f * hAnim), 28);
    }
    draw->AddCircleFilled(swatch_bb.GetCenter(), r, swatchCol, 28);
    draw->AddCircle(swatch_bb.GetCenter(), r,
                    LerpColorU32(g_state.border, g_state.text, 0.35f + 0.65f * hAnim), 28, 1.3f);

    const ImGuiID popup_id = ImHashStr("##NLColorPopup", 0, id);
    if (pressed) {
        ImGui::OpenPopupEx(popup_id, ImGuiPopupFlags_None);
        ImGui::SetNextWindowPos(ImVec2(swatch_bb.Min.x - 160.0f, swatch_bb.Max.y + 6.0f), ImGuiCond_Appearing);
    }

    bool changed = false;
    if (ImGui::IsPopupOpen(popup_id, ImGuiPopupFlags_None)) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(8.0f, 8.0f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, g_state.group_hdr_bg.to_vec4(1.0f, false));
        ImGui::PushStyleColor(ImGuiCol_Border, g_state.border_accent.to_vec4(0.85f, false));

        if (ImGui::BeginPopupEx(popup_id,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_Popup |
                                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
            ImGui::SetNextItemWidth(175.0f);
            constexpr ImGuiColorEditFlags pickerFlags =
                ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoInputs |
                ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_PickerHueBar |
                ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_InputRGB |
                ImGuiColorEditFlags_Float;
            changed = ImGui::ColorPicker4("##picker", col, pickerFlags);
            ImGui::EndPopup();
        }

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);
    }

    return changed;
}

// Single-row tactile keycap keybind control:
//   [Label]                        [ key name ] [ x ]
// Returns 1 if the bind button was clicked, 2 if the clear button was clicked, 0 otherwise.
inline int KeyBindRow(const char* label, const char* keyText, bool armed, bool showClear = true)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return 0;

    const ImGuiStyle& style = ImGui::GetStyle();
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const ImVec2 label_size = ImGui::CalcTextSize(label, label_end, true);

    const float w = ImGui::GetContentRegionAvail().x;
    const float rowH = label_size.y + style.FramePadding.y * 2.0f + 3.0f;
    const float clearW = showClear ? rowH : 0.0f;
    const float gap = showClear ? 5.0f : 0.0f;
    const float btnW = showClear ? 108.0f : 134.0f;
    const ImVec2 pos = window->DC.CursorPos;

    const ImRect clear_bb(pos + ImVec2(w - clearW, 0.0f), pos + ImVec2(w, rowH));
    const ImRect bind_bb(pos + ImVec2(w - clearW - gap - btnW, 0.0f),
                         pos + ImVec2(w - clearW - gap, rowH));
    const ImRect total_bb(pos, pos + ImVec2(w, rowH));

    ImGui::ItemSize(total_bb, style.FramePadding.y);

    const ImGuiID bindId = window->GetID(label);
    const ImGuiID clearId = ImHashStr("##nl_kb_clear", 0, bindId);

    const bool bindAdded = ImGui::ItemAdd(bind_bb, bindId);
    const bool clearAdded = showClear ? ImGui::ItemAdd(clear_bb, clearId) : false;
    if (!bindAdded && !clearAdded)
        return 0;

    bool bindHovered = false, bindHeld = false;
    bool clearHovered = false, clearHeld = false;
    const bool bindPressed = bindAdded && ImGui::ButtonBehavior(bind_bb, bindId, &bindHovered, &bindHeld);
    const bool clearPressed = clearAdded && ImGui::ButtonBehavior(clear_bb, clearId, &clearHovered, &clearHeld);

    static std::unordered_map<ImGuiID, float> anims;
    float& anim = anims[bindId];
    anim = SmoothLerp(anim, (armed || bindHovered) ? 1.0f : 0.0f, 0.16f);

    ImDrawList* draw = window->DrawList;
    if (label != label_end) {
        draw->AddText(ImVec2(total_bb.Min.x, total_bb.GetCenter().y - label_size.y * 0.5f),
                      LerpColorU32(g_state.text_disabled, g_state.text, (armed || bindHovered || clearHovered) ? 0.95f : 0.0f),
                      label, label_end);
    }

    const float t = static_cast<float>(ImGui::GetTime());
    const float armedPulse = armed ? (0.65f + 0.35f * std::sin(t * 7.5f)) : 1.0f;

    draw->AddRectFilled(bind_bb.Min, bind_bb.Max,
                        LerpColorU32(g_state.frame_inactive, g_state.frame_active, anim), 5.0f);
    if (armed) {
        draw->AddRect(bind_bb.Min - ImVec2(1.0f, 1.0f), bind_bb.Max + ImVec2(1.0f, 1.0f),
                      g_state.accent_color.to_u32(0.35f * armedPulse), 6.0f, 0, 2.0f);
    }
    draw->AddRect(bind_bb.Min, bind_bb.Max,
                  armed ? g_state.accent_bright.to_u32(armedPulse)
                        : LerpColorU32(g_state.border, g_state.border_accent, anim),
                  5.0f);

    const char* shownText = armed ? "press key..." : (keyText ? keyText : "none");
    const ImVec2 txtSz = ImGui::CalcTextSize(shownText);
    draw->PushClipRect(bind_bb.Min + ImVec2(4.0f, 0.0f), bind_bb.Max - ImVec2(4.0f, 0.0f), true);
    const float tx = (txtSz.x <= bind_bb.GetWidth() - 8.0f)
        ? (bind_bb.GetCenter().x - txtSz.x * 0.5f)
        : (bind_bb.Min.x + 5.0f);
    draw->AddText(ImVec2(tx, bind_bb.GetCenter().y - txtSz.y * 0.5f),
                  armed ? g_state.accent_bright.to_u32()
                        : (bindHovered ? g_state.text.to_u32() : g_state.text.to_u32(0.86f)),
                  shownText);
    draw->PopClipRect();

    if (showClear) {
        const ImU32 cBg = (clearHeld && clearHovered)
            ? g_state.button_active.to_u32()
            : (clearHovered ? g_state.frame_active.to_u32() : g_state.frame_inactive.to_u32());
        draw->AddRectFilled(clear_bb.Min, clear_bb.Max, cBg, 5.0f);
        draw->AddRect(clear_bb.Min, clear_bb.Max,
                      clearHovered ? g_state.border_accent.to_u32(0.85f) : g_state.border.to_u32(), 5.0f);
        const ImVec2 xSz = ImGui::CalcTextSize(NL_ICON_TIMES);
        draw->AddText(clear_bb.GetCenter() - xSz * 0.5f,
                      clearHovered ? g_state.accent_bright.to_u32() : g_state.text_disabled.to_u32(),
                      NL_ICON_TIMES);
    }

    if (bindPressed)
        return 1;
    if (clearPressed)
        return 2;
    return 0;
}

// Crisp subsection header inside a GroupBox with crimson pill indicator and optional description.
inline void SectionHeader(const char* title, const char* desc = nullptr)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return;

    const ImVec2 pos = window->DC.CursorPos;
    const ImVec2 tsz = ImGui::CalcTextSize(title);
    ImDrawList* dl = window->DrawList;
    dl->AddRectFilled(ImVec2(pos.x, pos.y + 2.0f),
                      ImVec2(pos.x + 3.0f, pos.y + tsz.y - 2.0f),
                      g_state.accent_bright.to_u32(0.95f), 1.5f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 9.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, g_state.text.to_vec4(0.96f));
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();

    if (desc && desc[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text, g_state.text_disabled.to_vec4(0.86f));
        ImGui::TextWrapped("%s", desc);
        ImGui::PopStyleColor();
    }
}

// Compact muted description line directly beneath a feature toggle or setting.
inline void FeatureDesc(const char* text)
{
    if (!text || text[0] == '\0')
        return;
    ImGui::PushStyleColor(ImGuiCol_Text, g_state.text_disabled.to_vec4(0.84f));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// Clickable config preset card with Crimson Obsidian styling, active indicator,
// optional pill badge, and auto-sized wrapped summary text.
inline bool PresetCard(const char* idStr, const char* title, const char* badge,
                       const char* desc, bool active, bool recommended = false)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return false;

    const ImGuiID id = window->GetID(idStr);
    const ImVec2 pos = window->DC.CursorPos;
    const float w = ImGui::GetContentRegionAvail().x;
    const float padX = 12.0f;
    const float descTop = 30.0f;
    const float bottomPad = 10.0f;

    ImFont* font = ImGui::GetFont();
    const float fontSz = ImGui::GetFontSize();
    const float wrapW = ImMax(40.0f, w - padX * 2.0f);
    float descH = 0.0f;
    if (desc && desc[0] != '\0') {
        const ImVec2 dsz = font->CalcTextSizeA(fontSz, FLT_MAX, wrapW, desc);
        descH = dsz.y;
    }
    const float h = (descH > 0.0f) ? ImMax(64.0f, descTop + descH + bottomPad) : 42.0f;

    const ImRect bb(pos, pos + ImVec2(w, h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, id))
        return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    static std::unordered_map<ImGuiID, float> hoverMap;
    float& hov = hoverMap[id];
    hov = SmoothLerp(hov, (active || hovered) ? 1.0f : 0.0f, 0.16f);

    ImDrawList* draw = window->DrawList;
    const ImU32 bgCol = active
        ? g_state.frame_active.to_u32(0.88f)
        : (held && hovered) ? g_state.button_active.to_u32()
                            : LerpColorU32(g_state.frame_inactive, g_state.button_hovered, hov);
    draw->AddRectFilled(bb.Min, bb.Max, bgCol, 8.0f);

    if (active || hov > 0.05f) {
        const float tintA = active ? 0.14f : (0.08f * hov);
        draw->AddRectFilled(bb.Min + ImVec2(1.0f, 1.0f), bb.Max - ImVec2(1.0f, 1.0f),
                            g_state.accent_color.to_u32(tintA), 7.5f);
    }

    const ImU32 borderCol = active
        ? g_state.accent_bright.to_u32(0.82f)
        : LerpColorU32(g_state.border, g_state.border_accent, hov * 0.80f);
    draw->AddRect(bb.Min, bb.Max, borderCol, 8.0f, 0, active ? 1.3f : 1.0f);

    if (active) {
        draw->AddRectFilled(ImVec2(bb.Min.x + 2.0f, bb.Min.y + 10.0f),
                            ImVec2(bb.Min.x + 5.0f, bb.Max.y - 10.0f),
                            g_state.emerald.to_u32(0.95f), 2.0f);
    }

    const float titleY = bb.Min.y + 9.0f;
    float titleX = bb.Min.x + padX;
    if (active) {
        const ImVec2 dotPos(titleX + 4.0f, titleY + 7.0f);
        draw->AddCircleFilled(dotPos, 5.2f, g_state.emerald.to_u32(0.24f), 14);
        draw->AddCircleFilled(dotPos, 2.7f, g_state.emerald.to_u32(0.98f), 14);
        titleX += 14.0f;
    }

    draw->AddText(ImVec2(titleX, titleY),
                  active ? g_state.text.to_u32() : g_state.text.to_u32(0.93f),
                  title ? title : "");

    const char* pillTxt = active ? "ACTIVE" : badge;
    if (pillTxt && pillTxt[0] != '\0') {
        const ImVec2 psz = ImGui::CalcTextSize(pillTxt);
        const float pillW = psz.x + 12.0f;
        const float pillH = 17.0f;
        const ImVec2 pMin(bb.Max.x - padX - pillW, bb.Min.y + 8.0f);
        const ImVec2 pMax(pMin.x + pillW, pMin.y + pillH);
        const ImU32 pBg = active
            ? g_state.emerald.to_u32(0.18f)
            : (recommended ? g_state.accent_color.to_u32(0.24f) : g_state.button.to_u32(0.90f));
        const ImU32 pBdr = active
            ? g_state.emerald.to_u32(0.75f)
            : (recommended ? g_state.border_accent.to_u32(0.78f) : g_state.border.to_u32());
        const ImU32 pCol = active
            ? g_state.emerald.to_u32(0.98f)
            : (recommended ? g_state.accent_bright.to_u32(0.98f) : g_state.text_disabled.to_u32(0.92f));
        draw->AddRectFilled(pMin, pMax, pBg, 8.0f);
        draw->AddRect(pMin, pMax, pBdr, 8.0f);
        draw->AddText(ImVec2(pMin.x + 6.0f, pMin.y + (pillH - psz.y) * 0.5f), pCol, pillTxt);
    }

    if (desc && desc[0] != '\0') {
        const ImVec2 dMin(bb.Min.x + padX, bb.Min.y + descTop);
        draw->AddText(font, fontSz, dMin, g_state.text_disabled.to_u32(active ? 0.92f : 0.84f),
                      desc, nullptr, wrapW);
    }

    return pressed;
}

// Top-right Aegis Crimson Obsidian watermark pill (independent of ESP master).
// Returns bottom Y coordinate in screen pixels so top-right toasts avoid overlap.
inline float DrawAegisWatermark(ImDrawList* dl, int screenW, const char* versionStr,
                                float fps, const char* clockStr, const char* activeTags)
{
    if (!dl || screenW <= 0)
        return 12.0f;

    const float t = static_cast<float>(ImGui::GetTime());
    char infoBuf[192]{};
    if (activeTags && activeTags[0] != '\0') {
        std::snprintf(infoBuf, sizeof(infoBuf), "v%s  |  %s  |  %.0f fps  |  %s",
                      versionStr ? versionStr : "1.0.0",
                      activeTags,
                      static_cast<double>(fps),
                      clockStr ? clockStr : "");
    } else {
        std::snprintf(infoBuf, sizeof(infoBuf), "v%s  |  STANDBY  |  %.0f fps  |  %s",
                      versionStr ? versionStr : "1.0.0",
                      static_cast<double>(fps),
                      clockStr ? clockStr : "");
    }

    const char* brandA = "AEGIS";
    const ImVec2 brandSz = ImGui::CalcTextSize(brandA);
    const ImVec2 infoSz  = ImGui::CalcTextSize(infoBuf);

    const float emblemZone = 26.0f;
    const float padX = 11.0f;
    const float gapBrandInfo = 10.0f;
    const float boxH = 28.0f;
    const float boxW = padX + emblemZone + brandSz.x + gapBrandInfo + infoSz.x + padX;

    const ImVec2 pMin(static_cast<float>(screenW) - boxW - 14.0f, 12.0f);
    const ImVec2 pMax(pMin.x + boxW, pMin.y + boxH);

    // Elevated obsidian pill (all RGB channels > 0 so colorkey stays solid)
    dl->AddRectFilled(pMin, pMax, IM_COL32(16, 11, 14, 240), 7.0f);
    dl->AddRect(pMin, pMax, g_state.border_accent.to_u32(0.55f, false), 7.0f, 0, 1.1f);

    // Signature crimson top accent shimmer bar
    const float midX = (pMin.x + pMax.x) * 0.5f;
    dl->AddRectFilledMultiColor(
        ImVec2(pMin.x + 8.0f, pMin.y), ImVec2(midX, pMin.y + 2.0f),
        g_state.accent_deep.to_u32(0.25f, false), g_state.accent_bright.to_u32(0.95f, false),
        g_state.accent_bright.to_u32(0.95f, false), g_state.accent_deep.to_u32(0.25f, false));
    dl->AddRectFilledMultiColor(
        ImVec2(midX, pMin.y), ImVec2(pMax.x - 8.0f, pMin.y + 2.0f),
        g_state.accent_bright.to_u32(0.95f, false), g_state.accent_deep.to_u32(0.25f, false),
        g_state.accent_deep.to_u32(0.25f, false), g_state.accent_bright.to_u32(0.95f, false));

    // Miniature animated Aegis emblem
    const float midY = (pMin.y + pMax.y) * 0.5f;
    DrawAegisEmblem(dl, ImVec2(pMin.x + padX + 9.0f, midY + 0.5f), 15.0f, t);

    // Brand wordmark + crimson divider + live telemetry string
    const float bx = pMin.x + padX + emblemZone;
    dl->AddText(ImVec2(bx, midY - brandSz.y * 0.5f), g_state.accent_bright.to_u32(1.0f, false), brandA);

    const float sepX = bx + brandSz.x + gapBrandInfo * 0.5f;
    dl->AddLine(ImVec2(sepX, pMin.y + 7.0f), ImVec2(sepX, pMax.y - 7.0f),
                g_state.border_accent.to_u32(0.55f, false), 1.0f);

    dl->AddText(ImVec2(bx + brandSz.x + gapBrandInfo, midY - infoSz.y * 0.5f),
                g_state.text.to_u32(0.92f, false), infoBuf);

    return pMax.y;
}

} // namespace nl
