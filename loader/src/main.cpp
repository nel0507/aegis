// projects/AegisPlatform/loader/src/main.cpp
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wincodec.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "aegis_logo_data.h"
#include "api_client.h"
#include "dpapi_store.h"
#include "hwid.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

bool g_uiDebugLayout = false; // --ui-debug-layout: paint card box edges for layout checks
bool g_uiPreviewPopup = false; // --ui-preview-popup: open the settings modal for layout checks

constexpr int kWinWidth = 940;
constexpr int kWinHeight = 600;
constexpr int kCompactWinWidth = 432;
constexpr int kCompactSplashHeight = 360;
constexpr int kCompactSignInHeight = 450;
constexpr int kCompactRegisterHeight = 590;
constexpr int kTitleBarHeight = 48;

// One spacing scale for the whole window. Every card, label and button reads
// from these, so changing the rhythm is a change in one place instead of a hunt
// through forty hard-coded SetCursorPos calls.
constexpr float kGutter = 30.0f;   // window edge -> content
constexpr float kGap = 20.0f;      // column -> column
constexpr float kStack = 16.0f;    // card -> card inside a column
constexpr float kCardPadX = 22.0f;
constexpr float kCardPadY = 18.0f;
constexpr float kRowLabel = 11.0f; // label -> value

ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
IDXGISwapChain* g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
ID3D11ShaderResourceView* g_logoSrv = nullptr;
HWND g_hwnd = nullptr;
UINT g_resizeWidth = 0;
UINT g_resizeHeight = 0;

ImFont* g_fontRegular = nullptr;
ImFont* g_fontSemi = nullptr;
ImFont* g_fontTitle = nullptr;
ImFont* g_fontMono = nullptr;
ImFont* g_fontSmall = nullptr;
ImFont* g_fontSmallSemi = nullptr;
float g_titleBarRightInteractiveW = 280.0f;

struct Toast {
    std::string message;
    int level = 0; // 0 = info, 1 = success, 2 = error
    std::chrono::steady_clock::time_point created;
};

struct LoaderState {
    std::mutex mtx;
    std::mutex toastMtx;
    std::string apiBaseUrl = "https://rosaegis.vercel.app";
    std::string loaderVersion = "1.6.9";
    std::string hwid;

    // Server status
    bool statusLoaded = false;
    bool serverOnline = false;
    bool maintenanceMode = false;
    std::string maintenanceMsg;
    int pingMs = 0;

    // Auth state
    bool authenticated = false;
    bool busy = false;
    float progress = 0.0f;
    std::string busyLabel;
    std::string inlineError;
    std::string token;
    std::string sessionId;
    std::string username;
    std::string tier;
    std::string plan = "standard";
    std::string productSlug;
    std::string productName;
    std::string expiresAt;
    bool lifetime = false;
    int heartbeatIntervalSec = 45;
    long long serverTimeOffsetSec = 0;

    // Installed release & update state
    std::string installedVersion = "0.0.0";
    std::wstring installedFilePath;
    aegis::ReleaseInfo latestRelease;

    // Cloud configuration state (account-scoped, never HWID-bound)
    std::string cloudMessage = "Not synced yet.";
    std::string cloudUpdatedAt;
    bool cloudAutoSync = true;
    bool cloudSyncing = false;
    long long cloudLastSyncUnix = 0;
    std::string cloudState = "idle"; // idle | syncing | saved | pulled | error | off

    // Launch Splash state
    bool launchSplashActive = false;
    bool launchSuccess = false;
    bool requestFadeClose = false;
    float launchProgress = 0.0f;
    std::string launchStage;

    // Self-update state
    bool loaderUpdating = false;
    bool loaderUpdateComplete = false;
    float loaderUpdateProgress = 0.0f;
    std::string loaderUpdateStage;
    std::string loaderTargetVersion;

    // Notifications
    std::vector<Toast> toasts;
};

LoaderState g_state;
std::atomic<bool> g_statusCheckInFlight{ false };
std::atomic<bool> g_loaderUpdateStarted{ false };
std::atomic<bool> g_cloudBusy{ false };
bool g_showCloudPopup = false;
std::chrono::steady_clock::time_point g_lastStatusCheck{};
char g_keyInput[96] = {};
char g_serverUrlInput[256] = "https://rosaegis.vercel.app";
bool g_rememberMe = false;
bool g_showServerConfig = false;
std::chrono::steady_clock::time_point g_startupTime;

// Login card mode: 0 = sign in, 1 = create account. Flipped by the link under
// the button, never by tabs. The license key is typed on the create-account
// card, because an account and its key are created in the same breath.
int g_authMode = 0;
char g_userInput[40] = {};
char g_passInput[136] = {};
char g_passConfirm[136] = {};
char g_regKeyInput[64] = {};
bool g_showPass = false;
bool g_showPassConfirm = false;

// Workers cannot touch the ImGui-owned text buffers safely, so they raise this
// and the frame loop clears the credential fields on the next pass.
std::atomic<bool> g_wipeCredentials{ false };

float SmoothLerp(float cur, float target, float t) {
    float k = std::min(1.0f, std::max(0.0f, t));
    return cur + (target - cur) * k;
}

float EaseOutCubic(float t) {
    float c = std::min(1.0f, std::max(0.0f, t));
    float inv = 1.0f - c;
    return 1.0f - inv * inv * inv;
}

void DrawRoundedVerticalGradient(
    ImDrawList* dl, ImVec2 minP, ImVec2 maxP,
    ImU32 colTop, ImU32 colBot,
    float rounding, ImDrawFlags flags = ImDrawFlags_RoundCornersTop) {
    if (maxP.x <= minP.x || maxP.y <= minP.y) return;
    const int vtxStart = dl->VtxBuffer.Size;
    dl->AddRectFilled(minP, maxP, IM_COL32(255, 255, 255, 255), rounding, flags);
    const int vtxEnd = dl->VtxBuffer.Size;
    const float invH = 1.0f / std::max(1.0f, maxP.y - minP.y);
    const float r0 = static_cast<float>((colTop >> IM_COL32_R_SHIFT) & 0xFF);
    const float g0 = static_cast<float>((colTop >> IM_COL32_G_SHIFT) & 0xFF);
    const float b0 = static_cast<float>((colTop >> IM_COL32_B_SHIFT) & 0xFF);
    const float a0 = static_cast<float>((colTop >> IM_COL32_A_SHIFT) & 0xFF);
    const float r1 = static_cast<float>((colBot >> IM_COL32_R_SHIFT) & 0xFF);
    const float g1 = static_cast<float>((colBot >> IM_COL32_G_SHIFT) & 0xFF);
    const float b1 = static_cast<float>((colBot >> IM_COL32_B_SHIFT) & 0xFF);
    const float a1 = static_cast<float>((colBot >> IM_COL32_A_SHIFT) & 0xFF);
    for (int i = vtxStart; i < vtxEnd; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = std::min(1.0f, std::max(0.0f, (v.pos.y - minP.y) * invH));
        const float origA = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
        const int r = static_cast<int>(r0 + (r1 - r0) * t + 0.5f);
        const int g = static_cast<int>(g0 + (g1 - g0) * t + 0.5f);
        const int b = static_cast<int>(b0 + (b1 - b0) * t + 0.5f);
        const int a = static_cast<int>((a0 + (a1 - a0) * t) * origA + 0.5f);
        v.col = IM_COL32(r, g, b, a);
    }
}

void ResizeWindowCentered(HWND hwnd, int targetW, int targetH, int& curW, int& curH) {
    if (!hwnd || (targetW == curW && targetH == curH)) return;
    RECT rc{};
    int cx = GetSystemMetrics(SM_CXSCREEN) / 2;
    int cy = GetSystemMetrics(SM_CYSCREEN) / 2;
    if (GetWindowRect(hwnd, &rc)) {
        cx = (rc.left + rc.right) / 2;
        cy = (rc.top + rc.bottom) / 2;
    }
    int nx = cx - targetW / 2;
    int ny = cy - targetH / 2;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        const RECT& wa = mi.rcWork;
        if (nx + targetW > wa.right) nx = wa.right - targetW;
        if (ny + targetH > wa.bottom) ny = wa.bottom - targetH;
        if (nx < wa.left) nx = wa.left;
        if (ny < wa.top) ny = wa.top;
    }

    curW = targetW;
    curH = targetH;
    SetWindowPos(hwnd, nullptr, nx, ny, targetW, targetH, SWP_NOZORDER | SWP_NOACTIVATE);
    g_resizeWidth = static_cast<UINT>(targetW);
    g_resizeHeight = static_cast<UINT>(targetH);
}

void DrawAmbientBackdrop(ImDrawList* dl, float W, float H, float titleH, float animTime) {
    dl->PushClipRect(ImVec2(0.0f, titleH), ImVec2(W, H), true);

    // Soft breathing crimson atmospheric blooms (radial layered glow, zero hard seams)
    const float breath = 0.84f + 0.16f * std::sin(animTime * 1.15f);
    const ImVec2 topCenter(W * 0.28f, titleH - 30.0f);
    for (int i = 0; i < 4; ++i) {
        const float r = 130.0f + static_cast<float>(i) * 95.0f;
        const int a = static_cast<int>((14.0f - static_cast<float>(i) * 2.8f) * breath);
        if (a > 0) dl->AddCircleFilled(topCenter, r, IM_COL32(235, 28, 56, a), 64);
    }
    const ImVec2 botCenter(W * 0.82f, H + 40.0f);
    for (int i = 0; i < 3; ++i) {
        const float r = 120.0f + static_cast<float>(i) * 95.0f;
        const int a = static_cast<int>((10.0f - static_cast<float>(i) * 2.5f) * (1.16f - 0.16f * breath));
        if (a > 0) dl->AddCircleFilled(botCenter, r, IM_COL32(190, 18, 52, a), 64);
    }

    // Subtle obsidian architectural grid
    const float step = 44.0f;
    for (float x = step; x < W; x += step) {
        dl->AddLine(ImVec2(x, titleH), ImVec2(x, H), IM_COL32(255, 255, 255, 5));
    }
    for (float y = titleH + step; y < H; y += step) {
        dl->AddLine(ImVec2(0.0f, y), ImVec2(W, y), IM_COL32(255, 255, 255, 5));
    }

    // Delicate drifting crimson embers
    constexpr int kParticleCount = 12;
    for (int i = 0; i < kParticleCount; ++i) {
        const float fi = static_cast<float>(i);
        const float speed = 10.0f + std::fmod(fi * 5.9f, 11.0f);
        const float spanH = H - titleH + 40.0f;
        const float py = H + 12.0f - std::fmod(animTime * speed + fi * 53.0f, spanH);
        const float baseX = std::fmod(fi * 113.0f + 46.0f, W - 56.0f) + 28.0f;
        const float px = baseX + std::sin(animTime * 0.75f + fi * 1.9f) * 12.0f;
        const float lifeFade = std::sin(std::min(1.0f, std::max(0.0f, (py - titleH) / (H - titleH))) * 3.14159f);
        const int pa = static_cast<int>(52.0f * lifeFade);
        if (pa > 3) {
            const float radius = 1.0f + std::fmod(fi * 0.45f, 0.9f);
            const ImU32 pCol = (i % 3 == 0) ? IM_COL32(251, 90, 114, pa)
                             : (i % 2 == 0) ? IM_COL32(239, 35, 60, pa)
                                            : IM_COL32(255, 255, 255, pa / 2);
            dl->AddCircleFilled(ImVec2(px, py), radius, pCol);
        }
    }

    dl->PopClipRect();
}

void DrawCardSpecular(ImDrawList* dl, ImVec2 pos, ImVec2 size, float animTime = 0.0f) {
    const float inset = std::max(20.0f, size.x * 0.14f);
    const float pulse = 0.85f + 0.15f * std::sin(animTime * 1.8f);
    const int specA = static_cast<int>(175.0f * pulse);
    const float y0 = pos.y + 0.5f;
    const float y1 = pos.y + 1.75f;
    dl->AddRectFilledMultiColor(
        ImVec2(pos.x + inset, y0),
        ImVec2(pos.x + size.x * 0.5f, y1),
        IM_COL32(239, 35, 60, 0), IM_COL32(244, 63, 94, specA),
        IM_COL32(244, 63, 94, specA), IM_COL32(239, 35, 60, 0));
    dl->AddRectFilledMultiColor(
        ImVec2(pos.x + size.x * 0.5f, y0),
        ImVec2(pos.x + size.x - inset, y1),
        IM_COL32(244, 63, 94, specA), IM_COL32(239, 35, 60, 0),
        IM_COL32(239, 35, 60, 0), IM_COL32(244, 63, 94, specA));
}

void DrawGradientProgressBar(ImDrawList* dl, ImVec2 pos, ImVec2 size, float progress, bool success, float animTime) {
    float p = std::min(1.0f, std::max(0.0f, progress));
    float r = size.y * 0.5f;
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(12, 11, 17, 255), r);
    dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(255, 255, 255, 22), r);

    float fillW = std::max(p > 0.01f ? size.y : 0.0f, size.x * p);
    if (fillW > 1.0f) {
        ImVec2 fMax(pos.x + fillW, pos.y + size.y);
        ImU32 cL = success ? IM_COL32(16, 185, 129, 255) : IM_COL32(184, 16, 48, 255);
        ImU32 cR = success ? IM_COL32(52, 211, 153, 255) : IM_COL32(251, 56, 86, 255);
        dl->AddRect(ImVec2(pos.x - 1.0f, pos.y - 1.0f), ImVec2(fMax.x + 1.0f, fMax.y + 1.0f),
            success ? IM_COL32(16, 185, 129, 48) : IM_COL32(239, 35, 60, 56), r + 1.0f, 0, 2.0f);
        const int vtxStart = dl->VtxBuffer.Size;
        dl->AddRectFilled(pos, fMax, IM_COL32(255, 255, 255, 255), r);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtxStart, dl->VtxBuffer.Size, pos, ImVec2(fMax.x, pos.y), cL, cR);
        if (!success && p < 0.99f) {
            float shimmerX = pos.x + std::fmod(animTime * 210.0f, size.x + 90.0f) - 45.0f;
            dl->PushClipRect(ImVec2(pos.x + 2.0f, pos.y), ImVec2(std::max(pos.x + 2.0f, fMax.x - 2.0f), fMax.y), true);
            dl->AddRectFilledMultiColor(
                ImVec2(shimmerX, pos.y), ImVec2(shimmerX + 46.0f, pos.y + size.y),
                IM_COL32(255, 255, 255, 0), IM_COL32(255, 232, 236, 75),
                IM_COL32(255, 232, 236, 75), IM_COL32(255, 255, 255, 0));
            dl->PopClipRect();
        }
    }
}

void DrawAnimatedHalo(ImDrawList* dl, ImVec2 center, float baseR, float animTime, bool success) {
    // Soft multi-layer atmospheric glow + clean dark glass medallion pedestal
    const float breath = 0.86f + 0.14f * std::sin(animTime * 1.7f);
    const ImU32 glowFar = success
        ? IM_COL32(16, 185, 129, static_cast<int>(12.0f * breath))
        : IM_COL32(239, 35, 60, static_cast<int>(15.0f * breath));
    const ImU32 glowMid = success
        ? IM_COL32(16, 185, 129, static_cast<int>(24.0f * breath))
        : IM_COL32(239, 35, 60, static_cast<int>(28.0f * breath));
    dl->AddCircleFilled(center, baseR + 24.0f, glowFar, 56);
    dl->AddCircleFilled(center, baseR + 10.0f, glowMid, 56);

    // Subtle dark obsidian medallion behind the 3D faceted logo
    dl->AddCircleFilled(center, baseR + 4.0f, IM_COL32(13, 12, 18, 225), 56);
    dl->AddCircle(center, baseR + 4.0f,
        success ? IM_COL32(16, 185, 129, 75) : IM_COL32(244, 63, 94, 68), 56, 1.0f);

    // Subtle expanding pulse ring
    const float wave = std::fmod(animTime * 0.45f, 1.0f);
    const float pulseR = baseR + 4.0f + wave * 18.0f;
    const int pulseA = static_cast<int>((1.0f - wave) * 48.0f);
    const ImU32 ringCol = success ? IM_COL32(16, 185, 129, pulseA) : IM_COL32(244, 63, 94, pulseA);
    dl->AddCircle(center, pulseR, ringCol, 56, 1.0f);

    // Clean orbital accent arc
    const float a0 = animTime * 1.4f;
    const float span = success ? 6.28318f : 1.45f;
    dl->PathClear();
    dl->PathArcTo(center, baseR + 9.0f, a0, a0 + span, 36);
    dl->PathStroke(success ? IM_COL32(16, 185, 129, 170) : IM_COL32(244, 63, 94, 145), 0, 1.4f);
}

bool DrawToggleSwitch(const char* id, const char* label, bool* value, float& animFrac, float dt) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = 40.0f, h = 22.0f;
    ImGui::PushFont(g_fontSmallSemi ? g_fontSmallSemi : g_fontRegular);
    const ImVec2 lts = ImGui::CalcTextSize(label);
    ImGui::PopFont();
    ImGui::InvisibleButton(id, ImVec2(w + 10.0f + lts.x, h + 4.0f));
    bool clicked = ImGui::IsItemClicked();
    if (clicked) *value = !(*value);

    animFrac = SmoothLerp(animFrac, *value ? 1.0f : 0.0f, dt * 14.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 trackMin(p.x, p.y + 2.0f);
    ImVec2 trackMax(p.x + w, p.y + 2.0f + h);

    if (animFrac > 0.04f) {
        dl->AddRect(ImVec2(trackMin.x - 1.5f, trackMin.y - 1.5f), ImVec2(trackMax.x + 1.5f, trackMax.y + 1.5f),
            IM_COL32(239, 35, 60, static_cast<int>(65.0f * animFrac)), (h + 3.0f) * 0.5f, 0, 1.8f);
    }

    int r = static_cast<int>(28.0f + (225.0f - 28.0f) * animFrac);
    int g = static_cast<int>(25.0f + (36.0f - 25.0f) * animFrac);
    int b = static_cast<int>(36.0f + (58.0f - 36.0f) * animFrac);
    dl->AddRectFilled(trackMin, trackMax, IM_COL32(r, g, b, 255), h * 0.5f);
    dl->AddRect(trackMin, trackMax, IM_COL32(255, 255, 255, *value ? 72 : 28), h * 0.5f);

    float knobX = trackMin.x + 11.0f + animFrac * (w - 22.0f);
    float knobR = 7.4f + 0.5f * animFrac;
    dl->AddCircleFilled(ImVec2(knobX, trackMin.y + h * 0.5f), knobR, IM_COL32(252, 248, 250, 255));
    ImGui::PushFont(g_fontSmallSemi ? g_fontSmallSemi : g_fontRegular);
    dl->AddText(ImVec2(trackMax.x + 10.0f, trackMin.y + (h - lts.y) * 0.5f), IM_COL32(226, 224, 232, 255), label);
    ImGui::PopFont();
    return clicked;
}

bool DrawGradientButton(const char* id, const char* label, ImVec2 size, float& hoverAnim, float animTime, float dt) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, size);
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    hoverAnim = SmoothLerp(hoverAnim, hovered ? 1.0f : 0.0f, dt * 13.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pressY = active ? 1.0f : 0.0f;
    ImVec2 bMin(p.x, p.y + pressY);
    ImVec2 pMax(p.x + size.x, p.y + size.y + pressY);
    constexpr float kRound = 10.0f;

    // Soft crimson ambient bloom on hover
    if (hoverAnim > 0.02f) {
        dl->AddRect(ImVec2(bMin.x - 3.0f, bMin.y - 3.0f), ImVec2(pMax.x + 3.0f, pMax.y + 3.0f),
            IM_COL32(239, 35, 60, static_cast<int>(30.0f * hoverAnim)), kRound + 3.0f, 0, 3.5f);
        dl->AddRect(ImVec2(bMin.x - 1.5f, bMin.y - 1.5f), ImVec2(pMax.x + 1.5f, pMax.y + 1.5f),
            IM_COL32(244, 63, 94, static_cast<int>(64.0f * hoverAnim)), kRound + 1.5f, 0, 2.0f);
    }

    int boost = active ? -18 : static_cast<int>(18.0f * hoverAnim);
    ImU32 cL = IM_COL32(std::min(255, 186 + boost), std::min(255, std::max(0, 18 + boost / 2)), std::min(255, std::max(0, 44 + boost / 2)), 255);
    ImU32 cR = IM_COL32(std::min(255, 238 + boost / 2), std::min(255, std::max(0, 34 + boost / 2)), std::min(255, std::max(0, 66 + boost / 2)), 255);

    // Vertex-shaded rounded rect: silky horizontal gradient with crisp rounded corners & zero seam
    const int vtxStart = dl->VtxBuffer.Size;
    dl->AddRectFilled(bMin, pMax, IM_COL32(255, 255, 255, 255), kRound);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtxStart, dl->VtxBuffer.Size, bMin, ImVec2(pMax.x, bMin.y), cL, cR);

    // Subtle sheen sweep while hovered
    if (hoverAnim > 0.05f) {
        const float sweepW = 90.0f;
        const float sweepX = bMin.x + std::fmod(animTime * 220.0f, size.x + sweepW * 2.0f) - sweepW;
        const int sheenA = static_cast<int>(38.0f * hoverAnim);
        dl->PushClipRect(ImVec2(bMin.x + 2.0f, bMin.y + 1.0f), ImVec2(pMax.x - 2.0f, pMax.y - 1.0f), true);
        dl->AddRectFilledMultiColor(
            ImVec2(sweepX, bMin.y), ImVec2(sweepX + sweepW * 0.5f, pMax.y),
            IM_COL32(255, 255, 255, 0), IM_COL32(255, 238, 242, sheenA),
            IM_COL32(255, 238, 242, sheenA), IM_COL32(255, 255, 255, 0));
        dl->AddRectFilledMultiColor(
            ImVec2(sweepX + sweepW * 0.5f, bMin.y), ImVec2(sweepX + sweepW, pMax.y),
            IM_COL32(255, 238, 242, sheenA), IM_COL32(255, 255, 255, 0),
            IM_COL32(255, 255, 255, 0), IM_COL32(255, 238, 242, sheenA));
        dl->PopClipRect();
    }

    // Subtle top bevel highlight & crisp border
    dl->AddRect(bMin, pMax, IM_COL32(255, 198, 206, static_cast<int>(44.0f + 46.0f * hoverAnim)), kRound, 0, 1.0f);
    dl->AddLine(ImVec2(bMin.x + 14.0f, bMin.y + 1.0f), ImVec2(pMax.x - 14.0f, bMin.y + 1.0f), IM_COL32(255, 234, 238, 92), 1.0f);

    ImGui::PushFont(g_fontSemi);
    ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(bMin.x + (size.x - ts.x) * 0.5f, bMin.y + (size.y - ts.y) * 0.5f - 0.5f), IM_COL32(255, 255, 255, 255), label);
    ImGui::PopFont();
    return clicked;
}

enum class AuthInputIcon { User, Lock, Key };

void DrawAuthVectorIcon(ImDrawList* dl, AuthInputIcon icon, ImVec2 center, ImU32 col) {
    const float cx = center.x;
    const float cy = center.y;
    if (icon == AuthInputIcon::User) {
        dl->AddCircle(ImVec2(cx, cy - 3.2f), 2.7f, col, 18, 1.45f);
        dl->PathClear();
        dl->PathArcTo(ImVec2(cx, cy + 6.5f), 5.6f, 3.14159f + 0.44f, 6.28318f - 0.44f, 18);
        dl->PathStroke(col, 0, 1.45f);
    } else if (icon == AuthInputIcon::Lock) {
        dl->PathClear();
        dl->PathArcTo(ImVec2(cx, cy - 2.3f), 3.0f, 3.14159f, 6.28318f, 16);
        dl->PathStroke(col, 0, 1.45f);
        dl->AddLine(ImVec2(cx - 3.0f, cy - 2.3f), ImVec2(cx - 3.0f, cy - 0.1f), col, 1.45f);
        dl->AddLine(ImVec2(cx + 3.0f, cy - 2.3f), ImVec2(cx + 3.0f, cy - 0.1f), col, 1.45f);
        dl->AddRect(ImVec2(cx - 5.1f, cy - 0.3f), ImVec2(cx + 5.1f, cy + 6.1f), col, 2.2f, 0, 1.45f);
        dl->AddCircleFilled(ImVec2(cx, cy + 2.9f), 1.15f, col, 12);
    } else {
        dl->AddCircle(ImVec2(cx - 3.1f, cy), 2.9f, col, 16, 1.45f);
        dl->AddLine(ImVec2(cx - 0.2f, cy), ImVec2(cx + 6.2f, cy), col, 1.45f);
        dl->AddLine(ImVec2(cx + 3.5f, cy), ImVec2(cx + 3.5f, cy + 2.5f), col, 1.45f);
        dl->AddLine(ImVec2(cx + 5.8f, cy), ImVec2(cx + 5.8f, cy + 2.0f), col, 1.45f);
    }
}

void DrawRevealEyeIcon(ImDrawList* dl, ImVec2 center, bool revealed, ImU32 col) {
    const float cx = center.x;
    const float cy = center.y;
    dl->AddBezierCubic(
        ImVec2(cx - 6.8f, cy), ImVec2(cx - 3.1f, cy - 4.9f),
        ImVec2(cx + 3.1f, cy - 4.9f), ImVec2(cx + 6.8f, cy), col, 1.4f, 14);
    dl->AddBezierCubic(
        ImVec2(cx - 6.8f, cy), ImVec2(cx - 3.1f, cy + 4.9f),
        ImVec2(cx + 3.1f, cy + 4.9f), ImVec2(cx + 6.8f, cy), col, 1.4f, 14);
    dl->AddCircle(ImVec2(cx, cy), 2.1f, col, 14, 1.4f);
    if (revealed) {
        // Slashed eye when visible (click to hide)
        dl->AddLine(ImVec2(cx - 5.5f, cy + 5.2f), ImVec2(cx + 5.5f, cy - 5.2f), IM_COL32(10, 10, 16, 255), 3.0f);
        dl->AddLine(ImVec2(cx - 5.5f, cy + 5.2f), ImVec2(cx + 5.5f, cy - 5.2f), col, 1.45f);
    }
}

void DrawLabeledIconInput(
    const char* id, const char* label, const char* hint,
    char* buf, size_t bufSize, float x, float y, float width,
    AuthInputIcon icon, ImFont* inputFont,
    bool isPassword = false, bool* revealFlag = nullptr) {
    constexpr float kBoxH = 38.0f;
    constexpr float kRound = 9.0f;

    ImGui::SetCursorPos(ImVec2(x, y));
    ImGui::PushFont(g_fontSmallSemi);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.72f, 0.71f, 0.79f, 1.0f));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::PopFont();

    const float boxY = y + 20.0f;
    ImGui::SetCursorPos(ImVec2(x, boxY));
    ImVec2 boxMin = ImGui::GetCursorScreenPos();
    ImVec2 boxMax(boxMin.x + width, boxMin.y + kBoxH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);

    const bool hasEye = isPassword && (revealFlag != nullptr);
    const float leftPad = 36.0f;
    const float rightPad = hasEye ? 38.0f : 12.0f;
    const float innerW = std::max(40.0f, width - leftPad - rightPad);

    ImGui::PushFont(inputFont ? inputFont : g_fontRegular);
    const float textH = ImGui::GetFontSize();
    const float padV = std::max(4.0f, std::floor((kBoxH - textH) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, padV));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    ImGui::SetCursorPos(ImVec2(x + leftPad, boxY));
    ImGui::SetNextItemWidth(innerW);
    ImGuiInputTextFlags flags = (isPassword && (!revealFlag || !(*revealFlag))) ? ImGuiInputTextFlags_Password : 0;
    ImGui::InputTextWithHint(id, hint, buf, bufSize, flags);
    const bool isActive = ImGui::IsItemActive();
    const bool isItemHov = ImGui::IsItemHovered();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    ImGui::PopFont();

    bool eyeHov = false;
    if (hasEye) {
        char eyeId[48]{};
        std::snprintf(eyeId, sizeof(eyeId), "%s_eye", id);
        ImGui::SetCursorPos(ImVec2(x + width - 34.0f, boxY + 3.0f));
        if (ImGui::InvisibleButton(eyeId, ImVec2(30.0f, kBoxH - 6.0f))) {
            *revealFlag = !(*revealFlag);
        }
        eyeHov = ImGui::IsItemHovered();
        const ImVec2 eyeCenter(boxMax.x - 19.0f, boxMin.y + kBoxH * 0.5f);
        if (eyeHov) {
            dl->AddRectFilled(ImVec2(boxMax.x - 33.0f, boxMin.y + 4.0f), ImVec2(boxMax.x - 5.0f, boxMax.y - 4.0f),
                              IM_COL32(255, 255, 255, 14), 6.0f);
        }
        const ImU32 eyeCol = *revealFlag
            ? IM_COL32(248, 108, 128, 255)
            : (eyeHov ? IM_COL32(236, 234, 244, 255) : IM_COL32(138, 136, 154, 255));
        DrawRevealEyeIcon(dl, eyeCenter, *revealFlag, eyeCol);
    }

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool boxHovered = isItemHov || eyeHov ||
        (mouse.x >= boxMin.x && mouse.x <= boxMax.x && mouse.y >= boxMin.y && mouse.y <= boxMax.y && ImGui::IsWindowHovered());

    // Left vector icon
    const ImU32 iconCol = isActive
        ? IM_COL32(244, 78, 104, 255)
        : (boxHovered ? IM_COL32(188, 186, 202, 255) : IM_COL32(132, 130, 148, 255));
    DrawAuthVectorIcon(dl, icon, ImVec2(boxMin.x + 19.0f, boxMin.y + kBoxH * 0.5f), iconCol);

    // Channel 0: box background + border + crimson focus glow
    dl->ChannelsSetCurrent(0);
    const ImU32 bgCol = isActive ? IM_COL32(16, 13, 22, 255)
                      : boxHovered ? IM_COL32(13, 12, 20, 255)
                                   : IM_COL32(10, 10, 15, 255);
    dl->AddRectFilled(boxMin, boxMax, bgCol, kRound);
    if (isActive) {
        dl->AddRect(ImVec2(boxMin.x - 1.5f, boxMin.y - 1.5f), ImVec2(boxMax.x + 1.5f, boxMax.y + 1.5f),
                    IM_COL32(239, 35, 60, 50), kRound + 1.5f, 0, 2.4f);
        dl->AddRect(boxMin, boxMax, IM_COL32(244, 63, 94, 215), kRound, 0, 1.35f);
    } else {
        dl->AddRect(boxMin, boxMax, boxHovered ? IM_COL32(255, 255, 255, 44) : IM_COL32(255, 255, 255, 22), kRound, 0, 1.0f);
    }
    dl->ChannelsMerge();
}

bool DrawSecondaryButton(const char* id, const char* label, ImVec2 size, bool danger = false, float rounding = 8.0f) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, size);
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a(p.x, p.y + (active ? 0.5f : 0.0f));
    ImVec2 b(p.x + size.x, p.y + size.y + (active ? 0.5f : 0.0f));

    ImU32 bg = danger
        ? (active ? IM_COL32(74, 18, 26, 255) : hovered ? IM_COL32(56, 16, 24, 255) : IM_COL32(28, 14, 19, 255))
        : (active ? IM_COL32(34, 30, 42, 255) : hovered ? IM_COL32(28, 26, 36, 255) : IM_COL32(19, 18, 26, 255));
    ImU32 bd = danger
        ? (hovered ? IM_COL32(244, 63, 94, 155) : IM_COL32(244, 63, 94, 72))
        : (hovered ? IM_COL32(244, 63, 94, 115) : IM_COL32(255, 255, 255, 26));
    ImU32 fg = danger
        ? (hovered ? IM_COL32(255, 196, 202, 255) : IM_COL32(232, 150, 158, 255))
        : (hovered ? IM_COL32(250, 248, 252, 255) : IM_COL32(204, 200, 212, 255));

    dl->AddRectFilled(a, b, bg, rounding);
    dl->AddRect(a, b, bd, rounding, 0, 1.0f);
    ImFont* btnFont = (size.y <= 28.0f && g_fontSmallSemi) ? g_fontSmallSemi : (g_fontSemi ? g_fontSemi : g_fontRegular);
    ImGui::PushFont(btnFont);
    ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(a.x + (size.x - ts.x) * 0.5f, a.y + (size.y - ts.y) * 0.5f - 0.5f), fg, label);
    ImGui::PopFont();
    return clicked;
}

void PushToast(const std::string& msg, int level = 0) {
    std::lock_guard<std::mutex> lock(g_state.toastMtx);
    g_state.toasts.push_back({ msg, level, std::chrono::steady_clock::now() });
    if (g_state.toasts.size() > 4) g_state.toasts.erase(g_state.toasts.begin());
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::time_t ParseIsoUtcEpoch(const std::string& isoUtc) {
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
    if (std::sscanf(isoUtc.c_str(), "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &s) < 3) {
        return 0;
    }
    std::tm tmUtc{};
    tmUtc.tm_year = Y - 1900;
    tmUtc.tm_mon = M - 1;
    tmUtc.tm_mday = D;
    tmUtc.tm_hour = h;
    tmUtc.tm_min = m;
    tmUtc.tm_sec = s;
    return _mkgmtime(&tmUtc);
}

void SyncServerClock(const std::string& serverTimeIso) {
    std::time_t srv = ParseIsoUtcEpoch(serverTimeIso);
    if (srv <= 0) return;
    std::time_t loc = std::time(nullptr);
    g_state.serverTimeOffsetSec = static_cast<long long>(srv - loc);
}

std::string NormalizeLicenseKeyInput(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    for (char& ch : s) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string FormatExpiryText(const std::string& isoUtc, bool lifetime, long long serverOffsetSec, ImVec4& outColor) {
    if (lifetime || isoUtc.empty()) {
        outColor = ImVec4(0.16f, 0.84f, 0.56f, 1.0f);
        return "Lifetime (Never Expires)";
    }
    std::time_t expTime = ParseIsoUtcEpoch(isoUtc);
    std::time_t nowTime = std::time(nullptr) + static_cast<std::time_t>(serverOffsetSec);
    if (expTime <= 0) {
        outColor = ImVec4(0.75f, 0.80f, 0.90f, 1.0f);
        return isoUtc.substr(0, 10);
    }

    std::tm tmLocal{};
    localtime_s(&tmLocal, &expTime);
    char dateBuf[48] = {};
    std::strftime(dateBuf, sizeof(dateBuf), "%b %d, %Y %H:%M", &tmLocal);

    long long diffSec = static_cast<long long>(expTime - nowTime);
    if (diffSec <= 0) {
        outColor = ImVec4(0.98f, 0.35f, 0.35f, 1.0f);
        return std::string(dateBuf) + " (Expired)";
    }

    long long days = diffSec / 86400;
    long long hours = (diffSec % 86400) / 3600;
    long long mins = (diffSec % 3600) / 60;

    if (days >= 7)      outColor = ImVec4(0.16f, 0.84f, 0.56f, 1.0f);
    else if (days >= 1) outColor = ImVec4(0.96f, 0.65f, 0.18f, 1.0f);
    else                outColor = ImVec4(0.98f, 0.38f, 0.38f, 1.0f);

    char remBuf[48] = {};
    if (days > 0)       std::snprintf(remBuf, sizeof(remBuf), " (%lldd %lldh left)", days, hours);
    else if (hours > 0) std::snprintf(remBuf, sizeof(remBuf), " (%lldh %lldm left)", hours, mins);
    else                std::snprintf(remBuf, sizeof(remBuf), " (%lldm left)", std::max(1LL, mins));

    return std::string(dateBuf) + remBuf;
}

// Compact remaining duration for pills and headers ("Lifetime", "14d 6h left", "Expired").
std::string FormatRemainingShort(const std::string& isoUtc, bool lifetime, long long serverOffsetSec, ImVec4& outColor) {
    if (lifetime || isoUtc.empty()) {
        outColor = ImVec4(0.16f, 0.84f, 0.56f, 1.0f);
        return "Lifetime";
    }
    const std::time_t expTime = ParseIsoUtcEpoch(isoUtc);
    const std::time_t nowTime = std::time(nullptr) + static_cast<std::time_t>(serverOffsetSec);
    if (expTime <= 0) {
        outColor = ImVec4(0.75f, 0.80f, 0.90f, 1.0f);
        return isoUtc.substr(0, 10);
    }
    const long long diffSec = static_cast<long long>(expTime - nowTime);
    if (diffSec <= 0) {
        outColor = ImVec4(0.98f, 0.35f, 0.35f, 1.0f);
        return "Expired";
    }
    const long long days = diffSec / 86400;
    const long long hours = (diffSec % 86400) / 3600;
    const long long mins = (diffSec % 3600) / 60;
    if (days >= 7)      outColor = ImVec4(0.16f, 0.84f, 0.56f, 1.0f);
    else if (days >= 1) outColor = ImVec4(0.96f, 0.65f, 0.18f, 1.0f);
    else                outColor = ImVec4(0.98f, 0.38f, 0.38f, 1.0f);
    char buf[48] = {};
    if (days > 0)       std::snprintf(buf, sizeof(buf), "%lldd %lldh left", days, hours);
    else if (hours > 0) std::snprintf(buf, sizeof(buf), "%lldh %lldm left", hours, mins);
    else                std::snprintf(buf, sizeof(buf), "%lldm left", std::max(1LL, mins));
    return buf;
}

// Whole seconds left on the licence, or -1 for a lifetime licence. This is
// what the loader hands the runtime so the in-game menu footer can tick its
// own countdown without either process needing the other's clock.
long long RemainingSeconds(const std::string& isoUtc, bool lifetime, long long serverOffsetSec) {
    if (lifetime) return -1;
    const std::time_t expTime = ParseIsoUtcEpoch(isoUtc);
    if (expTime <= 0) return 0;
    return static_cast<long long>(expTime) -
           static_cast<long long>(std::time(nullptr) + serverOffsetSec);
}

std::wstring GetAppDataDir() {
    PWSTR path = nullptr;
    std::wstring dir = L".\\AegisData";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)) && path) {
        dir = std::wstring(path) + L"\\Aegis";
        CoTaskMemFree(path);
    }
    std::error_code ec;
    std::filesystem::create_directories(dir + L"\\releases", ec);
    return dir;
}

std::string ReadInstalledVersion(const std::string& productSlug) {
    std::wstring verFile = GetAppDataDir() + L"\\" + Utf8ToWide(productSlug) + L".version";
    std::ifstream in(verFile);
    std::string ver;
    if (in && std::getline(in, ver) && !ver.empty()) return ver;
    return "0.0.0";
}

std::wstring ReadInstalledPath(const std::string& productSlug) {
    std::wstring pathFile = GetAppDataDir() + L"\\" + Utf8ToWide(productSlug) + L".path";
    std::ifstream in(pathFile);
    std::string utf8;
    if (in && std::getline(in, utf8) && !utf8.empty()) {
        std::wstring wp = Utf8ToWide(utf8);
        std::error_code ec;
        if (std::filesystem::exists(wp, ec)) return wp;
    }
    return {};
}

void WriteInstalledMeta(const std::string& productSlug, const std::string& version, const std::wstring& exePath) {
    std::wstring verFile = GetAppDataDir() + L"\\" + Utf8ToWide(productSlug) + L".version";
    std::ofstream outVer(verFile, std::ios::trunc);
    if (outVer) outVer << version;

    std::wstring pathFile = GetAppDataDir() + L"\\" + Utf8ToWide(productSlug) + L".path";
    std::ofstream outPath(pathFile, std::ios::trunc);
    if (outPath) outPath << WideToUtf8(exePath);
}

// ---------------------------------------------------------------------------
// CLOUD CONFIGURATION
//
// The account document the server keeps is opaque; this client writes a
// settings file it understands (format aegis-ini-v1) and restores it to the
// exact path the product reads on start. No HWID, no machine id: the same
// account on any PC resolves to the same row, so the settings follow the login.
// ---------------------------------------------------------------------------

constexpr size_t kCloudConfigMaxBytes = 256 * 1024;
constexpr const wchar_t* kProductConfigFile = L"rosesp.ini";

std::wstring ResolveProductConfigPath(const std::wstring& installedExePath, const std::string& filename) {
    std::wstring name = filename.empty() ? std::wstring(kProductConfigFile) : Utf8ToWide(filename);
    if (!installedExePath.empty()) {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::path(installedExePath).parent_path();
        if (!dir.empty()) {
            // Prefer a settings file already sitting next to the product; if the
            // product has never written one, target the default name anyway so
            // the first Save has somewhere real to read from.
            std::filesystem::path candidate = dir / name;
            if (std::filesystem::exists(candidate, ec) || std::filesystem::exists(dir, ec)) {
                return candidate.wstring();
            }
        }
    }
    // Product not installed yet: keep the document in the loader's own profile
    // store so it survives a reinstall and is copied out on the next launch.
    return GetAppDataDir() + L"\\profiles\\" + name;
}

bool ReadTextFileUtf8(const std::wstring& path, std::string& out, size_t maxBytes) {
    out.clear();
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) return false;
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() > maxBytes) return false;
    out.swap(data);
    return true;
}

bool WriteTextFileUtf8(const std::wstring& path, const std::string& data) {
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.flush();
    return out.good();
}

enum class CloudConfigOp { Restore, Save, Load, Reset };

// ---------------------------------------------------------------------------
// Settings sync
//
// One settings file per account, not per machine: sign in anywhere, the file
// comes down before the product starts, and every edit made here goes back up.
// The server keeps a revision timestamp per row and a digest of the document,
// so the loop below can tell "nothing changed" from "someone else changed it"
// without downloading the body.
// ---------------------------------------------------------------------------

struct CloudSyncBadge {
    std::string updatedAt;   // server revision this machine has agreed on
    std::string sha;         // digest of the document at that revision
    std::string pendingSha;  // local digest waiting to be confirmed stable
    int pendingSeen = 0;     // consecutive scans that saw pendingSha
    long long lastMetaCheckUnix = 0;
    long long lastSyncUnix = 0;
};

CloudSyncBadge g_cloudSync;
std::mutex g_cloudSyncMtx;
std::atomic<bool> g_cloudLoopStarted{ false };

std::string TrimCloudLine(const std::string& in) {
    size_t b = 0, e = in.size();
    while (b < e && (in[b] == ' ' || in[b] == '\r' || in[b] == '\t')) ++b;
    while (e > b && (in[e - 1] == ' ' || in[e - 1] == '\r' || in[e - 1] == '\t')) --e;
    return in.substr(b, e - b);
}

std::string Sha256HexOfText(const std::string& text) {
    return aegis::ComputeSha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

std::wstring CloudMarkerPath(const std::string& slug) {
    return GetAppDataDir() + L"\\profiles\\" + Utf8ToWide(slug) + L".cloud";
}

// Caller holds g_cloudSyncMtx.
void WriteCloudMarkersLocked(const std::string& slug) {
    const bool autoOn = g_state.cloudAutoSync;
    std::string out = g_cloudSync.updatedAt + "\n" + g_cloudSync.sha + "\n" +
                      std::to_string(g_cloudSync.lastSyncUnix) + "\n" + (autoOn ? "1" : "0") + "\n";
    WriteTextFileUtf8(CloudMarkerPath(slug), out);
}

void LoadCloudMarkers(const std::string& slug) {
    std::string raw;
    if (!ReadTextFileUtf8(CloudMarkerPath(slug), raw, 4096)) return;

    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t nl = raw.find('\n', start);
        if (nl == std::string::npos) { lines.push_back(raw.substr(start)); break; }
        lines.push_back(raw.substr(start, nl - start));
        start = nl + 1;
    }

    bool autoOn = true;
    bool haveAuto = false;
    {
        std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
        if (lines.size() > 0) g_cloudSync.updatedAt = TrimCloudLine(lines[0]);
        if (lines.size() > 1) g_cloudSync.sha = TrimCloudLine(lines[1]);
        if (lines.size() > 2) g_cloudSync.lastSyncUnix = std::atoll(lines[2].c_str());
        if (lines.size() > 3 && !TrimCloudLine(lines[3]).empty()) {
            autoOn = TrimCloudLine(lines[3]) != "0";
            haveAuto = true;
        }
    }
    if (haveAuto) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.cloudAutoSync = autoOn;
    }
}

void CloudSyncRecordSaved(const std::string& slug, const std::string& updatedAt, const std::string& sha) {
    std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
    if (!updatedAt.empty()) g_cloudSync.updatedAt = updatedAt;
    if (!sha.empty()) g_cloudSync.sha = sha;
    g_cloudSync.lastSyncUnix = static_cast<long long>(std::time(nullptr));
    g_cloudSync.pendingSha.clear();
    g_cloudSync.pendingSeen = 0;
    WriteCloudMarkersLocked(slug);
}

void SetCloudUiState(const char* state, const std::string& msg, int toastLevel) {
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.cloudState = state;
        g_state.cloudMessage = msg;
    }
    if (toastLevel >= 0) PushToast(msg, toastLevel);
}

// One pass. Cheap when nothing moved: a file read plus, at most every 20 s, a
// header-only request. Returns after releasing the busy flag.
void CloudSyncTick() {
    std::string token, slug, apiUrl, version;
    std::wstring installedPath;
    bool authed = false, autoOn = true, betweenActions = false;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        token = g_state.token;
        slug = g_state.productSlug.empty() ? "aegis-core" : g_state.productSlug;
        apiUrl = g_state.apiBaseUrl;
        version = g_state.loaderVersion;
        installedPath = g_state.installedFilePath;
        authed = g_state.authenticated;
        autoOn = g_state.cloudAutoSync;
        betweenActions = !(g_state.busy || g_state.launchSplashActive || g_state.loaderUpdating);
    }
    if (!authed || token.empty() || !autoOn || !betweenActions) return;
    if (g_cloudBusy.exchange(true)) return;

    const std::string filename = "rosesp.ini";
    const std::wstring targetPath = ResolveProductConfigPath(installedPath, filename);

    std::string localContent;
    const bool haveLocal = ReadTextFileUtf8(targetPath, localContent, kCloudConfigMaxBytes);
    const std::string localSha = haveLocal ? Sha256HexOfText(localContent) : std::string();

    std::string knownSha, knownAt;
    {
        std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
        knownSha = g_cloudSync.sha;
        knownAt = g_cloudSync.updatedAt;
    }
    const bool localDirty = haveLocal && !localSha.empty() && localSha != knownSha;

    // Two identical scans before a push: the product rewrites this file while it
    // is still shutting down, and shipping a half-written document would follow
    // the account onto every other machine.
    std::string stableSha;
    {
        std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
        if (localDirty && g_cloudSync.pendingSha == localSha) {
            ++g_cloudSync.pendingSeen;
        } else {
            g_cloudSync.pendingSha = localDirty ? localSha : std::string();
            g_cloudSync.pendingSeen = localDirty ? 1 : 0;
        }
        if (g_cloudSync.pendingSeen >= 2) stableSha = g_cloudSync.pendingSha;
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    bool metaDue = false;
    {
        std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
        metaDue = (now - g_cloudSync.lastMetaCheckUnix) >= 20 || localDirty;
        if (metaDue) g_cloudSync.lastMetaCheckUnix = now;
    }
    if (!metaDue) { g_cloudBusy.store(false); return; }

    aegis::ApiClient client(apiUrl);
    aegis::CloudConfigMeta meta = client.FetchAccountConfigMeta(token, slug);
    if (!meta.ok) {
        // Offline or the session just died: keep the local file, retry next tick.
        g_cloudBusy.store(false);
        return;
    }

    const bool remoteMoved = meta.exists && !meta.updatedAt.empty() && meta.updatedAt != knownAt;

    if (remoteMoved) {
        // First contact on a new machine lands here too (knownAt is empty), which
        // is what makes "sign in on another PC" restore the account's settings
        // instead of overwriting them with that PC's defaults.
        aegis::CloudConfigResult res = client.FetchAccountConfig(token, slug);
        if (res.ok && res.exists && res.format == "aegis-ini-v1" && !res.content.empty()) {
            if (localDirty && !localContent.empty() && localContent != res.content) {
                // Never destroy the local edit: park it beside the file the
                // product reads, so a bad merge costs nothing.
                WriteTextFileUtf8(targetPath + L".local-" + Utf8ToWide(std::to_string(now)) + L".ini", localContent);
            }
            if (WriteTextFileUtf8(targetPath, res.content)) {
                CloudSyncRecordSaved(slug, res.updatedAt, res.sha256);
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.cloudUpdatedAt = res.updatedAt;
                }
                // Keep a machine-independent copy: before the product is installed
                // there is nothing next to an exe to write to, and the install step
                // seeds from here.
                std::wstring profilePath = GetAppDataDir() + L"\\profiles\\" + Utf8ToWide(filename);
                if (profilePath != targetPath) WriteTextFileUtf8(profilePath, res.content);
                SetCloudUiState("pulled", "Settings restored from your account.", 1);
            }
        } else if (res.ok && res.exists) {
            CloudSyncRecordSaved(slug, res.updatedAt, res.sha256);
        }
        g_cloudBusy.store(false);
        return;
    }

    if (!meta.exists && !haveLocal) {
        SetCloudUiState("idle", "No saved settings on this account yet.", -1);
        g_cloudBusy.store(false);
        return;
    }

    const bool shouldPush = (!stableSha.empty() || (!meta.exists && haveLocal)) && !localContent.empty();
    if (shouldPush) {
        aegis::CloudSaveResult saved = client.SaveAccountConfig(
            token, slug, filename, localContent, version,
            meta.exists ? knownAt : std::string(), meta.exists);

        if (saved.ok) {
            CloudSyncRecordSaved(slug, saved.updatedAt, saved.sha256);
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.cloudUpdatedAt = saved.updatedAt;
            }
            SetCloudUiState("saved", "Settings saved to your account.", -1);
        } else if (saved.conflict) {
            // Another device wrote between our probe and our save. Drop back to
            // the pull path on the next tick rather than forcing the write.
            SetCloudUiState("error", "Settings changed on another device; reloading.", -1);
            std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
            g_cloudSync.lastMetaCheckUnix = 0;
        } else {
            SetCloudUiState("error", saved.error.empty() ? "Settings sync failed." : saved.error, -1);
        }
    } else if (meta.exists && haveLocal && meta.updatedAt == knownAt) {
        SetCloudUiState("idle", "Settings in sync.", -1);
    }

    g_cloudBusy.store(false);
}

void StartCloudSyncLoop() {
    if (g_cloudLoopStarted.exchange(true)) return;
    std::thread([]() {
        for (;;) {
            CloudSyncTick();
            Sleep(4000);
        }
    }).detach();
}

// Called the moment a session becomes authenticated: load this machine's markers,
// run one pass immediately so the product is never launched on defaults while a
// cloud copy exists, then let the loop keep both sides at the same revision.
void StartCloudAutoSync() {
    std::string slug;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        slug = g_state.productSlug.empty() ? "aegis-core" : g_state.productSlug;
    }
    LoadCloudMarkers(slug);
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.cloudState = "syncing";
        g_state.cloudMessage = "Syncing your settings...";
    }
    StartCloudSyncLoop();
    CloudSyncTick();
}

void StartCloudConfigTask(CloudConfigOp op) {
    if (g_cloudBusy.exchange(true)) return;

    std::string token, slug, apiUrl, version, filename;
    std::wstring installedPath;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        token = g_state.token;
        slug = g_state.productSlug.empty() ? "aegis-core" : g_state.productSlug;
        apiUrl = g_state.apiBaseUrl;
        version = g_state.loaderVersion;
        installedPath = g_state.installedFilePath;
        g_state.cloudMessage = "Working...";
    }
    filename = "rosesp.ini";
    const std::wstring targetPath = ResolveProductConfigPath(installedPath, filename);

    std::thread([op, token, slug, apiUrl, version, filename, targetPath]() {
        aegis::ApiClient client(apiUrl);

        const auto finish = [&](const std::string& msg, int level) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.cloudMessage = msg;
            }
            if (level >= 0) PushToast(msg, level);
            g_cloudBusy.store(false);
        };

        if (token.empty()) {
            finish("Sign in first.", 2);
            return;
        }

        if (op == CloudConfigOp::Save) {
            std::string content;
            if (!ReadTextFileUtf8(targetPath, content, kCloudConfigMaxBytes)) {
                finish("No settings file to save at " + WideToUtf8(targetPath), 2);
                return;
            }
            std::string err;
            aegis::CloudSaveResult saved = client.SaveAccountConfig(token, slug, filename, content, version, "", false);
            if (!saved.ok) {
                finish(saved.error.empty() ? "Cloud save rejected." : saved.error, 2);
                return;
            }
            CloudSyncRecordSaved(slug, saved.updatedAt, saved.sha256);
            finish("Configuration saved to your account.", 1);
            return;
        }

        if (op == CloudConfigOp::Reset) {
            std::string err;
            if (!client.ResetAccountConfig(token, slug, err)) {
                finish(err, 2);
                return;
            }
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(targetPath), ec);
            finish("Cloud configuration reset. Product starts from defaults.", 1);
            return;
        }

        // Restore (automatic after login) and Load (manual button) share the
        // same read-and-apply path; only the toast wording differs.
        auto res = client.FetchAccountConfig(token, slug);
        if (!res.ok) {
            finish(res.error.empty() ? "Cloud configuration unavailable." : res.error, op == CloudConfigOp::Load ? 2 : -1);
            return;
        }
        if (!res.exists) {
            finish("No saved configuration on this account yet.", op == CloudConfigOp::Load ? 0 : -1);
            return;
        }
        if (res.format != "aegis-ini-v1" || res.content.empty()) {
            finish("Saved configuration was written by the web dashboard; open the dashboard to download it.", op == CloudConfigOp::Load ? 0 : -1);
            return;
        }
        if (!WriteTextFileUtf8(targetPath, res.content)) {
            finish("Could not write settings to " + WideToUtf8(targetPath), 2);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.cloudUpdatedAt = res.updatedAt;
        }
        CloudSyncRecordSaved(slug, res.updatedAt, res.sha256);
        finish(op == CloudConfigOp::Restore ? "Cloud configuration restored." : "Configuration loaded from your account.", 1);
    }).detach();
}

#ifndef NDEBUG
void SaveServerUrlToRegistry(const std::string& url) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\AegisLoader", 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        std::wstring wurl = Utf8ToWide(url);
        RegSetValueExW(hKey, L"ServerUrl", 0, REG_SZ, reinterpret_cast<const BYTE*>(wurl.c_str()), static_cast<DWORD>((wurl.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hKey);
    }
}
#endif

void LoadConfig() {
#ifdef NDEBUG
    // Production builds lock the verified HTTPS server endpoint (encrypted at compile time)
    // so loader.ini or registry edits cannot redirect license auth to a fake local server.
    g_state.apiBaseUrl = AEGIS_XOR("https://rosaegis.vercel.app");
    g_state.loaderVersion = "1.6.9";
#else
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path iniPath = std::filesystem::path(exePath).parent_path() / L"loader.ini";
    if (!std::filesystem::exists(iniPath)) iniPath = L"loader.ini";

    if (std::filesystem::exists(iniPath)) {
        wchar_t urlBuf[256] = {};
        if (GetPrivateProfileStringW(L"Server", L"ApiBaseUrl", L"https://rosaegis.vercel.app", urlBuf, _countof(urlBuf), iniPath.c_str()) > 0) {
            std::string iniUrl = WideToUtf8(urlBuf);
            if (!iniUrl.empty()) g_state.apiBaseUrl = iniUrl;
        }
        wchar_t verBuf[64] = {};
        if (GetPrivateProfileStringW(L"Client", L"LoaderVersion", L"1.5.1", verBuf, _countof(verBuf), iniPath.c_str()) > 0) {
            g_state.loaderVersion = WideToUtf8(verBuf);
        }
    }

    // Registry override if user customized endpoint in GUI (Debug only)
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AegisLoader", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        wchar_t buf[256] = {};
        DWORD cb = sizeof(buf);
        DWORD type = 0;
        if (RegQueryValueExW(hKey, L"ServerUrl", nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS && type == REG_SZ) {
            std::string regUrl = WideToUtf8(buf);
            if (!regUrl.empty() &&
                regUrl != "http://127.0.0.1:3000" &&
                regUrl != "http://localhost:3000" &&
                regUrl.find("ros-project1.vercel.app") == std::string::npos) {
                while (!regUrl.empty() && (regUrl.back() == ' ' || regUrl.back() == '/')) regUrl.pop_back();
                g_state.apiBaseUrl = regUrl;
            }
        }
        RegCloseKey(hKey);
    }
#endif
    std::strncpy(g_serverUrlInput, g_state.apiBaseUrl.c_str(), sizeof(g_serverUrlInput) - 1);
}

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

void LoadEmbeddedLogoTexture() {
    if (!g_pd3dDevice || !g_pd3dDeviceContext || g_logoSrv) return;

    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory) {
        return;
    }

    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    do {
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory(
                const_cast<BYTE*>(reinterpret_cast<const BYTE*>(aegis_assets::kAegisLogoPng)),
                static_cast<DWORD>(aegis_assets::kAegisLogoPngSize)))) break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;
        if (FAILED(factory->CreateFormatConverter(&converter))) break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;

        UINT w = 0, h = 0;
        if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) break;
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
        if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data()))) break;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 0;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(g_pd3dDevice->CreateTexture2D(&desc, nullptr, &tex)) && tex) {
            g_pd3dDeviceContext->UpdateSubresource(tex, 0, nullptr, pixels.data(), w * 4, 0);
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = desc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);
            if (SUCCEEDED(g_pd3dDevice->CreateShaderResourceView(tex, &srvDesc, &g_logoSrv)) && g_logoSrv) {
                g_pd3dDeviceContext->GenerateMips(g_logoSrv);
            }
            tex->Release();
        }
    } while (false);

    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    factory->Release();
}

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    }
    if (FAILED(hr)) return false;

    CreateRenderTarget();
    LoadEmbeddedLogoTexture();
    return true;
}

void CleanupDeviceD3D() {
    if (g_logoSrv) { g_logoSrv->Release(); g_logoSrv = nullptr; }
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void LoadFonts(ImGuiIO& io) {
    ImFontConfig cfg;
    cfg.OversampleH = 3;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    const char* regularPath = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* semiPath = "C:\\Windows\\Fonts\\seguisb.ttf";
    const char* boldPath = "C:\\Windows\\Fonts\\segoeuib.ttf";
    const char* cascadiaMono = "C:\\Windows\\Fonts\\CascadiaMono.ttf";
    const char* consolaMono = "C:\\Windows\\Fonts\\consola.ttf";

    if (std::filesystem::exists(regularPath)) {
        g_fontRegular = io.Fonts->AddFontFromFileTTF(regularPath, 15.0f, &cfg);
        g_fontSmall = io.Fonts->AddFontFromFileTTF(regularPath, 13.0f, &cfg);
    }
    if (!g_fontRegular) {
        g_fontRegular = io.Fonts->AddFontDefault();
    }
    if (!g_fontSmall) {
        g_fontSmall = g_fontRegular;
    }

    if (std::filesystem::exists(semiPath)) {
        g_fontSemi = io.Fonts->AddFontFromFileTTF(semiPath, 15.5f, &cfg);
        g_fontSmallSemi = io.Fonts->AddFontFromFileTTF(semiPath, 13.0f, &cfg);
    } else {
        g_fontSemi = g_fontRegular;
        g_fontSmallSemi = g_fontSmall;
    }

    if (std::filesystem::exists(boldPath)) {
        g_fontTitle = io.Fonts->AddFontFromFileTTF(boldPath, 22.0f, &cfg);
    } else if (std::filesystem::exists(semiPath)) {
        g_fontTitle = io.Fonts->AddFontFromFileTTF(semiPath, 22.0f, &cfg);
    } else {
        g_fontTitle = g_fontRegular;
    }

    if (std::filesystem::exists(cascadiaMono)) {
        g_fontMono = io.Fonts->AddFontFromFileTTF(cascadiaMono, 13.0f, &cfg);
    } else if (std::filesystem::exists(consolaMono)) {
        g_fontMono = io.Fonts->AddFontFromFileTTF(consolaMono, 13.5f, &cfg);
    } else {
        g_fontMono = g_fontRegular;
    }
}

void ApplyExecutiveDarkTheme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 12.0f;
    s.FrameRounding = 8.0f;
    s.GrabRounding = 8.0f;
    s.PopupRounding = 12.0f;
    s.ScrollbarRounding = 6.0f;
    s.ScrollbarSize = 6.0f;
    s.WindowPadding = ImVec2(0, 0);
    s.FramePadding = ImVec2(13, 9);
    s.ItemSpacing = ImVec2(10, 10);
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg]         = ImVec4(0.031f, 0.031f, 0.047f, 1.00f); // Deep Obsidian #08080C
    c[ImGuiCol_ChildBg]          = ImVec4(0.063f, 0.063f, 0.086f, 1.00f); // Elevated Obsidian #101016
    c[ImGuiCol_Border]           = ImVec4(1.000f, 1.000f, 1.000f, 0.085f);
    c[ImGuiCol_Text]             = ImVec4(0.960f, 0.960f, 0.972f, 1.00f); // #F5F5F8
    c[ImGuiCol_TextDisabled]     = ImVec4(0.560f, 0.555f, 0.620f, 1.00f);
    c[ImGuiCol_FrameBg]          = ImVec4(0.039f, 0.039f, 0.059f, 1.00f); // #0A0A0F
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.065f, 0.058f, 0.086f, 1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.095f, 0.065f, 0.088f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.860f, 0.135f, 0.220f, 1.00f); // Crimson
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.940f, 0.200f, 0.285f, 1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.700f, 0.105f, 0.175f, 1.00f);
    c[ImGuiCol_CheckMark]        = ImVec4(0.985f, 0.976f, 0.980f, 1.00f);
    c[ImGuiCol_PlotHistogram]    = ImVec4(0.900f, 0.160f, 0.245f, 1.00f);
    c[ImGuiCol_Separator]        = ImVec4(1.000f, 1.000f, 1.000f, 0.075f);
    c[ImGuiCol_ScrollbarBg]      = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
    c[ImGuiCol_ScrollbarGrab]    = ImVec4(0.450f, 0.160f, 0.215f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.780f, 0.200f, 0.275f, 0.85f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.940f, 0.240f, 0.330f, 1.00f);
}

// Draws the crisp 3D faceted crimson Aegis 'A' emblem (hardware texture with vector fallback)
void DrawAegisLogo(ImDrawList* dl, ImVec2 center, float size) {
    float r = size * 0.5f;
    ImVec2 tl(center.x - r, center.y - r);
    ImVec2 br(center.x + r, center.y + r);

    if (g_logoSrv) {
        dl->AddImage(reinterpret_cast<ImTextureID>(g_logoSrv), tl, br);
        return;
    }

    // Vector fallback matching the faceted crimson 'A' geometry
    auto pt = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(tl.x + nx * size, tl.y + ny * size);
    };
    ImVec2 leftArm[4] = { pt(0.48f, 0.11f), pt(0.48f, 0.25f), pt(0.23f, 0.75f), pt(0.08f, 0.89f) };
    ImVec2 leftIn[4]  = { pt(0.48f, 0.25f), pt(0.48f, 0.42f), pt(0.37f, 0.64f), pt(0.23f, 0.75f) };
    ImVec2 bar[4]     = { pt(0.23f, 0.75f), pt(0.37f, 0.64f), pt(0.69f, 0.57f), pt(0.28f, 0.80f) };
    ImVec2 rightTop[4]= { pt(0.52f, 0.11f), pt(0.76f, 0.53f), pt(0.70f, 0.55f), pt(0.52f, 0.25f) };
    ImVec2 rightBot[4]= { pt(0.77f, 0.57f), pt(0.92f, 0.89f), pt(0.75f, 0.89f), pt(0.65f, 0.72f) };
    dl->AddConvexPolyFilled(leftArm, 4, IM_COL32(235, 24, 52, 255));
    dl->AddConvexPolyFilled(leftIn, 4, IM_COL32(128, 10, 28, 255));
    dl->AddConvexPolyFilled(bar, 4, IM_COL32(215, 20, 48, 255));
    dl->AddConvexPolyFilled(rightTop, 4, IM_COL32(235, 24, 52, 255));
    dl->AddConvexPolyFilled(rightBot, 4, IM_COL32(196, 16, 42, 255));
}

int CompareSemver(const std::string& a, const std::string& b) {
    auto parse = [](const std::string& s) -> std::array<int, 3> {
        std::array<int, 3> parts{ 0, 0, 0 };
        size_t i = 0;
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) i = 1;
        for (int idx = 0; idx < 3 && i < s.size(); ++idx) {
            int val = 0;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
                val = val * 10 + (s[i] - '0');
                ++i;
            }
            parts[idx] = val;
            if (i < s.size() && s[i] == '.') ++i;
            else break;
        }
        return parts;
    };
    auto pa = parse(a);
    auto pb = parse(b);
    for (int i = 0; i < 3; ++i) {
        if (pa[i] != pb[i]) return pa[i] > pb[i] ? 1 : -1;
    }
    return 0;
}

void CleanupPreviousLoaderBackup() {
    wchar_t selfBuf[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, selfBuf, MAX_PATH) == 0) return;
    std::wstring selfPath(selfBuf);
    std::wstring oldPath = selfPath + L".old";
    std::wstring newPath = selfPath + L".new";

    std::error_code ec;
    if (std::filesystem::exists(newPath, ec)) {
        std::filesystem::remove(newPath, ec);
    }
    if (std::filesystem::exists(oldPath, ec)) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (DeleteFileW(oldPath.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) break;
            Sleep(120);
        }
    }
}

void StartLoaderSelfUpdate(const aegis::ServerStatusInfo& st) {
    if (g_loaderUpdateStarted.exchange(true)) return;

    std::string url;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        url = g_state.apiBaseUrl;
        g_state.loaderUpdating = true;
        g_state.loaderUpdateComplete = false;
        g_state.loaderUpdateProgress = 0.08f;
        g_state.loaderTargetVersion = st.loaderVersion;
        g_state.loaderUpdateStage = "Downloading Aegis Loader v" + st.loaderVersion + "...";
    }

    std::thread([url, st]() {
        auto abortUpdate = [](const std::string& errMsg) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.loaderUpdating = false;
                g_state.loaderUpdateComplete = false;
                g_state.loaderUpdateProgress = 0.0f;
                g_state.loaderUpdateStage.clear();
            }
            g_loaderUpdateStarted.store(false);
            PushToast(errMsg, 2);
        };

        wchar_t selfBuf[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, selfBuf, MAX_PATH) == 0) {
            abortUpdate("Auto-update failed: unable to resolve loader path.");
            return;
        }
        std::wstring selfPath(selfBuf);
        std::wstring newPath = selfPath + L".new";
        std::wstring oldPath = selfPath + L".old";

        aegis::ApiClient client(url);
        std::string dlPath = st.loaderDownloadUrl.empty() ? "/api/v1/public/download-loader" : st.loaderDownloadUrl;
        std::string dlErr;

        bool ok = client.DownloadLoaderUpdate(
            dlPath,
            st.loaderSha256,
            st.loaderSize,
            newPath,
            [&](size_t downloaded, size_t total) {
                float frac = total > 0 ? static_cast<float>(downloaded) / static_cast<float>(total) : 0.45f;
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.loaderUpdateProgress = 0.10f + 0.72f * std::min(1.0f, std::max(0.0f, frac));
                if (total > 0) {
                    char buf[96] = {};
                    std::snprintf(buf, sizeof(buf), "Downloading v%s... (%.1f / %.1f MB)",
                        st.loaderVersion.c_str(),
                        static_cast<double>(downloaded) / (1024.0 * 1024.0),
                        static_cast<double>(total) / (1024.0 * 1024.0));
                    g_state.loaderUpdateStage = buf;
                }
            },
            dlErr);

        if (!ok) {
            DeleteFileW(newPath.c_str());
            abortUpdate("Auto-update failed: " + (dlErr.empty() ? "download verification error" : dlErr));
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.loaderUpdateProgress = 0.88f;
            g_state.loaderUpdateStage = "Signature & SHA-256 verified. Installing update...";
        }

        DeleteFileW(oldPath.c_str());
        if (!MoveFileExW(selfPath.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(newPath.c_str());
            abortUpdate("Auto-update failed: unable to prepare executable swap.");
            return;
        }

        if (!MoveFileExW(newPath.c_str(), selfPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(oldPath.c_str(), selfPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            DeleteFileW(newPath.c_str());
            abortUpdate("Auto-update failed: unable to replace loader binary.");
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.loaderUpdateProgress = 1.0f;
            g_state.loaderUpdateComplete = true;
            g_state.loaderUpdateStage = "Updated to v" + st.loaderVersion + ". Restarting Aegis...";
        }

        Sleep(550);

        std::wstring workDir = std::filesystem::path(selfPath).parent_path().wstring();
        std::wstring cmdLine = L"\"" + selfPath + L"\" --updated";
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(selfPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, workDir.c_str(), &si, &pi)) {
            abortUpdate("Update installed — please reopen Aegis.exe manually.");
            return;
        }

        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.requestFadeClose = true;
        }
    }).detach();
}

void StartServerStatusCheck() {
    if (g_statusCheckInFlight.exchange(true)) return;
    g_lastStatusCheck = std::chrono::steady_clock::now();
    std::thread([]() {
        std::string url;
        std::string localVer;
        bool isAuth = false;
        bool isBusy = false;
        bool isLaunchSplash = false;
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            url = g_state.apiBaseUrl;
            localVer = g_state.loaderVersion;
            isAuth = g_state.authenticated;
            isBusy = g_state.busy;
            isLaunchSplash = g_state.launchSplashActive;
        }
        auto t0 = std::chrono::steady_clock::now();
        aegis::ApiClient client(url);
        auto st = client.FetchServerStatus();
        int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.statusLoaded = true;
            g_state.serverOnline = st.online;
            g_state.maintenanceMode = st.maintenance;
            g_state.maintenanceMsg = st.maintenanceMessage;
            g_state.pingMs = std::max(1, ms);
        }
        g_lastStatusCheck = std::chrono::steady_clock::now();
        g_statusCheckInFlight.store(false);

        if (st.online && !st.maintenance && st.signatureVerified &&
            !st.loaderSha256.empty() && !st.loaderVersion.empty() &&
            !isAuth && !isBusy && !isLaunchSplash &&
            CompareSemver(st.loaderVersion, localVer) > 0) {
            StartLoaderSelfUpdate(st);
        }
    }).detach();
}

// One landing pad for every successful session - key sign-in and account
// sign-in both end here, so the authenticated dashboard cannot tell which door
// was used and neither path can forget to refresh the update manifest.
void ApplySessionState(const aegis::AuthResult& res,
                       const std::string& installedVer,
                       const std::wstring& installedPath,
                       const aegis::ReleaseInfo& latestRel) {
    std::lock_guard<std::mutex> lock(g_state.mtx);
    SyncServerClock(res.serverTime);
    g_state.busy = false;
    g_state.progress = 1.0f;
    g_state.authenticated = true;
    g_state.serverOnline = true;
    g_state.inlineError.clear();
    g_state.token = res.token;
    g_state.sessionId = res.sessionId;
    g_state.username = res.username;
    g_state.tier = res.tier;
    g_state.plan = (res.plan == "vip") ? "vip" : "standard";
    g_state.productSlug = res.productSlug;
    g_state.productName = res.productName;
    g_state.expiresAt = res.expiresAt;
    g_state.lifetime = res.lifetime;
    g_state.heartbeatIntervalSec = res.heartbeatIntervalSec;
    g_state.installedVersion = installedVer;
    g_state.installedFilePath = installedPath;
    g_state.latestRelease = latestRel;
}

void FailSignIn(const std::string& message) {
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.busy = false;
        g_state.progress = 0.0f;
        g_state.inlineError = message;
    }
}

std::string TrimSpaces(const char* raw) {
    std::string s = raw ? std::string(raw) : std::string();
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

// Server codes that mean "the account exists and the password is right, there is
// just no launchable license on it". That is not a login failure, so it gets its
// own sentence instead of the server's bare code.
bool IsLicenseGateCode(const std::string& code) {
    return code == "NO_LICENSE" || code == "NO_ACTIVE_LICENSE" ||
           code == "LICENSE_EXPIRED" || code == "LICENSE_SUSPENDED" ||
           code == "LICENSE_REVOKED";
}

// Account token -> loader session. Single landing pad for sign-in and for
// registration, so both doors end in exactly the same place.
// A key is bound at registration now, so an account with no license is the
// exceptional case, not a stage the customer walks through.
void RunAccountSession(const std::string& webToken) {
    std::string url, hwid;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        url = g_state.apiBaseUrl;
        hwid = g_state.hwid;
    }

    aegis::ApiClient client(url);
    auto res = client.CreateAccountSession(webToken, hwid, "0.0.0");

    if (!res.ok) {
        if (IsLicenseGateCode(res.errorCode)) {
            FailSignIn("This account has no active license. Create a new account with your key, "
                       "or ask an administrator to attach a key to this one.");
            return;
        }
        FailSignIn(res.error);
        return;
    }

    std::string installedVer = ReadInstalledVersion(res.productSlug);
    std::wstring installedPath = ReadInstalledPath(res.productSlug);
    if (!installedPath.empty()) {
        std::wstring fname = std::filesystem::path(installedPath).filename().wstring();
        for (auto& ch : fname) ch = static_cast<wchar_t>(towlower(ch));
        wchar_t selfPath[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
        std::error_code ec;
        if (fname == L"aegis.exe" || fname == L"aegisloader.exe" ||
            std::filesystem::equivalent(installedPath, selfPath, ec)) {
            installedPath.clear();
            installedVer = "0.0.0";
        }
    }
    aegis::ReleaseInfo latestRel = res.latestUpdate;
    std::string checkErr;
    client.CheckUpdate(res.token, installedVer, latestRel, checkErr);
    std::error_code ec;
    if (!latestRel.sha256.empty() && !installedPath.empty() && std::filesystem::exists(installedPath, ec)) {
        if (aegis::ComputeFileSha256Hex(installedPath) != latestRel.sha256) {
            latestRel.available = true;
        }
    }

    ApplySessionState(res, installedVer, installedPath, latestRel);
    PushToast("Signed in. Ready to launch.", 1);
    StartCloudAutoSync();
}

// Account door: username + password, then the server hands back the same signed
// loader session a key produces. The password exists only in this lambda.
void StartAccountSignIn() {
    const std::string username = TrimSpaces(g_userInput);
    const std::string password = g_passInput;

    if (username.empty() || password.empty()) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Enter your username and password.";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (g_state.busy) return;
        g_state.busy = true;
        g_state.progress = 0.2f;
        g_state.busyLabel = "Signing in to your account...";
        g_state.inlineError.clear();
    }

    std::thread([username, password]() {
        std::string url;
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            url = g_state.apiBaseUrl;
        }

        aegis::ApiClient client(url);
        auto login = client.LoginAccount(username, password);
        g_wipeCredentials.store(true);

        if (!login.ok) {
            FailSignIn(login.error);
            return;
        }
        if (login.mustChangePassword) {
            FailSignIn("This password was issued by an administrator. Set your own on the website, then sign in here.");
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.username = login.username;
            g_state.busyLabel = "Checking license & hardware signature...";
            g_state.progress = 0.55f;
        }

        RunAccountSession(login.token);
    }).detach();
}

// Registration creates the account and binds the key in one request. The server
// validates the key before it writes the user row, so a bad key means no account
// exists afterwards and the name is still free to try again.
void StartAccountRegister() {
    const std::string username = TrimSpaces(g_userInput);
    const std::string password = g_passInput;
    const std::string confirm = g_passConfirm;
    const std::string licenseKey = NormalizeLicenseKeyInput(g_regKeyInput);

    if (username.size() < 3) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Username must be 3-32 characters: letters, numbers, dot, dash, underscore.";
        return;
    }
    if (password.size() < 8) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Password must be at least 8 characters.";
        return;
    }
    if (password != confirm) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Passwords do not match.";
        return;
    }
    if (licenseKey.size() < 8) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Enter the license key you were given. It is printed on your order.";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (g_state.busy) return;
        g_state.busy = true;
        g_state.progress = 0.3f;
        g_state.busyLabel = "Creating your account & activating your key...";
        g_state.inlineError.clear();
    }

    std::thread([username, password, licenseKey]() {
        std::string url;
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            url = g_state.apiBaseUrl;
        }

        aegis::ApiClient client(url);
        auto reg = client.RegisterAccount(username, password, licenseKey);
        g_wipeCredentials.store(true);
        SecureZeroMemory(g_regKeyInput, sizeof(g_regKeyInput));

        if (!reg.ok) {
            FailSignIn(reg.error);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.username = reg.username;
            g_state.busyLabel = "License activated. Preparing your dashboard...";
            g_state.progress = 0.7f;
        }
        RunAccountSession(reg.token);
    }).detach();
}

void StartAuthentication(const std::string& rawKey, bool remember) {
    std::string licenseKey = NormalizeLicenseKeyInput(rawKey);
    if (licenseKey.empty()) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.inlineError = "Please enter your license key.";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (g_state.busy) return;
        g_state.busy = true;
        g_state.progress = 0.25f;
        g_state.busyLabel = "Verifying license key & hardware signature...";
        g_state.inlineError.clear();
    }

    std::thread([licenseKey, remember]() {
        try {
            std::string url, hwid;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                url = g_state.apiBaseUrl;
                hwid = g_state.hwid;
            }

            aegis::ApiClient client(url);
            auto res = client.VerifyLicense(licenseKey, hwid, "0.0.0");

            if (!res.ok) {
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.busy = false;
                    g_state.progress = 0.0f;
                    g_state.inlineError = res.error;
                }
                PushToast(res.error, 2);
                return;
            }

            if (remember) aegis::SaveRememberedKey(licenseKey);
            else aegis::ClearRememberedKey();

            std::string installedVer = ReadInstalledVersion(res.productSlug);
            std::wstring installedPath = ReadInstalledPath(res.productSlug);
            if (!installedPath.empty()) {
                std::wstring fname = std::filesystem::path(installedPath).filename().wstring();
                for (auto& ch : fname) ch = static_cast<wchar_t>(towlower(ch));
                wchar_t selfPath[MAX_PATH] = {};
                GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
                std::error_code ec;
                if (fname == L"aegis.exe" || fname == L"aegisloader.exe" || std::filesystem::equivalent(installedPath, selfPath, ec)) {
                    installedPath.clear();
                    installedVer = "0.0.0";
                }
            }
            aegis::ReleaseInfo latestRel = res.latestUpdate;
            std::string checkErr;
            client.CheckUpdate(res.token, installedVer, latestRel, checkErr);
            std::error_code ec;
            if (!latestRel.sha256.empty() && !installedPath.empty() && std::filesystem::exists(installedPath, ec)) {
                if (aegis::ComputeFileSha256Hex(installedPath) != latestRel.sha256) {
                    latestRel.available = true;
                }
            }

            ApplySessionState(res, installedVer, installedPath, latestRel);
            PushToast("License verified. Ready to launch.", 1);
            // Settings follow the account, not the machine: pull the saved
            // document as soon as the session exists, before any launch can
            // start the product with stale local settings.
            StartCloudAutoSync();
        } catch (const std::exception& ex) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.busy = false;
                g_state.progress = 0.0f;
                g_state.inlineError = ex.what();
            }
            PushToast(ex.what(), 2);
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.busy = false;
                g_state.progress = 0.0f;
                g_state.inlineError = "Unexpected authentication error.";
            }
            PushToast("Unexpected authentication error.", 2);
        }
    }).detach();
}

bool IsProcessRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void TerminateExistingRosEspProcesses() {
    const DWORD selfPid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == selfPid) continue;
            std::wstring exe = pe.szExeFile;
            for (auto& ch : exe) ch = static_cast<wchar_t>(towlower(ch));
            if (exe.find(L"rosesp") != std::wstring::npos) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (h) {
                    TerminateProcess(h, 0);
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

bool LaunchExecutableInternal(
    const std::wstring& exePath,
    const aegis_sec::SignedLaunchTicket& ticket,
    std::string& outError) {
    if (!IsProcessRunning(L"ros64.exe")) {
        outError = "Launch unsuccessful: Please open the game first.";
        return false;
    }

    TerminateExistingRosEspProcesses();
    Sleep(120);

    std::error_code ec;
    if (exePath.empty() || !std::filesystem::exists(exePath, ec)) {
        outError = "Downloaded build not found on disk.";
        return false;
    }

    std::wstring ext = std::filesystem::path(exePath).extension().wstring();
    for (auto& ch : ext) ch = static_cast<wchar_t>(towlower(ch));
    if (ext != L".exe") {
        ShellExecuteW(nullptr, L"open", std::filesystem::path(exePath).parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }

    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    if (std::filesystem::equivalent(exePath, selfPath, ec)) {
        outError = "Uploaded release is Aegis.exe itself. Upload your software .exe in Admin -> Upload Loader.";
        return false;
    }

    // Prepare single-instance AES-256-GCM encrypted IPC pipe for signed launch ticket handoff.
    const std::string pipeSuffix = aegis_sec::GenerateNonceHex(12);
    const std::string pipeKeyHex = aegis_sec::GenerateNonceHex(32);
    std::vector<uint8_t> pipeKeyBytes;
    if (pipeSuffix.size() < 24 || !aegis_sec::HexToBytes(pipeKeyHex, pipeKeyBytes) || pipeKeyBytes.size() != 32) {
        outError = "Secure launch channel initialization failed.";
        return false;
    }

    const std::string serialized = aegis_sec::SerializeLaunchTicket(ticket);
    std::vector<uint8_t> encTicket;
    if (!aegis_sec::EncryptBytesAesGcm(
            reinterpret_cast<const uint8_t*>(serialized.data()),
            serialized.size(),
            pipeKeyBytes.data(),
            encTicket)) {
        SecureZeroMemory(pipeKeyBytes.data(), pipeKeyBytes.size());
        outError = "Failed to encrypt launch ticket.";
        return false;
    }
    SecureZeroMemory(pipeKeyBytes.data(), pipeKeyBytes.size());

    const std::wstring pipeName = Utf8ToWide(AEGIS_XOR("\\\\.\\pipe\\aegis_tkt_") + pipeSuffix);
    HANDLE hPipe = CreateNamedPipeW(
        pipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1,
        static_cast<DWORD>(encTicket.size() + 64),
        64,
        5000,
        nullptr);
    if (hPipe == INVALID_HANDLE_VALUE) {
        outError = "Failed to create secure launch pipe (error " + std::to_string(GetLastError()) + ").";
        return false;
    }

    HANDLE hEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = hEvt;
    BOOL connPending = FALSE;
    if (!ConnectNamedPipe(hPipe, &ov)) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            connPending = TRUE;
        } else if (err != ERROR_PIPE_CONNECTED) {
            CloseHandle(hEvt);
            CloseHandle(hPipe);
            outError = "Secure pipe listener failed (error " + std::to_string(err) + ").";
            return false;
        }
    }

    std::wstring params = L"--no-update --menu --force ros64.exe";
    std::wstring cmd = L"\"" + exePath + L"\" " + params;
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring workDir = std::filesystem::path(exePath).parent_path().wstring();

    // Pass ephemeral pipe name + key via inherited environment block only (never CLI args),
    // then scrub from loader process environment immediately after CreateProcessW.
    const std::wstring envPipeVar = Utf8ToWide(AEGIS_XOR("AEGIS_IPC_PIPE"));
    const std::wstring envKeyVar  = Utf8ToWide(AEGIS_XOR("AEGIS_IPC_KEY"));
    const std::wstring envOffVar  = Utf8ToWide(AEGIS_XOR("AEGIS_SRV_OFFSET"));
    const std::wstring wKeyHex    = Utf8ToWide(pipeKeyHex);
    SetEnvironmentVariableW(envPipeVar.c_str(), pipeName.c_str());
    SetEnvironmentVariableW(envKeyVar.c_str(), wKeyHex.c_str());

    // The client judges ticket freshness against its own wall clock unless we hand
    // it the server offset. A shop PC two hours behind is a valid customer, not a
    // replay attempt, so the loader - which already tracks the offset for the
    // countdown - passes it along.
    int64_t serverOffsetSec = 0;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        serverOffsetSec = g_state.serverTimeOffsetSec;
    }
    // The ticket carries the server's own issue time and it arrived seconds ago,
    // so its difference to this PC's clock is better than a cached status offset.
    if (ticket.issuedAt > 0) {
        const int64_t fromTicket = ticket.issuedAt - static_cast<int64_t>(std::time(nullptr));
        if (fromTicket > -1576800000LL && fromTicket < 1576800000LL) serverOffsetSec = fromTicket;
    }
    const std::wstring wOffset = Utf8ToWide(std::to_string(serverOffsetSec));
    SetEnvironmentVariableW(envOffVar.c_str(), wOffset.c_str());

    // Display-only identity for the runtime's menu footer: the account name
    // and the whole seconds left on the licence (-1 for lifetime). Never
    // signed and never consulted by the feature gate - the plan claim in the
    // launch ticket is what Fast Drop and Telekill hang off.
    const std::wstring envHolderVar = Utf8ToWide(AEGIS_XOR("AEGIS_HOLDER"));
    const std::wstring envRemainVar = Utf8ToWide(AEGIS_XOR("AEGIS_LIC_REMAIN"));
    {
        std::string holder, remain;
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            holder = g_state.username;
            remain = std::to_string(
                RemainingSeconds(g_state.expiresAt, g_state.lifetime,
                                 g_state.serverTimeOffsetSec));
        }
        SetEnvironmentVariableW(envHolderVar.c_str(), Utf8ToWide(holder).c_str());
        SetEnvironmentVariableW(envRemainVar.c_str(), Utf8ToWide(remain).c_str());
    }

    BOOL created = CreateProcessW(
        exePath.c_str(),
        cmdBuf.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NO_WINDOW,
        nullptr,
        workDir.c_str(),
        &si,
        &pi);

    SetEnvironmentVariableW(envPipeVar.c_str(), nullptr);
    SetEnvironmentVariableW(envKeyVar.c_str(), nullptr);
    SetEnvironmentVariableW(envOffVar.c_str(), nullptr);
    SetEnvironmentVariableW(envHolderVar.c_str(), nullptr);
    SetEnvironmentVariableW(envRemainVar.c_str(), nullptr);

    if (!created) {
        CancelIo(hPipe);
        CloseHandle(hEvt);
        CloseHandle(hPipe);
        outError = "Unable to launch executable (error " + std::to_string(GetLastError()) + ").";
        return false;
    }

    bool delivered = false;
    std::string failStage = "connect_timeout";
    std::string failCode;
    if (connPending) {
        const DWORD waitRc = WaitForSingleObject(hEvt, 8000);
        if (waitRc == WAIT_OBJECT_0) {
            DWORD dummy = 0;
            if (GetOverlappedResult(hPipe, &ov, &dummy, FALSE)) {
                connPending = FALSE;
            } else {
                failStage = "connect_err_" + std::to_string(GetLastError());
            }
        }
    }

    if (!connPending) {
        ULONG clientPid = 0;
        if (!GetNamedPipeClientProcessId(hPipe, &clientPid) || clientPid != pi.dwProcessId) {
            failStage = "pid_mismatch";
        } else {
            const uint32_t frameLen = static_cast<uint32_t>(encTicket.size());
            std::vector<uint8_t> frame(4 + encTicket.size());
            std::memcpy(frame.data(), &frameLen, 4);
            std::memcpy(frame.data() + 4, encTicket.data(), encTicket.size());

            OVERLAPPED wov{};
            wov.hEvent = hEvt;
            ResetEvent(hEvt);
            DWORD written = 0;
            BOOL wrOk = WriteFile(hPipe, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &wov);
            if (!wrOk && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(hEvt, 4000) == WAIT_OBJECT_0) {
                    wrOk = GetOverlappedResult(hPipe, &wov, &written, FALSE);
                } else {
                    failStage = "write_timeout";
                }
            } else if (wrOk) {
                wrOk = GetOverlappedResult(hPipe, &wov, &written, TRUE);
            } else {
                failStage = "write_err_" + std::to_string(GetLastError());
            }

            if (wrOk && written == frame.size()) {
                // Wait for client's 2-byte "OK" ACK so we never disconnect before client drains & verifies
                char ack[2]{};
                OVERLAPPED rov{};
                rov.hEvent = hEvt;
                ResetEvent(hEvt);
                DWORD ackRead = 0;
                BOOL rdOk = ReadFile(hPipe, ack, 2, nullptr, &rov);
                if (!rdOk && GetLastError() == ERROR_IO_PENDING) {
                    if (WaitForSingleObject(hEvt, 5000) == WAIT_OBJECT_0) {
                        rdOk = GetOverlappedResult(hPipe, &rov, &ackRead, FALSE);
                    }
                } else if (rdOk) {
                    rdOk = GetOverlappedResult(hPipe, &rov, &ackRead, TRUE);
                }
                if (rdOk && ackRead == 2 && ack[0] == 'O' && ack[1] == 'K') {
                    delivered = true;
                } else if (rdOk && ackRead == 2 && ack[0] == 'E') {
                    // The client names the gate it refused at. Keep the code in the
                    // text so a screenshot is enough for support to route it.
                    switch (ack[1]) {
                        case '1':
                            failStage = "ticket signature rejected";
                            break;
                        case '2':
                            failStage = "hardware ID mismatch";
                            break;
                        case '3':
                            failStage = "PC clock out of sync";
                            break;
                        case '4':
                            failStage = "server address mismatch";
                            break;
                        case '5':
                            failStage = "ticket decryption failed";
                            break;
                        case '6':
                            failStage = "ticket format rejected";
                            break;
                        case '7':
                            failStage = "client anti-tamper blocked launch";
                            break;
                        case '8':
                            failStage = "launch environment incomplete";
                            break;
                        default:
                            failStage = "client refused the ticket";
                            break;
                    }
                    failCode = "E";
                    failCode.push_back(ack[1]);
                } else {
                    failStage = "ack_rejected";
                }
            } else if (failStage == "connect_timeout") {
                failStage = "short_write";
            }
        }
    }

    CancelIo(hPipe);
    DisconnectNamedPipe(hPipe);
    CloseHandle(hEvt);
    CloseHandle(hPipe);

    DWORD exitCode = STILL_ACTIVE;
    for (int i = 0; i < 6; ++i) {
        Sleep(100);
        if (!GetExitCodeProcess(pi.hProcess, &exitCode) || exitCode != STILL_ACTIVE) break;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (!delivered) {
        if (failStage == "connect_timeout") {
            outError = "Secure client handshake timed out (upload the latest protected rosesp.exe in Admin).";
        } else if (failCode == "E2") {
            outError = "This PC's hardware ID no longer matches the key. Reset HWID on the website, then launch again.";
        } else if (failCode == "E3") {
            outError = "Your PC clock is more than 5 minutes out of sync with the server. Sync Windows time, then launch again.";
        } else if (failCode == "E1") {
            outError = "Launch ticket signature rejected. Update Aegis from the website, then launch again.";
        } else if (failCode == "E7") {
            outError = "The protected client blocked the launch. Close debuggers, overlays and security tools, then retry.";
        } else if (failCode == "E8") {
            outError = "The protected client did not receive its launch environment. Restart Aegis and retry.";
        } else if (failCode == "E4" || failCode == "E5" || failCode == "E6") {
            outError = "Secure client handshake failed (" + failStage + "). Update Aegis from the website, then retry.";
        } else if (exitCode == 0xA3) {
            outError = "The protected client refused to start (anti-tamper or security software). Close debuggers and overlays, then retry.";
        } else if (exitCode == 0xDEAD) {
            outError = "The protected client detected tampering and stopped. Reinstall Aegis from the website.";
        } else {
            outError = "Secure client handshake failed (" + failStage + "). Please retry.";
        }
        return false;
    }
    if (exitCode != STILL_ACTIVE && exitCode != 0) {
        outError = "Software exited immediately (code " + std::to_string(exitCode) + ").";
        return false;
    }
    return true;
}

void PerformLogout(bool notifyServer);

void StartLaunchSequence() {
    if (!IsProcessRunning(L"ros64.exe")) {
        const std::string err = "Launch unsuccessful: Please open the game first.";
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            g_state.inlineError = err;
        }
        PushToast(err, 2);
        return;
    }

    std::string url, token, sessionId, hwid, slug, curVer;
    aegis::ReleaseInfo rel;
    std::wstring existingPath;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        if (g_state.busy || g_state.launchSplashActive || !g_state.authenticated) return;
        g_state.launchSplashActive = true;
        g_state.launchSuccess = false;
        g_state.launchProgress = 0.12f;
        g_state.launchStage = "Validating active license session...";
        g_state.inlineError.clear();
        url = g_state.apiBaseUrl;
        token = g_state.token;
        sessionId = g_state.sessionId;
        hwid = g_state.hwid;
        slug = g_state.productSlug;
        curVer = g_state.installedVersion;
        rel = g_state.latestRelease;
        existingPath = g_state.installedFilePath;
    }

    std::thread([url, token, sessionId, hwid, slug, curVer, rel, existingPath]() {
        try {
            aegis::ApiClient client(url);
            aegis::ReleaseInfo activeRel = rel;
            std::wstring targetPath = existingPath;

            std::string tamperReason;
            if (aegis_sec::DetectDebuggerOrTamper(tamperReason)) {
                client.ReportTamper(token, "loader_launch_tamper", tamperReason, hwid);
                PerformLogout(false);
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.launchSplashActive = false;
                    g_state.inlineError = "Security check failed (" + tamperReason + "). Close debug/analysis tools.";
                }
                PushToast("Security check failed. Close debugging tools.", 2);
                return;
            }

            // Verify live session & server manifest before launching (ECDSA P-256 signed)
            auto hb = client.SendHeartbeat(token, sessionId, hwid, curVer);
            if (!hb.ok) {
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.launchSplashActive = false;
                }
                if (hb.errorCode != "NETWORK_ERROR") {
                    PerformLogout(false);
                    {
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        g_state.inlineError = hb.error;
                    }
                }
                PushToast("Session closed: " + hb.error, 2);
                return;
            }

            if (!hb.serverTime.empty() || !hb.plan.empty()) {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                if (!hb.serverTime.empty()) SyncServerClock(hb.serverTime);
                if (!hb.plan.empty()) {
                    g_state.plan = (hb.plan == "vip") ? "vip" : "standard";
                    if (!hb.tier.empty()) g_state.tier = hb.tier;
                }
            }

            // Always verify cached binary integrity against server SHA-256 & version
            std::error_code ec;
            bool needDownload = activeRel.available || targetPath.empty() || !std::filesystem::exists(targetPath, ec);
            if (activeRel.releaseId <= 0 || activeRel.downloadUrl.empty() || hb.updateAvailable || (!hb.latestSha256.empty() && hb.latestSha256 != activeRel.sha256)) {
                std::string checkErr;
                if (client.CheckUpdate(token, curVer, activeRel, checkErr) && activeRel.available) {
                    needDownload = true;
                }
            }
            if (!needDownload && !activeRel.sha256.empty()) {
                std::string diskSha = aegis::ComputeFileSha256Hex(targetPath);
                if (diskSha.empty() || diskSha != activeRel.sha256) {
                    needDownload = true;
                }
            }

            if (needDownload) {
                if (activeRel.releaseId <= 0 || activeRel.downloadUrl.empty()) {
                    std::string checkErr;
                    client.CheckUpdate(token, "0.0.0", activeRel, checkErr);
                }
                if (activeRel.releaseId <= 0 || activeRel.downloadUrl.empty()) {
                    {
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        g_state.launchSplashActive = false;
                    }
                    PushToast("No software build is published on the server yet.", 2);
                    return;
                }

                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.launchProgress = 0.28f;
                    g_state.launchStage = "Downloading v" + activeRel.version + " & verifying SHA-256...";
                }

                // Close any currently running overlay before finalizing an update on disk
                TerminateExistingRosEspProcesses();
                Sleep(150);

                std::wstring safeName = std::filesystem::path(Utf8ToWide(activeRel.fileName)).filename().wstring();
                if (safeName.empty() || safeName == L"." || safeName == L"..") safeName = L"payload.exe";
                std::wstring safeVer = std::filesystem::path(Utf8ToWide(activeRel.version)).filename().wstring();
                std::wstring shaTag = activeRel.sha256.size() >= 8 ? Utf8ToWide(activeRel.sha256.substr(0, 8)) : L"";
                std::wstring destName;
                if (!safeVer.empty()) destName += safeVer + L"_";
                if (!shaTag.empty())  destName += shaTag + L"_";
                destName += safeName;
                std::wstring destPath = GetAppDataDir() + L"\\releases\\" + destName;
                std::string dlErr;
                bool ok = client.DownloadRelease(
                    token,
                    sessionId,
                    hwid,
                    activeRel,
                    destPath,
                    [](size_t downloaded, size_t total) {
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        float ratio = total > 0 ? static_cast<float>(downloaded) / static_cast<float>(total) : 0.5f;
                        g_state.launchProgress = 0.28f + ratio * 0.44f;
                    },
                    dlErr);

                if (!ok) {
                    {
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        g_state.launchSplashActive = false;
                        g_state.inlineError = dlErr;
                    }
                    PushToast(dlErr, 2);
                    return;
                }

                WriteInstalledMeta(slug, activeRel.version, destPath);
                // Settings that came down from the account before anything was
                // installed on this machine live in the profile store; the product
                // reads rosesp.ini from its own folder, so seed it on first install.
                {
                    std::error_code seedEc;
                    std::filesystem::path installedDir = std::filesystem::path(destPath).parent_path();
                    if (!installedDir.empty()) {
                        std::filesystem::path seeded = installedDir / L"rosesp.ini";
                        std::filesystem::path stored =
                            std::filesystem::path(GetAppDataDir()) / L"profiles" / L"rosesp.ini";
                        if (std::filesystem::exists(stored, seedEc) && !std::filesystem::exists(seeded, seedEc)) {
                            std::filesystem::copy_file(stored, seeded, seedEc);
                        }
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.installedVersion = activeRel.version;
                    g_state.installedFilePath = destPath;
                    g_state.latestRelease = activeRel;
                    g_state.latestRelease.available = false;
                    g_state.latestRelease.mandatory = false;
                }
                targetPath = destPath;
            }

            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.launchProgress = 0.78f;
                g_state.launchStage = "Requesting signed launch authorization...";
            }

            aegis_sec::SignedLaunchTicket ticket{};
            std::string ticketErr;
            if (!client.RequestLaunchTicket(token, sessionId, hwid, ticket, ticketErr)) {
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.launchSplashActive = false;
                    g_state.inlineError = ticketErr;
                }
                PushToast(ticketErr, 2);
                return;
            }

            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.launchProgress = 0.86f;
                g_state.launchStage = "Integrity verified. Starting protected client...";
            }
            Sleep(250);

            std::string launchErr;
            if (!LaunchExecutableInternal(targetPath, ticket, launchErr)) {
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.launchSplashActive = false;
                    g_state.inlineError = launchErr;
                }
                PushToast(launchErr, 2);
                return;
            }

            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.launchProgress = 1.0f;
                g_state.launchSuccess = true;
                g_state.launchStage = "Successfully Launched - Closing loader...";
            }
            PushToast("Successfully launched!", 1);
            Sleep(1050);

            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.requestFadeClose = true;
            }
        } catch (const std::exception& ex) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.launchSplashActive = false;
            }
            PushToast(ex.what(), 2);
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                g_state.launchSplashActive = false;
            }
            PushToast("Unexpected launch error.", 2);
        }
    }).detach();
}

void PerformLogout(bool notifyServer) {
    std::string url, tok;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        url = g_state.apiBaseUrl;
        tok = g_state.token;
        if (!g_state.token.empty()) {
            SecureZeroMemory(g_state.token.data(), g_state.token.size());
            g_state.token.clear();
        }
        g_state.sessionId.clear();
        g_state.tier.clear();
        g_state.plan = "standard";
        g_state.authenticated = false;
        g_state.busy = false;
        g_state.progress = 0.0f;
    }
    if (notifyServer && !tok.empty()) {
        aegis::ApiClient client(url);
        client.Logout(tok);
    }
    if (!tok.empty()) SecureZeroMemory(tok.data(), tok.size());

    // Account credentials never outlive the session they opened.
    SecureZeroMemory(g_passInput, sizeof(g_passInput));
    SecureZeroMemory(g_passConfirm, sizeof(g_passConfirm));
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_NCHITTEST: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hWnd, &pt);
            RECT rc{};
            GetClientRect(hWnd, &rc);
            if (pt.y >= 0 && pt.y < kTitleBarHeight && pt.x < (rc.right - static_cast<LONG>(g_titleBarRightInteractiveW))) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                g_resizeWidth = LOWORD(lParam);
                g_resizeHeight = HIWORD(lParam);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR lpCmdLine, int) {
    {
        using FnSetDpiContext = BOOL(WINAPI*)(HANDLE);
        if (HMODULE hUser32 = GetModuleHandleW(L"user32.dll")) {
            auto pSetDpi = reinterpret_cast<FnSetDpiContext>(GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
            if (pSetDpi) {
                pSetDpi(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)));
            }
        }
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    aegis_sec::CaptureTextSectionBaseline();
    {
        std::string initTamper;
        if (aegis_sec::DetectDebuggerOrTamper(initTamper)) {
            MessageBoxW(nullptr,
                        L"Security check failed: close debugging or packet-capture tools before running Aegis.",
                        L"Aegis Security",
                        MB_OK | MB_ICONERROR);
            return 1;
        }
    }

    LoadConfig();
    CleanupPreviousLoaderBackup();
    if (lpCmdLine && std::wstring(lpCmdLine).find(L"--updated") != std::wstring::npos) {
        PushToast("Updated to Aegis Loader v" + g_state.loaderVersion + "!", 1);
    }
    g_state.hwid = aegis::ComputeHardwareId();

    // Background anti-debug & .text self-integrity watchdog (hidden from debugger)
    std::atomic<bool> watchdogStop{ false };
    std::thread watchdogThread([&watchdogStop]() {
        aegis_sec::HideCurrentThreadFromDebugger();
        while (!watchdogStop.load()) {
            for (int i = 0; i < 40 && !watchdogStop.load(); ++i) Sleep(100);
            if (watchdogStop.load()) break;
            std::string reason;
            if (aegis_sec::DetectDebuggerOrTamper(reason)) {
                std::string url, tok, hwid;
                {
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    url = g_state.apiBaseUrl;
                    tok = g_state.token;
                    hwid = g_state.hwid;
                }
                if (!url.empty() && !tok.empty()) {
                    aegis::ApiClient client(url);
                    client.ReportTamper(tok, "loader_watchdog_tamper", reason, hwid);
                }
                TerminateExistingRosEspProcesses();
                ExitProcess(0xDEAD);
            }
        }
    });

    std::string savedKey;
    if (aegis::LoadRememberedKey(savedKey)) {
        std::strncpy(g_keyInput, savedKey.c_str(), sizeof(g_keyInput) - 1);
        SecureZeroMemory(savedKey.data(), savedKey.size());
        g_rememberMe = true;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"AegisWindowClass";
    RegisterClassExW(&wc);

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int curWinW = kCompactWinWidth;
    int curWinH = kCompactSplashHeight;
    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW | WS_EX_LAYERED,
        wc.lpszClassName,
        L"Aegis",
        WS_POPUP | WS_MINIMIZEBOX,
        (screenW - curWinW) / 2, (screenH - curWinH) / 2, curWinW, curWinH,
        nullptr, nullptr, hInstance, nullptr);
    g_hwnd = hwnd;
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);

    const DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &cornerPref, sizeof(cornerPref));
    MARGINS shadow{ 0, 0, 0, 1 };
    DwmExtendFrameIntoClientArea(hwnd, &shadow);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, hInstance);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    LoadFonts(io);

    ApplyExecutiveDarkTheme();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    StartServerStatusCheck();
    g_startupTime = std::chrono::steady_clock::now();

#ifdef AEGIS_PREVIEW
    // Layout preview: --ui-preview renders the signed-in dashboard with sample
    // values and no session, so the grid can be checked without a key. This
    // whole block is compiled out of a shipping build (AegisPreview is not set).
    g_uiDebugLayout = wcsstr(GetCommandLineW(), L"--ui-debug-layout") != nullptr;
    g_uiPreviewPopup = wcsstr(GetCommandLineW(), L"--ui-preview-popup") != nullptr;
    if (wcsstr(GetCommandLineW(), L"--ui-preview") != nullptr) {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        g_state.authenticated = true;
        g_state.username = "killywilly";
        g_state.tier = "Standard";
        g_state.productName = "Aegis Loader";
        g_state.expiresAt = "2026-12-12T18:00:00.000Z";
        g_state.hwid = std::string("ba1af9c4d62e70b53f8120ac5de6f01234567890abcdef0123456789abcdef012");
        g_state.installedVersion = "1.5.29";
        g_state.cloudMessage = "Settings saved to your account.";
        g_state.cloudState = "saved";
        g_state.cloudLastSyncUnix = static_cast<long long>(std::time(nullptr));
        g_state.latestRelease.available = true;
        g_state.latestRelease.mandatory = false;
        g_state.latestRelease.version = "1.6.12";
        g_state.latestRelease.channel = "stable";
        g_state.latestRelease.sha256 = "22f0cb666d15d2a37078276529e3a0149888ac60b558aa6496f5c577eb39fb7b";
        g_state.latestRelease.changelog =
            "Aegis 1.6.12\n- Healer Speed holds a clean base: no stacking, no slide at a standstill\n"
            "- Telekill rebinds itself when the held character goes stale after a respawn\n"
            "- ESP: no more boxes on parked scenery, empty cars, or unstreamed bodies\n"
            "- Aimbot holds the target it already has instead of re-picking every frame\n"
            "- Team anchor survives a missed avatar read, so teammates stay off the threat count\n";
    }
#endif

    auto lastHeartbeat = std::chrono::steady_clock::now();
    auto lastFrameTime = std::chrono::steady_clock::now();

    float winAlpha = 0.0f;
    BYTE lastAppliedWinAlpha = 0;
    float screenAlpha = 0.0f;
    float slideY = 12.0f;
    float visualProg = 0.0f;
    float visualLaunchProg = 0.0f;
    float visualUpdateProg = 0.0f;
    float authBtnHover = 0.0f;
    float launchBtnHover = 0.0f;
    float cloudSaveHover = 0.0f;
    int lastScreenId = -1;

    bool running = true;
    while (running) {
        auto frameNow = std::chrono::steady_clock::now();
        float dt = std::min(0.05f, std::chrono::duration<float>(frameNow - lastFrameTime).count());
        lastFrameTime = frameNow;
        float animTime = std::chrono::duration<float>(frameNow - g_startupTime).count();
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        // Dynamically size the OS window to the compact mobile card on splash/auth
        // and expand to the full desktop layout once signed in.
        {
            bool preAuth = false, preLaunch = false, preUpdating = false, preHasErr = false;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                preAuth = g_state.authenticated;
                preLaunch = g_state.launchSplashActive;
                preUpdating = g_state.loaderUpdating;
                preHasErr = !g_state.inlineError.empty();
            }
            auto preStartupMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                frameNow - g_startupTime).count();
            const bool preSplash = (preStartupMs < 1150) && !preUpdating;

            int desiredW = kWinWidth;
            int desiredH = kWinHeight;
            if (preSplash || preLaunch || preUpdating) {
                desiredW = kCompactWinWidth;
                desiredH = kCompactSplashHeight;
            } else if (!preAuth) {
                desiredW = kCompactWinWidth;
                const int errExtra = preHasErr ? 62 : 0;
                desiredH = ((g_authMode == 1) ? kCompactRegisterHeight : kCompactSignInHeight) + errExtra;
            }
            ResizeWindowCentered(hwnd, desiredW, desiredH, curWinW, curWinH);
        }

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = g_resizeHeight = 0;
            CreateRenderTarget();
        }

        // Auto-reconnect server status check if offline (every 4s) or periodic refresh when online (every 30s)
        if (!g_statusCheckInFlight.load() && !g_loaderUpdateStarted.load()) {
            bool isLoaded = false, isOnline = false, isAuth = false;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                isLoaded = g_state.statusLoaded;
                isOnline = g_state.serverOnline;
                isAuth = g_state.authenticated;
            }
            if (isLoaded) {
                auto statusElapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    frameNow - g_lastStatusCheck).count();
                if ((!isOnline && statusElapsed >= 4) || (isOnline && !isAuth && statusElapsed >= 30)) {
                    StartServerStatusCheck();
                }
            }
        }

        // Background session heartbeat
        {
            bool shouldBeat = false;
            std::string url, tok, sid, hwid, curVer;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - lastHeartbeat).count();
                if (g_state.authenticated && elapsed >= g_state.heartbeatIntervalSec) {
                    shouldBeat = true;
                    lastHeartbeat = std::chrono::steady_clock::now();
                    url = g_state.apiBaseUrl;
                    tok = g_state.token;
                    sid = g_state.sessionId;
                    hwid = g_state.hwid;
                    curVer = g_state.installedVersion;
                }
            }
            if (shouldBeat) {
                std::thread([url, tok, sid, hwid, curVer]() {
                    aegis::ApiClient client(url);
                    auto hb = client.SendHeartbeat(tok, sid, hwid, curVer);
                    if (!hb.ok) {
                        if (hb.errorCode != "NETWORK_ERROR") {
                            PerformLogout(false);
                            {
                                std::lock_guard<std::mutex> lock(g_state.mtx);
                                g_state.inlineError = hb.error;
                            }
                            PushToast("Session closed: " + hb.error, 2);
                        } else {
                            PushToast("Heartbeat connection issue — retrying...", 0);
                        }
                    } else {
                        if (!hb.serverTime.empty() || !hb.plan.empty()) {
                            std::lock_guard<std::mutex> lock(g_state.mtx);
                            if (!hb.serverTime.empty()) SyncServerClock(hb.serverTime);
                            if (!hb.plan.empty()) {
                                g_state.plan = (hb.plan == "vip") ? "vip" : "standard";
                                if (!hb.tier.empty()) g_state.tier = hb.tier;
                            }
                        }
                        if (hb.updateAvailable) {
                            aegis::ReleaseInfo rel;
                            std::string err;
                            if (client.CheckUpdate(tok, curVer, rel, err)) {
                                std::lock_guard<std::mutex> lock(g_state.mtx);
                                g_state.latestRelease = rel;
                            }
                            if (hb.mandatoryUpdate) {
                                PushToast("Mandatory update v" + hb.latestVersion + " available.", 2);
                            }
                        }
                    }
                }).detach();
            }
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("##Root", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float W = io.DisplaySize.x;
        const float H = io.DisplaySize.y;
        const bool isCompactWin = (W < 600.0f);

        if (isCompactWin) {
            // Standalone mobile card surface (no outer desktop background or grid)
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(16, 16, 22, 255));
            DrawRoundedVerticalGradient(dl, ImVec2(0, 0), ImVec2(W, 170.0f),
                IM_COL32(228, 28, 58, 36), IM_COL32(16, 16, 22, 0), 0.0f);
            DrawCardSpecular(dl, ImVec2(0, 0), ImVec2(W, H), animTime);
        } else {
            // Animated Crimson Obsidian Backdrop (glows, subtle grid, floating embers)
            DrawAmbientBackdrop(dl, W, H, static_cast<float>(kTitleBarHeight), animTime);

            // Custom 48px Title Bar with animated crimson laser pulse line
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, static_cast<float>(kTitleBarHeight)), IM_COL32(11, 11, 16, 255));
            dl->AddLine(ImVec2(0, static_cast<float>(kTitleBarHeight)), ImVec2(W, static_cast<float>(kTitleBarHeight)), IM_COL32(255, 255, 255, 18));
            {
                float beamW = 180.0f;
                float beamX = std::fmod(animTime * 175.0f, W + beamW * 2.0f) - beamW;
                dl->PushClipRect(ImVec2(0, static_cast<float>(kTitleBarHeight) - 1.5f), ImVec2(W, static_cast<float>(kTitleBarHeight) + 1.5f), true);
                dl->AddRectFilledMultiColor(
                    ImVec2(beamX, static_cast<float>(kTitleBarHeight) - 1.0f),
                    ImVec2(beamX + beamW * 0.5f, static_cast<float>(kTitleBarHeight) + 1.0f),
                    IM_COL32(239, 35, 60, 0), IM_COL32(244, 63, 94, 195),
                    IM_COL32(244, 63, 94, 195), IM_COL32(239, 35, 60, 0));
                dl->AddRectFilledMultiColor(
                    ImVec2(beamX + beamW * 0.5f, static_cast<float>(kTitleBarHeight) - 1.0f),
                    ImVec2(beamX + beamW, static_cast<float>(kTitleBarHeight) + 1.0f),
                    IM_COL32(244, 63, 94, 195), IM_COL32(239, 35, 60, 0),
                    IM_COL32(239, 35, 60, 0), IM_COL32(244, 63, 94, 195));
                dl->PopClipRect();
            }
            DrawAegisLogo(dl, ImVec2(28.0f, 24.0f), 26.0f);

            ImGui::PushFont(g_fontSemi);
            const ImVec2 brandTs = ImGui::CalcTextSize("AEGIS");
            const float brandX = 50.0f;
            dl->AddText(ImVec2(brandX, (static_cast<float>(kTitleBarHeight) - brandTs.y) * 0.5f), IM_COL32(246, 246, 250, 255), "AEGIS");
            ImGui::PopFont();

            const std::string verTag = "v" + g_state.loaderVersion;
            ImGui::PushFont(g_fontMono);
            const ImVec2 vts = ImGui::CalcTextSize(verTag.c_str());
            const ImVec2 vMin(brandX + brandTs.x + 10.0f, 14.0f);
            const ImVec2 vMax(vMin.x + vts.x + 14.0f, 34.0f);
            dl->AddRectFilled(vMin, vMax, IM_COL32(239, 35, 60, 28), 6.0f);
            dl->AddRect(vMin, vMax, IM_COL32(244, 63, 94, 68), 6.0f);
            dl->AddText(ImVec2(vMin.x + 7.0f, vMin.y + (20.0f - vts.y) * 0.5f), IM_COL32(252, 142, 158, 255), verTag.c_str());
            ImGui::PopFont();
        }

        bool online = false, maint = false, loaded = false, auth = false, busy = false;
        bool launchSplash = false, launchOk = false, fadeClosing = false;
        bool loaderUpdating = false, loaderUpdateOk = false;
        float progress = 0.0f, launchProg = 0.0f, loaderUpdateProg = 0.0f;
        int ping = 0;
        std::string busyLabel, inlineErr, launchStage, loaderUpdateStage, titleUsername, titleExpires;
        bool titleLifetime = false;
        long long titleOffset = 0;
        {
            std::lock_guard<std::mutex> lock(g_state.mtx);
            loaded = g_state.statusLoaded;
            online = g_state.serverOnline;
            maint = g_state.maintenanceMode;
            ping = g_state.pingMs;
            auth = g_state.authenticated;
            busy = g_state.busy;
            progress = g_state.progress;
            busyLabel = g_state.busyLabel;
            inlineErr = g_state.inlineError;
            launchSplash = g_state.launchSplashActive;
            launchOk = g_state.launchSuccess;
            fadeClosing = g_state.requestFadeClose;
            launchProg = g_state.launchProgress;
            launchStage = g_state.launchStage;
            loaderUpdating = g_state.loaderUpdating;
            loaderUpdateOk = g_state.loaderUpdateComplete;
            loaderUpdateProg = g_state.loaderUpdateProgress;
            loaderUpdateStage = g_state.loaderUpdateStage;
            titleUsername = g_state.username;
            titleExpires = g_state.expiresAt;
            titleLifetime = g_state.lifetime;
            titleOffset = g_state.serverTimeOffsetSec;
        }

        // Credentials die with the request that used them, and never survive a
        // live session. The worker raises the flag; the frame loop does the wipe
        // because these buffers belong to the text widgets.
        if (g_wipeCredentials.exchange(false) || auth) {
            SecureZeroMemory(g_passInput, sizeof(g_passInput));
            SecureZeroMemory(g_passConfirm, sizeof(g_passConfirm));
            g_showPass = false;
            g_showPassConfirm = false;
        }
        auto startupMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            frameNow - g_startupTime).count();
        bool showStartupSplash = (startupMs < 1150) && !loaderUpdating;

        // Smooth OS-level window fade-in & post-launch fade-out (snap to 255 so DWM stays fully opaque)
        winAlpha = SmoothLerp(winAlpha, fadeClosing ? 0.0f : 1.0f, dt * (fadeClosing ? 6.5f : 9.0f));
        if (!fadeClosing && winAlpha > 0.99f) winAlpha = 1.0f;
        const BYTE targetByte = static_cast<BYTE>(std::min(255.0f, std::max(0.0f, winAlpha * 255.0f + 0.5f)));
        if (targetByte != lastAppliedWinAlpha) {
            SetLayeredWindowAttributes(hwnd, 0, targetByte, LWA_ALPHA);
            lastAppliedWinAlpha = targetByte;
        }
        if (fadeClosing && winAlpha < 0.03f) {
            running = false;
        }

        // Smooth screen transition & slide-up
        int curScreenId = loaderUpdating ? 4 : ((showStartupSplash || launchSplash) ? (launchSplash ? 3 : 0) : (auth ? 2 : 1));
        if (curScreenId != lastScreenId) {
            lastScreenId = curScreenId;
            screenAlpha = 0.0f;
            slideY = 14.0f;
        }
        screenAlpha = SmoothLerp(screenAlpha, 1.0f, dt * 10.0f);
        slideY = SmoothLerp(slideY, 0.0f, dt * 11.0f);
        visualProg = SmoothLerp(visualProg, progress, dt * 9.0f);
        visualLaunchProg = SmoothLerp(visualLaunchProg, launchProg, dt * 8.0f);
        visualUpdateProg = SmoothLerp(visualUpdateProg, loaderUpdateProg, dt * 8.0f);

        // Right-aligned dynamic status chip & optional account pill in title bar
        {
            char statusBuf[64]{};
            if (!loaded) std::snprintf(statusBuf, sizeof(statusBuf), isCompactWin ? "Connecting" : "Connecting...");
            else if (maint) std::snprintf(statusBuf, sizeof(statusBuf), "Maintenance");
            else if (online) std::snprintf(statusBuf, sizeof(statusBuf), isCompactWin ? "Online %dms" : "Operational  %dms", ping);
            else std::snprintf(statusBuf, sizeof(statusBuf), isCompactWin ? "Offline" : "Offline | Retry");

            ImGui::PushFont(g_fontSmallSemi);
            const ImVec2 stTs = ImGui::CalcTextSize(statusBuf);
            const float chipW = std::max(isCompactWin ? 88.0f : 116.0f, stTs.x + 36.0f);
            const ImVec2 chipMax(W - 92.0f, 36.0f);
            const ImVec2 chipMin(chipMax.x - chipW, 12.0f);

            ImGui::SetCursorPos(chipMin);
            if (ImGui::InvisibleButton("##StatusChipBtn", ImVec2(chipW, 24.0f))) {
                StartServerStatusCheck();
            }
            const bool chipHov = ImGui::IsItemHovered();
            dl->AddRectFilled(chipMin, chipMax, chipHov ? IM_COL32(26, 22, 34, 240) : IM_COL32(12, 12, 18, 200), 12.0f);
            dl->AddRect(chipMin, chipMax, chipHov ? IM_COL32(244, 63, 94, 90) : IM_COL32(255, 255, 255, 24), 12.0f);

            ImU32 dotCol = !loaded ? IM_COL32(140, 134, 148, 255)
                         : maint ? IM_COL32(239, 68, 68, 255)
                         : online ? IM_COL32(16, 185, 129, 255)
                                  : IM_COL32(239, 68, 68, 255);
            if (loaded && online && !maint) {
                float haloA = 45.0f + 45.0f * std::sin(animTime * 4.2f);
                dl->AddCircleFilled(ImVec2(chipMin.x + 13.0f, 24.0f), 6.8f, IM_COL32(16, 185, 129, static_cast<int>(haloA)));
            } else if (loaded && (!online || maint)) {
                float haloA = 45.0f + 45.0f * std::sin(animTime * 5.0f);
                dl->AddCircleFilled(ImVec2(chipMin.x + 13.0f, 24.0f), 6.8f, IM_COL32(239, 68, 68, static_cast<int>(haloA)));
            }
            dl->AddCircleFilled(ImVec2(chipMin.x + 13.0f, 24.0f), 3.4f, dotCol);

            ImU32 stFg = !loaded ? IM_COL32(150, 146, 160, 255)
                       : (maint || !online) ? IM_COL32(252, 132, 138, 255)
                                            : IM_COL32(232, 232, 240, 255);
            dl->AddText(ImVec2(chipMin.x + 24.0f, chipMin.y + (24.0f - stTs.y) * 0.5f - 0.5f), stFg, statusBuf);

            float rightUsed = W - chipMin.x + 10.0f;
            if (!isCompactWin && auth && !titleUsername.empty()) {
                const std::string uTag = titleUsername.size() > 16 ? (titleUsername.substr(0, 15) + "...") : titleUsername;
                ImVec4 chipLicCol(0.75f, 0.80f, 0.90f, 1.0f);
                const std::string chipLic = FormatRemainingShort(titleExpires, titleLifetime, titleOffset, chipLicCol);
                const std::string chipSep = "  \xC2\xB7  ";   // middot, same width both sides

                const ImVec2 uTs = ImGui::CalcTextSize(uTag.c_str());
                const ImVec2 sepTs = ImGui::CalcTextSize(chipSep.c_str());
                const ImVec2 licTs = ImGui::CalcTextSize(chipLic.c_str());
                const float uW = uTs.x + sepTs.x + licTs.x + 30.0f;
                const ImVec2 uMax(chipMin.x - 10.0f, 36.0f);
                const ImVec2 uMin(uMax.x - uW, 12.0f);
                dl->AddRectFilled(uMin, uMax, IM_COL32(24, 17, 26, 255), 12.0f);
                dl->AddRect(uMin, uMax, IM_COL32(244, 63, 94, 56), 12.0f);
                dl->AddCircleFilled(ImVec2(uMin.x + 12.0f, 24.0f), 3.2f, IM_COL32(244, 63, 94, 255));
                const float textY = uMin.y + (24.0f - uTs.y) * 0.5f - 0.5f;
                const float nameX = uMin.x + 21.0f;
                dl->AddText(ImVec2(nameX, textY), IM_COL32(240, 234, 240, 255), uTag.c_str());
                dl->AddText(ImVec2(nameX + uTs.x, textY), IM_COL32(124, 118, 138, 255), chipSep.c_str());
                dl->AddText(ImVec2(nameX + uTs.x + sepTs.x, textY),
                            ImGui::ColorConvertFloat4ToU32(chipLicCol), chipLic.c_str());
                rightUsed = W - uMin.x + 12.0f;
            }
            ImGui::PopFont();
            g_titleBarRightInteractiveW = rightUsed;
        }

        // Compact version badge on top-left of mobile card
        if (isCompactWin) {
            const std::string verTag = "v" + g_state.loaderVersion;
            ImGui::PushFont(g_fontMono);
            const ImVec2 vts = ImGui::CalcTextSize(verTag.c_str());
            const ImVec2 vMin(18.0f, 14.0f);
            const ImVec2 vMax(vMin.x + vts.x + 14.0f, 34.0f);
            dl->AddRectFilled(vMin, vMax, IM_COL32(239, 35, 60, 26), 6.0f);
            dl->AddRect(vMin, vMax, IM_COL32(244, 63, 94, 64), 6.0f);
            dl->AddText(ImVec2(vMin.x + 7.0f, vMin.y + (20.0f - vts.y) * 0.5f), IM_COL32(252, 142, 158, 255), verTag.c_str());
            ImGui::PopFont();
        }

        // Sleek vector Minimize / Close buttons
        {
            ImVec2 minPos(W - 80.0f, 10.0f);
            ImGui::SetCursorPos(minPos);
            if (ImGui::InvisibleButton("##WinMin", ImVec2(32.0f, 28.0f))) ShowWindow(hwnd, SW_MINIMIZE);
            bool minHov = ImGui::IsItemHovered();
            if (minHov) dl->AddRectFilled(minPos, ImVec2(minPos.x + 32.0f, minPos.y + 28.0f), IM_COL32(255, 255, 255, 18), 7.0f);
            dl->AddLine(ImVec2(minPos.x + 11.0f, minPos.y + 15.0f), ImVec2(minPos.x + 21.0f, minPos.y + 15.0f),
                        minHov ? IM_COL32(248, 246, 250, 255) : IM_COL32(168, 166, 180, 255), 1.5f);

            ImVec2 clsPos(W - 44.0f, 10.0f);
            ImGui::SetCursorPos(clsPos);
            if (ImGui::InvisibleButton("##WinClose", ImVec2(32.0f, 28.0f))) running = false;
            bool clsHov = ImGui::IsItemHovered();
            if (clsHov) dl->AddRectFilled(clsPos, ImVec2(clsPos.x + 32.0f, clsPos.y + 28.0f), IM_COL32(224, 28, 54, 240), 7.0f);
            ImU32 xCol = clsHov ? IM_COL32(255, 255, 255, 255) : IM_COL32(168, 166, 180, 255);
            dl->AddLine(ImVec2(clsPos.x + 11.5f, clsPos.y + 9.5f), ImVec2(clsPos.x + 20.5f, clsPos.y + 18.5f), xCol, 1.5f);
            dl->AddLine(ImVec2(clsPos.x + 20.5f, clsPos.y + 9.5f), ImVec2(clsPos.x + 11.5f, clsPos.y + 18.5f), xCol, 1.5f);
        }

        // Main Workspace (compact mobile card fills window edge-to-edge; desktop dashboard uses gutters)
        const float mainX = isCompactWin ? 0.0f : kGutter;
        const float mainY = isCompactWin ? (static_cast<float>(kTitleBarHeight) + slideY * 0.5f)
                                         : (static_cast<float>(kTitleBarHeight) + 20.0f + slideY);
        const float mainW = isCompactWin ? W : (W - kGutter * 2.0f);
        const float mainH = isCompactWin ? (H - static_cast<float>(kTitleBarHeight))
                                         : (H - static_cast<float>(kTitleBarHeight) - 40.0f);
        ImGui::SetCursorPos(ImVec2(mainX, mainY));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, screenAlpha);
        ImGui::BeginChild("##MainArea", ImVec2(mainW, mainH), false, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);

        if (showStartupSplash || launchSplash || loaderUpdating) {
            // COMPACT STANDALONE SPLASH (Startup, Self-Update, or Launch)
            ImVec2 spPos = ImGui::GetWindowPos();
            ImDrawList* sdl = ImGui::GetWindowDrawList();

            bool splashGreen = loaderUpdating ? loaderUpdateOk : launchOk;
            ImVec2 logoCenter(spPos.x + mainW * 0.5f, spPos.y + 68.0f);
            DrawAnimatedHalo(sdl, logoCenter, 34.0f, animTime, splashGreen);
            DrawAegisLogo(sdl, logoCenter, 58.0f);

            ImGui::SetCursorPos(ImVec2(0.0f, 126.0f));
            const char* heading = loaderUpdating
                ? (loaderUpdateOk ? "Update Installed" : "Updating Aegis Loader")
                : (showStartupSplash
                    ? "AEGIS"
                    : (launchOk ? "Successfully Launched" : "Launching Software"));
            ImGui::PushFont(g_fontTitle);
            float hw = ImGui::CalcTextSize(heading).x;
            ImGui::SetCursorPosX((mainW - hw) * 0.5f);
            if (splashGreen) ImGui::TextColored(ImVec4(0.16f, 0.84f, 0.56f, 1.0f), "%s", heading);
            else             ImGui::Text("%s", heading);
            ImGui::PopFont();

            ImGui::SetCursorPosY(156.0f);
            const char* subText = loaderUpdating
                ? loaderUpdateStage.c_str()
                : (showStartupSplash
                    ? "Initializing Aegis loader..."
                    : launchStage.c_str());
            ImGui::PushFont(g_fontSmall);
            float sw = ImGui::CalcTextSize(subText).x;
            ImGui::SetCursorPosX(std::max(20.0f, (mainW - sw) * 0.5f));
            ImGui::TextDisabled("%s", subText);
            ImGui::PopFont();

            float barVal = loaderUpdating
                ? (loaderUpdateOk ? 1.0f : visualUpdateProg)
                : (showStartupSplash
                    ? EaseOutCubic(static_cast<float>(startupMs) / 1080.0f)
                    : (launchOk ? 1.0f : visualLaunchProg));
            const float barPad = 36.0f;
            const float barW = mainW - barPad * 2.0f;
            DrawGradientProgressBar(sdl, ImVec2(spPos.x + barPad, spPos.y + 202.0f), ImVec2(barW, 9.0f), barVal, splashGreen, animTime);

            if (loaderUpdating || launchSplash) {
                const char* updSteps[3] = { "1. Download", "2. Verify", "3. Restart" };
                const char* lchSteps[3] = { "1. Session", "2. Integrity", "3. Launch" };
                const float updThresh[3] = { 0.08f, 0.82f, 0.96f };
                const float lchThresh[3] = { 0.10f, 0.28f, 0.80f };
                const char* const* steps = loaderUpdating ? updSteps : lchSteps;
                const float* thresholds = loaderUpdating ? updThresh : lchThresh;
                const float stepGap = 10.0f;
                const float pillW = (barW - stepGap * 2.0f) / 3.0f;
                const float startX = spPos.x + barPad;
                const float pillY = spPos.y + 236.0f;
                ImGui::PushFont(g_fontSmallSemi);
                for (int i = 0; i < 3; ++i) {
                    bool active = barVal >= thresholds[i];
                    ImVec2 pMin(startX + static_cast<float>(i) * (pillW + stepGap), pillY);
                    ImVec2 pMax(pMin.x + pillW, pillY + 26.0f);
                    sdl->AddRectFilled(pMin, pMax, active ? IM_COL32(48, 18, 26, 255) : IM_COL32(12, 12, 18, 255), 13.0f);
                    sdl->AddRect(pMin, pMax, active ? IM_COL32(244, 63, 94, 165) : IM_COL32(255, 255, 255, 20), 13.0f);
                    ImVec2 ts = ImGui::CalcTextSize(steps[i]);
                    sdl->AddText(ImVec2(pMin.x + (pillW - ts.x) * 0.5f, pMin.y + (26.0f - ts.y) * 0.5f - 0.5f),
                        active ? IM_COL32(255, 238, 240, 255) : IM_COL32(124, 120, 134, 255), steps[i]);
                }
                ImGui::PopFont();
            } else {
                ImGui::PushFont(g_fontMono);
                char footBuf[64]{};
                std::snprintf(footBuf, sizeof(footBuf), "Aegis Loader v%s  |  Win64", g_state.loaderVersion.c_str());
                const float fw = ImGui::CalcTextSize(footBuf).x;
                ImGui::SetCursorPos(ImVec2((mainW - fw) * 0.5f, 240.0f));
                ImGui::TextDisabled("%s", footBuf);
                ImGui::PopFont();
            }
        } else if (!auth) {
            // STANDALONE MOBILE-STYLE AUTH INTERFACE (identical rhythm across Sign In & Create Account)
            const bool registering = (g_authMode == 1);
            const float padX = 28.0f;
            const float fieldW = mainW - padX * 2.0f;
            ImVec2 cp = ImGui::GetWindowPos();
            ImDrawList* cdl = ImGui::GetWindowDrawList();

            const bool enterPressed = !busy && !g_showServerConfig &&
                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                ImGui::IsKeyPressed(ImGuiKey_Enter, false);

            // Centered emblem medallion (fixed position & size so switching tabs never shifts header)
            const float boxSize = 58.0f;
            const float boxTop = 8.0f;
            {
                ImVec2 boxMin(cp.x + (mainW - boxSize) * 0.5f, cp.y + boxTop);
                ImVec2 boxMax(boxMin.x + boxSize, boxMin.y + boxSize);
                ImVec2 logoCenter((boxMin.x + boxMax.x) * 0.5f, (boxMin.y + boxMax.y) * 0.5f);
                const float breath = 0.85f + 0.15f * std::sin(animTime * 1.7f);
                cdl->AddCircleFilled(logoCenter, boxSize * 0.72f, IM_COL32(239, 35, 60, static_cast<int>(24.0f * breath)), 48);
                cdl->AddRectFilled(boxMin, boxMax, IM_COL32(12, 12, 19, 250), 14.0f);
                cdl->AddRect(boxMin, boxMax, IM_COL32(239, 35, 60, 88), 14.0f, 0, 1.0f);
                DrawAegisLogo(cdl, logoCenter, boxSize * 0.72f);
            }

            // Centered Title + Subtitle
            const float titleY = boxTop + boxSize + 12.0f;
            {
                const char* title = registering ? "Create Account" : "Sign In";
                ImGui::PushFont(g_fontTitle);
                const float tw = ImGui::CalcTextSize(title).x;
                ImGui::SetCursorPos(ImVec2((mainW - tw) * 0.5f, titleY));
                ImGui::TextUnformatted(title);
                ImGui::PopFont();

                const char* blurb = registering
                    ? "Account + license key. No email, no phone."
                    : "Your account, your license, your settings.";
                ImGui::PushFont(g_fontSmall);
                const float bw = ImGui::CalcTextSize(blurb).x;
                ImGui::SetCursorPos(ImVec2((mainW - bw) * 0.5f, titleY + 26.0f));
                ImGui::TextDisabled("%s", blurb);
                ImGui::PopFont();
            }

            // Segmented mode switcher matching .auth-mode-tabs
            const float tabsY = titleY + 54.0f;
            const float tabsH = 36.0f;
            {
                const float inset = 3.0f;
                const float segW = (fieldW - inset * 2.0f - 4.0f) * 0.5f;
                ImVec2 t0(cp.x + padX, cp.y + tabsY);
                ImVec2 t1(t0.x + fieldW, t0.y + tabsH);
                cdl->AddRectFilled(t0, t1, IM_COL32(9, 9, 14, 255), 9.0f);
                cdl->AddRect(t0, t1, IM_COL32(255, 255, 255, 20), 9.0f);

                const char* tabLabels[2] = { "Sign In", "Create Account" };
                for (int i = 0; i < 2; ++i) {
                    const float sx = padX + inset + static_cast<float>(i) * (segW + 4.0f);
                    ImGui::SetCursorPos(ImVec2(sx, tabsY + inset));
                    char tabId[24]{};
                    std::snprintf(tabId, sizeof(tabId), "##AuthTab%d", i);
                    const bool clicked = ImGui::InvisibleButton(tabId, ImVec2(segW, tabsH - inset * 2.0f));
                    const bool hovered = ImGui::IsItemHovered();
                    const bool activeTab = (g_authMode == i);
                    if (clicked && !busy && !activeTab) {
                        g_authMode = i;
                        g_showPass = false;
                        g_showPassConfirm = false;
                        SecureZeroMemory(g_passInput, sizeof(g_passInput));
                        SecureZeroMemory(g_passConfirm, sizeof(g_passConfirm));
                        SecureZeroMemory(g_regKeyInput, sizeof(g_regKeyInput));
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        g_state.inlineError.clear();
                    }
                    ImVec2 s0(cp.x + sx, cp.y + tabsY + inset);
                    ImVec2 s1(s0.x + segW, s0.y + tabsH - inset * 2.0f);
                    if (activeTab) {
                        cdl->AddRectFilled(s0, s1, IM_COL32(239, 35, 60, 46), 7.0f);
                        cdl->AddRect(s0, s1, IM_COL32(239, 35, 60, 108), 7.0f);
                    } else if (hovered) {
                        cdl->AddRectFilled(s0, s1, IM_COL32(255, 255, 255, 10), 7.0f);
                    }
                    ImGui::PushFont(g_fontSmallSemi);
                    const ImVec2 ts = ImGui::CalcTextSize(tabLabels[i]);
                    cdl->AddText(ImVec2(s0.x + (segW - ts.x) * 0.5f, s0.y + ((tabsH - inset * 2.0f) - ts.y) * 0.5f - 0.5f),
                                 activeTab ? IM_COL32(255, 255, 255, 255)
                                           : (hovered ? IM_COL32(232, 232, 240, 255) : IM_COL32(154, 152, 168, 255)),
                                 tabLabels[i]);
                    ImGui::PopFont();
                }
            }

            // Form fields — identical 70px stride (20px label + 38px input + 12px gap) across both modes
            constexpr float kFieldStride = 70.0f;
            float curY = tabsY + tabsH + 16.0f;

            DrawLabeledIconInput("##UserInput", "Username", "yourname",
                                 g_userInput, sizeof(g_userInput), padX, curY, fieldW,
                                 AuthInputIcon::User, g_fontRegular, false, nullptr);
            curY += kFieldStride;

            DrawLabeledIconInput("##PassInput", "Password", "Enter your password",
                                 g_passInput, sizeof(g_passInput), padX, curY, fieldW,
                                 AuthInputIcon::Lock, g_fontRegular, true, &g_showPass);
            curY += kFieldStride;

            if (registering) {
                DrawLabeledIconInput("##PassConfirm", "Confirm Password", "Repeat your password",
                                     g_passConfirm, sizeof(g_passConfirm), padX, curY, fieldW,
                                     AuthInputIcon::Lock, g_fontRegular, true, &g_showPassConfirm);
                curY += kFieldStride;

                DrawLabeledIconInput("##RegKey", "License Key", "AEGIS-XXXX-XXXX-XXXX-XXXX",
                                     g_regKeyInput, sizeof(g_regKeyInput), padX, curY, fieldW,
                                     AuthInputIcon::Key, g_fontMono, false, nullptr);
                curY += kFieldStride;
            }

            // Remove trailing 12px field gap and apply consistent 18px gap before Error / CTA
            curY += 6.0f;

            if (!inlineErr.empty()) {
                ImGui::SetCursorPos(ImVec2(padX, curY));
                ImGui::PushFont(g_fontSmall);
                const ImVec2 errTs = ImGui::CalcTextSize(inlineErr.c_str(), nullptr, false, fieldW - 26.0f);
                const float errH = std::max(34.0f, std::min(44.0f, errTs.y + 14.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.22f, 0.06f, 0.09f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.96f, 0.25f, 0.37f, 0.40f));
                ImGui::BeginChild("##ErrBox", ImVec2(fieldW, errH), true, ImGuiWindowFlags_NoScrollbar);
                {
                    ImVec2 ep = ImGui::GetWindowPos();
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2(ep.x + 5.0f, ep.y + 6.0f), ImVec2(ep.x + 8.0f, ep.y + errH - 6.0f),
                        IM_COL32(244, 63, 94, 255), 1.5f);
                    ImGui::SetCursorPos(ImVec2(15.0f, (errH - errTs.y) * 0.5f));
                    ImGui::PushTextWrapPos(fieldW - 12.0f);
                    ImGui::TextColored(ImVec4(0.99f, 0.62f, 0.66f, 1.0f), "%s", inlineErr.c_str());
                    ImGui::PopTextWrapPos();
                }
                ImGui::EndChild();
                ImGui::PopStyleColor(2);
                ImGui::PopFont();
                curY += errH + 12.0f;
            }

            ImGui::SetCursorPos(ImVec2(padX, curY));
            if (busy) {
                ImGui::PushFont(g_fontSmall);
                ImGui::TextDisabled("%s", busyLabel.c_str());
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(padX, curY + 22.0f));
                ImVec2 barPos = ImGui::GetCursorScreenPos();
                DrawGradientProgressBar(cdl, barPos, ImVec2(fieldW, 9.0f), visualProg, false, animTime);
            } else {
                const char* cta = registering ? "Create Account & Activate" : "Sign In";
                const bool clicked = DrawGradientButton("##AuthBtn", cta, ImVec2(fieldW, 44.0f), authBtnHover, animTime, dt);
                if (clicked || enterPressed) {
                    if (registering) StartAccountRegister();
                    else             StartAccountSignIn();
                }
            }

#ifndef NDEBUG
            ImGui::SetCursorPos(ImVec2(padX, mainH - 26.0f));
            ImGui::PushFont(g_fontSmall);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.09f, 0.12f, 0.65f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            if (ImGui::SmallButton(g_showServerConfig ? "Hide Server Settings" : "Server Settings")) {
                g_showServerConfig = !g_showServerConfig;
            }
            ImGui::PopStyleColor(3);
            ImGui::PopFont();
            if (g_showServerConfig) {
                ImGui::SetCursorPosX(padX);
                ImGui::SetNextItemWidth(fieldW - 90.0f);
                ImGui::InputText("##SrvUrl", g_serverUrlInput, sizeof(g_serverUrlInput));
                ImGui::SameLine(0, 6);
                if (ImGui::Button("Save", ImVec2(84.0f, 0))) {
                    std::string nextUrl = g_serverUrlInput;
                    while (!nextUrl.empty() && (nextUrl.back() == ' ' || nextUrl.back() == '/')) nextUrl.pop_back();
                    if (nextUrl.rfind("http://", 0) != 0 && nextUrl.rfind("https://", 0) != 0) {
                        PushToast("Server URL must start with http:// or https://", 2);
                    } else {
                        std::strncpy(g_serverUrlInput, nextUrl.c_str(), sizeof(g_serverUrlInput) - 1);
                        g_serverUrlInput[sizeof(g_serverUrlInput) - 1] = '\0';
                        {
                            std::lock_guard<std::mutex> lock(g_state.mtx);
                            g_state.apiBaseUrl = nextUrl;
                        }
                        SaveServerUrlToRegistry(nextUrl);
                        StartServerStatusCheck();
                        PushToast("Server endpoint saved.", 1);
                    }
                }
            }
#endif
        } else {
            // AUTHENTICATED DASHBOARD
            std::string uname, tier, plan, prodName, expStr, instVer;
            std::string cloudMsg, cloudState;
            std::wstring instPath;
            bool isLife = false, cloudAuto = true;
            long long srvOffset = 0, cloudLastSync = 0;
            aegis::ReleaseInfo rel;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                uname = g_state.username;
                tier = g_state.tier;
                plan = g_state.plan;
                prodName = g_state.productName;
                expStr = g_state.expiresAt;
                isLife = g_state.lifetime;
                srvOffset = g_state.serverTimeOffsetSec;
                instVer = g_state.installedVersion;
                instPath = g_state.installedFilePath;
                rel = g_state.latestRelease;
                cloudMsg = g_state.cloudMessage;
                cloudState = g_state.cloudState;
                cloudAuto = g_state.cloudAutoSync;
                cloudLastSync = g_state.cloudLastSyncUnix;
            }

            const float contentW = W - kGutter * 2.0f;
            const float leftW = std::floor(contentW * 0.45f);
            const float rightW = contentW - leftW - kGap;
            const float colStackGap = 14.0f;
            const float licenseH = 216.0f;
            const float ctaH = 46.0f;
            const float signOutH = 34.0f;
            const float errReserve = inlineErr.empty() ? 0.0f : 40.0f;
            const float availH = ImGui::GetWindowSize().y - 2.0f;
            const float stackH = std::max(490.0f, availH);
            const float syncH = std::max(124.0f, stackH - licenseH - colStackGap - colStackGap - ctaH - errReserve - 10.0f - signOutH);

            auto vgap = [&](float px) {
                if (px > 10.0f) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (px - 10.0f));
            };

            // Shared chrome: rounded-top crimson ambient wash (zero corner bleed) + specular edge
            auto beginCard = [&](const char* id, ImVec2 size) {
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kCardPadX, kCardPadY));
                ImGui::BeginChild(id, size, true, ImGuiWindowFlags_NoScrollbar);
                ImGui::PopStyleVar();
                ImVec2 cp = ImGui::GetWindowPos();
                ImVec2 cs = ImGui::GetWindowSize();
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                DrawRoundedVerticalGradient(cdl, cp, ImVec2(cp.x + cs.x, cp.y + 68.0f),
                    IM_COL32(225, 28, 56, 20), IM_COL32(16, 16, 22, 0), 12.0f, ImDrawFlags_RoundCornersTop);
                DrawCardSpecular(cdl, cp, cs, animTime);
                if (g_uiDebugLayout) {
                    cdl->AddLine(ImVec2(cp.x, cp.y), ImVec2(cp.x + cs.x, cp.y), IM_COL32(255, 0, 255, 255), 2.0f);
                    cdl->AddLine(ImVec2(cp.x, cp.y + kCardPadY), ImVec2(cp.x + cs.x, cp.y + kCardPadY), IM_COL32(0, 255, 0, 255), 2.0f);
                    cdl->AddLine(ImVec2(cp.x, cp.y + cs.y), ImVec2(cp.x + cs.x, cp.y + cs.y), IM_COL32(0, 255, 255, 255), 2.0f);
                }
            };

            auto sectionLabel = [&](const char* text) {
                ImGui::SetCursorPos(ImVec2(kCardPadX, 16.0f));
                ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(p.x, p.y + 1.5f), ImVec2(p.x + 3.0f, p.y + 13.5f),
                    IM_COL32(244, 63, 94, 255), 1.5f);
                ImGui::Dummy(ImVec2(11.0f, 0.0f));
                ImGui::SameLine(0, 0);
                ImGui::PushFont(g_fontSmallSemi);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.92f, 0.96f, 1.0f));
                ImGui::TextUnformatted(text);
                ImGui::PopStyleColor();
                ImGui::PopFont();
            };

            auto hairline = [&](float y) {
                ImVec2 cp = ImGui::GetWindowPos();
                ImVec2 cs = ImGui::GetWindowSize();
                ImGui::GetWindowDrawList()->AddLine(
                    ImVec2(cp.x + kCardPadX, cp.y + y),
                    ImVec2(cp.x + cs.x - kCardPadX, cp.y + y),
                    IM_COL32(255, 255, 255, 15), 1.0f);
            };

            auto pill = [&](const char* text, ImU32 fg, ImU32 bg, ImU32 border, ImVec2 pos, float w) {
                ImVec2 cp = ImGui::GetWindowPos();
                ImVec2 a(cp.x + pos.x, cp.y + pos.y);
                ImVec2 b(a.x + w, a.y + 20.0f);
                ImDrawList* d = ImGui::GetWindowDrawList();
                d->AddRectFilled(a, b, bg, 10.0f);
                d->AddRect(a, b, border, 10.0f);
                ImGui::PushFont(g_fontSmallSemi);
                ImVec2 ts = ImGui::CalcTextSize(text);
                d->AddText(ImVec2(a.x + (w - ts.x) * 0.5f, a.y + (20.0f - ts.y) * 0.5f - 0.5f), fg, text);
                ImGui::PopFont();
            };

            // ---------------- Left column ----------------
            bool wantCloudPopup = false;
            ImGui::BeginChild("##LeftCol", ImVec2(leftW, stackH), false,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);

            beginCard("##LicenseCard", ImVec2(leftW, licenseH));
            {
                const float rightEdge = leftW - kCardPadX;
                sectionLabel("ACTIVE LICENSE");
                pill("VERIFIED",
                     IM_COL32(110, 231, 183, 255), IM_COL32(12, 42, 31, 225),
                     IM_COL32(16, 185, 129, 92),
                     ImVec2(rightEdge - 72.0f, 13.5f), 72.0f);
                hairline(42.0f);

                ImVec4 expCol{};
                std::string expLabel = FormatExpiryText(expStr, isLife, srvOffset, expCol);

                float rowY = 52.0f;
                auto infoRow = [&](const char* label, const std::string& value, ImVec4 col) {
                    ImGui::PushFont(g_fontSmallSemi);
                    ImGui::SetCursorPos(ImVec2(kCardPadX, rowY + 1.0f));
                    ImGui::TextDisabled("%s", label);
                    ImGui::PopFont();

                    ImGui::PushFont(g_fontSemi);
                    const float vw = ImGui::CalcTextSize(value.c_str()).x;
                    ImGui::SetCursorPos(ImVec2(std::max(kCardPadX + 82.0f, rightEdge - vw), rowY));
                    ImGui::TextColored(col, "%s", value.c_str());
                    ImGui::PopFont();
                    rowY += 25.0f;
                };

                infoRow("ACCOUNT", uname.empty() ? "Licensed User" : uname,
                        ImVec4(0.95f, 0.95f, 0.98f, 1.0f));
                infoRow("SOFTWARE", prodName.empty() ? "Aegis Suite" : prodName,
                        ImVec4(0.88f, 0.88f, 0.92f, 1.0f));

                // Subscription Plan row with VIP gold vs Standard crimson pill badge
                {
                    const bool isVipPlan = (plan == "vip") || aegis_sec::IsVipPlanString(tier);
                    const std::string tierLabel = isVipPlan ? "VIP PLAN" : "STANDARD";
                    ImGui::PushFont(g_fontSmallSemi);
                    ImGui::SetCursorPos(ImVec2(kCardPadX, rowY + 1.0f));
                    ImGui::TextDisabled("PLAN");
                    const float tw = ImGui::CalcTextSize(tierLabel.c_str()).x + 18.0f;
                    ImGui::PopFont();
                    if (isVipPlan) {
                        pill(tierLabel.c_str(),
                             IM_COL32(252, 211, 77, 255), IM_COL32(62, 42, 12, 225),
                             IM_COL32(245, 158, 11, 130),
                             ImVec2(rightEdge - tw, rowY - 2.0f), tw);
                    } else {
                        pill(tierLabel.c_str(),
                             IM_COL32(255, 160, 174, 255), IM_COL32(52, 16, 26, 220),
                             IM_COL32(244, 63, 94, 86),
                             ImVec2(rightEdge - tw, rowY - 2.0f), tw);
                    }
                    rowY += 25.0f;
                }

                // Expiry row (compact font if long)
                {
                    ImGui::PushFont(g_fontSmallSemi);
                    ImGui::SetCursorPos(ImVec2(kCardPadX, rowY + 1.0f));
                    ImGui::TextDisabled("EXPIRY");
                    const float vw = ImGui::CalcTextSize(expLabel.c_str()).x;
                    ImGui::SetCursorPos(ImVec2(std::max(kCardPadX + 66.0f, rightEdge - vw), rowY + 1.0f));
                    ImGui::TextColored(expCol, "%s", expLabel.c_str());
                    ImGui::PopFont();
                }

                // HWID footer
                const float footerLineY = licenseH - 54.0f;
                const float footerRowY = licenseH - 40.0f;
                hairline(footerLineY);
                ImGui::PushFont(g_fontSmallSemi);
                ImGui::SetCursorPos(ImVec2(kCardPadX, footerRowY + 4.0f));
                ImGui::TextDisabled("BOUND HWID");
                ImGui::PopFont();

                const std::string hwidShort = g_state.hwid.substr(0, 14);
                ImGui::PushFont(g_fontMono);
                const float hw = ImGui::CalcTextSize(hwidShort.c_str()).x;
                ImGui::SetCursorPos(ImVec2(rightEdge - 60.0f - hw, footerRowY + 4.0f));
                ImGui::TextColored(ImVec4(0.96f, 0.50f, 0.58f, 1.0f), "%s", hwidShort.c_str());
                ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(rightEdge - 52.0f, footerRowY));
                if (DrawSecondaryButton("##CopyHwid", "Copy", ImVec2(52.0f, 24.0f), false, 6.0f)) {
                    ImGui::SetClipboardText(g_state.hwid.c_str());
                    PushToast("HWID copied.", 1);
                }
            }
            ImGui::EndChild();
            vgap(colStackGap);

            // Cloud settings sync card
            beginCard("##SyncCard", ImVec2(leftW, syncH));
            {
                const float rightEdge = leftW - kCardPadX;
                const float innerW = leftW - kCardPadX * 2.0f;
                sectionLabel("SETTINGS SYNC");
                const ImU32 stateFg = cloudAuto ? IM_COL32(255, 184, 194, 255) : IM_COL32(168, 162, 174, 255);
                const ImU32 stateBg = cloudAuto ? IM_COL32(52, 18, 26, 235) : IM_COL32(26, 24, 32, 235);
                const ImU32 stateBd = cloudAuto ? IM_COL32(244, 63, 94, 88) : IM_COL32(255, 255, 255, 26);
                pill(cloudAuto ? "AUTO" : "OFF", stateFg, stateBg, stateBd,
                     ImVec2(rightEdge - 56.0f, 13.5f), 56.0f);
                hairline(42.0f);

                // Recessed live sync status well
                const float wellY = 52.0f;
                const float wellH = std::max(38.0f, syncH - wellY - 48.0f);
                ImVec2 cp = ImGui::GetWindowPos();
                ImDrawList* sdl = ImGui::GetWindowDrawList();
                ImVec2 w0(cp.x + kCardPadX, cp.y + wellY);
                ImVec2 w1(cp.x + kCardPadX + innerW, cp.y + wellY + wellH);
                sdl->AddRectFilled(w0, w1, IM_COL32(10, 10, 15, 240), 9.0f);
                sdl->AddRect(w0, w1, IM_COL32(255, 255, 255, 18), 9.0f);

                ImU32 syncDot = !cloudAuto ? IM_COL32(140, 134, 148, 255)
                              : (cloudState == "error") ? IM_COL32(239, 68, 68, 255)
                              : (cloudState == "syncing") ? IM_COL32(245, 158, 11, 255)
                              : IM_COL32(16, 185, 129, 255);
                const bool compactWell = (wellH < 52.0f);
                const float msgY = compactWell ? (wellY + (wellH - 15.0f) * 0.5f) : (wellY + 12.0f);
                sdl->AddCircleFilled(ImVec2(w0.x + 15.0f, cp.y + msgY + 7.5f), 3.6f, syncDot);

                ImGui::SetCursorPos(ImVec2(kCardPadX + 27.0f, msgY));
                ImGui::PushFont(g_fontRegular);
                ImGui::TextUnformatted(cloudMsg.empty() ? "Not synced yet." : cloudMsg.c_str());
                ImGui::PopFont();

                if (!compactWell) {
                    ImGui::SetCursorPos(ImVec2(kCardPadX + 27.0f, msgY + 21.0f));
                    ImGui::PushFont(g_fontSmall);
                    if (cloudLastSync > 0) {
                        std::time_t t = static_cast<std::time_t>(cloudLastSync);
                        std::tm tmv{};
                        localtime_s(&tmv, &t);
                        char buf[32]{};
                        std::strftime(buf, sizeof(buf), "%H:%M", &tmv);
                        ImGui::TextDisabled("Last saved at %s  |  rosesp.ini", buf);
                    } else {
                        ImGui::TextDisabled("Waiting for first save  |  rosesp.ini");
                    }
                    ImGui::PopFont();
                }

                // Footer row: crisp caption left + centered Manage button right
                const float syncFooterY = syncH - 38.0f;
                ImGui::PushFont(g_fontSmall);
                ImGui::SetCursorPos(ImVec2(kCardPadX, syncFooterY + 5.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.52f, 0.50f, 0.58f, 1.0f));
                ImGui::TextUnformatted("Follows your account to any PC.");
                ImGui::PopStyleColor();
                ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(rightEdge - 82.0f, syncFooterY));
                if (DrawSecondaryButton("##ManageSyncBtn", "Manage", ImVec2(82.0f, 26.0f), false, 7.0f)) {
                    wantCloudPopup = true;
                }
            }
            ImGui::EndChild();

            // CTA + Sign Out pinned cleanly to bottom of left column (zero overlap with SyncCard)
            const float footerReserve = ctaH + errReserve + 10.0f + signOutH;
            ImGui::SetCursorPosY(stackH - footerReserve);

            if (!busy) {
                const bool cloudSyncing = g_cloudBusy.load();
                if (cloudSyncing) ImGui::BeginDisabled();
                const char* ctaLabel = rel.available ? "Download Update & Launch" : "Load & Launch Software";
                if (DrawGradientButton("##LaunchBtn", ctaLabel, ImVec2(leftW, ctaH), launchBtnHover, animTime, dt)) {
                    StartLaunchSequence();
                }
                if (cloudSyncing) ImGui::EndDisabled();

                if (!inlineErr.empty()) {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4.0f);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.22f, 0.06f, 0.09f, 0.96f));
                    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.96f, 0.25f, 0.37f, 0.40f));
                    ImGui::BeginChild("##DashErrBox", ImVec2(leftW, 32.0f), true, ImGuiWindowFlags_NoScrollbar);
                    ImGui::PushFont(g_fontSmall);
                    ImGui::SetCursorPos(ImVec2(12.0f, 8.0f));
                    ImGui::TextColored(ImVec4(0.99f, 0.62f, 0.66f, 1.0f), "%s", inlineErr.c_str());
                    ImGui::PopFont();
                    ImGui::EndChild();
                    ImGui::PopStyleColor(2);
                }

                ImGui::SetCursorPosY(stackH - signOutH);
                if (DrawSecondaryButton("##SignOutBtn", "Sign Out", ImVec2(leftW, signOutH), false, 9.0f)) {
                    PerformLogout(true);
                    PushToast("Signed out.", 0);
                }

                if (wantCloudPopup) ImGui::OpenPopup("##CloudConfigPopup");
                if (g_uiPreviewPopup) ImGui::OpenPopup("##CloudConfigPopup");

                constexpr float kPopupW = 460.0f;
                constexpr float kPopupH = 396.0f;
                ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
                ImGui::SetNextWindowSize(ImVec2(kPopupW, kPopupH), ImGuiCond_Always);
                ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.063f, 0.060f, 0.084f, 1.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
                if (ImGui::BeginPopupModal("##CloudConfigPopup", nullptr,
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove)) {
                    ImGui::PopStyleVar(2);
                    ImVec2 wp = ImGui::GetWindowPos();
                    ImDrawList* pdl = ImGui::GetWindowDrawList();

                    // Rounded-top crimson header band (zero corner bleed)
                    DrawRoundedVerticalGradient(pdl, wp, ImVec2(wp.x + kPopupW, wp.y + 92.0f),
                        IM_COL32(125, 20, 38, 175), IM_COL32(16, 15, 22, 0), 12.0f, ImDrawFlags_RoundCornersTop);
                    DrawCardSpecular(pdl, wp, ImVec2(kPopupW, kPopupH), animTime);
                    DrawAegisLogo(pdl, ImVec2(wp.x + 42.0f, wp.y + 46.0f), 34.0f);

                    ImGui::SetCursorPos(ImVec2(74.0f, 22.0f));
                    ImGui::PushFont(g_fontTitle);
                    ImGui::TextUnformatted("Settings Sync");
                    ImGui::PopFont();
                    ImGui::SetCursorPos(ImVec2(74.0f, 50.0f));
                    ImGui::PushFont(g_fontSmall);
                    ImGui::TextDisabled("Stored on your account, not this machine.");
                    ImGui::PopFont();
                    pdl->AddLine(ImVec2(wp.x, wp.y + 92.0f), ImVec2(wp.x + kPopupW, wp.y + 92.0f),
                                 IM_COL32(244, 63, 94, 64), 1.0f);

                    const float pad = 24.0f;
                    const float innerW2 = kPopupW - pad * 2.0f;

                    // Row 1: automatic sync
                    ImGui::SetCursorPos(ImVec2(pad, 110.0f));
                    ImGui::PushFont(g_fontSemi);
                    ImGui::TextUnformatted("Automatic sync");
                    ImGui::PopFont();
                    ImGui::SetCursorPos(ImVec2(pad, 132.0f));
                    ImGui::PushFont(g_fontSmall);
                    ImGui::TextDisabled(cloudAuto ? "Saves every change while the product runs."
                                                  : "Paused. Nothing is sent until you save.");
                    ImGui::PopFont();

                    static bool cloudToggleInit = false;
                    static float cloudToggleAnim = 0.0f;
                    if (!cloudToggleInit) {
                        cloudToggleAnim = cloudAuto ? 1.0f : 0.0f;
                        cloudToggleInit = true;
                    }
                    ImGui::SetCursorPos(ImVec2(innerW2 + pad - 72.0f, 116.0f));
                    if (DrawToggleSwitch("##CloudAutoToggle", cloudAuto ? "On" : "Off",
                                         &cloudAuto, cloudToggleAnim, dt)) {
                        std::string slug;
                        {
                            std::lock_guard<std::mutex> lock(g_state.mtx);
                            g_state.cloudAutoSync = cloudAuto;
                            slug = g_state.productSlug.empty() ? "aegis-core" : g_state.productSlug;
                        }
                        {
                            std::lock_guard<std::mutex> lock(g_cloudSyncMtx);
                            g_cloudSync.lastMetaCheckUnix = 0;
                            WriteCloudMarkersLocked(slug);
                        }
                        PushToast(cloudAuto ? "Automatic sync enabled." : "Automatic sync paused.", 0);
                    }

                    pdl->AddLine(ImVec2(wp.x + pad, wp.y + 162.0f), ImVec2(wp.x + kPopupW - pad, wp.y + 162.0f),
                                 IM_COL32(255, 255, 255, 18), 1.0f);

                    // Row 2: account copy
                    ImGui::PushFont(g_fontSmallSemi);
                    ImGui::SetCursorPos(ImVec2(pad, 176.0f));
                    ImGui::TextDisabled("ACCOUNT COPY");
                    ImGui::PopFont();

                    ImGui::SetCursorPos(ImVec2(pad, 198.0f));
                    ImGui::PushFont(g_fontRegular);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.88f, 0.87f, 0.92f, 1.0f));
                    ImGui::PushTextWrapPos(pad + innerW2 - 10.0f);
                    ImGui::TextWrapped("%s", cloudMsg.empty() ? "No settings saved yet." : cloudMsg.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::PopStyleColor();
                    ImGui::PopFont();

                    ImGui::PushFont(g_fontSmall);
                    ImGui::SetCursorPos(ImVec2(pad, 240.0f));
                    ImGui::TextDisabled("%s", cloudLastSync > 0 ? "Last saved" : "Never synced");
                    ImGui::PopFont();
                    if (cloudLastSync > 0) {
                        std::time_t t = static_cast<std::time_t>(cloudLastSync);
                        std::tm tmv{};
                        localtime_s(&tmv, &t);
                        char buf[48]{};
                        std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
                        ImGui::PushFont(g_fontMono);
                        ImGui::SetCursorPos(ImVec2(pad + 86.0f, 240.0f));
                        ImGui::TextUnformatted(buf);
                        ImGui::PopFont();
                    }

                    // Small state chip top-right of account block
                    {
                        const char* chip = cloudAuto ? "SYNCED TO ACCOUNT" : "MANUAL ONLY";
                        ImGui::PushFont(g_fontSmallSemi);
                        const ImVec2 ts = ImGui::CalcTextSize(chip);
                        const float cw = ts.x + 18.0f;
                        ImVec2 c0(wp.x + kPopupW - pad - cw, wp.y + 172.0f);
                        ImVec2 c1(c0.x + cw, c0.y + 20.0f);
                        pdl->AddRectFilled(c0, c1, cloudAuto ? IM_COL32(52, 18, 26, 230) : IM_COL32(28, 24, 32, 230), 10.0f);
                        pdl->AddRect(c0, c1, cloudAuto ? IM_COL32(244, 63, 94, 85) : IM_COL32(255, 255, 255, 28), 10.0f);
                        pdl->AddText(ImVec2(c0.x + 9.0f, c0.y + (20.0f - ts.y) * 0.5f - 0.5f),
                                     cloudAuto ? IM_COL32(255, 190, 196, 255) : IM_COL32(168, 162, 174, 255), chip);
                        ImGui::PopFont();
                    }

                    // Actions
                    const bool busyNow = g_cloudBusy.load();
                    ImGui::SetCursorPos(ImVec2(pad, 272.0f));
                    if (busyNow) ImGui::BeginDisabled();
                    if (DrawGradientButton("##CloudSaveNow", "Save Now", ImVec2(innerW2, 42.0f),
                                           cloudSaveHover, animTime, dt)) {
                        StartCloudConfigTask(CloudConfigOp::Save);
                    }
                    if (busyNow) ImGui::EndDisabled();

                    const float halfW = (innerW2 - 10.0f) * 0.5f;
                    ImGui::SetCursorPos(ImVec2(pad, 322.0f));
                    if (busyNow) ImGui::BeginDisabled();
                    if (DrawSecondaryButton("##CloudRestore", "Restore From Account", ImVec2(halfW, 32.0f), false, 8.0f)) {
                        StartCloudConfigTask(CloudConfigOp::Load);
                    }
                    ImGui::SetCursorPos(ImVec2(pad + halfW + 10.0f, 322.0f));
                    if (DrawSecondaryButton("##CloudDelete", "Delete Cloud Copy", ImVec2(halfW, 32.0f), true, 8.0f)) {
                        StartCloudConfigTask(CloudConfigOp::Reset);
                    }
                    if (busyNow) ImGui::EndDisabled();

                    ImGui::PushFont(g_fontSmall);
                    ImGui::SetCursorPos(ImVec2(pad, 366.0f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.46f, 0.44f, 0.52f, 1.0f));
                    ImGui::TextUnformatted("Sign in on any PC to pick these up.");
                    ImGui::PopStyleColor();
                    ImGui::PopFont();

                    ImGui::SetCursorPos(ImVec2(kPopupW - pad - 80.0f, 360.0f));
                    if (DrawSecondaryButton("##CloseCloudModal", "Close", ImVec2(80.0f, 26.0f), false, 7.0f)) {
                        ImGui::CloseCurrentPopup();
                    }

                    ImGui::EndPopup();
                } else {
                    ImGui::PopStyleVar(2);
                }
                ImGui::PopStyleColor(); // PopupBg
            } else {
                ImGui::PushFont(g_fontSmall);
                ImGui::TextDisabled("%s", busyLabel.c_str());
                ImGui::PopFont();
                ImVec2 dashBarPos = ImGui::GetCursorScreenPos();
                DrawGradientProgressBar(ImGui::GetWindowDrawList(), dashBarPos,
                                        ImVec2(leftW, 9.0f), visualProg, false, animTime);
                ImGui::Dummy(ImVec2(leftW, 14.0f));
            }

            ImGui::EndChild();

            ImGui::SameLine(0, kGap);

            // ---------------- Right column ----------------
            beginCard("##ReleaseCard", ImVec2(rightW, stackH));
            {
                const float innerW = rightW - kCardPadX * 2.0f;
                const float rightEdge = rightW - kCardPadX;
                sectionLabel("INCLUDED FEATURES & RELEASE");

                // Channel pill top-right
                {
                    std::string chTag = rel.channel.empty() ? "STABLE" : rel.channel;
                    for (char& ch : chTag) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                    ImGui::PushFont(g_fontSmallSemi);
                    const float cw = ImGui::CalcTextSize(chTag.c_str()).x + 18.0f;
                    ImGui::PopFont();
                    pill(chTag.c_str(),
                         IM_COL32(252, 165, 178, 255), IM_COL32(46, 16, 26, 220),
                         IM_COL32(244, 63, 94, 78),
                         ImVec2(rightEdge - cw, 13.5f), cw);
                }
                hairline(42.0f);

                ImGui::SetCursorPos(ImVec2(kCardPadX, 54.0f));
                const bool isVipPlan = (plan == "vip") || aegis_sec::IsVipPlanString(tier);
                auto featureRow = [&](const char* label, int idx, int style = 0) {
                    // style: 0 = standard crimson, 1 = VIP gold unlocked, 2 = locked muted
                    ImGui::SetCursorPosX(kCardPadX);
                    ImVec2 p = ImGui::GetCursorScreenPos();
                    float pulse = 0.70f + 0.30f * std::sin(animTime * 2.2f - static_cast<float>(idx) * 0.75f);
                    ImDrawList* rdl = ImGui::GetWindowDrawList();
                    if (style == 1) {
                        rdl->AddCircleFilled(ImVec2(p.x + 5.5f, p.y + 8.5f), 5.6f,
                                             IM_COL32(245, 158, 11, static_cast<int>(64.0f * pulse)));
                        rdl->AddCircleFilled(ImVec2(p.x + 5.5f, p.y + 8.5f), 2.7f, IM_COL32(252, 211, 77, 255));
                    } else if (style == 2) {
                        rdl->AddCircle(ImVec2(p.x + 5.5f, p.y + 8.5f), 2.8f, IM_COL32(115, 112, 130, 190), 12, 1.2f);
                    } else {
                        rdl->AddCircleFilled(ImVec2(p.x + 5.5f, p.y + 8.5f), 5.4f,
                                             IM_COL32(239, 35, 60, static_cast<int>(54.0f * pulse)));
                        rdl->AddCircleFilled(ImVec2(p.x + 5.5f, p.y + 8.5f), 2.6f, IM_COL32(244, 63, 94, 255));
                    }
                    ImGui::Dummy(ImVec2(18.0f, 0.0f));
                    ImGui::SameLine(0, 0);
                    ImGui::PushFont(style == 1 ? g_fontSemi : g_fontRegular);
                    if (style == 1) {
                        ImGui::TextColored(ImVec4(0.99f, 0.84f, 0.34f, 1.0f), "%s", label);
                    } else if (style == 2) {
                        ImGui::TextColored(ImVec4(0.50f, 0.49f, 0.56f, 1.0f), "%s", label);
                    } else {
                        ImGui::TextUnformatted(label);
                    }
                    ImGui::PopFont();
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
                };
                featureRow("Aimbot & Silent Aim", 0, 0);
                featureRow("Player / Vehicle ESP & 2D Radar", 1, 0);
                featureRow("Healer Speed & Stream-Proof Overlay", 2, 0);
                if (isVipPlan) {
                    featureRow("Fast Drop & Telekill (VIP Unlocked)", 3, 1);
                } else {
                    featureRow("Fast Drop & Telekill (Requires VIP Plan)", 3, 2);
                }

                const float relY = ImGui::GetCursorPosY() + 4.0f;
                hairline(relY);

                // Side-by-side Version Metric Tiles (Installed vs Server Latest)
                const float tileY = relY + 12.0f;
                const float tileH = 58.0f;
                const float tileGap = 12.0f;
                const float tileW = (innerW - tileGap) * 0.5f;
                {
                    ImVec2 cp = ImGui::GetWindowPos();
                    ImDrawList* rdl = ImGui::GetWindowDrawList();

                    auto drawMetricTile = [&](float xOff, const char* title, const std::string& val, ImU32 valCol, bool highlightBorder) {
                        ImVec2 t0(cp.x + kCardPadX + xOff, cp.y + tileY);
                        ImVec2 t1(t0.x + tileW, t0.y + tileH);
                        rdl->AddRectFilled(t0, t1, IM_COL32(10, 10, 15, 245), 9.0f);
                        rdl->AddRect(t0, t1, highlightBorder ? IM_COL32(244, 63, 94, 82) : IM_COL32(255, 255, 255, 18), 9.0f);
                        ImGui::PushFont(g_fontSmallSemi);
                        rdl->AddText(ImVec2(t0.x + 14.0f, t0.y + 10.0f), IM_COL32(138, 136, 154, 255), title);
                        ImGui::PopFont();
                        ImGui::PushFont(g_fontSemi);
                        rdl->AddText(ImVec2(t0.x + 14.0f, t0.y + 30.0f), valCol, val.c_str());
                        ImGui::PopFont();
                    };

                    const std::string instText = (instVer.empty() || instVer == "0.0.0") ? "Not installed" : ("v" + instVer);
                    const std::string srvText = rel.version.empty() ? "v0.0.0" : ("v" + rel.version);
                    drawMetricTile(0.0f, "INSTALLED BUILD", instText,
                        (instVer.empty() || instVer == "0.0.0") ? IM_COL32(168, 166, 180, 255) : IM_COL32(236, 236, 244, 255),
                        false);
                    drawMetricTile(tileW + tileGap, "SERVER LATEST", srvText,
                        rel.available ? IM_COL32(255, 160, 174, 255) : IM_COL32(110, 231, 183, 255),
                        rel.available);
                }

                // Status callout bar
                const float calloutY = tileY + tileH + 12.0f;
                {
                    ImVec2 cp = ImGui::GetWindowPos();
                    ImVec2 b0(cp.x + kCardPadX, cp.y + calloutY);
                    ImVec2 b1(b0.x + innerW, b0.y + 32.0f);
                    ImDrawList* rdl = ImGui::GetWindowDrawList();
                    const bool isUpd = rel.available;
                    ImU32 bg = isUpd ? IM_COL32(48, 15, 24, 215) : IM_COL32(12, 40, 30, 205);
                    ImU32 bd = isUpd ? IM_COL32(244, 63, 94, 84) : IM_COL32(16, 185, 129, 82);
                    ImU32 fg = isUpd ? IM_COL32(252, 165, 178, 255) : IM_COL32(110, 231, 183, 255);
                    rdl->AddRectFilled(b0, b1, bg, 8.0f);
                    rdl->AddRect(b0, b1, bd, 8.0f);
                    const char* statusText = isUpd
                        ? (rel.mandatory ? "Mandatory update required before launch." : "Update ready for SHA-256 verified download.")
                        : "Integrity verified  |  Up to date.";
                    rdl->AddCircleFilled(ImVec2(b0.x + 14.0f, b0.y + 16.0f), 3.4f, fg);
                    ImGui::PushFont(g_fontSmallSemi);
                    const ImVec2 stTs = ImGui::CalcTextSize(statusText);
                    rdl->AddText(ImVec2(b0.x + 25.0f, b0.y + (32.0f - stTs.y) * 0.5f - 0.5f), fg, statusText);
                    ImGui::PopFont();
                }

                const float chgLblY = calloutY + 42.0f;
                ImGui::PushFont(g_fontSmallSemi);
                ImGui::SetCursorPos(ImVec2(kCardPadX, chgLblY));
                ImGui::TextDisabled("CHANGELOG");
                ImGui::PopFont();

                const float logY = chgLblY + 20.0f;
                const float shaReserve = rel.sha256.empty() ? 0.0f : 34.0f;
                const float logH = std::max(58.0f, (stackH - 16.0f) - logY - shaReserve);
                ImGui::SetCursorPos(ImVec2(kCardPadX, logY));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.039f, 0.039f, 0.059f, 1.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 11.0f));
                ImGui::BeginChild("##ChangelogScroll", ImVec2(innerW, logH), true);
                ImGui::PopStyleVar();
                ImGui::PushFont(g_fontSmall);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.82f, 0.82f, 0.88f, 1.0f));
                ImGui::TextWrapped("%s", rel.changelog.empty() ? "No release notes provided." : rel.changelog.c_str());
                ImGui::PopStyleColor();
                ImGui::PopFont();
                ImGui::EndChild();
                ImGui::PopStyleColor();

                if (!rel.sha256.empty()) {
                    const float shaY = stackH - 38.0f;
                    ImGui::SetCursorPos(ImVec2(kCardPadX, shaY + 4.0f));
                    ImGui::PushFont(g_fontMono);
                    ImGui::TextDisabled("SHA-256  %s", rel.sha256.substr(0, 32).c_str());
                    ImGui::PopFont();

                    ImGui::SetCursorPos(ImVec2(rightEdge - 52.0f, shaY));
                    if (DrawSecondaryButton("##CopySha", "Copy", ImVec2(52.0f, 22.0f), false, 6.0f)) {
                        ImGui::SetClipboardText(rel.sha256.c_str());
                        PushToast("SHA-256 hash copied.", 1);
                    }
                }
            }
            ImGui::EndChild();
        }

        ImGui::EndChild();
        ImGui::PopStyleVar(); // Alpha

        // Crisp 1px window border so the frameless window edges stay razor-sharp
        ImGui::GetForegroundDrawList()->AddRect(ImVec2(0.5f, 0.5f), ImVec2(W - 0.5f, H - 0.5f), IM_COL32(255, 255, 255, 24), 0.0f, 0, 1.0f);

        // Animated Bottom-Right Toast Notifications (elevated with subtle shadow, smooth slide & fade)
        {
            std::lock_guard<std::mutex> lock(g_state.toastMtx);
            auto now = std::chrono::steady_clock::now();
            g_state.toasts.erase(
                std::remove_if(g_state.toasts.begin(), g_state.toasts.end(),
                    [&](const Toast& t) {
                        return std::chrono::duration_cast<std::chrono::milliseconds>(now - t.created).count() > 4000;
                    }),
                g_state.toasts.end());

            ImDrawList* fgDl = ImGui::GetForegroundDrawList();
            float yOff = H - 52.0f;
            ImGui::PushFont(g_fontSmall);
            for (const auto& t : g_state.toasts) {
                float ageMs = static_cast<float>(std::chrono::duration_cast<std::chrono::milliseconds>(now - t.created).count());
                float inT = EaseOutCubic(std::min(1.0f, ageMs / 260.0f));
                float outAlpha = ageMs > 3600.0f ? std::max(0.0f, 1.0f - (ageMs - 3600.0f) / 400.0f) : 1.0f;
                float alphaScale = outAlpha * inT;
                float slideOffset = (1.0f - inT) * 28.0f;
                int bgA = static_cast<int>(248.0f * alphaScale);
                int fgA = static_cast<int>(255.0f * alphaScale);

                ImU32 accent = t.level == 1 ? IM_COL32(16, 185, 129, fgA)
                             : t.level == 2 ? IM_COL32(239, 68, 68, fgA)
                                            : IM_COL32(244, 63, 94, fgA);
                float toastMargin = isCompactWin ? 14.0f : 20.0f;
                const float maxToastW = std::min(500.0f, W - toastMargin * 2.0f);
                const ImVec2 rawTs = ImGui::CalcTextSize(t.message.c_str());
                float toastW = std::min(maxToastW, std::max(220.0f, rawTs.x + 36.0f));
                const float textWrapW = std::max(120.0f, toastW - 28.0f);
                const ImVec2 ts = ImGui::CalcTextSize(t.message.c_str(), nullptr, false, textWrapW);
                const float toastH = std::max(36.0f, ts.y + 18.0f);
                ImVec2 boxMin(W - toastMargin - toastW + slideOffset, yOff - (toastH - 36.0f));
                ImVec2 boxMax(W - toastMargin + slideOffset, yOff + 36.0f);
                fgDl->AddRectFilled(ImVec2(boxMin.x + 2.0f, boxMin.y + 4.0f), ImVec2(boxMax.x + 2.0f, boxMax.y + 4.0f),
                    IM_COL32(0, 0, 0, static_cast<int>(110.0f * alphaScale)), 9.0f);
                fgDl->AddRectFilled(boxMin, boxMax, IM_COL32(18, 17, 26, bgA), 9.0f);
                fgDl->AddRect(boxMin, boxMax, IM_COL32(255, 255, 255, static_cast<int>(30.0f * alphaScale)), 9.0f);
                fgDl->AddRectFilled(ImVec2(boxMin.x + 6.0f, boxMin.y + 8.0f), ImVec2(boxMin.x + 9.5f, boxMax.y - 8.0f), accent, 2.0f);
                fgDl->AddText(nullptr, 0.0f, ImVec2(boxMin.x + 19.0f, boxMin.y + (toastH - ts.y) * 0.5f - 0.5f),
                    IM_COL32(248, 246, 252, fgA), t.message.c_str(), nullptr, textWrapW);
                yOff -= (toastH + 8.0f);
            }
            ImGui::PopFont();
        }

        ImGui::End();
        ImGui::Render();

        const float clearColor[4] = { 0.031f, 0.027f, 0.035f, 1.0f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clearColor);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);
    }

    watchdogStop.store(true);
    if (watchdogThread.joinable()) watchdogThread.join();

    // When closing after a successful client launch, hand live session ownership to rosesp.exe
    // instead of revoking it on the server (rosesp.exe takes over live heartbeats & logout).
    bool launchedChild = false;
    {
        std::lock_guard<std::mutex> lock(g_state.mtx);
        launchedChild = g_state.launchSuccess;
    }
    PerformLogout(!launchedChild);
    SecureZeroMemory(g_keyInput, sizeof(g_keyInput));

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInstance);
    if (SUCCEEDED(comHr)) CoUninitialize();
    return 0;
}
