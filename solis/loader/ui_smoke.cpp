// loader/ui_smoke.cpp â€” offscreen renderer for the Solis deck.
//
// Not shipped. It builds the same loader_ui.hpp against the same imgui, feeds
// it synthetic states (activation, restoring, retrying, dashboard, settings,
// activity) and writes one BMP per state. That is how layout regressions get
// caught without a license key and without a UAC prompt:
//
//   .\build-ui-test.ps1
//
// ImGui's contract checks are live in this build (no NDEBUG), so a widget tree
// that breaks Begin/End pairing aborts here instead of shipping.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <d3d11.h>
#include <windows.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include "antitamper.hpp"
#include "loader_config.hpp"
#include "rosesp_logic.hpp"
#include "loader_state.hpp"
#include "loader_ui.hpp"
#include "solis_logo.hpp"
#include "solis_wordmark.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

// The deck opens at 760x500 and WM_GETMINMAXINFO stops it at 620x420. Every
// state is rendered at the first size; the two shells also get the second.
constexpr int kW = 760;
constexpr int kH = 500;
constexpr int kMinW = 620;
constexpr int kMinH = 420;

// The deck eases every transition against ImGui's frame delta. A headless loop
// renders far faster than 60 fps, so the real delta would be ~1 ms and a 16 %
// per-frame ease would never settle before the screenshot. Pinning the delta to
// 1/60 makes each state settle exactly as it does on a live deck.
constexpr float kFixedDt = 1.0f / 60.0f;

// 30 frames at the pinned delta is ~0.5 s of animation: the page fade, the
// hover lerps and the layout cursor animation are all finished by then.
constexpr int kSettleFrames = 30;

int g_w = kW;
int g_h = kH;

ID3D11Device *g_dev = nullptr;
ID3D11DeviceContext *g_ctx = nullptr;
IDXGISwapChain *g_swap = nullptr;
ID3D11RenderTargetView *g_rtv = nullptr;
HWND g_hwnd = nullptr;

LRESULT WINAPI WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  return DefWindowProcW(h, m, w, l);
}

bool CreateBackBufferView() {
  ID3D11Texture2D *back = nullptr;
  if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
    return false;
  g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
  back->Release();
  return g_rtv != nullptr;
}

bool InitD3D(HWND hwnd) {
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferCount = 2;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.BufferDesc.Width = static_cast<UINT>(g_w);
  sd.BufferDesc.Height = static_cast<UINT>(g_h);
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = hwnd;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

  D3D_FEATURE_LEVEL lvl{};
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0,
                                      D3D_FEATURE_LEVEL_10_0};
  if (FAILED(D3D11CreateDeviceAndSwapChain(
          nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
          D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &lvl, &g_ctx)))
    return false;

  return CreateBackBufferView();
}

// Swapchain resize, which is exactly what loader.cpp's WM_SIZE handler does.
// The window itself has to move too: ImGui_ImplWin32_NewFrame rewrites
// io.DisplaySize from the real client rect every frame, so a surface resize with
// a 760x500 window would have the deck lay itself out for 760 and get clipped.
void ResizeSurface(int w, int h) {
  SetWindowPos(g_hwnd, nullptr, 0, 0, w, h,
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  if (g_rtv) {
    g_rtv->Release();
    g_rtv = nullptr;
  }
  g_w = w;
  g_h = h;
  g_swap->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h),
                        DXGI_FORMAT_UNKNOWN, 0);
  CreateBackBufferView();
  ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
}

void WriteBmp(const char *path, const std::vector<unsigned char> &bgra) {
  BITMAPFILEHEADER fh{};
  BITMAPINFOHEADER ih{};
  ih.biSize = sizeof(ih);
  ih.biWidth = g_w;
  ih.biHeight = -g_h; // negative: top-down, which is the D3D row order
  ih.biPlanes = 1;
  ih.biBitCount = 32;
  ih.biCompression = BI_RGB;
  ih.biSizeImage = static_cast<DWORD>(bgra.size());
  fh.bfType = 0x4D42;
  fh.bfOffBits = sizeof(fh) + sizeof(ih);
  fh.bfSize = fh.bfOffBits + static_cast<DWORD>(bgra.size());

  FILE *f = nullptr;
  if (fopen_s(&f, path, "wb") != 0 || !f)
    return;
  std::fwrite(&fh, sizeof(fh), 1, f);
  std::fwrite(&ih, sizeof(ih), 1, f);
  std::fwrite(bgra.data(), 1, bgra.size(), f);
  std::fclose(f);
}

void CaptureFrame(const char *path) {
  ID3D11Texture2D *back = nullptr;
  if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
    return;

  D3D11_TEXTURE2D_DESC desc{};
  back->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;

  ID3D11Texture2D *staging = nullptr;
  if (FAILED(g_dev->CreateTexture2D(&desc, nullptr, &staging)) || !staging) {
    back->Release();
    return;
  }
  g_ctx->CopyResource(staging, back);

  D3D11_MAPPED_SUBRESOURCE map{};
  std::vector<unsigned char> pixels(static_cast<size_t>(g_w) * g_h * 4, 0);
  if (SUCCEEDED(g_ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
    for (int y = 0; y < g_h; ++y) {
      const unsigned char *src =
          static_cast<const unsigned char *>(map.pData) + y * map.RowPitch;
      std::memcpy(pixels.data() + static_cast<size_t>(y) * g_w * 4, src,
                  static_cast<size_t>(g_w) * 4);
    }
    g_ctx->Unmap(staging, 0);
  }
  staging->Release();
  back->Release();

  // Force the alpha channel opaque and reorder to the BMP's B,G,R byte order:
  // the swapchain is R8G8B8A8, so a straight copy reads as an orange-shifted
  // image in every viewer that trusts BI_RGB.
  for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
    const unsigned char r = pixels[i];
    pixels[i] = pixels[i + 2];
    pixels[i + 2] = r;
    pixels[i + 3] = 0xFF;
  }

  WriteBmp(path, pixels);
}

solis::Snapshot BaseSnapshot() {
  solis::Snapshot v;
  v.hwid = "S-1-5-21-4062584120-2205314813-3062760173-1001";
  v.licenseKey = "SLS-****-****-****-B186";
  v.expiryUnix = static_cast<int64_t>(time(nullptr)) + 86400ll * 27;
  v.holder = "killywilly";
  v.appVersion = "1.0.1";
  v.latestVersion = "1.0.1";
  v.gameRunning = true;
  v.authed = true;
  v.payloadVerified = true;
  v.savedKey = true;
  v.progress = 0.42f;
  return v;
}

// The deck must print the same string the dashboard's fmtDur prints for the same
// remaining seconds. Every case here is a shape the dashboard actually emits.
int CheckExpiryFormats() {
  int failed = 0;
  const int64_t now = static_cast<int64_t>(time(nullptr));
  auto expect = [&](int64_t in, const char *want) {
    const std::string got = lui::detail::Expiry(now + in, 0);
    if (got != want) {
      std::printf("FAIL expiry %lld -> \"%s\", wanted \"%s\"\n",
                  static_cast<long long>(in), got.c_str(), want);
      ++failed;
    }
  };
  // Lifetime is the sentinel expiry 0, not "now": a licence with no end date
  // stores 0 in the dashboard and must read the same here.
  if (lui::detail::Expiry(0, 0) != "Lifetime") {
    std::printf("FAIL expiry 0 -> \"%s\", wanted \"Lifetime\"\n",
                lui::detail::Expiry(0, 0).c_str());
    ++failed;
  }
  expect(0, "Expired");
  expect(-60, "Expired");
  expect(27 * 60 + 30, "27m");          // the reported bug: used to print "0h"
  expect(45, "0m");                     // under a minute, dashboard prints 0m
  expect(3661 + 30, "1h 1m");
  expect(3600 + 30, "1h");
  expect(86400 + 3661 + 30, "1d 1h");
  expect(86400 + 30, "1d");
  expect(86400ll * 27 + 30, "27d");

  // A skew must move the answer exactly like a later clock would.
  const std::string skewed = lui::detail::Expiry(now + 27 * 60 + 30 + 120, 120);
  if (skewed != "27m") {
    std::printf("FAIL expiry skew -> \"%s\", wanted \"27m\"\n", skewed.c_str());
    ++failed;
  }
  return failed;
}

// Key masking is the only thing standing between a shoulder-surfer and a live
// licence, and it runs on every successful activation. Checked here rather than
// discovered in a screenshot.
int CheckKeyMasking() {
  int failed = 0;
  auto expect = [&](const std::string &in, const char *want) {
    const std::string got = lui::detail::MaskKey(in);
    if (got != want) {
      std::printf("FAIL mask \"%s\" -> \"%s\", wanted \"%s\"\n", in.c_str(),
                  got.c_str(), want);
      ++failed;
    }
  };
  expect("SLS-7C41-90AE-2DD3-B186", "SLS-****-****-****-B186");
  expect("", "");
  expect("ABCD", "****");
  expect("AB12", "****");
  expect("ABCDEFGH", "AB****GH");
  expect("SLS-7C41-B186", "SLS-****-B186");
  return failed;
}

// The anti-tamper layer hides its needles behind a compile-time XOR. If the key
// and the index fold ever disagree, the checks silently stop matching anything â€”
// a failure that looks exactly like a clean machine. Decoded here so the layer
// cannot rot without the smoke run saying so.
int CheckAntiTamperStrings() {
  int failed = 0;
  {
    SOLIS_STR(kFrida, "frida");
    const std::string plain = kFrida.Decode();
    if (plain != "frida") {
      std::printf("FAIL xor decode -> \"%s\"\n", plain.c_str());
      ++failed;
    }
    // The stored bytes must not contain the plaintext, or the encoding is a no-op.
    if (std::string(kFrida.bytes, kFrida.bytes + 5) == std::string("frida")) {
      std::printf("FAIL xor stored plaintext in the binary\n");
      ++failed;
    }
  }
  {
    SOLIS_STR(kPath, "/api/tamper");
    if (kPath.Decode() != "/api/tamper") {
      std::printf("FAIL xor decode path -> \"%s\"\n", kPath.Decode().c_str());
      ++failed;
    }
  }
  // FNV must be stable and order-sensitive, otherwise the .text guard cannot see
  // a patch that swaps two bytes.
  const char a[] = "abcd", b[] = "abdc";
  if (solis::at::Fnv1a(a, 4) == solis::at::Fnv1a(b, 4)) {
    std::printf("FAIL fnv1a is order-insensitive\n");
    ++failed;
  }
  return failed;
}

// The response is destructive, so its policy is checked rather than trusted:
// a bare debugger must never blue-screen a dev box, and a cleared code patch must.
int CheckTamperPolicy() {
  int failed = 0;
  using solis::at::Finding;
  using solis::at::Response;
  const Response bc = solis::at::ParseResponse("bugcheck");
  const Response sd = solis::at::ParseResponse("shutdown");
  if (bc != Response::Bugcheck || sd != Response::Shutdown ||
      solis::at::ParseResponse("none") != Response::None ||
      solis::at::ParseResponse(nullptr) != Response::None) {
    std::printf("FAIL tamper policy parse\n");
    ++failed;
  }
  if (solis::at::ForFindings({}, bc, false) != Response::None) {
    std::printf("FAIL clean scan produced a response\n");
    ++failed;
  }
  if (solis::at::ForFindings({{"debugger", "d", true}}, bc, false) != Response::Exit) {
    std::printf("FAIL debugger-only should exit, not bugcheck\n");
    ++failed;
  }
  if (solis::at::ForFindings({{"debugger", "d", true}}, bc, true) != Response::Bugcheck) {
    std::printf("FAIL debugger with bugcheck-on-debugger was downgraded\n");
    ++failed;
  }
  if (solis::at::ForFindings({{"text_patch", "p", true}}, bc, false) != Response::Bugcheck) {
    std::printf("FAIL code patch did not earn the configured response\n");
    ++failed;
  }
  if (solis::at::ForFindings({{"module", "frida", true}}, sd, false) != Response::Shutdown) {
    std::printf("FAIL module finding ignored the shutdown policy\n");
    ++failed;
  }
  // Reverse-engineering tools: punished by default, demoted to a plain exit when
  // the knob is off â€” the IDA-open-on-another-project case.
  if (solis::at::ForFindings({{"re_tool", "ida64.exe", true}}, bc, false, true) !=
      Response::Bugcheck) {
    std::printf("FAIL re_tool did not earn the configured response\n");
    ++failed;
  }
  if (solis::at::ForFindings({{"re_tool", "ida64.exe", true}}, bc, false, false) !=
      Response::Exit) {
    std::printf("FAIL re_tool ignored kBugcheckOnReTools=false\n");
    ++failed;
  }
  // A hard signal outranks the demotion: a debugger beside a live code patch is
  // still a patch, and still earns the policy.
  if (solis::at::ForFindings({{"re_tool", "x64dbg.exe", true},
                              {"text_patch", "p", true}},
                             bc, false, false) != Response::Bugcheck) {
    std::printf("FAIL hard signal was demoted by a re_tool setting\n");
    ++failed;
  }
  return failed;
}

// FPS Boost used to shorten the skeleton read distance, which is what left a
// skeleton standing where its owner used to be. The replacement is a per-frame
// read budget: bounded, wider while aiming, never zero when there is work.
int CheckSkelReadBudget() {
  int failed = 0;
  using rosesp_logic::ComputeSkelReadBudget;

  if (ComputeSkelReadBudget(false, false, false, 0) != 0) {
    std::printf("FAIL budget with no candidates\n");
    ++failed;
  }
  if (ComputeSkelReadBudget(false, false, false, 100) > 32) {
    std::printf("FAIL unboosted budget above the cap\n");
    ++failed;
  }
  const int plain = ComputeSkelReadBudget(false, false, false, 100);
  const int boosted = ComputeSkelReadBudget(true, true, false, 100);
  const int aiming = ComputeSkelReadBudget(true, true, true, 100);
  if (!(boosted <= plain)) {
    std::printf("FAIL boost raised the budget\n");
    ++failed;
  }
  if (!(aiming >= boosted) || aiming == 0) {
    std::printf("FAIL aiming did not widen the budget\n");
    ++failed;
  }
  if (ComputeSkelReadBudget(true, true, false, 3) != 3) {
    std::printf("FAIL budget exceeded the candidate count\n");
    ++failed;
  }
  // The retirement window has to outlive the 90 ms last-pose fallback or every
  // animation hiccup would blank the skeleton, and stay short enough that nobody
  // sees a body a third of a second behind.
  if (!(rosesp_logic::kSkelPoseMaxAgeMs > 90 &&
        rosesp_logic::kSkelPoseMaxAgeMs <= 500)) {
    std::printf("FAIL skeleton pose age window out of range\n");
    ++failed;
  }
  // The python-state cadence is a performance knob, and a wrong value is silent:
  // too short and it costs what it was meant to save, too long and health bars
  // lag a hit.
  if (!(rosesp_logic::kPyStateRefreshMs >= 50 &&
        rosesp_logic::kPyStateRefreshMs <= 500)) {
    std::printf("FAIL python-state refresh cadence out of range\n");
    ++failed;
  }
  return failed;
}

// The rail card in the cheat menu is 170 px wide with a 52 px text inset, and it
// has to hold the Discord tag on one line and the countdown on the next. The
// countdown is fixed width by construction; a tag is not. Measured with real
// glyphs, so it runs after the ImGui context exists.
int CheckRailCardGeometry() {
  int failed = 0;
  const float budget = 170.0f - 52.0f - 4.0f;
  const char *samples[] = {"13d 04:12:33", "365d 23:59:59", "04:12:33",
                           "killywilly", "ros.legacy"};
  for (const char *s : samples) {
    const float w = ImGui::CalcTextSize(s).x;
    if (w > budget) {
      std::printf("FAIL rail card clip: \"%s\" is %.1f px, budget %.1f\n", s, w,
                  budget);
      ++failed;
    }
  }
  return failed;
}

// The two defaults the product promises: the key is remembered, and the loader
// closes once the client is injected. A file stamped by a build that saved both
// as 0 must be repaired on load, not left unchecked.
int CheckSettingsMigration() {
  int failed = 0;
  wchar_t dir[MAX_PATH]{};
  if (GetTempPathW(MAX_PATH, dir) == 0)
    return 1;
  const std::wstring path = std::wstring(dir) + L"\\solis_settings_test.cfg";

  const char *stale = "# Solis loader settings\n"
                      "settings_version=3\n"
                      "remember_key=0\n"
                      "auto_launch=1\n"
                      "close_on_launch=0\n"
                      "always_on_top=0\n"
                      "win_x=120\n"
                      "win_y=90\n"
                      "win_w=880\n"
                      "win_h=560\n";
  FILE *f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f)
    return 1;
  std::fwrite(stale, 1, std::strlen(stale), f);
  std::fclose(f);

  solis::Settings s;
  solis::LoadSettings(path, s);
  solis::MigrateSettings(path, s);

  if (!s.rememberKey) {
    std::printf("FAIL migration left rememberKey off\n");
    ++failed;
  }
  if (!s.closeOnLaunch) {
    std::printf("FAIL migration left closeOnLaunch off\n");
    ++failed;
  }
  if (s.winX != 120 || s.winY != 90 || s.winW != 880 || s.winH != 560) {
    std::printf("FAIL migration dropped the window rectangle\n");
    ++failed;
  }
  // The rewrite has to carry the new stamp, or the repair runs on every start.
  solis::Settings again;
  solis::LoadSettings(path, again);
  if (again.version != solis::kSettingsVersion) {
    std::printf("FAIL migration did not stamp version %d\n",
                solis::kSettingsVersion);
    ++failed;
  }
  DeleteFileW(path.c_str());
  return failed;
}

// The redeem gate depends on the loader telling two kinds of refusal apart: a key
// the server rejected outright (drop the saved copy) and an unclaimed key that
// becomes valid after /redeem (keep it). The server text is the contract, so the
// match has to survive case, surrounding words, and trailing punctuation.
int CheckSoftAuthRefusal() {
  int failed = 0;
  const char *soft[] = {
      "Not redeemed - run /redeem in the Solis Discord, then sign in again",
      "not redeemed",
      "NOT REDEEMED",
      "Key was not redeemed yet.",
  };
  for (const char *m : soft) {
    if (!solis::IsSoftAuthRefusal(m)) {
      std::printf("FAIL soft refusal missed: %s\n", m);
      ++failed;
    }
  }
  const char *hard[] = {
      "Invalid license key",
      "License has expired",
      "License banned",
      "HWID mismatch â€” ask admin for an HWID reset",
      "",
  };
  for (const char *m : hard) {
    if (solis::IsSoftAuthRefusal(m)) {
      std::printf("FAIL hard refusal classified as soft: %s\n", m);
      ++failed;
    }
  }
  return failed;
}

// Field binding for the offscreen deck. Real string, because the deck binds
// std::string - a fixed char buffer would not compile against it and a filled-in
// one is the only way to screenshot the activation form at its real extent.
std::string g_key = "SLS-7C41-90AE-2DD3-B186";

void RenderState(const char *path, int tab, const solis::Snapshot &view,
                 bool busy, const std::string *key = nullptr,
                 const ImVec2 *mouse = nullptr) {
  solis::Settings settings;
  settings.rememberKey = true;

  lui::Input in;
  in.view = view;
  in.key = const_cast<std::string *>(key ? key : &g_key);
  in.settings = &settings;
  in.busy = busy;

  for (int frame = 0; frame < kSettleFrames; ++frame) {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // Pinned after the backend frame, before NewFrame: everything the deck eases
    // this frame reads this value.
    ImGui::GetIO().DeltaTime = kFixedDt;
    ImGui::NewFrame();
    // After NewFrame: the deck's cursor reads IO directly, and the Win32 backend
    // overwrites MousePos every frame from the real OS cursor.
    if (mouse)
      ImGui::GetIO().MousePos = *mouse;
    int tabLocal = tab;
    lui::Render(in, tabLocal);
    ImGui::Render();

    const float clear[4] = {0.027f, 0.031f, 0.055f, 1.0f};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swap->Present(1, 0);
  }
  CaptureFrame(path);
  std::printf("wrote %s (%dx%d)\n", path, g_w, g_h);
}

} // namespace

int main() {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"SolisUiSmoke";
  RegisterClassExW(&wc);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"smoke", WS_POPUP, 0, 0, kW,
                           kH, nullptr, nullptr, wc.hInstance, nullptr);
  if (!g_hwnd) {
    std::printf("window creation failed\n");
    return 1;
  }

  if (!InitD3D(g_hwnd)) {
    std::printf("d3d init failed\n");
    return 1;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(static_cast<float>(g_w), static_cast<float>(g_h));
  nl::ApplyStyle(false);
  lui::ApplySolisDeckTheme();
  nl::LoadFonts(io, 1.0f);
  // The deck rasterises its own display faces on top of the shell's. Must happen
  // before the atlas is built, exactly as in loader.cpp.
  lui::LoadDeckFonts(io, 1.0f);
  // The deck brands itself with the same embedded emblem the shipped loader
  // uploads to the GPU, so the screenshot is the real thing.
  nl::g_gui.logo_tex = reinterpret_cast<ImTextureID>(solis_logo::CreateSRV(g_dev));
  nl::g_gui.wordmark_tex =
      reinterpret_cast<ImTextureID>(solis_wordmark::CreateSRV(g_dev));
  nl::g_gui.wordmark_aspect = solis_wordmark::kAspect;
  ImGui_ImplWin32_Init(g_hwnd);
  ImGui_ImplDX11_Init(g_dev, g_ctx);

  int failed = 0;
  failed += CheckExpiryFormats();
  failed += CheckKeyMasking();
  failed += CheckSettingsMigration();
  failed += CheckSoftAuthRefusal();
  failed += CheckAntiTamperStrings();
  failed += CheckTamperPolicy();
  failed += CheckSkelReadBudget();

  // --- Activation ---------------------------------------------------------
  solis::Snapshot activate;
  activate.hwid = "S-1-5-21-4062584120-2205314813-3062760173-1001";
  activate.stage = solis::Stage::LoginReady;
  activate.status = "Enter your license key to continue.";
  activate.savedKey = false;
  const std::string emptyKey;
  RenderState("ui_activate.bmp", 0, activate, false, &emptyKey);

  // Text metrics need a font, and a font exists only once a frame has run.
  failed += CheckRailCardGeometry();

  // Typed, not yet submitted: the state the CTA first enables in.
  RenderState("ui_activate_typed.bmp", 0, activate, false);

  // A cached key is being replayed. No form, no empty field flash.
  solis::Snapshot restoring = activate;
  restoring.stage = solis::Stage::Connecting;
  restoring.status = "Reconnecting to auth server...";
  restoring.savedKey = true;
  restoring.restoringSession = true;
  RenderState("ui_restoring.bmp", 0, restoring, true, &emptyKey);

  // /api/login in flight.
  solis::Snapshot verifying = activate;
  verifying.stage = solis::Stage::Authenticating;
  verifying.status = "Verifying your license...";
  RenderState("ui_verifying.bmp", 0, verifying, true);

  // Rejected key (HWID mismatch reveals the Copy Machine ID button).
  solis::Snapshot rejected = activate;
  rejected.stage = solis::Stage::LoginReady;
  rejected.errorMsg = "License is bound to another machine (HWID mismatch).";
  rejected.hwidMismatch = true;
  RenderState("ui_rejected.bmp", 0, rejected, false);

  // Unredeemed key: the longest text the server can send to this card, and the
  // state that must NOT wipe the saved key. Rendered so the wrap is checked
  // against the real card width, not imagined.
  solis::Snapshot unclaimed = activate;
  unclaimed.stage = solis::Stage::LoginReady;
  unclaimed.errorMsg =
      "Not redeemed - run /redeem in the Solis Discord, then sign in again";
  unclaimed.hwidMismatch = false;
  unclaimed.savedKey = true;
  RenderState("ui_unredeemed.bmp", 0, unclaimed, false);

  // Cursor over the activate button: the Y2K pointer is drawn by the deck, so
  // this is the only frame that shows its real size against the form.
  {
    const ImVec2 pointer(268.0f, 232.0f);
    RenderState("ui_cursor.bmp", 0, activate, false, nullptr, &pointer);
  }

  // Auth server unreachable, countdown running.
  solis::Snapshot retry = activate;
  retry.stage = solis::Stage::FatalError;
  retry.errorMsg = "Connection failed: WinHttp timed out after 20s";
  retry.connectAttempts = 2;
  retry.retrySecondsLeft = 3;
  RenderState("ui_retry.bmp", 0, retry, false);

  // --- Dashboard ----------------------------------------------------------
  solis::Snapshot session = BaseSnapshot();
  session.stage = solis::Stage::ReadyToLaunch;
  session.status = "License verified (SLS-****-****-****-B186) - client v1.0.1";
  session.announcementTitle = "v1.3.0 Live";
  session.announcementBody = "Cloud config sync and live patch notes are now enabled.";
  session.announcementLevel = "info";
  session.appChangelog =
      "- Added customizable loot filtering with 3 modes: Categories Only, Categories + Custom, and Selected Items Only.\n"
      "- Added an Item Picker tab (World -> Item Picker) with search, category tabs, Nearby match items, and custom item names.\n"
      "- Added a Sniper & Lv.3 quick preset plus All / Hide All category buttons.\n"
      "- Custom item selections now save automatically with your config and presets.";
  RenderState("ui_home.bmp", 0, session, false);

  // Dashboard without announcement banner (matches typical live Home state).
  solis::Snapshot homeClean = session;
  homeClean.announcementTitle.clear();
  homeClean.announcementBody.clear();
  homeClean.stage = solis::Stage::Running;
  RenderState("ui_home_clean.bmp", 0, homeClean, false);

  // Game closed: the launch button is armed but the gate is shut.
  solis::Snapshot waiting = session;
  waiting.gameRunning = false;
  RenderState("ui_home_waiting.bmp", 0, waiting, false);

  // Payload sync in flight, determinate progress.
  solis::Snapshot syncing = session;
  syncing.stage = solis::Stage::UpdatingPayload;
  syncing.status = "Downloading client_runtime.exe (8.4 / 19.1 MB)";
  syncing.progress = 0.44f;
  syncing.payloadVerified = false;
  RenderState("ui_syncing.bmp", 0, syncing, true);

  // The launch overlay: session verified + client spawned, waiting on the window.
  solis::Snapshot launching = session;
  launching.stage = solis::Stage::Launching;
  launching.status = "Waiting for the client window...";
  launching.progress = 0.72f;
  RenderState("ui_launching.bmp", 0, launching, true);

  // The state that was reported: 27 minutes left. The card used to print "0h".
  solis::Snapshot close = session;
  close.expiryUnix = static_cast<int64_t>(time(nullptr)) + 27 * 60 + 20;
  RenderState("ui_expiry_close.bmp", 0, close, false);

  // The customer's own case: a real display name and a ticked clock. This is the
  // frame the rail card has to survive at minimum window size, where the sidebar
  // is at its most cramped.
  solis::Snapshot railLong = session;
  railLong.holder = "John Awayon";
  railLong.expiryUnix = static_cast<int64_t>(time(nullptr)) + 5 * 3600 + 59 * 60 + 53;
  RenderState("ui_rail_long.bmp", 0, railLong, false);

  // A newer client build is published than the one on disk.
  solis::Snapshot update = session;
  update.updateAvailable = true;
  update.latestVersion = "1.0.2";
  RenderState("ui_update.bmp", 0, update, false);

  RenderState("ui_settings.bmp", 1, session, false);

  solis::Log().Add("Solis loader 1.2.0 started");
  solis::Log().Add("Connecting: Connecting to auth server...");
  solis::Log().Add("LoginReady: Enter your license key to continue.");
  solis::Log().Add("License verified");
  solis::Log().Add("ReadyToLaunch: License verified - client v1.0.1");
  solis::Log().Add("client_runtime.exe started");
  RenderState("ui_activity.bmp", 2, session, false);

  // --- Minimum window size ------------------------------------------------
  // 620x420 is the floor WM_GETMINMAXINFO allows. The activation block has to fit
  // without its footer, and the settings page is allowed to scroll - but no
  // widget may fall outside the clip rect and stop hit-testing.
  ResizeSurface(kMinW, kMinH);
  RenderState("ui_min_activate.bmp", 0, activate, false, &emptyKey);
  RenderState("ui_min_settings.bmp", 1, session, false);

  if (failed == 0)
    std::printf("logic checks: all passed\n");
  else
    std::printf("logic checks: %d failed\n", failed);

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  if (g_rtv)
    g_rtv->Release();
  if (g_swap)
    g_swap->Release();
  if (g_ctx)
    g_ctx->Release();
  if (g_dev)
    g_dev->Release();
  DestroyWindow(g_hwnd);
  UnregisterClassW(wc.lpszClassName, wc.hInstance);
  return failed == 0 ? 0 : 2;
}
