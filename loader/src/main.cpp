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

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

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

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

constexpr int kWinWidth = 860;
constexpr int kWinHeight = 540;
constexpr int kTitleBarHeight = 48;

ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
IDXGISwapChain* g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
HWND g_hwnd = nullptr;
UINT g_resizeWidth = 0;
UINT g_resizeHeight = 0;

ImFont* g_fontRegular = nullptr;
ImFont* g_fontSemi = nullptr;
ImFont* g_fontTitle = nullptr;
ImFont* g_fontMono = nullptr;

struct Toast {
    std::string message;
    int level = 0; // 0 = info, 1 = success, 2 = error
    std::chrono::steady_clock::time_point created;
};

struct LoaderState {
    std::mutex mtx;
    std::mutex toastMtx;
    std::string apiBaseUrl = "https://rosaegis.vercel.app";
    std::string loaderVersion = "1.6.2";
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

void DrawAmbientBackdrop(ImDrawList* dl, float W, float H, float titleH, float animTime) {
    dl->PushClipRect(ImVec2(0.0f, titleH), ImVec2(W, H), true);

    // Subtle crimson atmospheric corner blooms (breathing)
    float breath = 0.78f + 0.22f * std::sin(animTime * 1.4f);
    int topA = static_cast<int>(26.0f * breath);
    int botA = static_cast<int>(18.0f * (1.25f - 0.25f * breath));
    dl->AddRectFilledMultiColor(
        ImVec2(0.0f, titleH), ImVec2(W, titleH + 190.0f),
        IM_COL32(220, 38, 38, topA), IM_COL32(159, 18, 57, topA / 2),
        IM_COL32(8, 7, 10, 0), IM_COL32(8, 7, 10, 0));
    dl->AddRectFilledMultiColor(
        ImVec2(0.0f, H - 180.0f), ImVec2(W, H),
        IM_COL32(8, 7, 10, 0), IM_COL32(8, 7, 10, 0),
        IM_COL32(190, 18, 60, botA), IM_COL32(127, 29, 29, botA / 2));

    // Fine obsidian architectural grid
    const float step = 38.0f;
    for (float x = step; x < W; x += step) {
        dl->AddLine(ImVec2(x, titleH), ImVec2(x, H), IM_COL32(255, 255, 255, 6));
    }
    for (float y = titleH + step; y < H; y += step) {
        dl->AddLine(ImVec2(0.0f, y), ImVec2(W, y), IM_COL32(255, 255, 255, 6));
    }

    // Drifting crimson micro-embers
    constexpr int kParticleCount = 18;
    for (int i = 0; i < kParticleCount; ++i) {
        float fi = static_cast<float>(i);
        float speed = 14.0f + std::fmod(fi * 7.3f, 16.0f);
        float spanH = H - titleH + 40.0f;
        float py = H + 12.0f - std::fmod(animTime * speed + fi * 43.0f, spanH);
        float baseX = std::fmod(fi * 97.0f + 35.0f, W - 40.0f) + 20.0f;
        float px = baseX + std::sin(animTime * 0.9f + fi * 1.7f) * 16.0f;
        float lifeFade = std::sin(std::min(1.0f, std::max(0.0f, (py - titleH) / (H - titleH))) * 3.14159f);
        int pa = static_cast<int>(90.0f * lifeFade);
        if (pa > 3) {
            float radius = 1.2f + std::fmod(fi * 0.6f, 1.4f);
            ImU32 pCol = (i % 3 == 0) ? IM_COL32(251, 113, 133, pa)
                       : (i % 2 == 0) ? IM_COL32(239, 68, 68, pa)
                                      : IM_COL32(255, 255, 255, pa / 2);
            dl->AddCircleFilled(ImVec2(px, py), radius, pCol);
        }
    }

    dl->PopClipRect();
}

void DrawCardSpecular(ImDrawList* dl, ImVec2 pos, ImVec2 size, float animTime = 0.0f) {
    float inset = size.x * 0.10f;
    float pulse = 0.85f + 0.15f * std::sin(animTime * 2.1f);
    int specA = static_cast<int>(155.0f * pulse);
    dl->AddRectFilledMultiColor(
        ImVec2(pos.x + inset, pos.y),
        ImVec2(pos.x + size.x * 0.5f, pos.y + 1.8f),
        IM_COL32(255, 255, 255, 0), IM_COL32(248, 113, 113, specA),
        IM_COL32(248, 113, 113, specA), IM_COL32(255, 255, 255, 0));
    dl->AddRectFilledMultiColor(
        ImVec2(pos.x + size.x * 0.5f, pos.y),
        ImVec2(pos.x + size.x - inset, pos.y + 1.8f),
        IM_COL32(248, 113, 113, specA), IM_COL32(255, 255, 255, 0),
        IM_COL32(255, 255, 255, 0), IM_COL32(248, 113, 113, specA));

    // Crisp tactical top corner accents
    const float bLen = 10.0f;
    const ImU32 brkCol = IM_COL32(239, 68, 68, 115);
    dl->AddLine(ImVec2(pos.x + 1.0f, pos.y + 10.0f), ImVec2(pos.x + 1.0f, pos.y + 10.0f + bLen), brkCol, 1.4f);
    dl->AddLine(ImVec2(pos.x + size.x - 1.5f, pos.y + 10.0f), ImVec2(pos.x + size.x - 1.5f, pos.y + 10.0f + bLen), brkCol, 1.4f);
}

void DrawGradientProgressBar(ImDrawList* dl, ImVec2 pos, ImVec2 size, float progress, bool success, float animTime) {
    float p = std::min(1.0f, std::max(0.0f, progress));
    float r = size.y * 0.5f;
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(14, 11, 16, 255), r);
    dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(255, 255, 255, 24), r);

    float fillW = std::max(p > 0.01f ? size.y : 0.0f, size.x * p);
    if (fillW > 1.0f) {
        ImVec2 fMax(pos.x + fillW, pos.y + size.y);
        ImU32 cL = success ? IM_COL32(16, 185, 129, 255) : IM_COL32(185, 28, 28, 255);
        ImU32 cR = success ? IM_COL32(52, 211, 153, 255) : IM_COL32(244, 63, 94, 255);
        // Subtle glow around filled region
        dl->AddRect(ImVec2(pos.x - 1.0f, pos.y - 1.0f), ImVec2(fMax.x + 1.0f, fMax.y + 1.0f),
            success ? IM_COL32(16, 185, 129, 55) : IM_COL32(239, 68, 68, 65), r + 1.0f, 0, 2.0f);
        dl->AddRectFilled(pos, fMax, cL, r);
        dl->PushClipRect(pos, fMax, true);
        dl->AddRectFilledMultiColor(pos, fMax, cL, cR, cR, cL);
        if (!success && p < 0.99f) {
            float shimmerX = pos.x + std::fmod(animTime * 220.0f, size.x + 90.0f) - 45.0f;
            dl->AddRectFilledMultiColor(
                ImVec2(shimmerX, pos.y), ImVec2(shimmerX + 48.0f, pos.y + size.y),
                IM_COL32(255, 255, 255, 0), IM_COL32(255, 228, 230, 95),
                IM_COL32(255, 228, 230, 95), IM_COL32(255, 255, 255, 0));
        }
        dl->PopClipRect();
    }
}

void DrawAnimatedHalo(ImDrawList* dl, ImVec2 center, float baseR, float animTime, bool success) {
    // Expanding pulse wave
    float wave = std::fmod(animTime * 0.72f, 1.0f);
    float pulseR = baseR + wave * 24.0f;
    int pulseA = static_cast<int>((1.0f - wave) * 120.0f);
    ImU32 ringCol = success ? IM_COL32(16, 185, 129, pulseA) : IM_COL32(239, 68, 68, pulseA);
    dl->AddCircle(center, pulseR, ringCol, 48, 1.6f);

    // Outer clockwise orbital arc
    float a0 = animTime * 2.9f;
    float span = success ? 6.28318f : 1.95f;
    dl->PathClear();
    dl->PathArcTo(center, baseR + 7.5f, a0, a0 + span, 36);
    dl->PathStroke(success ? IM_COL32(16, 185, 129, 235) : IM_COL32(244, 63, 94, 230), 0, 2.2f);

    // Inner counter-rotating segmented ring
    if (!success) {
        float b0 = -animTime * 1.9f;
        dl->PathClear();
        dl->PathArcTo(center, baseR + 3.0f, b0, b0 + 1.35f, 24);
        dl->PathStroke(IM_COL32(251, 113, 133, 175), 0, 1.5f);

        dl->PathClear();
        dl->PathArcTo(center, baseR + 3.0f, b0 + 3.14159f, b0 + 3.14159f + 1.35f, 24);
        dl->PathStroke(IM_COL32(251, 113, 133, 175), 0, 1.5f);
    }
}

bool DrawToggleSwitch(const char* id, const char* label, bool* value, float& animFrac, float dt) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = 40.0f, h = 22.0f;
    ImGui::InvisibleButton(id, ImVec2(w + 12.0f + ImGui::CalcTextSize(label).x, h + 4.0f));
    bool clicked = ImGui::IsItemClicked();
    if (clicked) *value = !(*value);

    animFrac = SmoothLerp(animFrac, *value ? 1.0f : 0.0f, dt * 14.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 trackMin(p.x, p.y + 2.0f);
    ImVec2 trackMax(p.x + w, p.y + 2.0f + h);

    if (animFrac > 0.04f) {
        dl->AddRect(ImVec2(trackMin.x - 1.5f, trackMin.y - 1.5f), ImVec2(trackMax.x + 1.5f, trackMax.y + 1.5f),
            IM_COL32(239, 68, 68, static_cast<int>(65.0f * animFrac)), (h + 3.0f) * 0.5f, 0, 1.8f);
    }

    int r = static_cast<int>(30.0f + (220.0f - 30.0f) * animFrac);
    int g = static_cast<int>(24.0f + (38.0f - 24.0f) * animFrac);
    int b = static_cast<int>(34.0f + (38.0f - 34.0f) * animFrac);
    dl->AddRectFilled(trackMin, trackMax, IM_COL32(r, g, b, 255), h * 0.5f);
    dl->AddRect(trackMin, trackMax, IM_COL32(255, 255, 255, *value ? 75 : 28), h * 0.5f);

    float knobX = trackMin.x + 11.0f + animFrac * (w - 22.0f);
    float knobR = 7.4f + 0.6f * animFrac;
    dl->AddCircleFilled(ImVec2(knobX, trackMin.y + h * 0.5f), knobR, IM_COL32(252, 248, 248, 255));
    dl->AddText(ImVec2(trackMax.x + 11.0f, p.y + 3.0f), IM_COL32(228, 224, 228, 255), label);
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

    // Subtle crimson bloom on hover
    if (hoverAnim > 0.02f) {
        int glowA = static_cast<int>(78.0f * hoverAnim);
        dl->AddRect(ImVec2(bMin.x - 2.0f, bMin.y - 2.0f), ImVec2(pMax.x + 2.0f, pMax.y + 2.0f),
            IM_COL32(244, 63, 94, glowA), 11.0f, 0, 2.8f);
    }

    int boost = active ? -20 : static_cast<int>(24.0f * hoverAnim);
    ImU32 cL = IM_COL32(std::min(255, 190 + boost), std::min(255, std::max(0, 26 + boost)), std::min(255, std::max(0, 38 + boost)), 255);
    ImU32 cR = IM_COL32(std::min(255, 225 + boost / 2), std::min(255, std::max(0, 29 + boost)), std::min(255, std::max(0, 72 + boost)), 255);
    dl->AddRectFilled(bMin, pMax, cL, 9.0f);
    dl->PushClipRect(bMin, pMax, true);
    dl->AddRectFilledMultiColor(bMin, pMax, cL, cR, cR, cL);

    // Idle ambient sweep + stronger hover sweep
    float sweepSpeed = hoverAnim > 0.05f ? 250.0f : 115.0f;
    float sx = bMin.x + std::fmod(animTime * sweepSpeed, size.x + 120.0f) - 60.0f;
    int sweepA = static_cast<int>(18.0f + 46.0f * hoverAnim);
    dl->AddRectFilledMultiColor(
        ImVec2(sx, bMin.y), ImVec2(sx + 56.0f, pMax.y),
        IM_COL32(255, 255, 255, 0), IM_COL32(255, 232, 235, sweepA),
        IM_COL32(255, 232, 235, sweepA), IM_COL32(255, 255, 255, 0));

    dl->PopClipRect();
    dl->AddRect(bMin, pMax, IM_COL32(255, 180, 185, static_cast<int>(45.0f + 50.0f * hoverAnim)), 9.0f);
    dl->AddLine(ImVec2(bMin.x + 12.0f, bMin.y + 1.0f), ImVec2(pMax.x - 12.0f, bMin.y + 1.0f), IM_COL32(255, 225, 228, 92));

    ImGui::PushFont(g_fontSemi);
    ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(bMin.x + (size.x - ts.x) * 0.5f, bMin.y + (size.y - ts.y) * 0.5f - 1.0f), IM_COL32(255, 255, 255, 255), label);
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
            if (!client.SaveAccountConfig(token, slug, filename, content, version, err)) {
                finish(err, 2);
                return;
            }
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
    g_state.loaderVersion = "1.6.2";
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
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void LoadFonts(ImGuiIO& io) {
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    const char* regularPath = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* semiPath = "C:\\Windows\\Fonts\\seguisb.ttf";
    const char* monoPath = "C:\\Windows\\Fonts\\consola.ttf";

    if (std::filesystem::exists(regularPath)) {
        g_fontRegular = io.Fonts->AddFontFromFileTTF(regularPath, 17.0f, &cfg);
    }
    if (!g_fontRegular) {
        g_fontRegular = io.Fonts->AddFontDefault();
    }

    if (std::filesystem::exists(semiPath)) {
        g_fontSemi = io.Fonts->AddFontFromFileTTF(semiPath, 17.5f, &cfg);
        g_fontTitle = io.Fonts->AddFontFromFileTTF(semiPath, 24.0f, &cfg);
    } else {
        g_fontSemi = g_fontRegular;
        g_fontTitle = g_fontRegular;
    }

    if (std::filesystem::exists(monoPath)) {
        g_fontMono = io.Fonts->AddFontFromFileTTF(monoPath, 14.5f, &cfg);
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
    s.PopupRounding = 10.0f;
    s.ScrollbarRounding = 6.0f;
    s.ScrollbarSize = 6.0f;
    s.WindowPadding = ImVec2(0, 0);
    s.FramePadding = ImVec2(12, 10);
    s.ItemSpacing = ImVec2(10, 10);
    s.WindowBorderSize = 0.0f;
    s.ChildBorderSize = 1.0f;
    s.FrameBorderSize = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg]         = ImVec4(0.031f, 0.027f, 0.035f, 1.00f); // Obsidian #080709
    c[ImGuiCol_ChildBg]          = ImVec4(0.067f, 0.055f, 0.075f, 0.96f); // Smoked Garnet #110E13
    c[ImGuiCol_Border]           = ImVec4(1.000f, 0.350f, 0.380f, 0.12f);
    c[ImGuiCol_Text]             = ImVec4(0.985f, 0.976f, 0.980f, 1.00f); // #FBF9FA
    c[ImGuiCol_TextDisabled]     = ImVec4(0.655f, 0.620f, 0.645f, 1.00f);
    c[ImGuiCol_FrameBg]          = ImVec4(0.043f, 0.035f, 0.047f, 1.00f); // #0B090C
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.095f, 0.065f, 0.082f, 1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.140f, 0.078f, 0.098f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.820f, 0.145f, 0.210f, 1.00f); // Crimson
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.920f, 0.220f, 0.280f, 1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.680f, 0.110f, 0.165f, 1.00f);
    c[ImGuiCol_CheckMark]        = ImVec4(0.985f, 0.976f, 0.980f, 1.00f);
    c[ImGuiCol_PlotHistogram]    = ImVec4(0.880f, 0.180f, 0.240f, 1.00f);
    c[ImGuiCol_Separator]        = ImVec4(1.000f, 0.350f, 0.380f, 0.12f);
    c[ImGuiCol_ScrollbarBg]      = ImVec4(0.000f, 0.000f, 0.000f, 0.00f);
    c[ImGuiCol_ScrollbarGrab]    = ImVec4(0.420f, 0.160f, 0.200f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.760f, 0.220f, 0.280f, 0.85f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.940f, 0.260f, 0.340f, 1.00f);
}

// Draws the crisp geometric Crimson Aegis shield emblem directly with ImDrawList
void DrawAegisLogo(ImDrawList* dl, ImVec2 center, float size) {
    float r = size * 0.5f;
    ImVec2 tl(center.x - r, center.y - r);
    ImVec2 br(center.x + r, center.y + r);
    dl->AddRectFilled(tl, br, IM_COL32(28, 16, 22, 255), size * 0.24f);
    dl->AddRect(tl, br, IM_COL32(244, 63, 94, 85), size * 0.24f, 0, 1.1f);

    // Shield polygon
    ImVec2 s[5] = {
        { center.x, center.y - r * 0.62f },
        { center.x + r * 0.56f, center.y - r * 0.36f },
        { center.x + r * 0.52f, center.y + r * 0.22f },
        { center.x, center.y + r * 0.66f },
        { center.x - r * 0.52f, center.y + r * 0.22f }
    };
    ImVec2 s6[6] = { s[0], s[1], s[2], s[3], s[4], { center.x - r * 0.56f, center.y - r * 0.36f } };
    dl->AddConvexPolyFilled(s6, 6, IM_COL32(220, 38, 38, 46));
    dl->AddPolyline(s6, 6, IM_COL32(248, 113, 113, 255), ImDrawFlags_Closed, 1.9f);

    // Inner 'A' chevron
    ImVec2 top(center.x, center.y - r * 0.28f);
    ImVec2 bl(center.x - r * 0.28f, center.y + r * 0.28f);
    ImVec2 brA(center.x + r * 0.28f, center.y + r * 0.28f);
    dl->AddLine(top, bl, IM_COL32(252, 246, 248, 255), 2.1f);
    dl->AddLine(top, brA, IM_COL32(252, 246, 248, 255), 2.1f);
    dl->AddLine(ImVec2(center.x - r * 0.16f, center.y + r * 0.08f), ImVec2(center.x + r * 0.16f, center.y + r * 0.08f), IM_COL32(251, 113, 133, 255), 1.9f);

    // Crimson emblem status dot
    dl->AddCircleFilled(ImVec2(center.x + r * 0.62f, center.y - r * 0.62f), size * 0.09f, IM_COL32(244, 63, 94, 255));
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
    PushToast(message, 2);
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
    StartCloudConfigTask(CloudConfigOp::Restore);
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
            StartCloudConfigTask(CloudConfigOp::Restore);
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
    const std::wstring wKeyHex    = Utf8ToWide(pipeKeyHex);
    SetEnvironmentVariableW(envPipeVar.c_str(), pipeName.c_str());
    SetEnvironmentVariableW(envKeyVar.c_str(), wKeyHex.c_str());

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

    if (!created) {
        CancelIo(hPipe);
        CloseHandle(hEvt);
        CloseHandle(hPipe);
        outError = "Unable to launch executable (error " + std::to_string(GetLastError()) + ").";
        return false;
    }

    bool delivered = false;
    std::string failStage = "connect_timeout";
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

            if (!hb.serverTime.empty()) {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                SyncServerClock(hb.serverTime);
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
            if (pt.y >= 0 && pt.y < kTitleBarHeight && pt.x < (rc.right - 270)) {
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
    wc.lpszClassName = L"AegisWindowClass";
    RegisterClassExW(&wc);

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW | WS_EX_LAYERED,
        wc.lpszClassName,
        L"Aegis",
        WS_POPUP | WS_MINIMIZEBOX,
        (screenW - kWinWidth) / 2, (screenH - kWinHeight) / 2, kWinWidth, kWinHeight,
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
    auto lastHeartbeat = std::chrono::steady_clock::now();
    auto lastFrameTime = std::chrono::steady_clock::now();

    float winAlpha = 0.0f;
    float screenAlpha = 0.0f;
    float slideY = 12.0f;
    float visualProg = 0.0f;
    float visualLaunchProg = 0.0f;
    float visualUpdateProg = 0.0f;
    float authBtnHover = 0.0f;
    float launchBtnHover = 0.0f;
    float inputFocusAnim = 0.0f;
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
                        if (!hb.serverTime.empty()) {
                            std::lock_guard<std::mutex> lock(g_state.mtx);
                            SyncServerClock(hb.serverTime);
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

        // Animated Crimson Obsidian Backdrop (glows, subtle grid, floating embers)
        DrawAmbientBackdrop(dl, W, H, static_cast<float>(kTitleBarHeight), animTime);

        // Custom 48px Title Bar with animated crimson laser pulse line
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, static_cast<float>(kTitleBarHeight)), IM_COL32(13, 10, 15, 255));
        dl->AddLine(ImVec2(0, static_cast<float>(kTitleBarHeight)), ImVec2(W, static_cast<float>(kTitleBarHeight)), IM_COL32(239, 68, 68, 42));
        {
            float beamW = 190.0f;
            float beamX = std::fmod(animTime * 210.0f, W + beamW * 2.0f) - beamW;
            dl->PushClipRect(ImVec2(0, static_cast<float>(kTitleBarHeight) - 1.5f), ImVec2(W, static_cast<float>(kTitleBarHeight) + 1.5f), true);
            dl->AddRectFilledMultiColor(
                ImVec2(beamX, static_cast<float>(kTitleBarHeight) - 1.0f),
                ImVec2(beamX + beamW * 0.5f, static_cast<float>(kTitleBarHeight) + 1.0f),
                IM_COL32(244, 63, 94, 0), IM_COL32(248, 113, 113, 210),
                IM_COL32(248, 113, 113, 210), IM_COL32(244, 63, 94, 0));
            dl->AddRectFilledMultiColor(
                ImVec2(beamX + beamW * 0.5f, static_cast<float>(kTitleBarHeight) - 1.0f),
                ImVec2(beamX + beamW, static_cast<float>(kTitleBarHeight) + 1.0f),
                IM_COL32(248, 113, 113, 210), IM_COL32(244, 63, 94, 0),
                IM_COL32(244, 63, 94, 0), IM_COL32(248, 113, 113, 210));
            dl->PopClipRect();
        }
        DrawAegisLogo(dl, ImVec2(28.0f, 24.0f), 26.0f);

        ImGui::SetCursorPos(ImVec2(48, 14));
        ImGui::PushFont(g_fontSemi);
        ImGui::Text("AEGIS");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::PushFont(g_fontMono);
        ImGui::TextColored(ImVec4(0.95f, 0.44f, 0.52f, 0.90f), "v%s", g_state.loaderVersion.c_str());
        ImGui::PopFont();

        bool online = false, maint = false, loaded = false, auth = false, busy = false;
        bool launchSplash = false, launchOk = false, fadeClosing = false;
        bool loaderUpdating = false, loaderUpdateOk = false;
        float progress = 0.0f, launchProg = 0.0f, loaderUpdateProg = 0.0f;
        int ping = 0;
        std::string busyLabel, inlineErr, launchStage, loaderUpdateStage;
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
        }

        // Credentials die with the request that used them, and never survive a
        // live session. The worker raises the flag; the frame loop does the wipe
        // because these buffers belong to the text widgets.
        if (g_wipeCredentials.exchange(false) || auth) {
            SecureZeroMemory(g_passInput, sizeof(g_passInput));
            SecureZeroMemory(g_passConfirm, sizeof(g_passConfirm));
        }
        auto startupMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            frameNow - g_startupTime).count();
        bool showStartupSplash = (startupMs < 1150) && !loaderUpdating;

        // Smooth OS-level window fade-in & post-launch fade-out
        winAlpha = SmoothLerp(winAlpha, fadeClosing ? 0.0f : 1.0f, dt * (fadeClosing ? 6.5f : 8.5f));
        SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(std::min(255.0f, std::max(0.0f, winAlpha * 255.0f))), LWA_ALPHA);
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

        // Right-aligned live status chip in title bar with animated beacon halo
        ImVec2 chipMin(W - 265.0f, 11.0f);
        ImVec2 chipMax(W - 96.0f, 37.0f);
        dl->AddRectFilled(chipMin, chipMax, IM_COL32(22, 16, 24, 255), 13.0f);
        dl->AddRect(chipMin, chipMax, IM_COL32(244, 63, 94, 48), 13.0f);
        ImU32 dotCol = !loaded ? IM_COL32(140, 125, 135, 255)
                     : maint ? IM_COL32(239, 68, 68, 255)
                     : online ? IM_COL32(16, 185, 129, 255)
                              : IM_COL32(239, 68, 68, 255);
        if (loaded && online && !maint) {
            float haloA = 45.0f + 50.0f * std::sin(animTime * 4.2f);
            dl->AddCircleFilled(ImVec2(chipMin.x + 14.0f, 24.0f), 7.5f, IM_COL32(16, 185, 129, static_cast<int>(haloA)));
        } else if (loaded && (!online || maint)) {
            float haloA = 45.0f + 50.0f * std::sin(animTime * 5.0f);
            dl->AddCircleFilled(ImVec2(chipMin.x + 14.0f, 24.0f), 7.5f, IM_COL32(239, 68, 68, static_cast<int>(haloA)));
        }
        dl->AddCircleFilled(ImVec2(chipMin.x + 14.0f, 24.0f), 3.8f, dotCol);

        ImGui::SetCursorPos(ImVec2(chipMin.x + 24.0f, 15.0f));
        if (!loaded) ImGui::TextDisabled("Connecting...");
        else if (maint) ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "Maintenance");
        else if (online) ImGui::Text("Operational  %dms", ping);
        else ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "Offline | Retry");

        ImGui::SetCursorPos(chipMin);
        if (ImGui::InvisibleButton("##StatusChipBtn", ImVec2(chipMax.x - chipMin.x, chipMax.y - chipMin.y))) {
            StartServerStatusCheck();
        }

        // Minimize / Close buttons (with crimson hover on X)
        ImGui::SetCursorPos(ImVec2(W - 82.0f, 10.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.14f, 0.19f, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.24f, 0.18f, 0.24f, 0.95f));
        if (ImGui::Button("_", ImVec2(32, 28))) ShowWindow(hwnd, SW_MINIMIZE);
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0, 4);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.75f, 0.14f, 0.20f, 0.95f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.58f, 0.10f, 0.15f, 1.00f));
        if (ImGui::Button("X", ImVec2(32, 28))) running = false;
        ImGui::PopStyleColor(4);

        // Main Workspace (smooth cross-fade & slide transition)
        ImGui::SetCursorPos(ImVec2(28, static_cast<float>(kTitleBarHeight) + 22.0f + slideY));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, screenAlpha);
        ImGui::BeginChild("##MainArea", ImVec2(W - 56.0f, H - kTitleBarHeight - 40.0f), false, ImGuiWindowFlags_NoBackground);

        if (showStartupSplash || launchSplash || loaderUpdating) {
            // CENTERED ANIMATED LOADER SPLASH (Startup, Self-Update, or Post-Key Launch Splash)
            ImGui::SetCursorPos(ImVec2(162.0f, 44.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(32, 30));
            ImGui::BeginChild("##SplashCard", ImVec2(480.0f, 336.0f), true, ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();

            ImVec2 spPos = ImGui::GetWindowPos();
            ImVec2 spSize = ImGui::GetWindowSize();
            ImDrawList* sdl = ImGui::GetWindowDrawList();
            sdl->AddRectFilledMultiColor(
                spPos, ImVec2(spPos.x + spSize.x, spPos.y + 165.0f),
                IM_COL32(220, 38, 38, 28), IM_COL32(190, 18, 60, 22),
                IM_COL32(17, 14, 19, 0), IM_COL32(17, 14, 19, 0));
            DrawCardSpecular(sdl, spPos, spSize, animTime);

            bool splashGreen = loaderUpdating ? loaderUpdateOk : launchOk;
            ImVec2 logoCenter(spPos.x + 240.0f, spPos.y + 76.0f);
            DrawAnimatedHalo(sdl, logoCenter, 34.0f, animTime, splashGreen);
            DrawAegisLogo(sdl, logoCenter, 58.0f);

            ImGui::SetCursorPos(ImVec2(0.0f, 130.0f));
            const char* heading = loaderUpdating
                ? (loaderUpdateOk ? "Update Installed" : "Updating Aegis Loader")
                : (showStartupSplash
                    ? "AEGIS"
                    : (launchOk ? "Successfully Launched" : "Launching Software"));
            ImGui::PushFont(g_fontTitle);
            float hw = ImGui::CalcTextSize(heading).x;
            ImGui::SetCursorPosX((480.0f - hw) * 0.5f);
            if (splashGreen) ImGui::TextColored(ImVec4(0.16f, 0.84f, 0.56f, 1.0f), "%s", heading);
            else             ImGui::Text("%s", heading);
            ImGui::PopFont();

            ImGui::Spacing();
            const char* subText = loaderUpdating
                ? loaderUpdateStage.c_str()
                : (showStartupSplash
                    ? "Initializing hardware telemetry & key auth..."
                    : launchStage.c_str());
            float sw = ImGui::CalcTextSize(subText).x;
            ImGui::SetCursorPosX(std::max(24.0f, (480.0f - sw) * 0.5f));
            ImGui::TextDisabled("%s", subText);

            float barVal = loaderUpdating
                ? (loaderUpdateOk ? 1.0f : visualUpdateProg)
                : (showStartupSplash
                    ? EaseOutCubic(static_cast<float>(startupMs) / 1080.0f)
                    : (launchOk ? 1.0f : visualLaunchProg));
            DrawGradientProgressBar(sdl, ImVec2(spPos.x + 48.0f, spPos.y + 224.0f), ImVec2(384.0f, 10.0f), barVal, splashGreen, animTime);

            // Step indicator pills during Self-Update or Launch Splash
            if (loaderUpdating || launchSplash) {
                const char* updSteps[3] = { "1. Download", "2. Verify", "3. Restart" };
                const char* lchSteps[3] = { "1. Session", "2. Integrity", "3. Launch" };
                const float updThresh[3] = { 0.08f, 0.82f, 0.96f };
                const float lchThresh[3] = { 0.10f, 0.28f, 0.80f };
                const char* const* steps = loaderUpdating ? updSteps : lchSteps;
                const float* thresholds = loaderUpdating ? updThresh : lchThresh;
                float pillW = 112.0f;
                float startX = spPos.x + 48.0f;
                float pillY = spPos.y + 252.0f;
                for (int i = 0; i < 3; ++i) {
                    bool active = barVal >= thresholds[i];
                    ImVec2 pMin(startX + i * (pillW + 24.0f), pillY);
                    ImVec2 pMax(pMin.x + pillW, pillY + 26.0f);
                    sdl->AddRectFilled(pMin, pMax, active ? IM_COL32(48, 18, 26, 255) : IM_COL32(16, 13, 19, 255), 13.0f);
                    sdl->AddRect(pMin, pMax, active ? IM_COL32(244, 63, 94, 165) : IM_COL32(255, 255, 255, 22), 13.0f);
                    ImVec2 ts = ImGui::CalcTextSize(steps[i]);
                    sdl->AddText(ImVec2(pMin.x + (pillW - ts.x) * 0.5f, pMin.y + 5.0f),
                        active ? IM_COL32(255, 238, 240, 255) : IM_COL32(124, 115, 122, 255), steps[i]);
                }
            } else {
                ImGui::SetCursorPos(ImVec2(48.0f, 252.0f));
                ImGui::PushFont(g_fontMono);
                ImGui::TextDisabled("Aegis Loader v%s | Windows x64", g_state.loaderVersion.c_str());
                ImGui::PopFont();
            }

            ImGui::EndChild();
        } else if (!auth) {
            // MODERN 2-PANEL SPLIT SIGN-IN (CRIMSON OBSIDIAN)
            ImGui::BeginChild("##LoginLeft", ImVec2(276.0f, 430.0f), true, ImGuiWindowFlags_NoScrollbar);
            {
                ImVec2 lp = ImGui::GetWindowPos();
                ImVec2 ls = ImGui::GetWindowSize();
                ImDrawList* ldl = ImGui::GetWindowDrawList();
                ldl->AddRectFilledMultiColor(
                    lp, ImVec2(lp.x + ls.x, lp.y + 160.0f),
                    IM_COL32(220, 38, 38, 36), IM_COL32(190, 18, 60, 24),
                    IM_COL32(17, 14, 19, 0), IM_COL32(17, 14, 19, 0));
                DrawCardSpecular(ldl, lp, ls, animTime);

                ImVec2 shieldCenter(lp.x + 138.0f, lp.y + 78.0f);
                DrawAnimatedHalo(ldl, shieldCenter, 30.0f, animTime, false);
                DrawAegisLogo(ldl, shieldCenter, 50.0f);

                ImGui::SetCursorPos(ImVec2(0.0f, 126.0f));
                ImGui::PushFont(g_fontTitle);
                float aw = ImGui::CalcTextSize("AEGIS").x;
                ImGui::SetCursorPosX((276.0f - aw) * 0.5f);
                ImGui::Text("AEGIS");
                ImGui::PopFont();

                const char* sub = "Hardware-Locked Loader";
                float sw2 = ImGui::CalcTextSize(sub).x;
                ImGui::SetCursorPosX((276.0f - sw2) * 0.5f);
                ImGui::TextDisabled("%s", sub);

                ImGui::SetCursorPos(ImVec2(20.0f, 198.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.043f, 0.035f, 0.049f, 1.0f));
                ImGui::BeginChild("##StatusMini", ImVec2(236.0f, 114.0f), true, ImGuiWindowFlags_NoScrollbar);
                ImGui::SetCursorPos(ImVec2(14.0f, 12.0f));
                ImGui::TextDisabled("Cluster Status");
                {
                    ImVec2 sp = ImGui::GetCursorScreenPos();
                    ImU32 stCol = !loaded ? IM_COL32(128, 120, 126, 255)
                                : maint ? IM_COL32(239, 68, 68, 255)
                                : online ? IM_COL32(16, 185, 129, 255)
                                         : IM_COL32(239, 68, 68, 255);
                    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(sp.x + 19.0f, sp.y + 9.0f), 4.0f, stCol);
                }
                ImGui::SetCursorPosX(29.0f);
                if (!loaded) ImGui::TextDisabled("Connecting...");
                else if (maint) ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "Maintenance");
                else if (online) ImGui::TextColored(ImVec4(0.16f, 0.84f, 0.56f, 1.0f), "Online (%dms)", ping);
                else ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "Offline");

                ImGui::SetCursorPos(ImVec2(14.0f, 62.0f));
                ImGui::TextDisabled("Client Build");
                ImGui::SetCursorPosX(14.0f);
                ImGui::PushFont(g_fontMono);
                ImGui::Text("v%s | Win64", g_state.loaderVersion.c_str());
                ImGui::PopFont();
                ImGui::EndChild();
                ImGui::PopStyleColor();

                ImGui::SetCursorPos(ImVec2(20.0f, 326.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.043f, 0.035f, 0.049f, 1.0f));
                ImGui::BeginChild("##HwidMini", ImVec2(236.0f, 82.0f), true, ImGuiWindowFlags_NoScrollbar);
                ImGui::SetCursorPos(ImVec2(14.0f, 12.0f));
                ImGui::TextDisabled("Device HWID");
                ImGui::SetCursorPosX(14.0f);
                ImGui::PushFont(g_fontMono);
                ImGui::TextColored(ImVec4(0.96f, 0.52f, 0.58f, 1.0f), "%s...", g_state.hwid.substr(0, 20).c_str());
                ImGui::PopFont();
                ImGui::EndChild();
                ImGui::PopStyleColor();
            }
            ImGui::EndChild();

            ImGui::SameLine(0, 16);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28, 26));
            ImGui::BeginChild("##LoginRight", ImVec2(512.0f, 430.0f), true, ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();

            ImVec2 rp = ImGui::GetWindowPos();
            DrawCardSpecular(ImGui::GetWindowDrawList(), rp, ImGui::GetWindowSize(), animTime);

            // Enter submits from the card, but only when the card owns the
            // keyboard - otherwise a keystroke in a popup would launch a request.
            const bool enterPressed = !busy && !g_showServerConfig &&
                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                ImGui::IsKeyPressed(ImGuiKey_Enter, false);

            {
                // One card, two modes. Sign in, or create the account and its key
                // in the same breath - after which the dashboard is the next
                // screen, not another form.
                const bool registering = (g_authMode == 1);
                ImGui::PushFont(g_fontTitle);
                ImGui::Text(registering ? "Create account" : "Sign in");
                ImGui::PopFont();
                ImGui::TextDisabled(registering
                    ? "Account + license key. No email, no phone."
                    : "Use your Aegis account to continue.");

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                ImGui::PushFont(g_fontMono);
                ImGui::SetNextItemWidth(456.0f);
                ImGui::InputTextWithHint("##UserInput", "Username", g_userInput, sizeof(g_userInput));
                ImGui::SetNextItemWidth(456.0f);
                ImGui::InputTextWithHint("##PassInput", "Password", g_passInput, sizeof(g_passInput), ImGuiInputTextFlags_Password);
                if (registering) {
                    ImGui::SetNextItemWidth(456.0f);
                    ImGui::InputTextWithHint("##PassConfirm", "Confirm password", g_passConfirm, sizeof(g_passConfirm), ImGuiInputTextFlags_Password);

                    // The key is part of creating the account: the server binds it
                    // in the same request, so a bad key means no account exists.
                    ImGui::SetNextItemWidth(456.0f);
                    ImGui::InputTextWithHint("##RegKey", "License key (AEGIS-XXXX-XXXX-XXXX-XXXX)",
                                             g_regKeyInput, sizeof(g_regKeyInput));
                    bool keyFocused = ImGui::IsItemActive() || ImGui::IsItemHovered();
                    inputFocusAnim = SmoothLerp(inputFocusAnim, keyFocused ? 1.0f : 0.0f, dt * 12.0f);
                    if (inputFocusAnim > 0.02f) {
                        ImVec2 kp = ImGui::GetItemRectMin();
                        ImGui::GetWindowDrawList()->AddRect(
                            kp, ImVec2(kp.x + 456.0f, kp.y + 39.0f),
                            IM_COL32(239, 68, 68, static_cast<int>(205.0f * inputFocusAnim)), 8.0f, 0, 1.6f);
                    }
                }
                ImGui::PopFont();

                if (!inlineErr.empty()) {
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.24f, 0.07f, 0.09f, 0.92f));
                    ImGui::BeginChild("##ErrBox", ImVec2(-1, 40.0f), true, ImGuiWindowFlags_NoScrollbar);
                    ImGui::SetCursorPos(ImVec2(14, 10));
                    ImGui::TextColored(ImVec4(0.99f, 0.55f, 0.55f, 1.0f), "%s", inlineErr.c_str());
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                } else {
                    ImGui::Dummy(ImVec2(0, 12.0f));
                }

                ImGui::Spacing();
                if (busy) {
                    ImGui::Text("%s", busyLabel.c_str());
                    ImVec2 barPos = ImGui::GetCursorScreenPos();
                    DrawGradientProgressBar(ImGui::GetWindowDrawList(), barPos, ImVec2(456.0f, 9.0f), visualProg, false, animTime);
                    ImGui::Dummy(ImVec2(456.0f, 14.0f));
                } else {
                    const char* cta = registering ? "Create Account & Activate" : "Sign In & Continue";
                    const bool clicked = DrawGradientButton("##AuthBtn", cta, ImVec2(456.0f, 44.0f), authBtnHover, animTime, dt);
                    if (clicked || enterPressed) {
                        if (registering) StartAccountRegister();
                        else             StartAccountSignIn();
                    }
                }

                ImGui::Spacing();
                ImGui::TextDisabled(registering ? "Already have an account?" : "No account yet?");
                ImGui::SameLine(0, 6);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.09f, 0.12f, 0.65f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.42f, 0.48f, 1.0f));
                if (ImGui::SmallButton(registering ? "Sign in" : "Create one") && !busy) {
                    g_authMode = registering ? 0 : 1;
                    SecureZeroMemory(g_passInput, sizeof(g_passInput));
                    SecureZeroMemory(g_passConfirm, sizeof(g_passConfirm));
                    SecureZeroMemory(g_regKeyInput, sizeof(g_regKeyInput));
                    std::lock_guard<std::mutex> lock(g_state.mtx);
                    g_state.inlineError.clear();
                }
                ImGui::PopStyleColor(4);
            }

            ImGui::Spacing();
#ifdef NDEBUG
            ImGui::TextDisabled("Transport: TLS 1.3 + ECDSA P-256 Verified");
#else
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.09f, 0.12f, 0.65f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            if (ImGui::SmallButton(g_showServerConfig ? "Hide Server Settings" : "Server Settings")) {
                g_showServerConfig = !g_showServerConfig;
            }
            ImGui::PopStyleColor(3);
            if (g_showServerConfig) {
                ImGui::SetNextItemWidth(350.0f);
                ImGui::InputText("##SrvUrl", g_serverUrlInput, sizeof(g_serverUrlInput));
                ImGui::SameLine(0, 8);
                if (ImGui::Button("Save", ImVec2(98.0f, 0))) {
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

            ImGui::EndChild();
        } else {
            // AUTHENTICATED 2-COLUMN DASHBOARD (CRIMSON OBSIDIAN)
            std::string uname, tier, prodName, expStr, instVer;
            std::wstring instPath;
            bool isLife = false;
            long long srvOffset = 0;
            aegis::ReleaseInfo rel;
            {
                std::lock_guard<std::mutex> lock(g_state.mtx);
                uname = g_state.username;
                tier = g_state.tier;
                prodName = g_state.productName;
                expStr = g_state.expiresAt;
                isLife = g_state.lifetime;
                srvOffset = g_state.serverTimeOffsetSec;
                instVer = g_state.installedVersion;
                instPath = g_state.installedFilePath;
                rel = g_state.latestRelease;
            }

            // Left Column: Account, HWID & Launch Controls
            ImGui::BeginChild("##LeftCol", ImVec2(370.0f, 438.0f), false, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20, 14));
            ImGui::BeginChild("##SubCard", ImVec2(370.0f, 274.0f), true, ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();
            {
                ImVec2 scPos = ImGui::GetWindowPos();
                ImVec2 scSize = ImGui::GetWindowSize();
                ImDrawList* scDl = ImGui::GetWindowDrawList();
                scDl->AddRectFilledMultiColor(
                    scPos, ImVec2(scPos.x + scSize.x, scPos.y + 72.0f),
                    IM_COL32(220, 38, 38, 20), IM_COL32(159, 18, 57, 10),
                    IM_COL32(17, 14, 19, 0), IM_COL32(17, 14, 19, 0));
                DrawCardSpecular(scDl, scPos, scSize, animTime);
            }
            ImGui::PushFont(g_fontSemi);
            ImGui::Text("ACTIVE LICENSE");
            ImGui::PopFont();
            ImGui::SameLine(272.0f);
            {
                float badgePulse = 0.72f + 0.28f * std::sin(animTime * 3.0f);
                ImGui::TextColored(ImVec4(0.10f, 0.84f * badgePulse + 0.10f, 0.56f, 1.0f), "VERIFIED");
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextDisabled("Software & Tier");
            ImGui::PushFont(g_fontSemi);
            ImGui::Text("%s | %s", prodName.empty() ? "Aegis Suite" : prodName.c_str(), tier.c_str());
            ImGui::PopFont();

            ImGui::Spacing();
            ImGui::TextDisabled("Key Expiry Date");
            ImVec4 expCol{};
            std::string expLabel = FormatExpiryText(expStr, isLife, srvOffset, expCol);
            ImGui::PushFont(g_fontSemi);
            ImGui::TextColored(expCol, "%s", expLabel.c_str());
            ImGui::PopFont();

            ImGui::Spacing();
            ImGui::TextDisabled("Bound Hardware ID");
            ImGui::PushFont(g_fontMono);
            ImGui::TextColored(ImVec4(0.96f, 0.52f, 0.58f, 1.0f), "%s...", g_state.hwid.substr(0, 25).c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.08f, 0.11f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.45f, 0.12f, 0.18f, 1.0f));
            if (ImGui::SmallButton("Copy")) {
                ImGui::SetClipboardText(g_state.hwid.c_str());
                PushToast("HWID copied.", 1);
            }
            ImGui::PopStyleColor(2);
            ImGui::EndChild();

            ImGui::Spacing();

            // Action Buttons (Crimson->Rose Sheen CTA)
            if (!busy) {
                // The account's saved settings are pulled right after sign-in. The
                // product reads rosesp.ini once, at start, so letting a launch slip
                // through mid-restore would start it on last machine's settings.
                const bool cloudSyncing = g_cloudBusy.load();
                if (cloudSyncing) ImGui::BeginDisabled();
                const char* ctaLabel = rel.available ? "Download Update & Launch" : "Load & Launch Software";
                if (DrawGradientButton("##LaunchBtn", ctaLabel, ImVec2(370.0f, 46.0f), launchBtnHover, animTime, dt)) {
                    StartLaunchSequence();
                }
                if (cloudSyncing) {
                    ImGui::EndDisabled();
                    ImGui::TextDisabled("Restoring your saved settings...");
                }

                if (!inlineErr.empty()) {
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.24f, 0.07f, 0.09f, 0.92f));
                    ImGui::BeginChild("##DashErrBox", ImVec2(370.0f, 38.0f), true, ImGuiWindowFlags_NoScrollbar);
                    ImGui::SetCursorPos(ImVec2(12.0f, 9.0f));
                    ImGui::TextColored(ImVec4(0.99f, 0.55f, 0.55f, 1.0f), "%s", inlineErr.c_str());
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                }

                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.11f, 0.06f, 0.08f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.09f, 0.12f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.32f, 0.11f, 0.15f, 1.0f));
                if (ImGui::Button("Sign Out", ImVec2(370.0f, 34.0f))) {
                    PerformLogout(true);
                    PushToast("Signed out.", 0);
                }
                ImGui::PopStyleColor(3);

                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.09f, 0.07f, 0.10f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.10f, 0.14f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.28f, 0.12f, 0.17f, 1.0f));
                if (ImGui::Button("Cloud Configuration", ImVec2(370.0f, 30.0f))) {
                    ImGui::OpenPopup("##CloudConfigPopup");
                }
                ImGui::PopStyleColor(3);

                // Opened and declared in the same parent so the popup inherits
                // the ID stack of the column it was launched from.
                ImGui::SetNextWindowSize(ImVec2(340.0f, 0.0f), ImGuiCond_Appearing);
                if (ImGui::BeginPopupModal("##CloudConfigPopup", nullptr,
                                           ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize)) {
                    ImGui::PushFont(g_fontSemi);
                    ImGui::Text("ACCOUNT SETTINGS");
                    ImGui::PopFont();
                    ImGui::TextDisabled("Saved to your account, restored on any PC.");
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    std::string cloudMsg, cloudAt;
                    {
                        std::lock_guard<std::mutex> lock(g_state.mtx);
                        cloudMsg = g_state.cloudMessage;
                        cloudAt = g_state.cloudUpdatedAt;
                    }
                    ImGui::TextWrapped("%s", cloudMsg.c_str());
                    if (!cloudAt.empty()) {
                        ImGui::Spacing();
                        ImGui::TextDisabled("Last cloud save: %s", cloudAt.c_str());
                    }
                    ImGui::Spacing();

                    const bool cloudBusyNow = g_cloudBusy.load();
                    if (cloudBusyNow) ImGui::BeginDisabled();
                    if (ImGui::Button("Save Configuration", ImVec2(300.0f, 32.0f))) {
                        StartCloudConfigTask(CloudConfigOp::Save);
                    }
                    if (ImGui::Button("Load Configuration", ImVec2(300.0f, 32.0f))) {
                        StartCloudConfigTask(CloudConfigOp::Load);
                    }
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.07f, 0.10f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.46f, 0.11f, 0.16f, 1.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.56f, 0.14f, 0.20f, 1.0f));
                    if (ImGui::Button("Reset to Default", ImVec2(300.0f, 30.0f))) {
                        StartCloudConfigTask(CloudConfigOp::Reset);
                    }
                    ImGui::PopStyleColor(3);
                    if (cloudBusyNow) ImGui::EndDisabled();

                    ImGui::Spacing();
                    if (ImGui::Button("Close", ImVec2(300.0f, 28.0f))) {
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndPopup();
                }
            } else {
                ImGui::Text("%s", busyLabel.c_str());
                ImVec2 dashBarPos = ImGui::GetCursorScreenPos();
                DrawGradientProgressBar(ImGui::GetWindowDrawList(), dashBarPos, ImVec2(370.0f, 10.0f), visualProg, false, animTime);
                ImGui::Dummy(ImVec2(370.0f, 14.0f));
            }

            ImGui::EndChild();

            ImGui::SameLine(0, 18);

            // Right Column: App Features & Release Manifest
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20, 14));
            ImGui::BeginChild("##ReleaseCard", ImVec2(416.0f, 424.0f), true, ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleVar();
            {
                ImVec2 rcPos = ImGui::GetWindowPos();
                ImVec2 rcSize = ImGui::GetWindowSize();
                ImDrawList* rcDl = ImGui::GetWindowDrawList();
                rcDl->AddRectFilledMultiColor(
                    rcPos, ImVec2(rcPos.x + rcSize.x, rcPos.y + 72.0f),
                    IM_COL32(220, 38, 38, 20), IM_COL32(159, 18, 57, 10),
                    IM_COL32(17, 14, 19, 0), IM_COL32(17, 14, 19, 0));
                DrawCardSpecular(rcDl, rcPos, rcSize, animTime);
            }

            ImGui::PushFont(g_fontSemi);
            ImGui::Text("INCLUDED FEATURES & RELEASE");
            ImGui::PopFont();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextDisabled("App Features");
            auto DrawFeatureRow = [&](const char* label, int idx) {
                ImVec2 p = ImGui::GetCursorScreenPos();
                float pulse = 0.65f + 0.35f * std::sin(animTime * 2.8f - static_cast<float>(idx) * 0.7f);
                ImDrawList* rdl = ImGui::GetWindowDrawList();
                rdl->AddCircleFilled(ImVec2(p.x + 5.0f, p.y + 9.0f), 5.6f, IM_COL32(239, 68, 68, static_cast<int>(55.0f * pulse)));
                rdl->AddCircleFilled(ImVec2(p.x + 5.0f, p.y + 9.0f), 3.0f, IM_COL32(244, 63, 94, 255));
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16.0f);
                ImGui::Text("%s", label);
            };
            DrawFeatureRow("Aimbot, FOV Cone & Trigger Suite", 0);
            DrawFeatureRow("Player / Vehicle ESP, Skeleton & 2D Radar", 1);
            DrawFeatureRow("Stream-Proof Overlay & Capture Exclusion", 2);
            DrawFeatureRow("HWID Lock & SHA-256 Verified Updates", 3);

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextDisabled("Installed: v%s   |   Server: v%s (%s)",
                instVer.c_str(),
                rel.version.empty() ? "none" : rel.version.c_str(),
                rel.channel.empty() ? "stable" : rel.channel.c_str());

            if (rel.available) {
                ImGui::TextColored(
                    rel.mandatory ? ImVec4(0.98f, 0.45f, 0.45f, 1.0f) : ImVec4(0.98f, 0.52f, 0.58f, 1.0f),
                    rel.mandatory ? "Mandatory update required before launch." : "Update ready for SHA-256 download.");
            } else {
                ImGui::TextColored(ImVec4(0.16f, 0.84f, 0.56f, 1.0f), "Integrity verified | Up to date.");
            }

            ImGui::Spacing();
            ImGui::TextDisabled("Changelog");
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.043f, 0.035f, 0.047f, 1.0f));
            ImGui::BeginChild("##ChangelogScroll", ImVec2(-1, 88.0f), true);
            ImGui::TextWrapped("%s", rel.changelog.empty() ? "No release notes provided." : rel.changelog.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();

            if (!rel.sha256.empty()) {
                ImGui::Spacing();
                ImGui::PushFont(g_fontMono);
                ImGui::TextDisabled("SHA-256: %s...", rel.sha256.substr(0, 28).c_str());
                ImGui::PopFont();
            }

            ImGui::EndChild();
        }

        ImGui::EndChild();
        ImGui::PopStyleVar(); // Alpha

        // Animated Bottom-Right Toast Notifications (unobstructed, smooth slide-in & fade-out)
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
            float yOff = H - 54.0f;
            for (const auto& t : g_state.toasts) {
                float ageMs = static_cast<float>(std::chrono::duration_cast<std::chrono::milliseconds>(now - t.created).count());
                float inT = EaseOutCubic(std::min(1.0f, ageMs / 260.0f));
                float outAlpha = ageMs > 3600.0f ? std::max(0.0f, 1.0f - (ageMs - 3600.0f) / 400.0f) : 1.0f;
                float alphaScale = outAlpha * inT;
                float slideOffset = (1.0f - inT) * 32.0f;
                int bgA = static_cast<int>(246.0f * alphaScale);
                int fgA = static_cast<int>(255.0f * alphaScale);

                ImU32 accent = t.level == 1 ? IM_COL32(16, 185, 129, fgA)
                             : t.level == 2 ? IM_COL32(239, 68, 68, fgA)
                                            : IM_COL32(244, 63, 94, fgA);
                float toastW = std::max(338.0f, std::min(540.0f, ImGui::CalcTextSize(t.message.c_str()).x + 36.0f));
                ImVec2 boxMin(W - 18.0f - toastW + slideOffset, yOff);
                ImVec2 boxMax(W - 18.0f + slideOffset, yOff + 38.0f);
                fgDl->AddRectFilled(boxMin, boxMax, IM_COL32(20, 15, 22, bgA), 8.0f);
                fgDl->AddRect(boxMin, boxMax, IM_COL32(244, 63, 94, static_cast<int>(48.0f * alphaScale)), 8.0f);
                fgDl->AddRectFilled(boxMin, ImVec2(boxMin.x + 4.0f, boxMax.y), accent, 2.0f);
                fgDl->AddText(ImVec2(boxMin.x + 14.0f, boxMin.y + 10.0f), IM_COL32(252, 246, 248, fgA), t.message.c_str());
                yOff -= 46.0f;
            }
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
    return 0;
}
