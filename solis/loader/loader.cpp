// loader/loader.cpp — Solis deck: licence-key activation, loader & payload
// auto-update, session handoff, and the Neverlose shell shared with the client
// overlay.
//
// Frameless DWM window, DPI-aware, single instance. The loader owns three
// things: the session, the verified payload on disk, and the handoff pipe. The
// visual layer lives in loader_ui.hpp and returns intents; the workers below
// own every side effect.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// Must precede imgui.h: the deck uses ImVec2 operators for its card geometry.
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <shellapi.h>
#include <windows.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include "antitamper.hpp"
#include "keyauth_client.hpp"
#include "loader_config.hpp"
#include "loader_state.hpp"
#include "loader_ui.hpp"
#include "solis_logo.hpp"
#include "solis_wordmark.hpp"
#include "updater.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd,
                                                             UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace {

constexpr int kBaseW = 760;
constexpr int kBaseH = 500;
constexpr wchar_t kWindowClass[] = L"SolisDeckWnd";

// Retry policy for /api/init. A dead network at start-up used to leave the deck
// on "Connection failed" with a single button; now it retries itself four more
// times with a visible countdown and only then asks the user.
constexpr int kMaxAutoRetries = 5;
constexpr unsigned long long kRetryStepMs = 4000ull;

solis::LoaderState g_state;
solis::Settings g_settings;
std::wstring g_settingsPath;
int g_connectAttempts = 0;
unsigned long long g_retryAt = 0;
bool g_autoLoginTried = false;

// The licence-key field. Lives on the UI thread and is only ever copied by a
// worker at the moment it is started, so no lock is needed for the binding
// itself. The field is wiped once the server has answered - the raw key is a
// credential and the deck keeps only its masked form afterwards.
std::string g_key;
std::atomic<bool> g_clearKey{false};

// The cached key, DPAPI-encrypted. This is what makes "remember this key" work
// and it is the only credential that ever touches the disk. `g_sessionKey` is
// kept in memory only for the active session (zeroed on SignOut / exit) so
// toggling "Remember this key on this PC" in Settings takes effect immediately.
constexpr wchar_t kKeyFile[] = L"\\license.dat";
std::string g_savedKey;
std::string g_sessionKey;

void SecureWipeString(std::string &s) {
  if (!s.empty())
    SecureZeroMemory(&s[0], s.size());
  s.clear();
}

keyauth::Client g_auth(loader_cfg::kAppName, loader_cfg::kLoaderVersion,
                       loader_cfg::kApiBaseUrl);
std::atomic<bool> g_workerBusy{false};

// DX11 state
ID3D11Device *g_d3dDevice = nullptr;
ID3D11DeviceContext *g_d3dCtx = nullptr;
IDXGISwapChain *g_swapChain = nullptr;
ID3D11RenderTargetView *g_rtv = nullptr;
ID3D11ShaderResourceView *g_logoSrv = nullptr;
ID3D11ShaderResourceView *g_wordmarkSrv = nullptr;
HWND g_hwnd = nullptr;
float g_dpi = 1.0f;

// ---------------------------------------------------------------------------
// State helpers
// ---------------------------------------------------------------------------

void SetStatus(solis::Stage st, const std::string &msg, float prog = -1.0f) {
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    const bool changed = g_state.stage != st || g_state.status != msg;
    g_state.stage = st;
    g_state.status = msg;
    if (prog >= 0.0f)
      g_state.progress = prog;
    if (!changed)
      return;
  }
  solis::Log().Add(std::string(solis::StageName(st)) + ": " + msg);
}

void SetError(solis::Stage fallbackStage, const std::string &err) {
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.stage = fallbackStage;
    g_state.errorMsg = err;
    g_state.status = err;
    g_state.progress = 0.0f;
  }
  solis::Log().Add("ERROR: " + err);
}

void ClearError() {
  std::lock_guard<std::mutex> lk(g_state.mtx);
  g_state.errorMsg.clear();
}

// ---------------------------------------------------------------------------
// Clipboard / shell helpers
// ---------------------------------------------------------------------------

bool CopyToClipboard(const std::string &text) {
  if (!OpenClipboard(g_hwnd))
    return false;
  EmptyClipboard();
  const std::wstring wide = keyauth::Utf8ToWide(text);
  const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!mem) {
    CloseClipboard();
    return false;
  }
  void *dst = GlobalLock(mem);
  if (!dst) {
    GlobalFree(mem);
    CloseClipboard();
    return false;
  }
  std::memcpy(dst, wide.c_str(), bytes);
  GlobalUnlock(mem);
  if (!SetClipboardData(CF_UNICODETEXT, mem)) {
    GlobalFree(mem);
    CloseClipboard();
    return false;
  }
  CloseClipboard();
  return true;
}

void OpenDataFolder() {
  std::wstring dir;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    dir = g_state.storageDir;
  }
  if (!dir.empty())
    ShellExecuteW(g_hwnd, L"open", dir.c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
}

void SaveSettings() { solis::SaveSettings(g_settingsPath, g_settings); }

// Drops the cached credential. Never touches `rememberKey`: "use a different
// key" and "clear saved key" mean forget this key, not stop remembering the next
// one. Only the Settings toggle turns remembering off, so a user who clears a
// dead key and types a good one still gets it cached.
void ClearSavedKey() {
  std::wstring dir;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    dir = g_state.storageDir;
    g_state.savedKey = false;
    g_state.restoringSession = false;
  }
  if (!dir.empty()) {
    DeleteFileW((dir + kKeyFile).c_str());
    DeleteFileW((dir + L"\\session.dat").c_str());
  }
  SecureWipeString(g_savedKey);
  g_autoLoginTried = true;
  solis::Log().Add("Saved license key cleared");
}

void SyncRememberSetting() {
  SaveSettings();
  std::wstring dir;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    dir = g_state.storageDir;
  }
  if (!g_settings.rememberKey) {
    if (!g_savedKey.empty() ||
        (!dir.empty() &&
         GetFileAttributesW((dir + kKeyFile).c_str()) !=
             INVALID_FILE_ATTRIBUTES)) {
      ClearSavedKey();
    }
    return;
  }
  if (g_savedKey.empty() && !g_sessionKey.empty() && !dir.empty()) {
    if (keyauth::SaveEncryptedKey(dir + kKeyFile, g_sessionKey)) {
      g_savedKey = g_sessionKey;
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        g_state.savedKey = true;
      }
      solis::Log().Add("License key saved for this PC");
    } else {
      solis::Log().Add("WARNING: Failed to save license key on this PC");
    }
  }
}

// ---------------------------------------------------------------------------
// Input reconciliation
// ---------------------------------------------------------------------------

// Handing the window to the OS move loop (WM_NCLBUTTONDOWN / HTCAPTION) makes
// Windows eat the button-up inside its own modal loop. ImGui never sees the
// release, keeps MouseDown[0] latched true, and from then on every click is a
// "drag that is still in progress" - buttons highlight and never activate. Any
// focus change cleared it by accident, which is why the deck sometimes came
// back after an alt-tab. Reconcile against the real key state once per frame
// instead of hoping for a focus event.
void ReconcileMouseButtons() {
  ImGuiIO &io = ImGui::GetIO();
  for (int b = 0; b < ImGuiMouseButton_COUNT; ++b) {
    if (!io.MouseDown[b])
      continue;
    int vk = VK_LBUTTON;
    if (b == ImGuiMouseButton_Right)
      vk = VK_RBUTTON;
    else if (b == ImGuiMouseButton_Middle)
      vk = VK_MBUTTON;
    else if (b != ImGuiMouseButton_Left)
      continue;
    // 0x8000 is "down right now"; the low bit is "pressed since last poll" and
    // is not what the held-state check needs.
    if ((GetAsyncKeyState(vk) & 0x8000) == 0)
      io.AddMouseButtonEvent(b, false);
  }
}

// ---------------------------------------------------------------------------
// Workers
// ---------------------------------------------------------------------------

void StartInitWorker() {
  if (g_workerBusy.exchange(true))
    return;
  std::thread([]() {
    const int attempt = ++g_connectAttempts;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      g_state.connectAttempts = attempt;
      g_state.retrySecondsLeft = 0;
    }
    SetStatus(solis::Stage::Connecting,
              attempt > 1 ? "Reconnecting to auth server..."
                          : "Connecting to auth server...",
              0.15f);

    std::string selfHash;
    keyauth::Sha256File(updater::GetSelfExePath(), selfHash);

    const auto ir = g_auth.Init(selfHash);
    const bool alreadySameBinary = !selfHash.empty() &&
                                   !ir.loaderSha256.empty() &&
                                   keyauth::ToLowerAscii(selfHash) ==
                                       keyauth::ToLowerAscii(ir.loaderSha256);

    // Never downgrade. /api/init answers `invalidver` whenever the client and
    // the published loader release disagree - including when the client is the
    // newer of the two. Running a fresh build against a server that still
    // publishes the old one used to replace the new loader with the old one and
    // relaunch it, which reads as "the update did nothing". If the server is
    // older, keep running and say so.
    bool serverIsOlder = false;
    if (ir.updateRequired && !ir.serverVersion.empty() &&
        solis::VersionLess(ir.serverVersion, loader_cfg::kLoaderVersion)) {
      serverIsOlder = true;
      solis::Log().Add("Server publishes loader " + ir.serverVersion +
                       "; this build is " + loader_cfg::kLoaderVersion +
                       " - not downgrading");
    }

    if (ir.updateRequired && !alreadySameBinary && !serverIsOlder) {
      SetStatus(solis::Stage::SelfUpdating,
                "Loader update required - downloading...", 0.10f);
      std::string err;
      if (updater::SelfUpdateLoader(
              ir.downloadUrl, ir.loaderSha256,
              [](const std::string &s) {
                SetStatus(solis::Stage::SelfUpdating, s);
              },
              [](float p) {
                std::lock_guard<std::mutex> lk(g_state.mtx);
                g_state.progress = p;
              },
              err)) {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        g_state.requestExit = true;
      } else {
        SetError(solis::Stage::FatalError, err);
      }
      g_workerBusy = false;
      return;
    }

    if (!ir.ok &&
        !(ir.updateRequired && (alreadySameBinary || serverIsOlder))) {
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        g_state.restoringSession = false;
      }
      SetError(solis::Stage::FatalError, ir.message);
      g_workerBusy = false;
      return;
    }

    ClearError();
    g_connectAttempts = 0;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      g_state.connectAttempts = 0;
      g_state.retrySecondsLeft = 0;
      if (!ir.serverVersion.empty())
        g_state.latestVersion = ir.serverVersion;
      if (!ir.appVersion.empty() && g_state.latestVersion.empty())
        g_state.latestVersion = ir.appVersion;
      g_state.appChangelog = ir.appChangelog;
      g_state.announcementTitle = ir.announcementTitle;
      g_state.announcementBody = ir.announcementBody;
      g_state.announcementLevel = ir.announcementLevel;
    }
    SetStatus(solis::Stage::LoginReady, "Enter your license key to continue.",
              0.0f);
    g_workerBusy = false;

    // Anti-tamper runs after the connection is up, so a report can actually be
    // sent. Failures are silent: a check that fires on a clean machine must cost
    // nothing, and a check that fires on a cracked one must not announce itself.
    std::string tamperHwid;
    std::wstring tamperStorage;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      tamperHwid = g_state.hwid;
      tamperStorage = g_state.storageDir;
    }
    const std::vector<solis::at::Finding> startupFindings =
        solis::at::ScanStartup();
    solis::at::ReportFindings(
        startupFindings, tamperHwid, loader_cfg::kLoaderVersion,
        loader_cfg::kApiBaseUrl,
        solis::at::ForFindings(startupFindings,
                               solis::at::ParseResponse(loader_cfg::kTamperResponse),
                               loader_cfg::kBugcheckOnDebugger,
                               loader_cfg::kBugcheckOnReTools),
        tamperStorage, loader_cfg::kPayloadFileName);
  }).detach();
}

// ---------------------------------------------------------------------------
// Activation
// ---------------------------------------------------------------------------

/**
 * Payload sync, then arm the Launch button.
 *
 * Every activation path runs this, so "activated" always means the same thing:
 * a verified payload on disk and a stage the launch gate will accept. Anything
 * short of that drops back to LoginReady with the reason showing.
 */
keyauth::LicenseResult g_lastLic;
std::string g_lastWho;

bool SyncPayloadAndArm(const keyauth::LicenseResult &lr,
                       const std::wstring &storageDir, const std::string &who) {
  g_lastLic = lr;
  g_lastWho = who;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.latestVersion = lr.appVersion;
    g_state.errorMsg.clear();
  }

  std::wstring payloadPath;
  std::string appVer, upErr;
  if (!updater::EnsurePayloadUpdated(
          g_auth, lr, storageDir,
          [](const std::string &s) {
            SetStatus(solis::Stage::UpdatingPayload, s);
          },
          [](float p) {
            std::lock_guard<std::mutex> lk(g_state.mtx);
            g_state.progress = p;
          },
          payloadPath, appVer, upErr)) {
    // Stay on the dashboard in FatalError so the user gets an active Retry
    // button instead of "Awaiting license key" / disabled "PREPARING...".
    SetError(solis::Stage::FatalError, upErr);
    return false;
  }

  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.payloadPath = payloadPath;
    g_state.appVersion = appVer;
    g_state.payloadVerified = true;
    g_state.gameRunning =
        updater::IsProcessRunning(loader_cfg::kTargetProcessW);
    g_state.updateAvailable =
        !lr.appVersion.empty() && !appVer.empty() && lr.appVersion != appVer;
  }
  SetStatus(solis::Stage::ReadyToLaunch,
            "License verified (" + who + ") - client v" + appVer, 1.0f);
  return true;
}

/**
 * Validates a key and, on success, leaves the deck ready to launch.
 *
 * `fromCache` is the auto-resume path: the key came out of the DPAPI blob, so a
 * rejection means the cached credential is dead and must be dropped rather than
 * replayed on every launch.
 */
void StartLoginWorker(std::string key, bool remember, bool fromCache) {
  if (g_workerBusy.exchange(true))
    return;
  std::thread([key = std::move(key), remember, fromCache]() mutable {
    key = keyauth::TrimAscii(key);
    if (key.empty()) {
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        g_state.restoringSession = false;
      }
      SetError(solis::Stage::LoginReady, "Enter your license key.");
      g_workerBusy = false;
      return;
    }

    std::string hwid;
    std::wstring storageDir;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      g_state.errorMsg.clear();
      g_state.hwidMismatch = false;
      hwid = g_state.hwid;
      storageDir = g_state.storageDir;
    }

    SetStatus(solis::Stage::Authenticating,
              fromCache ? "Restoring your session..."
                        : "Verifying your license...",
              0.2f);
    const auto lr = g_auth.License(key, hwid);
    if (!lr.ok) {
      // Only wipe the cached key when the server explicitly rejected it
      // (invalid, banned, expired, or bound to another machine). A transient
      // network error must leave the user's saved key intact for next launch —
      // and so must an unredeemed key, which becomes valid the moment the buyer
      // runs /redeem. Making them retype it would be a second punishment for
      // the same problem.
      const std::string lowerMsg = keyauth::ToLowerAscii(lr.message);
      const bool softRefusal = solis::IsSoftAuthRefusal(lr.message);
      if (!lr.transportError && !softRefusal) {
        DeleteFileW((storageDir + kKeyFile).c_str());
        SecureWipeString(g_savedKey);
      }
      const bool mismatch = lowerMsg.find("hwid") != std::string::npos;
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        if (!lr.transportError && !softRefusal)
          g_state.savedKey = false;
        g_state.restoringSession = false;
        g_state.hwidMismatch = mismatch;
      }
      SetError(solis::Stage::LoginReady, lr.message);
      g_workerBusy = false;
      return;
    }

    g_sessionKey = key;
    const std::wstring keyFile = storageDir + kKeyFile;
    bool savedOk = false;
    if (remember) {
      savedOk = keyauth::SaveEncryptedKey(keyFile, key);
      if (savedOk) {
        g_savedKey = key;
        solis::Log().Add("License key saved for this PC");
      } else {
        solis::Log().Add("WARNING: Failed to save license key on this PC");
      }
    } else {
      DeleteFileW(keyFile.c_str());
      SecureWipeString(g_savedKey);
    }

    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      g_state.licenseKey = lui::detail::MaskKey(key);
      g_state.holder = lr.holder;
      g_state.expiryUnix = lr.expiryUnix;
      // The server reports the seconds it has left, and the expiry is an
      // absolute stamp on its clock. Storing the difference makes the deck
      // count the same seconds the dashboard does instead of the local clock's.
      if (lr.expiryUnix > 0 && lr.timeLeftSec > 0) {
        const int64_t serverNow = lr.expiryUnix - lr.timeLeftSec;
        g_state.clockSkewSec =
            serverNow - static_cast<int64_t>(std::time(nullptr));
      } else {
        g_state.clockSkewSec = 0;
      }
      g_state.savedKey = savedOk;
      g_state.restoringSession = false;
      g_state.authed = true;
    }
    solis::Log().Add("License verified");

    SyncPayloadAndArm(lr, storageDir, lui::detail::MaskKey(key));

    SecureWipeString(key);
    g_clearKey = true;
    g_workerBusy = false;
  }).detach();
}

void StartLaunchAndMonitorWorker() {
  if (g_workerBusy.exchange(true))
    return;
  std::thread([]() {
    std::wstring payloadPath;
    int64_t expiryUnix = 0;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      payloadPath = g_state.payloadPath;
      expiryUnix = g_state.expiryUnix;
      g_state.errorMsg.clear();
    }

    if (!updater::IsProcessRunning(loader_cfg::kTargetProcessW)) {
      SetError(solis::Stage::ReadyToLaunch, std::string("Start ") +
                                                loader_cfg::kTargetProcessA +
                                                " first, then click Launch.");
      g_workerBusy = false;
      return;
    }

    // Re-verify the live session right before handing it over. The deck can sit
    // on ReadyToLaunch for an hour; a key banned in the meantime must not get a
    // client process.
    //
    // The four numbers below are the launch overlay's contract: 0.15 in flight,
    // 0.35 session verified, 0.65 client spawned, 0.95 window up. The overlay
    // ticks a step off when progress passes its number, so each number is only
    // written *after* the step it stands for has actually succeeded.
    SetStatus(solis::Stage::Launching, "Verifying your session...", 0.15f);
    std::string chkMsg;
    if (!g_auth.CheckSession(chkMsg)) {
      SetError(solis::Stage::LoginReady, "Session expired: " + chkMsg);
      g_workerBusy = false;
      return;
    }

    SetStatus(solis::Stage::Launching,
              std::string("Starting ") + loader_cfg::kTargetProcessA + "...",
              0.35f);

    HANDLE hProc = nullptr;
    std::string err;
    if (!updater::LaunchPayloadAuthenticated(payloadPath, g_auth, expiryUnix,
                                             hProc, err)) {
      SetError(solis::Stage::ReadyToLaunch, err);
      g_workerBusy = false;
      return;
    }

    SetStatus(solis::Stage::Launching, "Waiting for the client window...",
              0.65f);
    const DWORD waitRes = WaitForSingleObject(hProc, 1200);
    if (waitRes == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(hProc, &code);
      CloseHandle(hProc);
      SetError(solis::Stage::ReadyToLaunch,
               "Client exited during startup (code " + std::to_string(code) +
                   ").");
      g_workerBusy = false;
      return;
    }

    CloseHandle(hProc);
    solis::Log().Add("client_runtime.exe started");
    // One frame of "window up" before the shell swaps to Running, so the last
    // tick is seen rather than skipped by the stage change.
    SetStatus(solis::Stage::Launching, "Client window is up.", 0.95f);
    std::this_thread::sleep_for(std::chrono::milliseconds(220));
    SetStatus(solis::Stage::Running, "Solis is running.", 1.0f);
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      g_state.launchedDetached = true;
      if (g_settings.closeOnLaunch)
        g_state.requestExit = true;
    }
    g_workerBusy = false;
  }).detach();
}

void SignOut() {
  g_auth.Logout();
  std::wstring dir;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    dir = g_state.storageDir;
    g_state.stage = solis::Stage::LoginReady;
    g_state.errorMsg.clear();
    g_state.status = "Signed out.";
    g_state.authed = false;
    g_state.licenseKey.clear();
    g_state.holder.clear();
    g_state.expiryUnix = 0;
    g_state.clockSkewSec = 0;
    g_state.appVersion.clear();
    g_state.payloadVerified = false;
    g_state.progress = 0.0f;
    g_state.savedKey = false;
    g_state.restoringSession = false;
    g_state.updateAvailable = false;
    g_state.latestVersion.clear();
    g_state.hwidMismatch = false;
    g_state.cloudConfigStatus.clear();
  }
  // Both names are removed: license.dat is what this build writes, session.dat
  // is the leftover from the account build that shipped for one afternoon.
  DeleteFileW((dir + kKeyFile).c_str());
  DeleteFileW((dir + L"\\session.dat").c_str());
  SecureWipeString(g_savedKey);
  SecureWipeString(g_sessionKey);
  solis::Log().Add("Signed out, cached license key removed");
  g_autoLoginTried = true; // do not immediately sign back in
}

// ---------------------------------------------------------------------------
// DX11
// ---------------------------------------------------------------------------

void CreateRenderTarget() {
  ID3D11Texture2D *backBuf = nullptr;
  if (SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf))) && backBuf) {
    g_d3dDevice->CreateRenderTargetView(backBuf, nullptr, &g_rtv);
    backBuf->Release();
  }
}

void CleanupRenderTarget() {
  if (g_rtv) {
    g_rtv->Release();
    g_rtv = nullptr;
  }
}

bool CreateDeviceD3D(HWND hWnd) {
  DXGI_SWAP_CHAIN_DESC sd{};
  sd.BufferCount = 2;
  sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.OutputWindow = hWnd;
  sd.SampleDesc.Count = 1;
  sd.Windowed = TRUE;
  sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0,
                                      D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL outLvl{};
  if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE,
                                           nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &sd, &g_swapChain,
                                           &g_d3dDevice, &outLvl, &g_d3dCtx))) {
    if (FAILED(D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_swapChain, &g_d3dDevice, &outLvl,
            &g_d3dCtx)))
      return false;
  }
  CreateRenderTarget();
  g_logoSrv = solis_logo::CreateSRV(g_d3dDevice);
  g_wordmarkSrv = solis_wordmark::CreateSRV(g_d3dDevice);
  return true;
}

void CleanupDeviceD3D() {
  if (g_logoSrv) {
    g_logoSrv->Release();
    g_logoSrv = nullptr;
  }
  if (g_wordmarkSrv) {
    g_wordmarkSrv->Release();
    g_wordmarkSrv = nullptr;
  }
  CleanupRenderTarget();
  if (g_swapChain) {
    g_swapChain->Release();
    g_swapChain = nullptr;
  }
  if (g_d3dCtx) {
    g_d3dCtx->Release();
    g_d3dCtx = nullptr;
  }
  if (g_d3dDevice) {
    g_d3dDevice->Release();
    g_d3dDevice = nullptr;
  }
}

// ---------------------------------------------------------------------------
// Window
// ---------------------------------------------------------------------------

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
    return TRUE;
  switch (msg) {
  case WM_NCCALCSIZE:
    // WS_THICKFRAME is kept for resize hit-testing and the DWM shadow, but the
    // non-client frame itself is removed so the deck draws edge to edge.
    if (wParam)
      return 0;
    break;
  case WM_GETMINMAXINFO: {
    auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
    mmi->ptMinTrackSize.x = static_cast<LONG>(620.0f * g_dpi);
    mmi->ptMinTrackSize.y = static_cast<LONG>(420.0f * g_dpi);
    return 0;
  }
  case WM_SIZE:
    if (g_d3dDevice && wParam != SIZE_MINIMIZED) {
      CleanupRenderTarget();
      g_swapChain->ResizeBuffers(0, LOWORD(lParam), HIWORD(lParam),
                                 DXGI_FORMAT_UNKNOWN, 0);
      CreateRenderTarget();
    }
    return 0;
  case WM_DPICHANGED: {
    const auto *suggested = reinterpret_cast<const RECT *>(lParam);
    SetWindowPos(hWnd, nullptr, suggested->left, suggested->top,
                 suggested->right - suggested->left,
                 suggested->bottom - suggested->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return 0;
  }
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  case WM_CLOSE:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void ApplyDwmChrome(HWND hWnd) {
  // Rounded corners (Win11 22000+) and the dark caption, so the shadow and the
  // shell agree with each other. Both are best effort: older builds ignore
  // them.
  enum : DWORD { kCornerPreference = 33, kDarkMode = 20 };
  const int round = 2; // DWMWCP_ROUND
  DwmSetWindowAttribute(hWnd, kCornerPreference, &round, sizeof(round));
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(hWnd, kDarkMode, &dark, sizeof(dark));
}

RECT LoadWindowRect() {
  RECT rc{};
  const LONG w = g_settings.winW > 0 ? static_cast<LONG>(g_settings.winW)
                                     : static_cast<LONG>(kBaseW * g_dpi);
  const LONG h = g_settings.winH > 0 ? static_cast<LONG>(g_settings.winH)
                                     : static_cast<LONG>(kBaseH * g_dpi);
  if (g_settings.winX >= 0 && g_settings.winY >= 0) {
    rc.left = g_settings.winX;
    rc.top = g_settings.winY;
  } else {
    rc.left = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    rc.top = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
  }
  // Never restore off-screen: a monitor that was unplugged must not strand the
  // deck at coordinates nobody can reach.
  if (rc.left < -w / 2)
    rc.left = 0;
  if (rc.top < -h / 2)
    rc.top = 0;
  rc.right = rc.left + w;
  rc.bottom = rc.top + h;
  return rc;
}

void PersistWindowRect(HWND hWnd) {
  RECT rc{};
  if (!GetWindowRect(hWnd, &rc))
    return;
  g_settings.winX = rc.left;
  g_settings.winY = rc.top;
  g_settings.winW = rc.right - rc.left;
  g_settings.winH = rc.bottom - rc.top;
  SaveSettings();
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

void StartCloudConfigWorker(bool upload) {
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    if (g_state.cloudConfigBusy)
      return;
    g_state.cloudConfigBusy = true;
    g_state.cloudConfigStatus =
        upload ? "Uploading solis.ini..." : "Downloading cloud config...";
  }
  std::thread([upload]() {
    std::wstring cfgPath;
    std::wstring legacyCfgPath;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      cfgPath = g_state.storageDir + L"\\solis.ini";
      legacyCfgPath = g_state.storageDir + L"\\rosesp.ini";
    }

    std::string statusMsg;
    if (upload) {
      HANDLE hf =
          CreateFileW(cfgPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (hf == INVALID_HANDLE_VALUE) {
        hf = CreateFileW(legacyCfgPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                         nullptr);
      }
      if (hf == INVALID_HANDLE_VALUE) {
        statusMsg = "No local solis.ini found yet (save once in-game first).";
      } else {
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0 ||
            sz.QuadPart > 24 * 1024) {
          CloseHandle(hf);
          statusMsg = "Local solis.ini is empty or exceeds 24 KB.";
        } else {
          std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
          DWORD got = 0;
          const BOOL ok = ReadFile(hf, &buf[0], static_cast<DWORD>(buf.size()),
                                   &got, nullptr);
          CloseHandle(hf);
          if (!ok || got == 0) {
            statusMsg = "Failed to read local solis.ini.";
          } else {
            buf.resize(got);
            std::string err;
            if (g_auth.SaveCloudConfig(buf, err)) {
              char msg[96];
              std::snprintf(msg, sizeof(msg), "Backed up to cloud (%.1f KB).",
                            static_cast<double>(buf.size()) / 1024.0);
              statusMsg = msg;
              solis::Log().Add("Cloud config uploaded (" +
                               std::to_string(buf.size()) + " bytes)");
            } else {
              statusMsg = "Backup failed: " + err;
              solis::Log().Add("ERROR: Cloud config upload: " + err);
            }
          }
        }
      }
    } else {
      std::string cloudCfg, err;
      if (!g_auth.GetCloudConfig(cloudCfg, err)) {
        statusMsg = "Restore failed: " + err;
        solis::Log().Add("ERROR: Cloud config download: " + err);
      } else if (cloudCfg.empty()) {
        statusMsg = "No cloud config saved for this license yet.";
      } else {
        const std::wstring tmpPath = cfgPath + L".tmp";
        HANDLE hf = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) {
          statusMsg = "Cannot write local solis.ini.";
        } else {
          DWORD wr = 0;
          const BOOL ok =
              WriteFile(hf, cloudCfg.data(),
                        static_cast<DWORD>(cloudCfg.size()), &wr, nullptr);
          CloseHandle(hf);
          if (!ok || wr != cloudCfg.size() ||
              !MoveFileExW(tmpPath.c_str(), cfgPath.c_str(),
                           MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmpPath.c_str());
            statusMsg = "Failed to replace local solis.ini.";
          } else {
            char msg[96];
            std::snprintf(msg, sizeof(msg), "Restored solis.ini (%.1f KB).",
                          static_cast<double>(cloudCfg.size()) / 1024.0);
            statusMsg = msg;
            solis::Log().Add("Cloud config restored (" +
                             std::to_string(cloudCfg.size()) + " bytes)");
          }
        }
      }
    }

    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.cloudConfigStatus = statusMsg;
    g_state.cloudConfigBusy = false;
  }).detach();
}

void HandleAction(lui::Action action, bool &running, int &tab) {
  switch (action) {
  case lui::Action::Authenticate:
    StartLoginWorker(g_key, g_settings.rememberKey, false);
    break;
  case lui::Action::RetryInit: {
    bool isAuthed = false;
    std::wstring storageDir;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      isAuthed = g_state.authed;
      storageDir = g_state.storageDir;
    }
    if (isAuthed && g_lastLic.ok) {
      if (!g_workerBusy.exchange(true)) {
        std::thread([storageDir]() {
          SyncPayloadAndArm(g_lastLic, storageDir, g_lastWho);
          g_workerBusy = false;
        }).detach();
      }
    } else {
      g_connectAttempts = 0;
      g_retryAt = 0;
      StartInitWorker();
    }
    break;
  }
  case lui::Action::Launch:
    StartLaunchAndMonitorWorker();
    break;
  case lui::Action::SignOut:
    SignOut();
    SecureWipeString(g_key);
    g_autoLoginTried = true;
    tab = 0;
    break;
  case lui::Action::ClearSavedKey:
    ClearSavedKey();
    break;
  case lui::Action::CopyHwid: {
    std::string hwid;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      hwid = g_state.hwid;
    }
    solis::Log().Add(CopyToClipboard(hwid) ? "HWID copied"
                                           : "Clipboard unavailable");
    break;
  }
  case lui::Action::CopyLog:
    solis::Log().Add(CopyToClipboard(solis::Log().AsText())
                         ? "Log copied to clipboard"
                         : "Clipboard unavailable");
    break;
  case lui::Action::ClearLog:
    solis::Log().Clear();
    break;
  case lui::Action::OpenDataFolder:
    OpenDataFolder();
    break;
  case lui::Action::CloudUploadConfig:
    StartCloudConfigWorker(true);
    break;
  case lui::Action::CloudDownloadConfig:
    StartCloudConfigWorker(false);
    break;
  case lui::Action::Minimize:
    ShowWindow(g_hwnd, SW_MINIMIZE);
    break;
  case lui::Action::Close:
    running = false;
    break;
  case lui::Action::None:
    break;
  }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  updater::CleanupOldLoaderBinary();

  // One deck at a time: two loaders share one cached payload and one license
  // session, and the second one to exit logs the first one out.
  HANDLE instanceMutex =
      CreateMutexW(nullptr, TRUE, L"Local\\SolisDeck_SingleInstance");
  if (instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND existing = FindWindowW(kWindowClass, nullptr)) {
      ShowWindow(existing, SW_RESTORE);
      SetForegroundWindow(existing);
    }
    CloseHandle(instanceMutex);
    return 0;
  }

  g_dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(
      MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
  if (!(g_dpi > 0.5f && g_dpi < 4.0f))
    g_dpi = 1.0f;

  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.storageDir = keyauth::GetStorageDir(loader_cfg::kStorageFolder);
    g_state.hwid = keyauth::GetMachineHwid();
  }
  std::wstring storageDir;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    storageDir = g_state.storageDir;
  }
  g_settingsPath = storageDir + L"\\loader.cfg";
  solis::LoadSettings(g_settingsPath, g_settings);
  // Builds before 1.3 could persist remember_key=0 with no way back. Repair it
  // once, then trust the file.
  solis::MigrateSettings(g_settingsPath, g_settings);

  g_savedKey = keyauth::LoadEncryptedKey(storageDir + kKeyFile);
  if (!g_settings.rememberKey && !g_savedKey.empty()) {
    DeleteFileW((storageDir + kKeyFile).c_str());
    SecureWipeString(g_savedKey);
  }
  const bool hasSavedKey = g_settings.rememberKey && !g_savedKey.empty();
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    g_state.savedKey = hasSavedKey;
    g_state.restoringSession = hasSavedKey;
  }
  // Nothing cached means there is nothing to resume; do not sit on the
  // auto-login path waiting for a key that will never arrive.
  g_autoLoginTried = !hasSavedKey;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_CLASSDC;
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
  wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(101));
  wc.lpszClassName = kWindowClass;
  RegisterClassExW(&wc);

  const RECT wr = LoadWindowRect();
  g_hwnd = CreateWindowExW(
      WS_EX_APPWINDOW, wc.lpszClassName,
      keyauth::Utf8ToWide(loader_cfg::kWindowTitle).c_str(),
      WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX, wr.left, wr.top,
      wr.right - wr.left, wr.bottom - wr.top, nullptr, nullptr, hInst, nullptr);

  if (!g_hwnd || !CreateDeviceD3D(g_hwnd)) {
    CleanupDeviceD3D();
    UnregisterClassW(wc.lpszClassName, hInst);
    return 1;
  }
  ApplyDwmChrome(g_hwnd);

  // Runtime anti-tamper watch. Startup findings are reported by the connect
  // worker; this catches what appears later — a debugger attached after launch, a
  // breakpoint set on the login path, or a hook spliced over a code page. Each
  // event is reported once per run, so a persistent condition cannot spam.
  {
    std::string watchHwid;
    std::wstring watchStorage;
    {
      std::lock_guard<std::mutex> lk(g_state.mtx);
      watchHwid = g_state.hwid;
      watchStorage = g_state.storageDir;
    }
    std::thread([watchHwid, watchStorage]() {
      std::vector<std::string> seen;
      const solis::at::Response policy =
          solis::at::ParseResponse(loader_cfg::kTamperResponse);
      for (;;) {
        Sleep(3000);
        for (const solis::at::Finding &f : solis::at::ScanRuntime()) {
          if (std::find(seen.begin(), seen.end(), f.id) != seen.end())
            continue;
          seen.push_back(f.id);
          solis::at::ReportFindings(
              {f}, watchHwid, loader_cfg::kLoaderVersion,
              loader_cfg::kApiBaseUrl,
              solis::at::ForFindings({f}, policy, loader_cfg::kBugcheckOnDebugger,
                                     loader_cfg::kBugcheckOnReTools),
              watchStorage, loader_cfg::kPayloadFileName);
        }
        if (seen.size() > 16)
          break;
      }
    }).detach();
  }

  ShowWindow(g_hwnd, SW_SHOWDEFAULT);
  UpdateWindow(g_hwnd);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  nl::ApplyStyle(false);
  lui::ApplySolisDeckTheme();
  ImGui::GetStyle().ScaleAllSizes(g_dpi);
  nl::LoadFonts(io, g_dpi);
  // The deck rasterises its own display faces on top of the shell's, at the
  // sizes it actually draws. Must happen before the atlas is built.
  lui::LoadDeckFonts(io, g_dpi);
  nl::g_gui.logo_tex = reinterpret_cast<ImTextureID>(g_logoSrv);
  nl::g_gui.wordmark_tex = reinterpret_cast<ImTextureID>(g_wordmarkSrv);
  nl::g_gui.wordmark_aspect = solis_wordmark::kAspect;
  nl::g_gui.ui_scale = g_dpi;
  ImGui_ImplWin32_Init(g_hwnd);
  ImGui_ImplDX11_Init(g_d3dDevice, g_d3dCtx);

  solis::Log().Add(std::string("Solis loader ") + loader_cfg::kLoaderVersion +
                   " started");
  StartInitWorker();

  int tab = 0;
  unsigned long long lastGamePoll = 0;
  unsigned long long lastAutoLoginCheck = 0;
  bool running = true;

  while (running) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if (msg.message == WM_QUIT)
        running = false;
    }
    if (!running)
      break;

    const unsigned long long now = GetTickCount64();

    // Per-second housekeeping: game presence, retry countdown, auto-login,
    // auto-launch, exit requests.
    if (now - lastGamePoll >= 500) {
      lastGamePoll = now;
      bool gameRunning = updater::IsProcessRunning(loader_cfg::kTargetProcessW);

      bool wantExit = false;
      solis::Stage stage = solis::Stage::Connecting;
      bool authed = false;
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        g_state.gameRunning = gameRunning;
        wantExit = g_state.requestExit;
        stage = g_state.stage;
        authed = g_state.authed;
      }

      if (wantExit) {
        running = false;
        continue;
      }

      // Auto-launch once the game is up and the payload is verified.
      if (g_settings.autoLaunch && authed &&
          stage == solis::Stage::ReadyToLaunch && gameRunning &&
          !g_workerBusy.load()) {
        solis::Log().Add("Game detected - launching automatically");
        StartLaunchAndMonitorWorker();
      }
    }

    // Auto-login once /api/init has settled and no worker is in flight.
    // Checking !g_workerBusy BEFORE latching g_autoLoginTried prevents the
    // race where StartInitWorker sets LoginReady a tick before clearing busy.
    if (!g_autoLoginTried && !g_workerBusy.load() &&
        now - lastAutoLoginCheck >= 100) {
      lastAutoLoginCheck = now;
      solis::Stage stage;
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        stage = g_state.stage;
      }
      if (stage == solis::Stage::LoginReady) {
        g_autoLoginTried = true;
        if (g_settings.rememberKey && !g_savedKey.empty()) {
          solis::Log().Add("Resuming with the saved license key");
          StartLoginWorker(g_savedKey, true, true);
        } else {
          std::lock_guard<std::mutex> lk(g_state.mtx);
          g_state.restoringSession = false;
        }
      }
    }

    // Connection retry countdown. Held in the UI thread so the deck can show
    // the seconds ticking instead of freezing on a dead socket.
    {
      solis::Stage stage;
      {
        std::lock_guard<std::mutex> lk(g_state.mtx);
        stage = g_state.stage;
      }
      if (stage == solis::Stage::FatalError) {
        if (g_retryAt == 0 && g_connectAttempts < kMaxAutoRetries &&
            !g_workerBusy.load()) {
          g_retryAt = now + kRetryStepMs;
        }
        if (g_retryAt != 0) {
          const int left =
              g_retryAt > now
                  ? static_cast<int>((g_retryAt - now) / 1000ull) + 1
                  : 0;
          {
            std::lock_guard<std::mutex> lk(g_state.mtx);
            g_state.retrySecondsLeft = left;
          }
          if (now >= g_retryAt && !g_workerBusy.load()) {
            g_retryAt = 0;
            solis::Log().Add("Retrying connection (attempt " +
                             std::to_string(g_connectAttempts + 1) + ")");
            StartInitWorker();
          }
        }
      } else {
        g_retryAt = 0;
      }
    }

    // Always-on-top is a Win32 property, applied when the toggle moves.
    static bool appliedTopmost = false;
    if (appliedTopmost != g_settings.alwaysOnTop) {
      appliedTopmost = g_settings.alwaysOnTop;
      SetWindowPos(g_hwnd, appliedTopmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0,
                   0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ReconcileMouseButtons();
    ImGui::NewFrame();

    // The key field is wiped once the server has answered, on the frame that
    // owns it. The worker only raises the flag.
    if (g_clearKey.exchange(false))
      SecureWipeString(g_key);

    lui::Input in;
    in.view = solis::Take(g_state);
    in.key = &g_key;
    in.settings = &g_settings;
    in.busy = g_workerBusy.load();

    const lui::Output out = lui::Render(in, tab);

    if (out.settingsChanged)
      SyncRememberSetting();
    if (out.dragWindow) {
      ReleaseCapture();
      SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    }
    if (out.action != lui::Action::None)
      HandleAction(out.action, running, tab);

    ImGui::Render();

    const float clearCol[4] = {0.027f, 0.031f, 0.055f, 1.00f};
    g_d3dCtx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_d3dCtx->ClearRenderTargetView(g_rtv, clearCol);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swapChain->Present(1, 0);
  }

  PersistWindowRect(g_hwnd);
  SecureWipeString(g_key);
  SecureWipeString(g_savedKey);
  SecureWipeString(g_sessionKey);

  bool keepSessionAlive = false;
  {
    std::lock_guard<std::mutex> lk(g_state.mtx);
    keepSessionAlive = g_state.launchedDetached;
  }
  if (!keepSessionAlive)
    g_auth.Logout();

  solis::Log().Add("Loader closed");

  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  CleanupDeviceD3D();
  DestroyWindow(g_hwnd);
  UnregisterClassW(wc.lpszClassName, hInst);
  if (instanceMutex)
    CloseHandle(instanceMutex);
  return 0;
}
