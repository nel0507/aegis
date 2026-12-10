// loader/updater.hpp — Loader self-update, authenticated payload auto-updater,
// SHA-256 integrity verification, and anonymous-pipe session handoff (x64).
#pragma once

#include "keyauth_client.hpp"
#include "loader_config.hpp"

#include <tlhelp32.h>

#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace updater {

using StatusFn = std::function<void(const std::string &)>;
using ProgressFn = std::function<void(float)>; // 0.0f .. 1.0f

inline std::wstring GetSelfExePath() {
  wchar_t buf[MAX_PATH * 4]{};
  const DWORD n = GetModuleFileNameW(nullptr, buf,
                                     static_cast<DWORD>(std::size(buf)));
  return (n > 0) ? std::wstring(buf, n) : std::wstring();
}

inline void CleanupOldLoaderBinary() {
  const std::wstring self = GetSelfExePath();
  if (self.empty())
    return;
  const std::wstring oldPath = self + L".old";
  for (int i = 0; i < 10; ++i) {
    if (DeleteFileW(oldPath.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
      break;
    Sleep(150);
  }
}

inline bool IsProcessRunning(const wchar_t *exeName) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return false;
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

inline void TerminateOldClientInstances() {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  const DWORD selfPid = GetCurrentProcessId();
  if (Process32FirstW(snap, &pe)) {
    do {
      if (pe.th32ProcessID == selfPid)
        continue;
      const std::wstring name = pe.szExeFile;
      const bool isLegacy = (_wcsicmp(name.c_str(), loader_cfg::kPayloadFileName) == 0);
      const bool isHashed =
          name.size() > 11 && _wcsnicmp(name.c_str(), L"client_", 7) == 0 &&
          _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0;
      if (isLegacy || isHashed) {
        HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                                pe.th32ProcessID);
        if (hp) {
          TerminateProcess(hp, 0);
          WaitForSingleObject(hp, 2500);
          CloseHandle(hp);
        }
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
}

inline void CleanupStalePayloadFiles(const std::wstring &storageDir,
                                     const std::wstring &keepFileName) {
  const std::wstring pat = storageDir + L"\\client_*.exe*";
  WIN32_FIND_DATAW fd{};
  HANDLE hf = FindFirstFileW(pat.c_str(), &fd);
  if (hf == INVALID_HANDLE_VALUE)
    return;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;
    if (_wcsicmp(fd.cFileName, keepFileName.c_str()) == 0)
      continue;
    const std::wstring full = storageDir + L"\\" + fd.cFileName;
    DeleteFileW(full.c_str()); // best-effort: skip any file held by AV scanner
  } while (FindNextFileW(hf, &fd));
  FindClose(hf);
}

inline void WriteTextFile(const std::wstring &path, const std::string &text) {
  HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hf == INVALID_HANDLE_VALUE)
    return;
  DWORD wr = 0;
  WriteFile(hf, text.data(), static_cast<DWORD>(text.size()), &wr, nullptr);
  CloseHandle(hf);
}

// Self-update the running loader.exe in-place (rename running exe -> .old,
// swap .new -> .exe, spawn new exe with --updated).
inline bool SelfUpdateLoader(const std::string &downloadUrl,
                             const std::string &expectedSha256,
                             const StatusFn &onStatus,
                             const ProgressFn &onProgress,
                             std::string &outErr) {
  outErr.clear();
  if (downloadUrl.empty()) {
    outErr = "New loader version required, but no loader binary is published.";
    return false;
  }
  const std::wstring selfPath = GetSelfExePath();
  if (selfPath.empty()) {
    outErr = "Failed to resolve loader executable path";
    return false;
  }

  const std::wstring newPath = selfPath + L".new";
  const std::wstring oldPath = selfPath + L".old";
  DeleteFileW(newPath.c_str());
  DeleteFileW(oldPath.c_str());

  if (onStatus)
    onStatus("Downloading loader update...");
  if (onProgress)
    onProgress(0.0f);

  std::string dlErr;
  if (!keyauth::DownloadHttpsFile(
          downloadUrl, newPath,
          [&](uint64_t done, uint64_t total) {
            if (onProgress && total > 0)
              onProgress(static_cast<float>(done) / static_cast<float>(total));
          },
          dlErr)) {
    outErr = "Loader update download failed: " + dlErr;
    return false;
  }

  if (!expectedSha256.empty()) {
    if (!keyauth::IsValidSha256Hex(expectedSha256)) {
      DeleteFileW(newPath.c_str());
      outErr = "Invalid loader_sha256 format on server";
      return false;
    }
    if (onStatus)
      onStatus("Verifying loader update integrity...");
    std::string actualHex;
    if (!keyauth::Sha256File(newPath, actualHex) ||
        keyauth::ToLowerAscii(actualHex) !=
            keyauth::ToLowerAscii(expectedSha256)) {
      DeleteFileW(newPath.c_str());
      outErr = "Loader update SHA-256 verification failed";
      return false;
    }
  }

  if (onStatus)
    onStatus("Applying loader update...");
  if (!MoveFileExW(selfPath.c_str(), oldPath.c_str(),
                   MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(newPath.c_str());
    outErr = "Cannot stage current loader binary (" +
             std::to_string(GetLastError()) + ")";
    return false;
  }

  if (!MoveFileExW(newPath.c_str(), selfPath.c_str(),
                   MOVEFILE_REPLACE_EXISTING)) {
    MoveFileExW(oldPath.c_str(), selfPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    DeleteFileW(newPath.c_str());
    outErr = "Cannot replace loader binary (" +
             std::to_string(GetLastError()) + ")";
    return false;
  }

  std::wstring cmd = L"\"" + selfPath + L"\" --updated";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(selfPath.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0,
                      nullptr, nullptr, &si, &pi)) {
    outErr = "Updated loader downloaded, please restart manually";
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

// Authenticated payload auto-updater: verifies local SHA-256 against the
// server manifest from /api/login, streams from /api/download with Bearer
// session auth if missing or outdated, and verifies SHA-256 before swapping.
inline bool EnsurePayloadUpdated(const keyauth::Client &client,
                                 const keyauth::LicenseResult &lic,
                                 const std::wstring &storageDir,
                                 const StatusFn &onStatus,
                                 const ProgressFn &onProgress,
                                 std::wstring &outPayloadPath,
                                 std::string &outVersion,
                                 std::string &outErr) {
  outErr.clear();
  outVersion.clear();
  const std::wstring verPath = storageDir + L"\\version.txt";

  if (onStatus)
    onStatus("Checking for updates...");
  if (onProgress)
    onProgress(0.05f);

  const std::string srvVer = keyauth::TrimAscii(lic.appVersion);
  const std::string srvSha =
      keyauth::ToLowerAscii(keyauth::TrimAscii(lic.appSha256));
  const std::string srvUrl = keyauth::TrimAscii(lic.downloadUrl);

  if (srvSha.empty()) {
    outErr = "No client build uploaded yet (upload client_runtime.exe in Admin Panel)";
    return false;
  }
  if (!keyauth::IsValidSha256Hex(srvSha)) {
    outErr = "Server app_sha256 is not a valid 64-char SHA-256 hex digest";
    return false;
  }
  outVersion = srvVer.empty() ? "latest" : srvVer;

  // Hash-versioned filename (client_<sha8>.exe) avoids Windows/AV exclusive
  // file-lock collisions against a previous client_runtime.exe image.
  const std::wstring fileName =
      L"client_" + keyauth::Utf8ToWide(srvSha.substr(0, 8)) + L".exe";
  outPayloadPath = storageDir + L"\\" + fileName;
  const std::wstring partPath = outPayloadPath + L".part";

  CleanupStalePayloadFiles(storageDir, fileName);

  // Check if local cached payload already matches server SHA-256
  std::string localSha;
  if (keyauth::Sha256File(outPayloadPath, localSha) &&
      keyauth::ToLowerAscii(localSha) == srvSha) {
    if (onStatus)
      onStatus("Up to date (v" + outVersion + ")");
    if (onProgress)
      onProgress(1.0f);
    WriteTextFile(verPath, outVersion);
    return true;
  }

  // Stream latest build from authenticated /api/download endpoint
  DeleteFileW(partPath.c_str());
  if (onStatus)
    onStatus("Downloading update v" + outVersion + "...");

  std::string dlErr;
  if (!client.DownloadPayload(
          srvUrl, partPath,
          [&](uint64_t done, uint64_t total) {
            if (onProgress) {
              if (total > 0)
                onProgress(0.10f +
                           0.80f * (static_cast<float>(done) /
                                    static_cast<float>(total)));
              else
                onProgress(0.50f);
            }
          },
          dlErr)) {
    outErr = "Update download failed: " + dlErr;
    return false;
  }

  if (onStatus)
    onStatus("Verifying update signature (SHA-256)...");
  if (onProgress)
    onProgress(0.95f);

  std::string dlSha;
  if (!keyauth::Sha256File(partPath, dlSha) ||
      keyauth::ToLowerAscii(dlSha) != srvSha) {
    DeleteFileW(partPath.c_str());
    outErr = "Update SHA-256 mismatch - file rejected for security";
    return false;
  }

  bool swapped = MoveFileExW(partPath.c_str(), outPayloadPath.c_str(),
                             MOVEFILE_REPLACE_EXISTING) != 0;
  if (!swapped) {
    if (onStatus)
      onStatus("Closing previous client instance...");
    TerminateOldClientInstances();
    for (int i = 0; i < 6 && !swapped; ++i) {
      Sleep(120);
      swapped = MoveFileExW(partPath.c_str(), outPayloadPath.c_str(),
                            MOVEFILE_REPLACE_EXISTING) != 0;
    }
  }
  if (!swapped) {
    const DWORD err = GetLastError();
    DeleteFileW(partPath.c_str());
    outErr = "Cannot finalize client binary (Win32 error " +
             std::to_string(err) + ")";
    return false;
  }

  CleanupStalePayloadFiles(storageDir, fileName);
  WriteTextFile(verPath, outVersion);
  if (onStatus)
    onStatus("Updated to v" + outVersion);
  if (onProgress)
    onProgress(1.0f);
  return true;
}

// Spawn the verified payload binary, passing the live session via an
// inherited anonymous pipe (never exposed in command-line arguments).
inline bool LaunchPayloadAuthenticated(const std::wstring &payloadPath,
                                       const keyauth::Client &client,
                                       int64_t expiryUnix,
                                       HANDLE &outProcHandle,
                                       std::string &outErr) {
  outProcHandle = nullptr;
  outErr.clear();

  // Ensure no stale overlay instance is left running before spawning the new one.
  TerminateOldClientInstances();

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hRead = nullptr, hWrite = nullptr;
  if (!CreatePipe(&hRead, &hWrite, &sa, 4096)) {
    outErr = "CreatePipe failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  SetHandleInformation(hWrite, HANDLE_FLAG_INHERIT, 0);

  const std::string handshake =
      "sessionid=" + client.SessionId() + "\n" +
      "name=" + client.AppName() + "\n" +
      "expiry=" + std::to_string(expiryUnix) + "\n";

  DWORD wr = 0;
  const BOOL wroteOk = WriteFile(hWrite, handshake.data(),
                                 static_cast<DWORD>(handshake.size()), &wr,
                                 nullptr);
  CloseHandle(hWrite);
  if (!wroteOk || wr != handshake.size()) {
    CloseHandle(hRead);
    outErr = "Failed to stage auth handshake";
    return false;
  }

  wchar_t hStr[32]{};
  std::swprintf(hStr, std::size(hStr), L"%llu",
                static_cast<unsigned long long>(
                    reinterpret_cast<uintptr_t>(hRead)));

  std::wstring cmd = L"\"" + payloadPath + L"\" --auth-pipe " + hStr + L" " +
                     loader_cfg::kTargetProcessW;

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(payloadPath.c_str(), &cmd[0], nullptr, nullptr,
                                 TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                                 &pi);
  CloseHandle(hRead);
  if (!ok) {
    outErr = "Failed to start client (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  CloseHandle(pi.hThread);
  outProcHandle = pi.hProcess;
  return true;
}

} // namespace updater
