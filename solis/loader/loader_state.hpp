// loader/loader_state.hpp — shared loader state, log ring, and persisted
// settings. Header-only and ImGui-free so the UI deck and the worker threads
// can both include it without dragging in the renderer.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace solis {

// ---------------------------------------------------------------------------
// Stages
// ---------------------------------------------------------------------------
enum class Stage {
  Connecting,     // /api/init in flight
  SelfUpdating,   // loader binary replacing itself
  LoginReady,     // waiting for a licence key
  Authenticating, // /api/login in flight
  UpdatingPayload,// client_runtime.exe download / verification
  ReadyToLaunch,  // authenticated, payload on disk and verified
  Launching,      // session re-check, spawn and first-window wait
  Running,        // payload spawned
  FatalError      // nothing to do but retry
};

inline const char *StageName(Stage s) {
  switch (s) {
  case Stage::Connecting: return "Connecting";
  case Stage::SelfUpdating: return "Updating loader";
  case Stage::LoginReady: return "Awaiting license key";
  case Stage::Authenticating: return "Authenticating";
  case Stage::UpdatingPayload: return "Updating client";
  case Stage::ReadyToLaunch: return "Ready";
  case Stage::Launching: return "Launching";
  case Stage::Running: return "Running";
  case Stage::FatalError: return "Error";
  }
  return "Unknown";
}

// Launching is deliberately not "busy": the launch overlay owns that state and
// the page underneath must not also paint a WORKING... button.
inline bool StageIsBusy(Stage s) {
  return s == Stage::Connecting || s == Stage::SelfUpdating ||
         s == Stage::Authenticating || s == Stage::UpdatingPayload;
}

// A login refusal that says nothing about the key's validity. `/api/login` sends
// this text when the key exists and is not banned or expired, but has not been
// claimed with /redeem yet — the buyer fixes it on Discord and the same key works.
// The loader must keep the saved key for that case: wiping it would make the fix
// cost a retype on top of the trip to Discord.
inline bool IsSoftAuthRefusal(const std::string &message) {
  std::string lower;
  lower.reserve(message.size());
  for (char c : message)
    lower.push_back(static_cast<char>(
        (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
  return lower.find("not redeemed") != std::string::npos;
}

// Dotted numeric version compare ("1.10.2" > "1.9.7", unlike a string compare).
// Anything that does not start with a digit ("latest", "") compares equal so the
// caller keeps trusting the server instead of guessing.
inline bool VersionLess(const std::string &a, const std::string &b) {
  if (a.empty() || b.empty())
    return false;
  if (a[0] < '0' || a[0] > '9' || b[0] < '0' || b[0] > '9')
    return false;
  size_t ia = 0, ib = 0;
  while (ia < a.size() || ib < b.size()) {
    int va = 0, vb = 0;
    bool anyA = false, anyB = false;
    while (ia < a.size() && a[ia] >= '0' && a[ia] <= '9') {
      va = va * 10 + (a[ia] - '0');
      ++ia;
      anyA = true;
    }
    while (ib < b.size() && b[ib] >= '0' && b[ib] <= '9') {
      vb = vb * 10 + (b[ib] - '0');
      ++ib;
      anyB = true;
    }
    if (!anyA && !anyB)
      return false; // neither side is dotted numbers - do not guess
    if (va != vb)
      return va < vb;
    while (ia < a.size() && a[ia] == '.')
      ++ia;
    while (ib < b.size() && b[ib] == '.')
      ++ib;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------
struct LoaderState {
  std::mutex mtx;
  Stage stage = Stage::Connecting;
  std::string status = "Connecting to auth server...";
  std::string errorMsg;

  std::string hwid;
  // Masked form of the key ("SLS-7C41-••••-••••-B186"). The raw key is a
  // credential: it never leaves the field it was typed into, and the deck only
  // ever sees this.
  std::string licenseKey;
  std::string appVersion;
  int64_t expiryUnix = 0;

  // Discord tag the key was claimed with, straight from /api/login. Empty until
  // the redeem gate has passed, which is the only time the deck paints it.
  std::string holder;

  // serverNow - localNow, captured when /api/login answered. The expiry is an
  // absolute server timestamp, so counting it down against the local clock made
  // the deck disagree with the dashboard by however far the machine's clock had
  // drifted. Adding this offset makes both count the same seconds.
  int64_t clockSkewSec = 0;

  float progress = 0.0f;

  bool gameRunning = false;
  bool authed = false;
  bool requestExit = false;
  bool launchedDetached = false;
  bool payloadVerified = false;

  // A cached key exists on disk. `restoringSession` stays true across startup
  // until auto-login completes, fails, or is cancelled so the activation screen
  // shows a steady restore view instead of flashing an empty input field.
  bool savedKey = false;
  bool restoringSession = false;

  // Set when /api/init reports a loader release newer than this build, so the
  // deck can say "update available" instead of silently self-updating.
  bool updateAvailable = false;
  std::string latestVersion;

  // Live portal feed carried in /api/init: pinned/newest announcement and the
  // current client release changelog shown on the Dashboard.
  std::string announcementTitle;
  std::string announcementBody;
  std::string announcementLevel;
  std::string appChangelog;

  // True only after an HWID mismatch rejection on the activation screen, so the
  // deck reveals a Copy Machine ID button solely when the user actually needs it.
  bool hwidMismatch = false;

  // Cloud config backup/restore feedback in Settings.
  std::string cloudConfigStatus;
  bool cloudConfigBusy = false;

  // Connection retry bookkeeping, driven by the UI thread.
  int connectAttempts = 0;
  int retrySecondsLeft = 0;

  std::wstring storageDir;
  std::wstring payloadPath;
};

// A copy of the fields the deck needs, taken under one lock per frame.
struct Snapshot {
  Stage stage = Stage::Connecting;
  std::string status;
  std::string errorMsg;
  std::string hwid;
  std::string licenseKey;
  std::string appVersion;
  int64_t expiryUnix = 0;
  int64_t clockSkewSec = 0;
  std::string holder;
  float progress = 0.0f;
  bool gameRunning = false;
  bool authed = false;
  bool payloadVerified = false;
  bool savedKey = false;
  bool restoringSession = false;
  bool updateAvailable = false;
  std::string latestVersion;
  std::string announcementTitle;
  std::string announcementBody;
  std::string announcementLevel;
  std::string appChangelog;
  bool hwidMismatch = false;
  std::string cloudConfigStatus;
  bool cloudConfigBusy = false;
  int connectAttempts = 0;
  int retrySecondsLeft = 0;
};

inline Snapshot Take(const LoaderState &s) {
  std::lock_guard<std::mutex> lk(const_cast<LoaderState &>(s).mtx);
  Snapshot v;
  v.stage = s.stage;
  v.status = s.status;
  v.errorMsg = s.errorMsg;
  v.hwid = s.hwid;
  v.licenseKey = s.licenseKey;
  v.appVersion = s.appVersion;
  v.expiryUnix = s.expiryUnix;
  v.clockSkewSec = s.clockSkewSec;
  v.holder = s.holder;
  v.progress = s.progress;
  v.gameRunning = s.gameRunning;
  v.authed = s.authed;
  v.payloadVerified = s.payloadVerified;
  v.savedKey = s.savedKey;
  v.restoringSession = s.restoringSession;
  v.updateAvailable = s.updateAvailable;
  v.latestVersion = s.latestVersion;
  v.announcementTitle = s.announcementTitle;
  v.announcementBody = s.announcementBody;
  v.announcementLevel = s.announcementLevel;
  v.appChangelog = s.appChangelog;
  v.hwidMismatch = s.hwidMismatch;
  v.cloudConfigStatus = s.cloudConfigStatus;
  v.cloudConfigBusy = s.cloudConfigBusy;
  v.connectAttempts = s.connectAttempts;
  v.retrySecondsLeft = s.retrySecondsLeft;
  return v;
}

// ---------------------------------------------------------------------------
// Log ring
//
// The loader had no history: every failure left one line on screen and was
// gone the moment the stage changed. A support report needs the sequence, so
// every stage transition, error and launch is appended here with a wall clock
// stamp and the deck can show it and copy it out.
// ---------------------------------------------------------------------------
struct LogEntry {
  uint32_t todMs = 0; // wall clock, milliseconds since local midnight
  std::string text;
};

class LogRing {
public:
  void Add(const std::string &text) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    LogEntry e;
    e.todMs = ((static_cast<uint32_t>(st.wHour) * 60u + st.wMinute) * 60u +
               st.wSecond) *
                  1000u +
              st.wMilliseconds;
    e.text = text;
    std::lock_guard<std::mutex> lk(mtx_);
    entries_.push_back(std::move(e));
    while (entries_.size() > kMax)
      entries_.pop_front();
  }

  std::vector<LogEntry> Snapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return std::vector<LogEntry>(entries_.begin(), entries_.end());
  }

  void Clear() {
    std::lock_guard<std::mutex> lk(mtx_);
    entries_.clear();
  }

  static std::string Stamp(uint32_t todMs) {
    const uint32_t secs = todMs / 1000u;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u", (secs / 3600u) % 24u,
                  (secs / 60u) % 60u, secs % 60u);
    return buf;
  }

  std::string AsText() const {
    std::string out;
    for (const LogEntry &e : Snapshot()) {
      out += "[" + Stamp(e.todMs) + "] " + e.text + "\r\n";
    }
    return out;
  }

private:
  static constexpr size_t kMax = 400;
  mutable std::mutex mtx_;
  std::deque<LogEntry> entries_;
};

inline LogRing &Log() {
  static LogRing ring;
  return ring;
}

// ---------------------------------------------------------------------------
// Persisted settings
//
// Plain key=value beside the cached payload. Anything unreadable falls back to
// the defaults, so a hand-edited or truncated file is never fatal.
//
// `version` exists because builds before 1.3 could persist every boolean as 0 on
// first save, which silently turned "remember this key" off for anyone who ran
// one. A file without a version stamp is migrated once by MigrateSettings.
// ---------------------------------------------------------------------------
struct Settings {
  int version = 0;           // 0 = written before the stamp existed
  bool rememberKey = true;   // DPAPI-cache the key and auto-validate on launch
  bool autoLaunch = true;    // start the client when the game appears
  bool closeOnLaunch = true; // exit the loader once the client is up
  bool alwaysOnTop = false;
  int winX = -1;             // -1 = centre on first run
  int winY = -1;
  int winW = 0;              // 0 = derive from DPI on first run, then persist
  int winH = 0;
};

// Bump whenever a stored preference changes meaning.
inline constexpr int kSettingsVersion = 4;

namespace settings_detail {

inline std::string ToLowerCopy(std::string v) {
  for (char &c : v)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return v;
}

inline std::string Trim(const std::string &v) {
  size_t a = 0, b = v.size();
  while (a < b && (v[a] == ' ' || v[a] == '\t' || v[a] == '\r'))
    ++a;
  while (b > a && (v[b - 1] == ' ' || v[b - 1] == '\t' || v[b - 1] == '\r'))
    --b;
  return v.substr(a, b - a);
}

} // namespace settings_detail

inline void LoadSettings(const std::wstring &path, Settings &out) {
  FILE *f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
    return;
  char line[256];
  while (std::fgets(line, sizeof(line), f)) {
    std::string s = settings_detail::Trim(line);
    if (s.empty() || s[0] == '#')
      continue;
    const size_t eq = s.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string key = settings_detail::ToLowerCopy(
        settings_detail::Trim(s.substr(0, eq)));
    const std::string val = settings_detail::Trim(s.substr(eq + 1));
    const bool on = (val == "1" || val == "true" || val == "yes");
    const int num = std::atoi(val.c_str());

    if (key == "settings_version")
      out.version = num;
    else if (key == "remember_key")
      out.rememberKey = on;
    else if (key == "auto_launch")
      out.autoLaunch = on;
    else if (key == "close_on_launch")
      out.closeOnLaunch = on;
    else if (key == "always_on_top")
      out.alwaysOnTop = on;
    else if (key == "win_x")
      out.winX = num;
    else if (key == "win_y")
      out.winY = num;
    else if (key == "win_w" && num >= 560 && num <= 2400)
      out.winW = num;
    else if (key == "win_h" && num >= 380 && num <= 1600)
      out.winH = num;
  }
  std::fclose(f);
}

inline void SaveSettings(const std::wstring &path, const Settings &s) {
  FILE *f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f)
    return;
  std::fprintf(f,
               "# Solis loader settings\n"
               "settings_version=%d\n"
               "remember_key=%d\n"
               "auto_launch=%d\n"
               "close_on_launch=%d\n"
               "always_on_top=%d\n"
               "win_x=%d\n"
               "win_y=%d\n"
               "win_w=%d\n"
               "win_h=%d\n",
               s.version, s.rememberKey ? 1 : 0, s.autoLaunch ? 1 : 0,
               s.closeOnLaunch ? 1 : 0, s.alwaysOnTop ? 1 : 0, s.winX, s.winY,
               s.winW, s.winH);
  std::fclose(f);
}

// One migration, run right after LoadSettings. A file with no version stamp was
// written by a build whose defaults could be all-false; the only intent we can
// trust from it is the window rectangle the user dragged. Remembering the key is
// what every user expects, so it is turned back on and the file is rewritten
// once with the stamp. Later versions of this function add their own branch.
inline void MigrateSettings(const std::wstring &path, Settings &s) {
  if (s.version >= kSettingsVersion)
    return;
  // version 4: a build between 1.3.5 and 1.3.6 could stamp the file without
  // repairing these two, so they came back as unchecked on a clean install.
  // Both are what the product means by "launch": the key is remembered, and the
  // loader gets out of the way once the client is up.
  s.rememberKey = true;
  s.closeOnLaunch = true;
  s.version = kSettingsVersion;
  SaveSettings(path, s);
}

} // namespace solis
