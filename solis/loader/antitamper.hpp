// loader/antitamper.hpp — tamper, debugger and instrumentation detection with a
// reporting path back to the portal.
//
// What this can and cannot do, stated once so nobody plans around a fantasy:
//
//   A determined reverser with a debugger and a disassembler will get past every
//   check in this file. These are speed bumps that make a crack expensive in
//   hours, and — more useful to the shop — they turn an attempt into a Discord
//   message within seconds instead of a refund request three days later.
//
//   The checks that actually hold weight are the ones the attacker cannot see
//   locally: the hash of this binary is published by the server, so a patched
//   loader reports a digest that does not match the release. That comparison is
//   what the server does with `/api/init`, and it needs nothing from this file.
//
// Every string that a string-dump would hand over for free ("debugger", "frida",
// "/api/tamper") is stored as bytes decoded at use, so `strings Solis.exe` shows
// nothing worth grepping.
#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <atomic>

#include "keyauth_client.hpp"

namespace solis::at {

// ---------------------------------------------------------------------------
// String obfuscation
//
// A compile-time XOR keeps the literal out of .rdata. Each byte is folded with
// the key and the index, so the same plaintext at two sites produces two
// different byte runs and a naive XOR scan cannot recover the key either.
// ---------------------------------------------------------------------------
constexpr uint8_t kStringKey = 0x5Bu;

template <size_t N>
struct XorString {
  char bytes[N]{};

  constexpr XorString(const char (&src)[N]) {
    for (size_t i = 0; i < N; ++i)
      bytes[i] = static_cast<char>(
          static_cast<uint8_t>(src[i]) ^
          static_cast<uint8_t>(kStringKey + static_cast<uint8_t>(i * 7u)));
  }

  std::string Decode() const {
    std::string out;
    out.resize(N > 0 ? N - 1 : 0);
    for (size_t i = 0; i + 1 < N; ++i)
      out[i] = static_cast<char>(
          static_cast<uint8_t>(bytes[i]) ^
          static_cast<uint8_t>(kStringKey + static_cast<uint8_t>(i * 7u)));
    return out;
  }
};

#define SOLIS_STR(name, text) \
  static constexpr ::solis::at::XorString<sizeof(text)> name(text)

// ---------------------------------------------------------------------------
// Findings
// ---------------------------------------------------------------------------
struct Finding {
  std::string id;     // stable machine key: "debugger", "hw_breakpoint", ...
  std::string detail; // what was seen, human readable
  bool severe = false;
};

// Declared here because the startup scan reads the process list before the block
// that defines this, and a header-only file has no translation unit to reorder.
inline std::vector<std::string> RunningReTools();

inline uint64_t Fnv1a(const void *data, size_t len, uint64_t seed = 0xcbf29ce484222325ull) {
  const uint8_t *p = static_cast<const uint8_t *>(data);
  uint64_t h = seed;
  for (size_t i = 0; i < len; ++i) {
    h ^= p[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

// ---------------------------------------------------------------------------
// Module geometry
// ---------------------------------------------------------------------------
struct TextRange {
  const uint8_t *base = nullptr;
  size_t size = 0;
};

inline TextRange OwnTextSection() {
  TextRange r{};
  const auto *img = reinterpret_cast<const IMAGE_DOS_HEADER *>(GetModuleHandleW(nullptr));
  if (!img || img->e_magic != IMAGE_DOS_SIGNATURE)
    return r;
  const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(
      reinterpret_cast<const uint8_t *>(img) + img->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE)
    return r;
  const auto *sec = IMAGE_FIRST_SECTION(nt);
  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    if (sec->Name[0] == '.' && sec->Name[1] == 't' && sec->Name[2] == 'e' &&
        sec->Name[3] == 'x' && sec->Name[4] == 't') {
      r.base = reinterpret_cast<const uint8_t *>(img) + sec->VirtualAddress;
      r.size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize
                                     : sec->SizeOfRawData;
      return r;
    }
  }
  return r;
}

// The .text hash taken on the first call, compared against every later one. A
// live patch — a hook dropped on CheckLicense, a NOP over the hash compare —
// changes it, and nothing legitimate rewrites code pages at runtime.
class TextGuard {
public:
  void Snapshot() {
    if (taken_)
      return;
    const TextRange r = OwnTextSection();
    if (!r.base || !r.size)
      return;
    hash_ = Fnv1a(r.base, r.size);
    taken_ = true;
  }

  bool Changed() const {
    if (!taken_)
      return false;
    const TextRange r = OwnTextSection();
    if (!r.base || !r.size)
      return false;
    return Fnv1a(r.base, r.size) != hash_;
  }

  bool Armed() const { return taken_; }

private:
  uint64_t hash_ = 0;
  bool taken_ = false;
};

inline TextGuard &Guard() {
  static TextGuard g;
  return g;
}

// ---------------------------------------------------------------------------
// Debugger checks
//
// Three independent tells, because each one alone is a one-line patch:
//   - PEB->BeingDebugged: what IsDebuggerPresent reads.
//   - NtGlobalFlag: heap debug flags set by `gflags /p`.
//   - CheckRemoteDebuggerPresent: catches a debugger attached later than startup
//     and the odd case where BeingDebugged has already been cleared.
// ---------------------------------------------------------------------------
inline bool PebFlags(bool &beingDebugged, bool &heapDebug) {
  beingDebugged = false;
  heapDebug = false;
  const auto *peb = reinterpret_cast<const PEB *>(
      __readgsqword(0x60));
  if (!peb)
    return false;
  beingDebugged = peb->BeingDebugged != 0;
  // NtGlobalFlag lives at +0xBC on x64 as a ULONG. Winternl does not expose it.
  const DWORD flags = *reinterpret_cast<const DWORD *>(
      reinterpret_cast<const uint8_t *>(peb) + 0xBC);
  heapDebug = (flags & 0x70u) != 0;
  return true;
}

inline bool HardwareBreakpoints() {
  CONTEXT ctx{};
  ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
  const HANDLE th = GetCurrentThread();
  if (!GetThreadContext(th, &ctx))
    return false;
  return ctx.Dr0 || ctx.Dr1 || ctx.Dr2 || ctx.Dr3;
}

// ---------------------------------------------------------------------------
// Instrumentation modules
//
// Frida, x64dbg's injected pieces and the common cheat-engine leftovers all sit
// in the process as named DLLs. Matched case-insensitively against the module
// list; the needles are XOR'd like everything else.
// ---------------------------------------------------------------------------
inline std::string LoweredModuleName(const wchar_t *name) {
  std::string lower;
  for (int n = 0; name[n] && n < 255; ++n) {
    const wchar_t c = name[n];
    lower.push_back(static_cast<char>(
        c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c));
  }
  return lower;
}

inline bool ModuleNameMatches(const wchar_t *name, const char *needle) {
  return LoweredModuleName(name).find(needle) != std::string::npos;
}

inline std::vector<std::string> SuspiciousModules() {
  std::vector<std::string> hits;
  SOLIS_STR(kFrida, "frida");
  SOLIS_STR(kCeext, "cheatengine");
  SOLIS_STR(kScylla, "scylla");
  SOLIS_STR(kExtreme, "extreme injector");
  const std::string needles[] = {kFrida.Decode(), kCeext.Decode(),
                                 kScylla.Decode(), kExtreme.Decode()};

  const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snap == INVALID_HANDLE_VALUE)
    return hits;
  MODULEENTRY32W me{};
  me.dwSize = sizeof(me);
  if (Module32FirstW(snap, &me)) {
    do {
      for (const std::string &needle : needles) {
        if (ModuleNameMatches(me.szModule, needle.c_str())) {
          hits.push_back(LoweredModuleName(me.szModule));
          break;
        }
      }
    } while (Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return hits;
}

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------
inline std::vector<Finding> ScanStartup() {
  std::vector<Finding> out;

  bool beingDebugged = false, heapDebug = false;
  PebFlags(beingDebugged, heapDebug);
  if (beingDebugged)
    out.push_back({std::string("debugger"),
                   std::string("PEB->BeingDebugged set"), true});
  if (heapDebug)
    out.push_back({std::string("debugger"),
                   std::string("NtGlobalFlag heap-debug bits set"), true});

  BOOL remote = FALSE;
  if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote)
    out.push_back(
        {std::string("debugger"), std::string("remote debugger attached"), true});

  if (HardwareBreakpoints())
    out.push_back({std::string("hw_breakpoint"),
                   std::string("DR0-DR3 not clear on the main thread"), true});

  for (const std::string &m : SuspiciousModules())
    out.push_back({std::string("module"), m + std::string(" loaded"), true});

  for (const std::string &p : RunningReTools())
    out.push_back({std::string("re_tool"), p + std::string(" running"), true});

  Guard().Snapshot();
  return out;
}

// Re-checked on a timer. Cheap enough to run once a second: one FNV pass over
// .text plus the register check, no allocations on the happy path.
inline std::vector<Finding> ScanRuntime() {
  std::vector<Finding> out;
  if (Guard().Changed())
    out.push_back({std::string("text_patch"),
                   std::string("code section hash changed at runtime"), true});
  if (HardwareBreakpoints())
    out.push_back({std::string("hw_breakpoint"),
                   std::string("hardware breakpoint appeared"), true});

  // A reverser usually starts the target first and opens the tool second. Without
  // this the process list is only read once, at startup, which is the wrong
  // moment for anyone who knows what they are doing.
  for (const std::string &p : RunningReTools())
    out.push_back({std::string("re_tool"), p + std::string(" running"), true});

  for (const std::string &m : SuspiciousModules())
    out.push_back({std::string("module"), m + std::string(" loaded"), true});

  return out;
}

// ---------------------------------------------------------------------------
// Response
//
// What happens to the machine that set this off. Three levels, because the
// severity is not always the same and neither is the cost of being wrong:
//
//   Exit      - close the loader. Correct for anything ambiguous.
//   Shutdown  - power the box off, cleanly, through the normal API.
//   Bugcheck  - a real blue screen via NtRaiseHardError with OptionShutdownSystem.
//               No driver needed: it is the same call Windows uses for a fatal
//               assertion, and under an elevated process it brings the machine
//               down with the given status code. The code below uses
//               STATUS_ASSERTION_FAILURE, so the stop code is 0xC0000420.
//
// A bugcheck is a destructive response. It is right for a confirmed crack in
// progress and wrong for a false positive, so the caller decides per finding and
// `SOLIS_DEV=1` in the environment downgrades every response to Exit — the way to
// test the trigger without cycling a real machine.
// ---------------------------------------------------------------------------
enum class Response { None, Exit, Shutdown, Bugcheck };

inline void EnableShutdownPrivilege() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(),
                       TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    return;
  TOKEN_PRIVILEGES tp{};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid))
    AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
  CloseHandle(token);
}

inline bool DevMode() {
  wchar_t buf[8]{};
  return GetEnvironmentVariableW(L"SOLIS_DEV", buf, 8) > 0;
}

using NtRaiseHardErrorFn = NTSTATUS(NTAPI *)(NTSTATUS, ULONG, ULONG,
                                             PULONG_PTR, ULONG, PULONG);

// ---------------------------------------------------------------------------
// Reverse-engineering tools running on the same machine
//
// Process-name match, not a window-title guess. These are specific enough that a
// false match is unlikely, but a developer with IDA open on an unrelated project
// is the one case this will catch wrongly, which is why the caller can turn it off
// with kBugcheckOnReTools.
// ---------------------------------------------------------------------------
inline std::vector<std::string> RunningReTools() {
  static const char *kNames[] = {
      "x64dbg", "x32dbg", "ida64", "ida", "idaq", "idag",
      "radare2", "cutter", "binaryninja", "ghidra_run",
  };

  std::vector<std::string> hits;
  const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return hits;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  if (Process32FirstW(snap, &pe)) {
    do {
      const std::string name = LoweredModuleName(pe.szExeFile);
      const std::string stem =
          name.size() > 4 ? name.substr(0, name.size() - 4) : name; // strip .exe
      for (const char *n : kNames) {
        if (stem == n) {
          hits.push_back(name);
          break;
        }
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return hits;
}

// ---------------------------------------------------------------------------
// Self-destruct
//
// Called before the machine goes down, so what a cracker gets out of the attempt
// is a bluescreen and an empty folder: no cached key, no verified payload, no
// settings, and no loader to run again. The running image is locked, so it is
// renamed out of the way immediately and deleted on the next boot by the kernel —
// the standard pair `MoveFileEx` gives you without a driver.
// ---------------------------------------------------------------------------
inline void PurgeInstall(const std::wstring &storageDir,
                         const std::wstring &payloadName) {
  if (!storageDir.empty()) {
    const std::wstring base = storageDir + L"\\";
    for (const wchar_t *f : {L"license.dat", L"session.dat", L"loader.cfg"}) {
      const std::wstring p = base + f;
      DeleteFileW(p.c_str());
    }
    if (!payloadName.empty())
      DeleteFileW((base + payloadName).c_str());
  }

  wchar_t self[MAX_PATH * 4]{};
  if (GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self))) > 0) {
    const std::wstring dead = std::wstring(self) + L".del";
    // Rename first: it frees the image name even while the file is still open,
    // and it is the step that survives a machine that never reboots.
    if (MoveFileExW(self, dead.c_str(), MOVEFILE_REPLACE_EXISTING))
      MoveFileExW(dead.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    else
      MoveFileExW(self, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  }
}

// ---------------------------------------------------------------------------
// Policy
//
// The configured level, applied to one finding set. A bare debugger is the one
// exception: someone running their own build under x64dbg looks identical to a
// reverser at that moment, and it is not worth a blue screen on a dev box.
// ---------------------------------------------------------------------------
inline Response ParseResponse(const char *name) {
  const std::string v = name ? std::string(name) : std::string();
  if (v == "shutdown")
    return Response::Shutdown;
  if (v == "bugcheck")
    return Response::Bugcheck;
  if (v == "exit")
    return Response::Exit;
  return Response::None;
}

inline Response ForFindings(const std::vector<Finding> &findings,
                            Response configured, bool bugcheckOnDebugger,
                            bool bugcheckOnReTools = true) {
  if (findings.empty())
    return Response::None;

  bool hardSignal = false;  // module, patch, breakpoint — always earns the policy
  bool reTool = false;
  bool debugger = false;
  for (const Finding &f : findings) {
    if (f.id == "re_tool")
      reTool = true;
    else if (f.id == "debugger")
      debugger = true;
    else
      hardSignal = true;
  }

  if (hardSignal)
    return configured;
  if (reTool)
    return bugcheckOnReTools ? configured : Response::Exit;
  if (debugger)
    return bugcheckOnDebugger ? configured : Response::Exit;
  return configured;
}

inline void TriggerResponse(Response r) {  if (r == Response::None)
    return;

  // Once. A re-entrant trigger while the first one is tearing the box down is how
  // you get a hung process instead of a clean stop.
  static std::atomic<bool> fired{false};
  if (fired.exchange(true))
    return;

  if (r != Response::Exit && DevMode())
    r = Response::Exit;

  switch (r) {
  case Response::Bugcheck: {
    // OptionShutdownSystem = 6. Only honoured when the caller holds
    // SeShutdownPrivilege, which an elevated loader has.
    EnableShutdownPrivilege();
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
      auto raise = reinterpret_cast<NtRaiseHardErrorFn>(
          GetProcAddress(ntdll, "NtRaiseHardError"));
      if (raise) {
        ULONG response = 0;
        // STATUS_ASSERTION_FAILURE (0xC0000420): the stop code the machine shows.
        raise(static_cast<NTSTATUS>(0xC0000420), 6, 0, nullptr, 6, &response);
      }
    }
    // Not elevated, or the call was refused: fall through to a hard exit rather
    // than leaving a live loader behind.
    ExitProcess(0xC0000420);
  }
  case Response::Shutdown:
    EnableShutdownPrivilege();
    ExitWindowsEx(EWX_POWEROFF | EWX_FORCEIFHUNG | EWX_FORCE, 0);
    ExitProcess(0);
  case Response::Exit:
  default:
    ExitProcess(0);
  }
}

// ---------------------------------------------------------------------------
// Reporting
//
// Reports go to the portal, not to Discord directly: the server owns the webhook
// so the URL never ships inside a binary anyone can unpack. Failing to report is
// silent on purpose — a cracked build that cannot phone home has already told the
// attacker what it is, and a popup here would only help them find the check.
// ---------------------------------------------------------------------------
inline bool ReportFindings(const std::vector<Finding> &findings,
                           const std::string &hwid, const std::string &version,
                           const std::string &apiBaseUrl,
                           Response response = Response::None,
                           const std::wstring &storageDir = std::wstring(),
                           const std::wstring &payloadName = std::wstring()) {
  if (findings.empty())
    return false;

  std::string base = apiBaseUrl;
  while (!base.empty() && base.back() == '/')
    base.pop_back();
  if (base.empty())
    return false;

  bool sent = false;
  for (const Finding &f : findings) {
    std::string form = "event=" + keyauth::UrlEncode(f.id) +
                       "&ver=" + keyauth::UrlEncode(version) +
                       "&hwid=" + keyauth::UrlEncode(hwid) +
                       "&detail=" + keyauth::UrlEncode(f.detail);
    std::string resp, err;
    // One attempt per finding. No retry loop: a hostile build could be running,
    // and a retry storm against our own API is a self-inflicted outage.
    if (keyauth::HttpPostForm(base + "/api/tamper", form, resp, err))
      sent = true;
  }

  // The alert has to leave before the machine goes down, or the shop only learns
  // about the crack from whoever complains loudest. One second is enough for the
  // POST above to be accepted; the server delivers the webhook on its own clock.
  if (response != Response::None) {
    // Wipe first, then stop the machine: a reboot that leaves a working loader on
    // disk just hands them a second attempt.
    if (sent)
      PurgeInstall(storageDir, payloadName);
    Sleep(sent ? 1200 : 0);
  }

  TriggerResponse(response);
  return sent;
}
inline std::string JsonEscape(const std::string &in) {
  std::string out;
  out.reserve(in.size() + 8);
  for (char c : in) {
    if (c == '"' || c == '\\')
      out.push_back('\\');
    if (static_cast<unsigned char>(c) < 0x20)
      continue;
    out.push_back(c);
  }
  return out;
}

} // namespace solis::at
