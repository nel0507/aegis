// loader/loader_config.hpp — Solis Vercel auth & auto-updater configuration
#pragma once

namespace loader_cfg {

// ---------------------------------------------------------------------------
// 1. Solis Auth Server Base URL (Vercel + Neon Postgres + Private Blob)
//    - Production: "https://getsolis.vercel.app"
//    - Local dev:  "http://127.0.0.1:3000"
//    - NOTE: Non-localhost URLs MUST use HTTPS (TLS cert validation enforced).
//    - No trailing slash.
// ---------------------------------------------------------------------------
inline constexpr const char *kApiBaseUrl = "https://getsolis.vercel.app";
inline constexpr const char *kAppName = "Solis";

// Loader semantic version. Must match the current "loader" release in /admin.
// To push a forced self-update to all users:
//   1. Bump kLoaderVersion below (e.g. "1.0" -> "1.1") and rebuild Solis.exe.
//   2. Upload the new Solis.exe in /admin -> Releases & Updates (Target: Loader).
//
// 1.3.5: settings migration (remember_key was persisted as 0 by early 1.3 builds),
//        launch overlay with real progress, clear-saved-key no longer disables
//        remembering.
// 1.3.6: brand wordmark in the deck header and the shell rail, and the loader
//        closes itself once the client is injected (settings migration resets
//        the stored close_on_launch flag to on).
inline constexpr const char *kLoaderVersion = "1.3.9";

// Local AppData folder name & payload/target settings
inline constexpr const wchar_t *kStorageFolder = L"SolisLoader";
inline constexpr const wchar_t *kPayloadFileName = L"client_runtime.exe";
inline constexpr const wchar_t *kTargetProcessW = L"ros64.exe";
inline constexpr const char *kTargetProcessA = "ros64.exe";

// Session heartbeat interval while the payload is running (ms)
inline constexpr unsigned long kHeartbeatIntervalMs = 5u * 60u * 1000u;

// Anti-tamper response, as a policy knob rather than a hard-coded punishment:
//
//   "none"      report and keep running. Use while tuning the checks.
//   "exit"      close the loader.
//   "shutdown"  power the machine off.
//   "bugcheck"  blue screen (0xC0000420). Destructive by design.
//
// Startup findings and runtime findings use the same policy. `SOLIS_DEV=1` in the
// environment downgrades every level to "exit" so the trigger can be tested
// without cycling real hardware.
inline constexpr const char *kTamperResponse = "bugcheck";

inline constexpr bool kBugcheckOnDebugger = false;

// A process-name match is the one check with a realistic false positive — a dev
// with IDA open on another project. Reported always; punished only when this is
// true.
inline constexpr bool kBugcheckOnReTools = true;

// Window branding
inline constexpr const char *kWindowTitle = "Solis";

} // namespace loader_cfg
