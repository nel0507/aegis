// c:\Users\valmo\Desktop\tools\Projects\rosesp\dropprobe.cpp
// Read-only CPython 2.7 + NeoX inspector for parachute / skydive / drop
// physics. Reuses verified offsets from rosesp.cpp. Never calls
// WriteProcessMemory.

#include <windows.h>

#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr uint64_t kMainAppRva = 0x31F53C0;
constexpr uint64_t kRegistryRva = 0x3202B70;
constexpr uint64_t kMainAppClient = 0x18;
constexpr uint64_t kClientEntityMap = 0xFC0;
constexpr uint64_t kMapSentinel = 0x08;
constexpr uint64_t kMapCount = 0x10;
constexpr uint64_t kNodeNext = 0x00;
constexpr uint64_t kNodeId = 0x10;
constexpr uint64_t kNodeKey = 0x18;
constexpr uint64_t kNodeSlot = 0x20;
constexpr uint64_t kEntityPosition = 0x1C;
constexpr uint64_t kEntityYaw = 0x44;
constexpr uint64_t kEntityPitch = 0x48;
constexpr uint64_t kEntityHeight = 0x1A4;
constexpr uint64_t kEntityPyDict = 0x1B0;

constexpr uint64_t kRegistrySpace = 0x10;
constexpr uint64_t kSpaceCamera = 0x900;
constexpr uint64_t kCameraFromSpace = 0x18;
constexpr uint64_t kHolderFromCamera = 0x38;
constexpr uint64_t kHolderEye = 0xC8;

constexpr uint64_t kPyStrTypeRva = 0x2E56650;
constexpr uint64_t kPyIntTypeRva = 0x2E59CC0;
constexpr uint64_t kPyFloatTypeRva = 0x2E5B570;
constexpr uint64_t kPyBoolTypeRva = 0x2E61460;
constexpr uint64_t kPyListTypeRva = 0x2E58280;
constexpr uint64_t kPyDictTypeRva = 0x2E650F0;

constexpr uint64_t kPyInterpHeadRva = 0x3ACCB28;
constexpr uint64_t kPyInterpModulesOff = 0x10;
constexpr uint64_t kPyModuleDictOff = 0x10;
constexpr uint64_t kMetaCObjectDict = 0x68;

struct PyDictEntry {
  int64_t me_hash;
  uint64_t me_key;
  uint64_t me_value;
};

HANDLE g_proc = nullptr;
uint64_t g_base = 0;
FILE *g_logFile = nullptr;

void Logf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::vprintf(fmt, ap);
  va_end(ap);
  if (g_logFile) {
    va_start(ap, fmt);
    std::vfprintf(g_logFile, fmt, ap);
    va_end(ap);
  }
}

void FlushLogs() {
  std::fflush(stdout);
  if (g_logFile)
    std::fflush(g_logFile);
}

bool ReadMem(uint64_t va, void *out, size_t len) {
  if (!g_proc || !va)
    return false;
  SIZE_T got = 0;
  if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(va), out, len, &got))
    return false;
  return got == len;
}

template <typename T> bool Read(uint64_t va, T &out) {
  return ReadMem(va, &out, sizeof(T));
}

bool PlausiblePointer(uint64_t p) {
  return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull && (p & 3) == 0;
}

uint64_t DeobfuscatePointer(uint64_t v, uint64_t key) {
  const uint64_t doubled = ~v << 1;
  const uint64_t mixed =
      ((doubled ^ (v >> 1)) & 0x5555555555555555ull) ^ doubled;
  return mixed ^ key;
}

bool EnableDebugPrivilege() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    return false;
  LUID luid{};
  if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
    CloseHandle(token);
    return false;
  }
  TOKEN_PRIVILEGES tp{};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Luid = luid;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  const BOOL ok =
      AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
  const DWORD err = GetLastError();
  CloseHandle(token);
  return ok && err == ERROR_SUCCESS;
}

DWORD FindProcessId(const wchar_t *name) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return 0;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  DWORD pid = 0;
  if (Process32FirstW(snap, &pe)) {
    do {
      if (_wcsicmp(pe.szExeFile, name) == 0) {
        pid = pe.th32ProcessID;
        break;
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return pid;
}

uint64_t ModuleBase(DWORD pid, const wchar_t *name) {
  HANDLE snap =
      CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if (snap == INVALID_HANDLE_VALUE)
    return 0;
  MODULEENTRY32W me{};
  me.dwSize = sizeof(me);
  uint64_t base = 0;
  if (Module32FirstW(snap, &me)) {
    do {
      if (_wcsicmp(me.szModule, name) == 0) {
        base = reinterpret_cast<uint64_t>(me.modBaseAddr);
        break;
      }
    } while (Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return base;
}

std::string ToLower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool ContainsAny(const std::string &hay,
                 const std::vector<const char *> &needles) {
  const std::string low = ToLower(hay);
  for (const char *n : needles) {
    if (low.find(n) != std::string::npos)
      return true;
  }
  return false;
}

std::string ReadPyStringEx(uint64_t va, size_t maxLen = 160) {
  if (!PlausiblePointer(va))
    return {};
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)) || q[1] != g_base + kPyStrTypeRva)
    return {};
  if (q[2] == 0 || q[2] > maxLen)
    return {};
  std::string out(static_cast<size_t>(q[2]), '\0');
  if (!ReadMem(va + 0x20, &out[0], static_cast<SIZE_T>(q[2])))
    return {};
  return out;
}

std::string ReadPyObjectTypeName(uint64_t pyObj) {
  if (!PlausiblePointer(pyObj))
    return {};
  uint64_t tp = 0, namePtr = 0;
  if (!Read(pyObj + 0x08, tp) || !PlausiblePointer(tp))
    return {};
  if (!Read(tp + 0x18, namePtr) || namePtr < 0x10000 ||
      namePtr >= 0x00007FFFFFFFFFFFull)
    return {};
  char buf[64]{};
  SIZE_T got = 0;
  if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(namePtr), buf,
                         sizeof(buf) - 1, &got) ||
      got == 0)
    return {};
  size_t len = 0;
  while (len < got && buf[len] >= 0x20 && buf[len] < 0x7F)
    ++len;
  return std::string(buf, len);
}

bool ReadPyDictEntriesPageChunked(uint64_t dictVa, uint32_t maxEntries,
                                  std::vector<PyDictEntry> &outTbl) {
  outTbl.clear();
  if (!PlausiblePointer(dictVa))
    return false;
  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return false;
  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
  if (used == 0 || mask > 65536 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return false;
  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), maxEntries);
  if (cnt == 0)
    return false;
  outTbl.resize(cnt);
  uint8_t *dst = reinterpret_cast<uint8_t *>(outTbl.data());
  const size_t totalBytes = outTbl.size() * sizeof(PyDictEntry);
  size_t readBytes = 0;
  for (size_t off = 0; off < totalBytes;) {
    const size_t pageLeft =
        0x1000 - static_cast<size_t>((tblVa + off) & 0xFFFull);
    const size_t chunk = (std::min)(pageLeft, totalBytes - off);
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(tblVa + off),
                           dst + off, chunk, &got) ||
        got == 0)
      break;
    readBytes += got;
    off += got;
  }
  outTbl.resize(readBytes / sizeof(PyDictEntry));
  return !outTbl.empty();
}

uint64_t FindPyObjectDict(uint64_t objVa) {
  if (!PlausiblePointer(objVa))
    return 0;
  uint64_t fastDict = 0;
  if (Read(objVa + kMetaCObjectDict, fastDict) && PlausiblePointer(fastDict)) {
    uint64_t dh[2]{};
    if (ReadMem(fastDict, dh, sizeof(dh)) && dh[1] == g_base + kPyDictTypeRva)
      return fastDict;
  }
  for (int i = 2; i < 52; ++i) {
    uint64_t cand = 0;
    if (!Read(objVa + static_cast<uint64_t>(i) * 8, cand))
      break;
    if (!PlausiblePointer(cand))
      continue;
    uint64_t dh[2]{};
    if (ReadMem(cand, dh, sizeof(dh)) && dh[1] == g_base + kPyDictTypeRva)
      return cand;
  }
  return 0;
}

bool DictLookup(uint64_t dictVa, const char *key, uint64_t &outVal) {
  outVal = 0;
  std::vector<PyDictEntry> tbl;
  if (!ReadPyDictEntriesPageChunked(dictVa, 4096u, tbl))
    return false;
  for (const auto &e : tbl) {
    if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
      continue;
    if (ReadPyStringEx(e.me_key, 128) == key) {
      outVal = e.me_value;
      return true;
    }
  }
  return false;
}

bool ReadPyIntOrFloat(uint64_t va, double &out) {
  if (!PlausiblePointer(va))
    return false;
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)))
    return false;
  if (q[1] == g_base + kPyIntTypeRva || q[1] == g_base + kPyBoolTypeRva) {
    out = static_cast<double>(static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
    return true;
  }
  if (q[1] == g_base + kPyFloatTypeRva) {
    std::memcpy(&out, &q[2], sizeof(out));
    return std::isfinite(out) != 0;
  }
  return false;
}

std::string FormatPyValue(uint64_t va) {
  if (!PlausiblePointer(va))
    return "null";
  uint64_t q[4]{};
  if (!ReadMem(va, q, sizeof(q)))
    return "<unreadable>";
  const uint64_t tp = q[1];
  char buf[160]{};
  if (tp == g_base + kPyIntTypeRva) {
    const int32_t v = static_cast<int32_t>(q[2] & 0xFFFFFFFFull);
    std::snprintf(buf, sizeof(buf), "int(%d) @0x%llX", v,
                  static_cast<unsigned long long>(va));
    return buf;
  }
  if (tp == g_base + kPyBoolTypeRva) {
    const int32_t v = static_cast<int32_t>(q[2] & 0xFFFFFFFFull);
    std::snprintf(buf, sizeof(buf), "bool(%s) @0x%llX", v ? "True" : "False",
                  static_cast<unsigned long long>(va));
    return buf;
  }
  if (tp == g_base + kPyFloatTypeRva) {
    double d = 0.0;
    std::memcpy(&d, &q[2], sizeof(d));
    std::snprintf(buf, sizeof(buf), "float(%.6g) @0x%llX", d,
                  static_cast<unsigned long long>(va));
    return buf;
  }
  if (tp == g_base + kPyStrTypeRva) {
    std::string s = ReadPyStringEx(va, 80);
    for (char &c : s) {
      if (static_cast<unsigned char>(c) < 0x20 ||
          static_cast<unsigned char>(c) >= 0x7F)
        c = '.';
    }
    return "str(\"" + s + "\")";
  }
  if (tp == g_base + kPyListTypeRva) {
    std::snprintf(buf, sizeof(buf), "list[len=%llu] @0x%llX",
                  static_cast<unsigned long long>(q[2]),
                  static_cast<unsigned long long>(va));
    return buf;
  }
  if (tp == g_base + kPyDictTypeRva) {
    const uint32_t used = static_cast<uint32_t>(q[3] & 0xFFFFFFFFull);
    std::snprintf(buf, sizeof(buf), "dict[used=%u] @0x%llX", used,
                  static_cast<unsigned long long>(va));
    return buf;
  }
  std::string tn = ReadPyObjectTypeName(va);
  if (tn.empty())
    tn = "unknown";
  if (tn == "tuple") {
    std::snprintf(buf, sizeof(buf), "tuple[len=%llu] @0x%llX",
                  static_cast<unsigned long long>(q[2]),
                  static_cast<unsigned long long>(va));
    return buf;
  }
  if (tn.find("Vector3") != std::string::npos) {
    float v[3]{};
    if (ReadMem(va - 0x10, v, sizeof(v))) {
      std::snprintf(buf, sizeof(buf), "%s(%.3f, %.3f, %.3f) @0x%llX",
                    tn.c_str(), v[0], v[1], v[2],
                    static_cast<unsigned long long>(va));
      return buf;
    }
  }
  std::snprintf(buf, sizeof(buf), "<%s> @0x%llX", tn.c_str(),
                static_cast<unsigned long long>(va));
  return buf;
}

bool IsPyScalarOrVec(uint64_t va) {
  if (!PlausiblePointer(va))
    return false;
  uint64_t q[2]{};
  if (!ReadMem(va, q, sizeof(q)))
    return false;
  const uint64_t tp = q[1];
  if (tp == g_base + kPyIntTypeRva || tp == g_base + kPyBoolTypeRva ||
      tp == g_base + kPyFloatTypeRva || tp == g_base + kPyStrTypeRva)
    return true;
  const std::string tn = ReadPyObjectTypeName(va);
  return tn.find("Vector") != std::string::npos;
}

void DumpNativeFloats(uint64_t ptr, const char *prefix,
                      size_t maxBytes = 0x180) {
  if (!PlausiblePointer(ptr))
    return;
  std::vector<uint8_t> raw(maxBytes, 0);
  if (!ReadMem(ptr, raw.data(), raw.size()))
    return;
  std::string out;
  int shown = 0;
  for (size_t off = 0x10; off + 4 <= maxBytes; off += 4) {
    float f = 0.0f;
    std::memcpy(&f, raw.data() + off, 4);
    if (std::isfinite(f) && std::fabs(f) >= 0.01f && std::fabs(f) <= 20000.0f) {
      // Highlight physics-plausible numbers (75, 100, 150, 300, 450, 500, 585,
      // etc.)
      char b[48];
      std::snprintf(b, sizeof(b), "+0x%zX=%.3g ", off, f);
      out += b;
      if (++shown >= 28)
        break;
    }
  }
  if (!out.empty()) {
    Logf("%s[floats @0x%llX] %s\n", prefix,
         static_cast<unsigned long long>(ptr), out.c_str());
  }
}

void DumpSubDictRecursive(uint64_t objOrDictVa, const char *prefix,
                          int maxPrint, int depth) {
  if (!PlausiblePointer(objOrDictVa) || depth > 2)
    return;
  uint64_t dictVa = 0;
  uint64_t dh[2]{};
  if (ReadMem(objOrDictVa, dh, sizeof(dh)) &&
      dh[1] == g_base + kPyDictTypeRva) {
    dictVa = objOrDictVa;
  } else {
    dictVa = FindPyObjectDict(objOrDictVa);
  }
  if (!dictVa) {
    // Possibly a native C++ object without Python __dict__ â€” dump floats &
    // scan ptrs
    const std::string tn = ReadPyObjectTypeName(objOrDictVa);
    if (!tn.empty() && tn != "NoneType" && tn != "list" && tn != "tuple" &&
        tn != "function") {
      DumpNativeFloats(objOrDictVa, prefix, 0x180);
      // Check first 8 qwords for embedded native pointer (typical NeoX C++
      // wrapper at +0x10..+0x28)
      uint64_t q[8]{};
      if (ReadMem(objOrDictVa, q, sizeof(q))) {
        for (int i = 2; i < 8; ++i) {
          if (PlausiblePointer(q[i])) {
            uint64_t vt = 0;
            if (Read(q[i], vt) && vt >= g_base && vt < g_base + 0x5000000ull) {
              Logf("%s[cppPtr +0x%X -> 0x%llX vtbl=base+0x%llX]\n", prefix,
                   i * 8, static_cast<unsigned long long>(q[i]),
                   static_cast<unsigned long long>(vt - g_base));
              DumpNativeFloats(q[i], prefix, 0x200);
            }
          }
        }
      }
    }
    return;
  }

  std::vector<PyDictEntry> tbl;
  if (!ReadPyDictEntriesPageChunked(dictVa, 1024u, tbl))
    return;
  int printed = 0;
  for (const auto &e : tbl) {
    if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
      continue;
    std::string k = ReadPyStringEx(e.me_key, 128);
    if (k.empty()) {
      uint64_t kq[3]{};
      if (ReadMem(e.me_key, kq, sizeof(kq)) &&
          kq[1] == g_base + kPyIntTypeRva) {
        k = std::to_string(static_cast<int32_t>(kq[2] & 0xFFFFFFFFull));
      } else {
        continue;
      }
    }
    if (k.size() >= 2 && k[0] == '_' && k[1] == '_')
      continue;
    const std::string tn = ReadPyObjectTypeName(e.me_value);
    if (tn == "function" || tn == "builtin_function_or_method" ||
        tn == "module")
      continue;
    Logf("%s%s = %s\n", prefix, k.c_str(), FormatPyValue(e.me_value).c_str());

    if (depth < 2 && !IsPyScalarOrVec(e.me_value) && tn != "NoneType" &&
        tn != "list" && tn != "tuple") {
      if (ContainsAny(k, {"phys", "move", "unit", "char", "ctrl", "para", "sky",
                          "fall", "glid", "mode", "speed", "grav", "vel",
                          "motor", "body", "agent"})) {
        std::string nextPref = std::string(prefix) + "  ";
        DumpSubDictRecursive(e.me_value, nextPref.c_str(), 45, depth + 1);
      }
    }
    if (++printed >= maxPrint) {
      Logf("%s... (truncated at %d)\n", prefix, maxPrint);
      break;
    }
  }
}

bool ReadCameraEye(float eye[3]) {
  uint64_t reg = 0, space = 0, camWrap = 0, cam = 0, holder = 0;
  if (!Read(g_base + kRegistryRva, reg) || !PlausiblePointer(reg))
    return false;
  if (!Read(reg + kRegistrySpace, space) || !PlausiblePointer(space))
    return false;
  if (!Read(space + kSpaceCamera, camWrap) || !PlausiblePointer(camWrap))
    return false;
  if (!Read(camWrap + kCameraFromSpace, cam) || !PlausiblePointer(cam))
    return false;
  if (!Read(cam + kHolderFromCamera, holder) || !PlausiblePointer(holder))
    return false;
  return ReadMem(holder + kHolderEye, eye, sizeof(float) * 3);
}

bool FindLocalEntity(uint64_t &outObj, uint32_t &outId, float outPos[3],
                     uint32_t &outEntCount) {
  outObj = 0;
  outId = 0;
  outEntCount = 0;
  float eye[3]{};
  const bool hasEye = ReadCameraEye(eye);
  uint64_t clientApp = 0, sentinel = 0;
  if (!Read(g_base + kMainAppRva + kMainAppClient, clientApp) ||
      !PlausiblePointer(clientApp) ||
      !Read(clientApp + kClientEntityMap + kMapSentinel, sentinel) ||
      !PlausiblePointer(sentinel) ||
      !Read(clientApp + kClientEntityMap + kMapCount, outEntCount))
    return false;

  float bestDist = 1e9f;
  uint64_t node = 0;
  Read(sentinel + kNodeNext, node);
  for (int i = 0; i < 16384 && PlausiblePointer(node) && node != sentinel;
       ++i) {
    uint64_t next = 0, key = 0, slot = 0;
    uint32_t id = 0;
    if (!Read(node + kNodeNext, next))
      break;
    Read(node + kNodeId, id);
    Read(node + kNodeKey, key);
    Read(node + kNodeSlot, slot);
    uint64_t v = 0;
    if (PlausiblePointer(slot) && Read(slot, v)) {
      const uint64_t obj = DeobfuscatePointer(v, key);
      if (PlausiblePointer(obj)) {
        uint64_t dictVa = 0;
        if (Read(obj + kEntityPyDict, dictVa) && PlausiblePointer(dictVa)) {
          uint64_t dh[4]{};
          if (ReadMem(dictVa, dh, sizeof(dh)) &&
              dh[1] == g_base + kPyDictTypeRva) {
            const uint32_t used = static_cast<uint32_t>(dh[3] & 0xFFFFFFFFull);
            if (used >= 150) {
              float pos[3]{};
              ReadMem(obj + kEntityPosition, pos, sizeof(pos));
              float d = 1e8f;
              if (hasEye) {
                const float dx = pos[0] - eye[0];
                const float dy = pos[1] - eye[1];
                const float dz = pos[2] - eye[2];
                d = std::sqrt(dx * dx + dy * dy + dz * dz);
              }
              if (d < bestDist) {
                bestDist = d;
                outObj = obj;
                outId = id;
                std::memcpy(outPos, pos, sizeof(pos));
              }
            }
          }
        }
      }
    }
    node = next;
  }
  return outObj != 0;
}

void DumpFullMatchSnapshot(uint64_t modsVa, uint64_t propModVa,
                           uint64_t globalsModVa, const char *tag,
                           bool dumpNewModules) {
  Logf("\n==================== SNAPSHOT [%s] ====================\n", tag);

  if (dumpNewModules && PlausiblePointer(modsVa)) {
    std::vector<PyDictEntry> modTbl;
    ReadPyDictEntriesPageChunked(modsVa, 32768u, modTbl);
    Logf("--- in-match physics/parachute/move sys.modules (total=%zu) ---\n",
         modTbl.size());
    for (const auto &e : modTbl) {
      const std::string name = ReadPyStringEx(e.me_key, 160);
      if (name.empty())
        continue;
      if (ContainsAny(name,
                      {"parachute", "skydive", "moveunit", "move_unit",
                       "charactermov", "player.logic_ctrls",
                       "player.state_machine", "dts_fall", "fall_ctrl"})) {
        Logf("  [MOD] %s\n", name.c_str());
      }
    }
  }

  // Globals.player & physicsAdapter
  uint64_t globalsPlayerVa = 0;
  if (globalsModVa) {
    uint64_t gDict = 0;
    if (Read(globalsModVa + kPyModuleDictOff, gDict) &&
        PlausiblePointer(gDict)) {
      uint64_t val = 0;
      if (DictLookup(gDict, "player", val)) {
        globalsPlayerVa = val;
        Logf("Globals.player = %s\n", FormatPyValue(val).c_str());
      }
      if (DictLookup(gDict, "physicsAdapter", val)) {
        Logf("Globals.physicsAdapter = %s\n", FormatPyValue(val).c_str());
        if (ReadPyObjectTypeName(val) != "NoneType") {
          DumpSubDictRecursive(val, "  ", 25, 1);
        }
      }
    }
  }

  // staticDataCache tables once populated
  if (propModVa) {
    uint64_t propDict = 0;
    if (Read(propModVa + kPyModuleDictOff, propDict) &&
        PlausiblePointer(propDict)) {
      uint64_t staticCache = 0;
      if (DictLookup(propDict, "staticDataCache", staticCache) &&
          PlausiblePointer(staticCache)) {
        const char *tables[] = {"data_battle_ground_param",
                                "data_battle_misc_param",
                                "data_avatar_speed_phase",
                                "data_dts_paragliding", "data_parachute_bag"};
        for (const char *tname : tables) {
          uint64_t tva = 0;
          if (DictLookup(staticCache, tname, tva) && PlausiblePointer(tva)) {
            uint64_t dh[4]{};
            if (ReadMem(tva, dh, sizeof(dh)) &&
                dh[1] == g_base + kPyDictTypeRva) {
              const uint32_t used =
                  static_cast<uint32_t>(dh[3] & 0xFFFFFFFFull);
              Logf("[TABLE] %s used=%u @0x%llX\n", tname, used,
                   static_cast<unsigned long long>(tva));
              if (used > 0) {
                std::vector<PyDictEntry> rows;
                ReadPyDictEntriesPageChunked(tva, 32u, rows);
                int rshown = 0;
                for (const auto &re : rows) {
                  if (!PlausiblePointer(re.me_key) ||
                      !PlausiblePointer(re.me_value))
                    continue;
                  Logf("  row[%s] = %s\n", FormatPyValue(re.me_key).c_str(),
                       FormatPyValue(re.me_value).c_str());
                  DumpSubDictRecursive(re.me_value, "    ", 45, 1);
                  if (++rshown >= 3)
                    break;
                }
              }
            }
          }
        }
      }
    }
  }

  // Local entity + gameObject components
  uint64_t localObj = 0;
  uint32_t localId = 0, entCount = 0;
  float pos[3]{};
  const bool found = FindLocalEntity(localObj, localId, pos, entCount);
  float eye[3]{};
  const bool hasEye = ReadCameraEye(eye);
  Logf("camera valid=%d eye=(%.1f,%.1f,%.1f) entity_count=%u found=%d\n",
       hasEye ? 1 : 0, eye[0], eye[1], eye[2], entCount, found ? 1 : 0);

  uint64_t targetDictVa = 0;
  if (found) {
    float yaw = 0, pitch = 0, h = 0;
    Read(localObj + kEntityYaw, yaw);
    Read(localObj + kEntityPitch, pitch);
    Read(localObj + kEntityHeight, h);
    Read(localObj + kEntityPyDict, targetDictVa);
    Logf("LOCAL obj=0x%llX id=%u pos=(%.1f,%.1f,%.1f) yaw=%.2f pitch=%.2f "
         "h=%.1f dict=0x%llX\n",
         static_cast<unsigned long long>(localObj), localId, pos[0], pos[1],
         pos[2], yaw, pitch, h, static_cast<unsigned long long>(targetDictVa));
  } else if (PlausiblePointer(globalsPlayerVa) &&
             ReadPyObjectTypeName(globalsPlayerVa) != "NoneType") {
    targetDictVa = FindPyObjectDict(globalsPlayerVa);
    Logf("Using Globals.player dict=0x%llX\n",
         static_cast<unsigned long long>(targetDictVa));
  }

  if (!PlausiblePointer(targetDictVa)) {
    FlushLogs();
    return;
  }

  std::vector<PyDictEntry> tbl;
  ReadPyDictEntriesPageChunked(targetDictVa, 4096u, tbl);
  uint64_t gameObjVa = 0;
  const std::vector<const char *> interesting = {
      "para", "sky",        "chute", "drop",  "plane", "glide", "dive",
      "fall", "fly",        "jump",  "speed", "vel",   "grav",  "height",
      "alt",  "open",       "move",  "motor", "phys",  "ctrl",  "state",
      "pose", "gameobject", "char",  "unit"};

  for (const auto &e : tbl) {
    if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
      continue;
    const std::string k = ReadPyStringEx(e.me_key, 128);
    if (k.empty())
      continue;
    if (k == "gameObject")
      gameObjVa = e.me_value;
    if (ContainsAny(k, interesting)) {
      Logf("  [AVATAR] %s = %s\n", k.c_str(),
           FormatPyValue(e.me_value).c_str());
    }
  }

  // Walk gameObject.____components__ (every Behaviour / Controller /
  // SpeedManager / CharacterController!)
  if (PlausiblePointer(gameObjVa)) {
    const uint64_t goDict = FindPyObjectDict(gameObjVa);
    uint64_t compsVa = 0;
    if (goDict && DictLookup(goDict, "____components__", compsVa) &&
        PlausiblePointer(compsVa)) {
      uint64_t lh[4]{};
      if (ReadMem(compsVa, lh, sizeof(lh)) &&
          lh[1] == g_base + kPyListTypeRva && lh[2] <= 256) {
        const size_t n = static_cast<size_t>(lh[2]);
        std::vector<uint64_t> comps(n);
        if (n > 0 && PlausiblePointer(lh[3]) &&
            ReadMem(lh[3], comps.data(), n * sizeof(uint64_t))) {
          Logf("\n--- gameObject.____components__ (count=%zu) ---\n", n);
          for (size_t i = 0; i < n; ++i) {
            const std::string tn = ReadPyObjectTypeName(comps[i]);
            Logf("  [COMP %zu] %s @0x%llX\n", i, tn.c_str(),
                 static_cast<unsigned long long>(comps[i]));
            if (ContainsAny(tn, {"speed", "move", "phys", "para", "fall",
                                 "glid", "char", "ctrl", "motor", "state",
                                 "machine", "jump", "flight", "controller"})) {
              DumpSubDictRecursive(comps[i], "    ", 60, 0);
            }
          }
        }
      }
    }
  }
  FlushLogs();
}

void DumpFuncCodeSummary(uint64_t fnVa, const char *prefix) {
  if (!PlausiblePointer(fnVa))
    return;
  const std::string tn = ReadPyObjectTypeName(fnVa);
  if (tn != "function")
    return;
  uint64_t codeVa = 0;
  if (!Read(fnVa + 0x10, codeVa) || !PlausiblePointer(codeVa))
    return;
  if (ReadPyObjectTypeName(codeVa) != "code")
    return;
  uint64_t slots[8]{};
  if (!ReadMem(codeVa + 0x20, slots, sizeof(slots)))
    return;
  int tupleIdx = 0;
  const char *tupleLabels[3] = {"consts", "names", "varnames"};
  for (int i = 0; i < 8 && tupleIdx < 3; ++i) {
    if (!PlausiblePointer(slots[i]))
      continue;
    if (ReadPyObjectTypeName(slots[i]) != "tuple")
      continue;
    uint64_t th[3]{};
    if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 256)
      continue;
    const size_t n = static_cast<size_t>(th[2]);
    std::vector<uint64_t> items(n);
    if (n > 0 && !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
      continue;
    std::string line;
    for (size_t j = 0; j < n; ++j) {
      if (!PlausiblePointer(items[j]))
        continue;
      uint64_t q[3]{};
      if (!ReadMem(items[j], q, sizeof(q)))
        continue;
      if (tupleIdx == 0) {
        if (q[1] == g_base + kPyFloatTypeRva) {
          double d = 0.0;
          std::memcpy(&d, &q[2], sizeof(d));
          char b[64];
          std::snprintf(b, sizeof(b), "%.6g ", d);
          line += b;
        } else if (q[1] == g_base + kPyIntTypeRva) {
          char b[64];
          std::snprintf(b, sizeof(b), "%d ",
                        static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
          line += b;
        } else if (q[1] == g_base + kPyStrTypeRva) {
          std::string s = ReadPyStringEx(items[j], 48);
          if (!s.empty() && s.find('\n') == std::string::npos)
            line += "\"" + s + "\" ";
        }
      } else if (tupleIdx == 1) {
        std::string s = ReadPyStringEx(items[j], 64);
        if (!s.empty())
          line += s + " ";
      }
      if (line.size() > 420) {
        line += "...";
        break;
      }
    }
    if (!line.empty() && tupleIdx < 2) {
      Logf("%s  %s: %s\n", prefix, tupleLabels[tupleIdx], line.c_str());
    }
    ++tupleIdx;
  }
}

void DumpLoadedParachuteModules(uint64_t modsVa) {
  const char *targets[] = {
      "helpers.move_unit", "player.logic_ctrls.ParachutePlayerController",
      "player.logic_ctrls.PlayerStatesV2", "iAntiCheating"};
  for (const char *mname : targets) {
    uint64_t mVa = 0;
    if (!DictLookup(modsVa, mname, mVa) || !PlausiblePointer(mVa)) {
      Logf("\n[MOD] %s -> NOT LOADED\n", mname);
      continue;
    }
    uint64_t mDict = 0;
    if (!Read(mVa + kPyModuleDictOff, mDict) || !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 4096u, entries);
    Logf("\n[MOD] %s (entries=%zu)\n", mname, entries.size());
    for (const auto &me : entries) {
      if (!PlausiblePointer(me.me_key) || !PlausiblePointer(me.me_value))
        continue;
      const std::string mk = ReadPyStringEx(me.me_key, 128);
      if (mk.empty() || (mk.size() >= 2 && mk[0] == '_' && mk[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(me.me_value);
      if (tn == "module" || tn == "builtin_function_or_method")
        continue;
      const bool isCls = (tn == "type" || tn == "classobj" ||
                          tn == "MetaCObject" || tn == "ClientEntityMeta");
      if (isCls && ContainsAny(mk, {"moveunit", "parachute", "glider",
                                    "anticheat", "fall", "character"})) {
        Logf("  [CLS] %s = %s\n", mk.c_str(),
             FormatPyValue(me.me_value).c_str());
        const uint64_t cdict = FindPyObjectDict(me.me_value);
        if (cdict) {
          std::vector<PyDictEntry> ce;
          ReadPyDictEntriesPageChunked(cdict, 2048u, ce);
          for (const auto &x : ce) {
            if (!PlausiblePointer(x.me_key) || !PlausiblePointer(x.me_value))
              continue;
            const std::string xk = ReadPyStringEx(x.me_key, 128);
            if (xk.empty() || (xk.size() >= 2 && xk[0] == '_' && xk[1] == '_'))
              continue;
            if (std::strcmp(mname, "helpers.move_unit") == 0 &&
                !ContainsAny(xk, {"para", "fall", "speed", "vel", "grav",
                                  "pose", "chute", "char", "update", "tick",
                                  "move", "dir", "glid", "sky", "y"}))
              continue;
            Logf("    .%s = %s\n", xk.c_str(),
                 FormatPyValue(x.me_value).c_str());
            DumpFuncCodeSummary(x.me_value, "    ");
          }
        }
      } else if (!isCls && tn != "function") {
        Logf("  .%s = %s\n", mk.c_str(), FormatPyValue(me.me_value).c_str());
      }
    }
  }

  // Also dump Character type's attributes & BattleGroundSkyDivingParam type's
  // attributes if we have a local entity or Globals.player
  uint64_t globalsModVa = 0;
  if (DictLookup(modsVa, "Globals", globalsModVa) &&
      PlausiblePointer(globalsModVa)) {
    uint64_t gDict = 0, goVa = 0;
    if (Read(globalsModVa + kPyModuleDictOff, gDict) &&
        DictLookup(gDict, "player", goVa) && PlausiblePointer(goVa) &&
        ReadPyObjectTypeName(goVa) == "GameObject") {
      const uint64_t goDict = FindPyObjectDict(goVa);
      uint64_t compsVa = 0;
      if (goDict && DictLookup(goDict, "____components__", compsVa)) {
        uint64_t lh[4]{};
        if (ReadMem(compsVa, lh, sizeof(lh)) &&
            lh[1] == g_base + kPyListTypeRva && lh[2] <= 256) {
          const size_t n = static_cast<size_t>(lh[2]);
          std::vector<uint64_t> comps(n);
          if (n > 0 && PlausiblePointer(lh[3]) &&
              ReadMem(lh[3], comps.data(), n * sizeof(uint64_t))) {
            for (uint64_t c : comps) {
              const std::string tn = ReadPyObjectTypeName(c);
              if (tn == "MoveUnit") {
                const uint64_t md = FindPyObjectDict(c);
                uint64_t chVa = 0;
                if (md && DictLookup(md, "character", chVa) &&
                    PlausiblePointer(chVa)) {
                  uint64_t tp = 0;
                  if (Read(chVa + 0x08, tp) && PlausiblePointer(tp)) {
                    Logf("\n[TYPE] Character (tp=0x%llX)\n",
                         static_cast<unsigned long long>(tp));
                    const uint64_t tdict = FindPyObjectDict(tp);
                    if (tdict) {
                      std::vector<PyDictEntry> te;
                      ReadPyDictEntriesPageChunked(tdict, 1024u, te);
                      for (const auto &x : te) {
                        const std::string xk = ReadPyStringEx(x.me_key, 96);
                        if (!xk.empty() &&
                            !(xk.size() >= 2 && xk[0] == '_' && xk[1] == '_')) {
                          Logf("  Character.%s = %s\n", xk.c_str(),
                               FormatPyValue(x.me_value).c_str());
                        }
                      }
                    }
                  }
                }
              } else if (tn == "PlayerParachute") {
                const uint64_t pd = FindPyObjectDict(c);
                uint64_t mpVa = 0;
                if (pd && DictLookup(pd, "_modeParam", mpVa) &&
                    PlausiblePointer(mpVa)) {
                  uint64_t tp = 0;
                  if (Read(mpVa + 0x08, tp) && PlausiblePointer(tp)) {
                    Logf("\n[TYPE] BattleGroundSkyDivingParam (obj=0x%llX "
                         "tp=0x%llX)\n",
                         static_cast<unsigned long long>(mpVa),
                         static_cast<unsigned long long>(tp));
                    const uint64_t tdict = FindPyObjectDict(tp);
                    if (tdict) {
                      std::vector<PyDictEntry> te;
                      ReadPyDictEntriesPageChunked(tdict, 1024u, te);
                      for (const auto &x : te) {
                        const std::string xk = ReadPyStringEx(x.me_key, 96);
                        if (!xk.empty() &&
                            !(xk.size() >= 2 && xk[0] == '_' && xk[1] == '_')) {
                          // If member_descriptor, offset is at +0x18 ->
                          // PyMemberDef* (+0x10 offset)
                          Logf("  SkyDivingParam.%s = %s\n", xk.c_str(),
                               FormatPyValue(x.me_value).c_str());
                        }
                      }
                    }
                    // Also dump first 40 qwords of _modeParam as PyObject* or
                    // raw floats/ints!
                    uint64_t rawQ[40]{};
                    if (ReadMem(mpVa, rawQ, sizeof(rawQ))) {
                      for (int i = 2; i < 40; ++i) {
                        if (PlausiblePointer(rawQ[i])) {
                          const std::string valStr = FormatPyValue(rawQ[i]);
                          if (valStr != "<unreadable>" &&
                              valStr != "<unknown>") {
                            Logf("  _modeParam[+0x%X] = %s\n", i * 8,
                                 valStr.c_str());
                          }
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  FlushLogs();
}

void DumpCodeHex(const char *label, uint64_t fnVa) {
  if (!PlausiblePointer(fnVa))
    return;
  uint8_t bytes[128]{};
  if (!ReadMem(fnVa, bytes, sizeof(bytes)))
    return;
  // Auto-follow short thunk `... E9 rel32` in first 16 bytes
  uint64_t targetVa = fnVa;
  for (int i = 0; i < 16; ++i) {
    if (bytes[i] == 0xE9 && i + 5 <= 16) {
      int32_t rel = 0;
      std::memcpy(&rel, bytes + i + 1, 4);
      const uint64_t dst =
          fnVa + static_cast<uint64_t>(i + 5) + static_cast<int64_t>(rel);
      if (PlausiblePointer(dst)) {
        targetVa = dst;
        ReadMem(targetVa, bytes, sizeof(bytes));
      }
      break;
    }
  }
  Logf("  [CODE] %s @0x%llX (base+0x%llX):", label,
       static_cast<unsigned long long>(targetVa),
       static_cast<unsigned long long>(targetVa >= g_base ? targetVa - g_base
                                                          : 0));
  for (int i = 0; i < 128; ++i) {
    if (i % 16 == 0)
      Logf("\n    +%02X: ", i);
    Logf("%02X ", bytes[i]);
  }
  Logf("\n");
}

void DumpCharacterNativeLayout(uint64_t modsVa) {
  uint64_t globalsModVa = 0;
  if (!DictLookup(modsVa, "Globals", globalsModVa) ||
      !PlausiblePointer(globalsModVa)) {
    Logf("Globals not found\n");
    return;
  }
  uint64_t gDict = 0, goVa = 0;
  if (!Read(globalsModVa + kPyModuleDictOff, gDict) ||
      !DictLookup(gDict, "player", goVa) || !PlausiblePointer(goVa) ||
      ReadPyObjectTypeName(goVa) != "GameObject") {
    Logf("Globals.player is not a GameObject (not in match right now)\n");
    return;
  }
  const uint64_t goDict = FindPyObjectDict(goVa);
  uint64_t compsVa = 0;
  if (!goDict || !DictLookup(goDict, "____components__", compsVa))
    return;
  uint64_t lh[4]{};
  if (!ReadMem(compsVa, lh, sizeof(lh)) || lh[1] != g_base + kPyListTypeRva ||
      lh[2] > 256)
    return;
  const size_t n = static_cast<size_t>(lh[2]);
  std::vector<uint64_t> comps(n);
  if (n == 0 || !PlausiblePointer(lh[3]) ||
      !ReadMem(lh[3], comps.data(), n * sizeof(uint64_t)))
    return;

  for (uint64_t c : comps) {
    const std::string tn = ReadPyObjectTypeName(c);
    if (tn == "MoveUnit") {
      const uint64_t md = FindPyObjectDict(c);
      uint64_t chVa = 0;
      if (md && DictLookup(md, "character", chVa) && PlausiblePointer(chVa)) {
        Logf("\n=== Character PyObject @0x%llX ===\n",
             static_cast<unsigned long long>(chVa));
        uint64_t chQ[12]{};
        if (ReadMem(chVa, chQ, sizeof(chQ))) {
          for (int i = 0; i < 12; ++i) {
            Logf("  chPy[+0x%02X] = 0x%llX\n", i * 8,
                 static_cast<unsigned long long>(chQ[i]));
          }
          const uint64_t cppChar = chQ[2]; // +0x10
          if (PlausiblePointer(cppChar)) {
            Logf("\n=== Native Character C++ @0x%llX (all finite floats "
                 "0x00..0x300) ===\n",
                 static_cast<unsigned long long>(cppChar));
            std::vector<uint8_t> raw(0x300, 0);
            if (ReadMem(cppChar, raw.data(), raw.size())) {
              for (size_t off = 0; off + 4 <= raw.size(); off += 4) {
                float f = 0.0f;
                std::memcpy(&f, raw.data() + off, 4);
                if (std::isfinite(f) && std::fabs(f) >= 0.001f &&
                    std::fabs(f) <= 50000.0f) {
                  Logf("  +0x%03zX = %.6g\n", off, f);
                }
              }
            }
          }
        }
        // Dump the native C++ Character methods called by the Python bindings:
        Logf("\n=== Native C++ Character methods ===\n");
        DumpCodeHex("Character::getFallSpeed", g_base + 0x81B770);
        DumpCodeHex("Character::getGravity", g_base + 0x81B8C0);
        DumpCodeHex("Character::getVerticalVelocity", g_base + 0x81BB70);
        DumpCodeHex("setFallSpeed+0x70", g_base + 0x819E80);
        DumpCodeHex("verticalVelocity.set+0x70", g_base + 0x81A790);
        // Also dump cppChar vtable entries 0..32 and check
        // [cppChar+0x28..0x180] pointers!
        uint64_t vt = 0;
        if (PlausiblePointer(chQ[2]) && Read(chQ[2], vt) &&
            PlausiblePointer(vt)) {
          Logf("  cppChar vtable = 0x%llX (base+0x%llX)\n",
               static_cast<unsigned long long>(vt),
               static_cast<unsigned long long>(vt - g_base));
          uint64_t qPtrs[24]{};
          if (ReadMem(chQ[2], qPtrs, sizeof(qPtrs))) {
            for (int i = 1; i < 24; ++i) {
              if (PlausiblePointer(qPtrs[i])) {
                uint64_t subVt = 0;
                Read(qPtrs[i], subVt);
                Logf("  cppChar[+0x%02X] = 0x%llX (firstQ=0x%llX)\n", i * 8,
                     static_cast<unsigned long long>(qPtrs[i]),
                     static_cast<unsigned long long>(subVt));
              }
            }
          }
        }
      }
    } else if (tn == "PlayerParachute") {
      const uint64_t pd = FindPyObjectDict(c);
      uint64_t mpVa = 0;
      if (pd && DictLookup(pd, "_modeParam", mpVa) && PlausiblePointer(mpVa)) {
        uint64_t tp = 0;
        if (Read(mpVa + 0x08, tp) && PlausiblePointer(tp)) {
          const uint64_t tdict = FindPyObjectDict(tp);
          if (tdict) {
            Logf("\n=== BattleGroundSkyDivingParam fields ===\n");
            const char *fields[] = {"FALL_DOWN_SPEED",
                                    "PARACHUTE_DOWN_SPEED",
                                    "FALL_SPEED",
                                    "PARACHUTE_SPEED",
                                    "PARACHUTE_OUTER_FORCE_SPEED",
                                    "FALL_OUTER_FORCE_SPEED",
                                    "HEIGHT_MUST_OPEN_PARACHUTE",
                                    "HEIGHT_DISCARD_PARACHUTE"};
            for (const char *fn : fields) {
              uint64_t mdVa = 0;
              if (DictLookup(tdict, fn, mdVa) && PlausiblePointer(mdVa)) {
                uint64_t mdef = 0;
                if (Read(mdVa + 0x20, mdef) && PlausiblePointer(mdef)) {
                  int type = 0;
                  int64_t off = 0;
                  Read(mdef + 0x08, type);
                  Read(mdef + 0x10, off);
                  uint64_t valVa = 0;
                  if (off >= 0 && off < 0x400 &&
                      Read(mpVa + static_cast<uint64_t>(off), valVa)) {
                    Logf("  %s (off=+0x%llX type=%d) = %s", fn,
                         static_cast<unsigned long long>(off), type,
                         FormatPyValue(valVa).c_str());
                    if (ReadPyObjectTypeName(valVa) == "tuple") {
                      uint64_t th[3]{};
                      if (ReadMem(valVa, th, sizeof(th)) && th[2] <= 16) {
                        Logf(" [");
                        for (uint64_t j = 0; j < th[2]; ++j) {
                          uint64_t item = 0;
                          if (Read(valVa + 0x18 + j * 8, item)) {
                            Logf("%s%s", j ? ", " : "",
                                 FormatPyValue(item).c_str());
                          }
                        }
                        Logf("]");
                      }
                    }
                    Logf("\n");
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  FlushLogs();
}

bool WriteMem(uint64_t va, const void *in, size_t len) {
  if (!g_proc || !va)
    return false;
  SIZE_T put = 0;
  if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), in, len, &put))
    return false;
  return put == len;
}

bool ReadCharFallSpeed(uint64_t cppChar, float &outSpeed, uint32_t &outKeyLo) {
  outSpeed = 0.0f;
  outKeyLo = 0;
  uint32_t enc = 0;
  uint64_t keyPtr = 0;
  uint64_t key = 0;
  if (!Read(cppChar + 0x70, enc))
    return false;
  if (!Read(cppChar + 0x78, keyPtr) || !PlausiblePointer(keyPtr))
    return false;
  if (!Read(keyPtr, key))
    return false;
  outKeyLo = static_cast<uint32_t>(key & 0xFFFFFFFFull);
  const uint32_t dec = enc ^ outKeyLo;
  std::memcpy(&outSpeed, &dec, sizeof(outSpeed));
  return std::isfinite(outSpeed) != 0;
}

bool WriteCharFallSpeed(uint64_t cppChar, float speed) {
  uint64_t keyPtr = 0;
  uint64_t key = 0;
  if (!Read(cppChar + 0x78, keyPtr) || !PlausiblePointer(keyPtr))
    return false;
  if (!Read(keyPtr, key))
    return false;
  uint32_t bits = 0;
  std::memcpy(&bits, &speed, sizeof(bits));
  const uint32_t enc = bits ^ static_cast<uint32_t>(key & 0xFFFFFFFFull);
  return WriteMem(cppChar + 0x70, &enc, sizeof(enc));
}

bool ResolveLocalMoveUnit(uint64_t globalsModVa, uint64_t &outGoVa,
                          uint64_t &outMoveDictVa, uint64_t &outCppChar) {
  outGoVa = 0;
  outMoveDictVa = 0;
  outCppChar = 0;
  if (!PlausiblePointer(globalsModVa))
    return false;
  uint64_t gDict = 0, goVa = 0;
  if (!Read(globalsModVa + kPyModuleDictOff, gDict) ||
      !DictLookup(gDict, "player", goVa) || !PlausiblePointer(goVa) ||
      ReadPyObjectTypeName(goVa) != "GameObject")
    return false;
  const uint64_t goDict = FindPyObjectDict(goVa);
  uint64_t compsVa = 0;
  if (!goDict || !DictLookup(goDict, "____components__", compsVa))
    return false;
  uint64_t lh[4]{};
  if (!ReadMem(compsVa, lh, sizeof(lh)) || lh[1] != g_base + kPyListTypeRva ||
      lh[2] > 256)
    return false;
  const size_t n = static_cast<size_t>(lh[2]);
  std::vector<uint64_t> comps(n);
  if (n == 0 || !PlausiblePointer(lh[3]) ||
      !ReadMem(lh[3], comps.data(), n * sizeof(uint64_t)))
    return false;
  for (uint64_t c : comps) {
    if (ReadPyObjectTypeName(c) == "MoveUnit") {
      const uint64_t md = FindPyObjectDict(c);
      uint64_t chVa = 0, cppChar = 0;
      if (md && DictLookup(md, "character", chVa) && PlausiblePointer(chVa) &&
          Read(chVa + 0x10, cppChar) && PlausiblePointer(cppChar)) {
        outGoVa = goVa;
        outMoveDictVa = md;
        outCppChar = cppChar;
        return true;
      }
    }
  }
  return false;
}

void RunFastDropTest(uint64_t globalsModVa, float paraSpeed,
                     float freefallSpeed, int seconds) {
  Logf("=== FAST-DROP LIVE TEST (%ds) ===\n", seconds);
  Logf("hotkey: HOLD Left Shift while in PARACHUTE (pose=6, target=%.1f) or "
       "FREEFALL (pose=5, target=%.1f)\n",
       paraSpeed, freefallSpeed);
  Logf("auto-restores fallSpeed & clamps vy=-60 on key release or landing "
       "(pose!=5,6). F12 quits early.\n");
  FlushLogs();

  const ULONGLONG startMs = GetTickCount64();
  const ULONGLONG endMs = startMs + static_cast<ULONGLONG>(seconds) * 1000ull;

  uint64_t cachedGo = 0, moveDict = 0, cppChar = 0;
  ULONGLONG lastResolveMs = 0;
  ULONGLONG lastLogMs = 0;
  bool boostActive = false;
  float savedFallSpeed = 96.0f;
  int lastPose = -1;

  while (GetTickCount64() < endMs) {
    if ((GetAsyncKeyState(VK_F12) & 0x8000) != 0) {
      Logf("[F12] exiting fast-drop test\n");
      break;
    }

    const ULONGLONG now = GetTickCount64();
    if (!cppChar || now - lastResolveMs >= 500) {
      lastResolveMs = now;
      uint64_t go = 0, md = 0, cc = 0;
      if (ResolveLocalMoveUnit(globalsModVa, go, md, cc)) {
        if (go != cachedGo || cc != cppChar) {
          cachedGo = go;
          moveDict = md;
          cppChar = cc;
          boostActive = false;
          float curFs = 0.0f;
          uint32_t keyLo = 0;
          ReadCharFallSpeed(cppChar, curFs, keyLo);
          Logf("[t=%llus] bound MoveUnit dict=0x%llX cppChar=0x%llX "
               "curFallSpeed=%.1f\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull),
               static_cast<unsigned long long>(moveDict),
               static_cast<unsigned long long>(cppChar), curFs);
          FlushLogs();
        }
      } else {
        if (cppChar) {
          Logf("[t=%llus] left match / MoveUnit gone\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull));
          FlushLogs();
        }
        cachedGo = moveDict = cppChar = 0;
        boostActive = false;
        Sleep(100);
        continue;
      }
    }

    // Read _pose from MoveUnit.__dict__
    int pose = -1;
    uint64_t poseVa = 0;
    double poseD = -1.0;
    if (DictLookup(moveDict, "_pose", poseVa) &&
        ReadPyIntOrFloat(poseVa, poseD)) {
      pose = static_cast<int>(poseD);
    }

    const bool inAirDrop =
        (pose == 5 || pose == 6 || pose == 12 || pose == 14 || pose == 15);
    const bool held = (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0;

    if (pose != lastPose) {
      float fs = 0.0f, vy = 0.0f, py = 0.0f;
      uint32_t kl = 0;
      ReadCharFallSpeed(cppChar, fs, kl);
      Read(cppChar + 0x118, vy);
      Read(cppChar + 0x34, py);
      Logf("[t=%llus] POSE %d -> %d  y=%.1f vy=%.1f fallSpeed=%.1f\n",
           static_cast<unsigned long long>((now - startMs) / 1000ull), lastPose,
           pose, py, vy, fs);
      FlushLogs();
      // If pose switched while boost was active (e.g. 12 -> 14 or 14 -> 0),
      // reset savedFallSpeed cleanly
      if (boostActive && !inAirDrop) {
        WriteCharFallSpeed(cppChar, 450.0f);
        if (vy < -75.0f) {
          const float safeVy = -60.0f;
          WriteMem(cppChar + 0x118, &safeVy, sizeof(safeVy));
        }
        boostActive = false;
        Logf("[t=%llus] BOOST AUTO-OFF on landing (pose=%d)\n",
             static_cast<unsigned long long>((now - startMs) / 1000ull), pose);
        FlushLogs();
      } else if (inAirDrop && fs >= 30.0f && fs <= 460.0f && !boostActive) {
        savedFallSpeed = fs;
      }
      lastPose = pose;
    }

    if (inAirDrop && held) {
      float want = paraSpeed;
      if (pose == 5)
        want = freefallSpeed; // FALL (cap 757.9)
      else if (pose == 6)
        want = paraSpeed; // PARACHUTE (cap 757.9)
      else if (pose == 12)
        want = 560.0f; // HIGH_SPEED_GLIDE (stock 240, cap 624.0)
      else if (pose == 14)
        want = 290.0f; // LOW_SPEED_GLIDE (stock 80, cap 312.0)
      else if (pose == 15)
        want = paraSpeed; // OPEN_PARAGLIDING

      if (!boostActive) {
        float curFs = 0.0f;
        uint32_t kl = 0;
        if (ReadCharFallSpeed(cppChar, curFs, kl) && curFs >= 30.0f &&
            curFs <= 460.0f) {
          savedFallSpeed = curFs;
        } else {
          savedFallSpeed =
              (pose == 12)
                  ? 240.0f
                  : (pose == 14 ? 80.0f : (pose == 6 ? 96.0f : 450.0f));
        }
        boostActive = true;
        Logf("[t=%llus] BOOST ON pose=%d savedFallSpeed=%.1f -> target=%.1f\n",
             static_cast<unsigned long long>((now - startMs) / 1000ull), pose,
             savedFallSpeed, want);
        FlushLogs();
      }
      WriteCharFallSpeed(cppChar, want);
      float curVy = 0.0f;
      if (Read(cppChar + 0x118, curVy) && curVy > -want) {
        const float newVy = -want;
        WriteMem(cppChar + 0x118, &newVy, sizeof(newVy));
      }
    } else if (boostActive) {
      const float restoreFs = inAirDrop ? savedFallSpeed : 450.0f;
      WriteCharFallSpeed(cppChar, restoreFs);
      float curVy = 0.0f;
      if (Read(cppChar + 0x118, curVy) && curVy < -75.0f) {
        const float safeVy = -60.0f;
        WriteMem(cppChar + 0x118, &safeVy, sizeof(safeVy));
      }
      boostActive = false;
      Logf("[t=%llus] BOOST OFF pose=%d restored fallSpeed=%.1f clamped "
           "vy=-60\n",
           static_cast<unsigned long long>((now - startMs) / 1000ull), pose,
           restoreFs);
      FlushLogs();
    }

    if (inAirDrop && now - lastLogMs >= 250) {
      lastLogMs = now;
      float fs = 0.0f, vy = 0.0f, py = 0.0f;
      uint32_t kl = 0;
      ReadCharFallSpeed(cppChar, fs, kl);
      Read(cppChar + 0x118, vy);
      Read(cppChar + 0x34, py);
      Logf("[t=%.2fs] pose=%d held=%d y=%.1f vy=%.1f fallSpeed=%.1f\n",
           static_cast<double>(now - startMs) / 1000.0, pose, held ? 1 : 0, py,
           vy, fs);
      FlushLogs();
    }

    Sleep(16);
  }

  // Final safety restore on exit
  if (boostActive && cppChar) {
    WriteCharFallSpeed(cppChar, 450.0f);
    const float safeVy = -60.0f;
    WriteMem(cppChar + 0x118, &safeVy, sizeof(safeVy));
    Logf("final safety restore applied\n");
  }
  FlushLogs();
}

void DumpWalkDirectionCode(uint64_t modsVa) {
  uint64_t colMod = 0;
  if (!DictLookup(modsVa, "collision", colMod) || !PlausiblePointer(colMod)) {
    Logf("collision module not found\n");
    return;
  }
  uint64_t colDict = 0, charTp = 0;
  if (!Read(colMod + kPyModuleDictOff, colDict) ||
      !DictLookup(colDict, "Character", charTp) || !PlausiblePointer(charTp)) {
    Logf("collision.Character not found\n");
    return;
  }
  const uint64_t tdict = FindPyObjectDict(charTp);
  if (!tdict) {
    Logf("Character tp_dict not found\n");
    return;
  }
  const char *meths[] = {"setWalkDirection", "getWalkDirection",
                         "setVelocityForTimeInterval"};
  for (const char *m : meths) {
    uint64_t dVa = 0, mdef = 0, fn = 0;
    if (DictLookup(tdict, m, dVa) && PlausiblePointer(dVa) &&
        Read(dVa + 0x20, mdef) && PlausiblePointer(mdef) &&
        Read(mdef + 0x08, fn)) {
      DumpCodeHex(m, fn);
      // Also dump +0x80..+0x140 of the thunk target so we see the C++ call!
      uint8_t b[16]{};
      uint64_t t = fn;
      if (ReadMem(fn, b, sizeof(b))) {
        for (int i = 0; i < 16; ++i) {
          if (b[i] == 0xE9 && i + 5 <= 16) {
            int32_t rel = 0;
            std::memcpy(&rel, b + i + 1, 4);
            t = fn + static_cast<uint64_t>(i + 5) + static_cast<int64_t>(rel);
            break;
          }
        }
      }
      std::string tail = std::string(m) + "+0x80";
      DumpCodeHex(tail.c_str(), t + 0x80);
    }
  }
  DumpCodeHex("Character::setWalkDirection", g_base + 0x81EDB0);
  DumpCodeHex("Character::getWalkDirection", g_base + 0x81BA10);
  FlushLogs();
}

void DumpWorldGrassWater(uint64_t modsVa) {
  auto dumpMethodOrGetSet = [&](const char *owner, const std::string &name,
                                uint64_t valVa, bool dumpCode) {
    const std::string tn = ReadPyObjectTypeName(valVa);
    if (tn == "method_descriptor") {
      uint64_t mdef = 0, fn = 0;
      if (Read(valVa + 0x20, mdef) && PlausiblePointer(mdef) &&
          Read(mdef + 0x08, fn)) {
        Logf("  %s.%s [method] fn=0x%llX (base+0x%llX)\n", owner, name.c_str(),
             static_cast<unsigned long long>(fn),
             static_cast<unsigned long long>(fn >= g_base ? fn - g_base : 0));
        if (dumpCode && fn >= g_base) {
          std::string lbl = std::string(owner) + "." + name;
          DumpCodeHex(lbl.c_str(), fn);
        }
      }
    } else if (tn == "getset_descriptor") {
      uint64_t gdef = 0, getFn = 0, setFn = 0;
      if (Read(valVa + 0x20, gdef) && PlausiblePointer(gdef)) {
        Read(gdef + 0x08, getFn);
        Read(gdef + 0x10, setFn);
        Logf("  %s.%s [getset] get=base+0x%llX set=base+0x%llX\n", owner,
             name.c_str(),
             static_cast<unsigned long long>(getFn >= g_base ? getFn - g_base
                                                             : 0),
             static_cast<unsigned long long>(setFn >= g_base ? setFn - g_base
                                                             : 0));
        if (dumpCode) {
          if (getFn >= g_base) {
            std::string lbl = std::string(owner) + "." + name + ".get";
            DumpCodeHex(lbl.c_str(), getFn);
          }
          if (setFn >= g_base) {
            std::string lbl = std::string(owner) + "." + name + ".set";
            DumpCodeHex(lbl.c_str(), setFn);
          }
        }
      }
    } else if (tn == "builtin_function_or_method") {
      uint64_t mdef = 0, fn = 0;
      if (Read(valVa + 0x10, mdef) && PlausiblePointer(mdef) &&
          Read(mdef + 0x08, fn)) {
        Logf("  %s.%s [builtin] fn=0x%llX (base+0x%llX)\n", owner, name.c_str(),
             static_cast<unsigned long long>(fn),
             static_cast<unsigned long long>(fn >= g_base ? fn - g_base : 0));
        if (dumpCode && fn >= g_base) {
          std::string lbl = std::string(owner) + "." + name;
          DumpCodeHex(lbl.c_str(), fn);
        }
      }
    } else {
      Logf("  %s.%s = %s\n", owner, name.c_str(), FormatPyValue(valVa).c_str());
    }
  };

  auto inspectTypeDict = [&](const char *typeName, uint64_t tpVa,
                             bool dumpAll) {
    const uint64_t tdict = FindPyObjectDict(tpVa);
    if (!tdict)
      return;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(tdict, 2048u, entries);
    Logf("\n=== TYPE %s (tp=0x%llX, attrs=%zu) ===\n", typeName,
         static_cast<unsigned long long>(tpVa), entries.size());
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string k = ReadPyStringEx(e.me_key, 128);
      if (k.empty() || (k.size() >= 2 && k[0] == '_' && k[1] == '_'))
        continue;
      const bool hot = ContainsAny(
          k, {"meadow", "grass",   "water",   "landscape", "foliage", "sea",
              "ocean",  "terrain", "visible", "enable",    "render",  "draw",
              "hide",   "show",    "detail",  "tree",      "plant",   "bush",
              "weed",   "lod",     "fog",     "wave"});
      if (!dumpAll && !hot)
        continue;
      const bool dumpCode = ContainsAny(
          k, {"meadow", "grass", "water", "landscape", "visible",
              "enable_water", "render_water", "draw_water", "sea", "foliage"});
      dumpMethodOrGetSet(typeName, k, e.me_value, dumpCode);
    }
  };

  // 1. Inspect world module
  uint64_t worldMod = 0;
  if (DictLookup(modsVa, "world", worldMod) && PlausiblePointer(worldMod)) {
    uint64_t wDict = 0;
    if (Read(worldMod + kPyModuleDictOff, wDict) && PlausiblePointer(wDict)) {
      std::vector<PyDictEntry> entries;
      ReadPyDictEntriesPageChunked(wDict, 2048u, entries);
      Logf("\n=== MODULE world (entries=%zu) ===\n", entries.size());
      for (const auto &e : entries) {
        if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
          continue;
        const std::string k = ReadPyStringEx(e.me_key, 128);
        if (k.empty() || (k.size() >= 2 && k[0] == '_' && k[1] == '_'))
          continue;
        const std::string tn = ReadPyObjectTypeName(e.me_value);
        Logf("  world.%s = %s\n", k.c_str(), FormatPyValue(e.me_value).c_str());
        if (k == "get_active_scene" ||
            ContainsAny(k, {"water", "meadow", "grass", "landscape"})) {
          dumpMethodOrGetSet("world", k, e.me_value, true);
        }
        if (tn == "type" &&
            (k == "scene" || ContainsAny(k, {"landscape", "water", "meadow",
                                             "terrain", "foliage", "sea"}))) {
          inspectTypeDict(("world." + k).c_str(), e.me_value, k != "scene");
        }
      }
    }
  } else {
    Logf("world module not found\n");
  }

  // 2. Inspect render module for water/meadow/grass/foliage toggles
  uint64_t renderMod = 0;
  if (DictLookup(modsVa, "render", renderMod) && PlausiblePointer(renderMod)) {
    uint64_t rDict = 0;
    if (Read(renderMod + kPyModuleDictOff, rDict) && PlausiblePointer(rDict)) {
      std::vector<PyDictEntry> entries;
      ReadPyDictEntriesPageChunked(rDict, 2048u, entries);
      Logf("\n=== MODULE render (filtered, total=%zu) ===\n", entries.size());
      for (const auto &e : entries) {
        if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
          continue;
        const std::string k = ReadPyStringEx(e.me_key, 128);
        if (k.empty())
          continue;
        if (ContainsAny(k, {"water", "meadow", "grass", "landscape", "foliage",
                            "terrain", "sea", "fog", "tree", "wave"})) {
          dumpMethodOrGetSet("render", k, e.me_value,
                             ContainsAny(k, {"water", "meadow", "grass"}));
        }
      }
    }
  }

  // 3. Check switches & const for meadow / water / NN check values
  const char *cfgMods[] = {"switches", "const", "helpers.graphic_settings"};
  for (const char *mn : cfgMods) {
    uint64_t mVa = 0, mDict = 0;
    if (!DictLookup(modsVa, mn, mVa) || !PlausiblePointer(mVa) ||
        !Read(mVa + kPyModuleDictOff, mDict) || !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 4096u, entries);
    Logf("\n=== MODULE %s (filtered, total=%zu) ===\n", mn, entries.size());
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string k = ReadPyStringEx(e.me_key, 128);
      if (k.empty())
        continue;
      if (ContainsAny(k, {"meadow", "grass", "water", "nn_check", "screen",
                          "fix_interval", "landscape", "foliage"})) {
        Logf("  %s.%s = %s\n", mn, k.c_str(),
             FormatPyValue(e.me_value).c_str());
        if (std::strcmp(mn, "helpers.graphic_settings") == 0) {
          DumpFuncCodeSummary(e.me_value, "  ");
        }
      }
    }
  }

  // 4. Also check sys.modules for any module whose name mentions landscape /
  // water / meadow / terrain
  {
    std::vector<PyDictEntry> mods;
    ReadPyDictEntriesPageChunked(modsVa, 8192u, mods);
    Logf("\n=== sys.modules matching landscape/water/meadow/terrain ===\n");
    for (const auto &m : mods) {
      if (!PlausiblePointer(m.me_key) || !PlausiblePointer(m.me_value))
        continue;
      const std::string k = ReadPyStringEx(m.me_key, 128);
      if (ContainsAny(k, {"landscape", "water", "meadow", "grass", "foliage",
                          "terrain"})) {
        Logf("  mod: %s = %s\n", k.c_str(), FormatPyValue(m.me_value).c_str());
      }
    }
  }

  // 5. Inspect landscape & meadow C extension modules completely!
  const char *extMods[] = {"landscape", "meadow"};
  for (const char *mn : extMods) {
    uint64_t mVa = 0, mDict = 0;
    if (!DictLookup(modsVa, mn, mVa) || !PlausiblePointer(mVa) ||
        !Read(mVa + kPyModuleDictOff, mDict) || !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 2048u, entries);
    Logf("\n=== EXT MODULE %s (entries=%zu) ===\n", mn, entries.size());
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string k = ReadPyStringEx(e.me_key, 128);
      if (k.empty() || (k.size() >= 2 && k[0] == '_' && k[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(e.me_value);
      Logf("  %s.%s = %s\n", mn, k.c_str(), FormatPyValue(e.me_value).c_str());
      if (tn == "type") {
        inspectTypeDict((std::string(mn) + "." + k).c_str(), e.me_value, true);
      } else if (tn == "builtin_function_or_method") {
        dumpMethodOrGetSet(
            mn, k, e.me_value,
            ContainsAny(k, {"water", "meadow", "grass", "visible", "enable",
                            "range", "render", "draw"}));
      }
    }
  }

  // 6. Follow active cppScene = *(*(base + 0x3202B70) + 0x10) -> Landscape /
  // Meadow / Vegetation / Water!
  Logf("\n=== LIVE SCENE / LANDSCAPE / MEADOW / WATER ===\n");
  uint64_t camReg = 0, cppScene = 0;
  if (Read(g_base + 0x3202B70, camReg) && PlausiblePointer(camReg) &&
      Read(camReg + 0x10, cppScene) && PlausiblePointer(cppScene)) {
    uint64_t scVt = 0, pyScene = 0;
    Read(cppScene, scVt);
    Read(cppScene + 0xDA0, pyScene);
    Logf("  cppScene=0x%llX vtbl=base+0x%llX pyScene=0x%llX (%s)\n",
         static_cast<unsigned long long>(cppScene),
         static_cast<unsigned long long>(scVt >= g_base ? scVt - g_base : 0),
         static_cast<unsigned long long>(pyScene),
         PlausiblePointer(pyScene) ? ReadPyObjectTypeName(pyScene).c_str()
                                   : "null");

    if (PlausiblePointer(scVt)) {
      uint64_t fnSetVeg = 0, fnGetLand = 0, fnSetTerrVis = 0;
      Read(scVt + 0x270, fnSetVeg);
      Read(scVt + 0x360, fnGetLand);
      Read(scVt + 0x458, fnSetTerrVis);
      if (fnSetVeg >= g_base)
        DumpCodeHex("Scene::SetVegetationEnable(vt+0x270)", fnSetVeg);
      if (fnGetLand >= g_base)
        DumpCodeHex("Scene::GetLandscape(vt+0x360)", fnGetLand);
      if (fnSetTerrVis >= g_base)
        DumpCodeHex("Scene::SetTerrainVisible(vt+0x458)", fnSetTerrVis);
    }

    uint64_t veg1 = 0, veg2 = 0, cppLand = 0, cppTerr = 0;
    Read(cppScene + 0x928, veg1);
    Read(cppScene + 0x930, veg2);
    Read(cppScene + 0xBE0, cppLand);
    Read(cppScene + 0xBD8, cppTerr);
    uint8_t ve1 = 0xFF, ve2 = 0xFF;
    float vr1 = -1.0f, vr2 = -1.0f;
    if (PlausiblePointer(veg1)) {
      Read(veg1 + 0x48, ve1);
      Read(veg1 + 0x4C, vr1);
    }
    if (PlausiblePointer(veg2)) {
      Read(veg2 + 0x48, ve2);
      Read(veg2 + 0x4C, vr2);
    }
    Logf("  vegMgr1=0x%llX (en@+0x48=%u, range@+0x4C=%.2f)\n",
         static_cast<unsigned long long>(veg1), static_cast<unsigned>(ve1),
         vr1);
    Logf("  vegMgr2=0x%llX (en@+0x48=%u, range@+0x4C=%.2f)\n",
         static_cast<unsigned long long>(veg2), static_cast<unsigned>(ve2),
         vr2);
    Logf("  cppLandscape(scene+0xBE0)=0x%llX  cppTerrain(scene+0xBD8)=0x%llX\n",
         static_cast<unsigned long long>(cppLand),
         static_cast<unsigned long long>(cppTerr));

    if (PlausiblePointer(cppLand)) {
      uint64_t lVt = 0, cppMeadow = 0;
      Read(cppLand, lVt);
      Read(cppLand + 0x1F0, cppMeadow);
      Logf("  cppLandscape vtbl=base+0x%llX  cppMeadow(land+0x1F0)=0x%llX\n",
           static_cast<unsigned long long>(lVt >= g_base ? lVt - g_base : 0),
           static_cast<unsigned long long>(cppMeadow));
      if (PlausiblePointer(cppMeadow)) {
        uint64_t mVt = 0, mData = 0;
        Read(cppMeadow, mVt);
        Read(cppMeadow + 0x90, mData);
        Logf("  cppMeadow vtbl=base+0x%llX  meadowData(meadow+0x90)=0x%llX\n",
             static_cast<unsigned long long>(mVt >= g_base ? mVt - g_base : 0),
             static_cast<unsigned long long>(mData));
        if (PlausiblePointer(mData)) {
          auto decXor = [&](uint32_t valOff, uint32_t keyOff, const char *nm) {
            uint32_t enc = 0;
            uint64_t kp = 0, kv = 0;
            if (Read(mData + valOff, enc) && Read(mData + keyOff, kp) &&
                PlausiblePointer(kp) && Read(kp, kv)) {
              uint32_t bits = enc ^ static_cast<uint32_t>(kv & 0xFFFFFFFFull);
              float f = 0.0f;
              std::memcpy(&f, &bits, 4);
              Logf("    meadowData[+0x%X ^ *(+0x%X)] (%s) = %.4f (enc=0x%08X "
                   "key=0x%08X)\n",
                   valOff, keyOff, nm, f, enc,
                   static_cast<uint32_t>(kv & 0xFFFFFFFFull));
            }
          };
          decXor(0x98, 0xA0, "fullRange");
          decXor(0xB8, 0xC0, "detailRange");
          decXor(0xA8, 0xB0, "fadeRange");
          decXor(0xC8, 0xD0, "range4");
          DumpNativeFloats(mData, "  mData ", 0x140);
          uint8_t mb[0x40]{};
          if (ReadMem(mData, mb, sizeof(mb))) {
            Logf("    mData[0x00..0x3F] bytes: ");
            for (int i = 0; i < 0x40; ++i)
              Logf("%02X ", mb[i]);
            Logf("\n");
          }
        }
        if (PlausiblePointer(mVt)) {
          uint64_t fnSetRange = 0, fnGetRange = 0;
          Read(mVt + 0x50, fnSetRange);
          Read(mVt + 0x58, fnGetRange);
          if (fnSetRange >= g_base)
            DumpCodeHex("Meadow::SetViewRange+0x70", fnSetRange + 0x70);
          if (fnGetRange >= g_base)
            DumpCodeHex("Meadow::GetViewRange+0x70", fnGetRange + 0x70);
        }
      }
    }

    // Inspect g_waterSystem = *(base + 0x3202128) (from
    // waterMgr.SetWaterTechnique)
    uint64_t waterSys = 0;
    Read(g_base + 0x3202128, waterSys);
    Logf("\n=== g_waterSystem *(base+0x3202128) = 0x%llX ===\n",
         static_cast<unsigned long long>(waterSys));
    if (PlausiblePointer(waterSys)) {
      uint64_t wVt = 0;
      Read(waterSys, wVt);
      Logf("  waterSys vtbl=base+0x%llX\n",
           static_cast<unsigned long long>(wVt >= g_base ? wVt - g_base : 0));
      if (PlausiblePointer(wVt)) {
        uint64_t vfn[20]{};
        if (ReadMem(wVt, vfn, sizeof(vfn))) {
          for (int i = 0; i < 20; ++i) {
            if (vfn[i] >= g_base && vfn[i] < g_base + 0x3000000ull) {
              Logf("  waterSys.vt[+0x%02X] = base+0x%llX\n", i * 8,
                   static_cast<unsigned long long>(vfn[i] - g_base));
            }
          }
          for (int i = 0; i < 12; ++i) {
            if (vfn[i] >= g_base && vfn[i] < g_base + 0x3000000ull) {
              char lb[48];
              std::snprintf(lb, sizeof(lb), "waterSys.vt+0x%02X", i * 8);
              DumpCodeHex(lb, vfn[i]);
            }
          }
        }
      }
      uint32_t wd[64]{};
      if (ReadMem(waterSys, wd, sizeof(wd))) {
        for (int i = 0; i < 64; i += 4) {
          Logf("  waterSys[+0x%02X]: %08X %08X %08X %08X\n", i * 4, wd[i],
               wd[i + 1], wd[i + 2], wd[i + 3]);
        }
      }
      DumpNativeFloats(waterSys, "  waterSys ", 0x200);
    }

    // Scan RTTI of g_waterMgr, cppScene[0..0x1100], cppLandscape[0..0x400],
    // g_renderSystem[0..0x200]
    auto readRtti = [&](uint64_t vt) -> std::string {
      if (vt < g_base || vt >= g_base + 0x3000000ull)
        return "";
      uint64_t col = 0;
      if (!Read(vt - 8, col) || col < g_base || col >= g_base + 0x3000000ull)
        return "";
      uint32_t tdRva = 0;
      if (!Read(col + 0x0C, tdRva) || tdRva == 0 || tdRva >= 0x4000000u)
        return "";
      char nb[96]{};
      if (!ReadMem(g_base + tdRva + 0x10, nb, sizeof(nb) - 1))
        return "";
      nb[95] = '\0';
      return std::string(nb);
    };
    auto scanObjRtti = [&](const char *label, uint64_t baseObj, uint32_t lo,
                           uint32_t hi) {
      Logf("\n=== RTTI scan %s @0x%llX [0x%X..0x%X] ===\n", label,
           static_cast<unsigned long long>(baseObj), lo, hi);
      if (!PlausiblePointer(baseObj))
        return;
      for (uint32_t off = lo; off < hi; off += 8) {
        uint64_t p = 0;
        if (!Read(baseObj + off, p) || !PlausiblePointer(p))
          continue;
        uint64_t vt = 0;
        if (!Read(p, vt))
          continue;
        std::string nm = readRtti(vt);
        if (!nm.empty()) {
          Logf("  +0x%03X = 0x%llX  vt=base+0x%llX  %s\n", off,
               static_cast<unsigned long long>(p),
               static_cast<unsigned long long>(vt - g_base), nm.c_str());
        }
      }
    };
    // 1. Walk ALL 128 ObjectGroup slots at cppScene + 0x478 (0..127)
    Logf("\n=== ALL ObjectGroups (cppScene+0x478[0..127]) ===\n");
    for (int gi = 0; gi < 128; ++gi) {
      uint64_t grp = 0;
      if (!Read(cppScene + 0x478 + static_cast<uint32_t>(gi) * 8u, grp) ||
          !PlausiblePointer(grp))
        continue;
      char nameBuf[64]{};
      // std::string at grp+0x30 (inline SSO if cap < 16, else ptr at grp+0x30)
      uint64_t len = 0, cap = 0;
      Read(grp + 0x40, len);
      Read(grp + 0x48, cap);
      if (len > 0 && len < 63) {
        if (cap >= 16) {
          uint64_t sp = 0;
          if (Read(grp + 0x30, sp) && PlausiblePointer(sp))
            ReadMem(sp, nameBuf, static_cast<size_t>(len));
        } else {
          ReadMem(grp + 0x30, nameBuf, static_cast<size_t>(len));
        }
      }
      uint8_t visFlag = 0xFF;
      Read(grp + 0x95, visFlag);
      Logf("  grp[%2d] @0x%llX vis=%u name=\"%s\"\n", gi,
           static_cast<unsigned long long>(grp), static_cast<unsigned>(visFlag),
           nameBuf);
    }

    // 2. Walk g_modelHead = *(base + 0x32021C0) (count at +0x32021C8, cppModel
    // at +0x30, next at +0x58)
    uint32_t mCount = 0;
    uint64_t mNode = 0;
    Read(g_base + 0x32021C8, mCount);
    Read(g_base + 0x32021C0, mNode);
    Logf("\n=== world.model list (count=%u, head=0x%llX) ===\n", mCount,
         static_cast<unsigned long long>(mNode));
    {
      uint64_t wMod2 = 0, wDict2 = 0, modTp = 0;
      if (DictLookup(modsVa, "world", wMod2) &&
          Read(wMod2 + kPyModuleDictOff, wDict2) &&
          DictLookup(wDict2, "model", modTp) && PlausiblePointer(modTp)) {
        // Walk tp_base chain (at tp + 0x100 in CPython 2.7 x64!)
        uint64_t curTp = modTp;
        for (int depth = 0; depth < 4 && PlausiblePointer(curTp); ++depth) {
          const uint64_t md = FindPyObjectDict(curTp);
          if (md) {
            for (const char *an :
                 {"visible", "filename", "name", "world_position"}) {
              uint64_t aVa = 0;
              if (DictLookup(md, an, aVa))
                dumpMethodOrGetSet("model_base", an, aVa, true);
            }
          }
          uint64_t nextTp = 0;
          Read(curTp + 0x100, nextTp);
          curTp = nextTp;
        }
      }
    }
    // Inspect Meadow chunk refresh (base+0x159CE0), SceneForwardPipeline
    // (base+0x32C2A20), OpenWorldLodSystem (cppScene+0x940), and RenderStep
    // chain (Renderer+0x98)!
    Logf("\n=== Meadow chunk refresh & Water pipeline ===\n");
    DumpCodeHex("MeadowChunk::OnViewRangeChanged(base+0x159CE0)",
                g_base + 0x159CE0);
    // Also dump Meadow::Render / Update or check base+0x13A330 / 0x13A3F0 /
    // 0x13AC30 / 0x13AB00
    DumpCodeHex("meadow.vt+0x30(base+0x13A330)", g_base + 0x13A330);
    DumpCodeHex("meadow.vt+0x38(base+0x13A3F0)", g_base + 0x13A3F0);
    DumpCodeHex("meadow.vt+0x90(base+0x13AB00)", g_base + 0x13AB00);
    // Check SceneForwardPipeline @base+0x32C2A20
    const uint64_t sfp = g_base + 0x32C2A20;
    scanObjRtti("SceneForwardPipeline[0..0x300]", sfp, 0x0, 0x300);
    uint64_t owLod = 0;
    if (Read(cppScene + 0x940, owLod) && PlausiblePointer(owLod)) {
      scanObjRtti("OpenWorldLodSystem[0..0x200]", owLod, 0x0, 0x200);
    }
    // Check RenderStep @ *(Renderer+0x98) and dump SceneForwardPipeline vtable
    uint64_t sfpVt = 0;
    if (Read(sfp, sfpVt) && PlausiblePointer(sfpVt)) {
      uint64_t vf[16]{};
      if (ReadMem(sfpVt, vf, sizeof(vf))) {
        Logf("  SceneForwardPipeline vtbl=base+0x%llX:\n",
             static_cast<unsigned long long>(sfpVt - g_base));
        for (int i = 0; i < 16; ++i)
          if (vf[i] >= g_base && vf[i] < g_base + 0x3000000ull)
            Logf("    sfp.vt[+0x%02X] = base+0x%llX\n", i * 8,
                 static_cast<unsigned long long>(vf[i] - g_base));
      }
    }
    // Also check all RenderStep pointers / names inside SceneForwardPipeline
    // (+0x00..+0x280) and check Renderer::GetTechnique(vt+0x2F8) on Renderer
    // @base+0x32C2800!
    {
      uint64_t rVt = 0, fnTech = 0;
      if (Read(g_base + 0x32C2800, rVt) && PlausiblePointer(rVt) &&
          Read(rVt + 0x2F8, fnTech) && fnTech >= g_base) {
        DumpCodeHex("Renderer::GetExtTech(vt+0x2F8)", fnTech);
      }
    }

    // 3. Also scan all objects in visible-models vector *(*(cppScene+0xF40)) +
    // 0x108 for RTTI / water!
    uint64_t visCtx = 0;
    if (Read(cppScene + 0xF40, visCtx) && PlausiblePointer(visCtx)) {
      uint64_t vBeg = 0, vEnd = 0;
      Read(visCtx + 0x108, vBeg);
      Read(visCtx + 0x110, vEnd);
      size_t cnt = (vEnd > vBeg && (vEnd - vBeg) < 0x100000)
                       ? static_cast<size_t>((vEnd - vBeg) / 8)
                       : 0;
      Logf("\n=== Visible scene objects in visCtx+0x108 (count=%zu) ===\n",
           cnt);
      std::vector<uint64_t> ptrs(std::min<size_t>(cnt, 2000));
      if (!ptrs.empty() && ReadMem(vBeg, ptrs.data(), ptrs.size() * 8)) {
        std::unordered_map<std::string, int> rttiCounts;
        for (uint64_t p : ptrs) {
          uint64_t vt = 0;
          if (PlausiblePointer(p) && Read(p, vt)) {
            std::string rn = readRtti(vt);
            if (!rn.empty())
              ++rttiCounts[rn];
          }
        }
        for (const auto &kv : rttiCounts) {
          Logf("  vis rtti: %s x %d\n", kv.first.c_str(), kv.second);
        }
      }
    }

    if (PlausiblePointer(pyScene)) {
      uint64_t pyLand = 0, pyMeadow = 0;
      Read(pyScene + 0x30, pyLand);
      Read(pyScene + 0x38, pyMeadow);
      Logf("  pyScene+0x30(landscape)=0x%llX (%s)\n",
           static_cast<unsigned long long>(pyLand),
           PlausiblePointer(pyLand) ? ReadPyObjectTypeName(pyLand).c_str()
                                    : "null");
      Logf("  pyScene+0x38(meadow)=0x%llX (%s)\n",
           static_cast<unsigned long long>(pyMeadow),
           PlausiblePointer(pyMeadow) ? ReadPyObjectTypeName(pyMeadow).c_str()
                                      : "null");

      if (PlausiblePointer(pyLand)) {
        uint64_t lq[8]{};
        if (ReadMem(pyLand, lq, sizeof(lq))) {
          for (int i = 0; i < 8; ++i)
            Logf("    pyLand[+0x%02X]=0x%llX\n", i * 8,
                 static_cast<unsigned long long>(lq[i]));
        }
        uint64_t lTp = 0;
        if (Read(pyLand + 0x08, lTp) && PlausiblePointer(lTp)) {
          inspectTypeDict("LandscapeType", lTp, true);
        }
      }
      if (PlausiblePointer(pyMeadow)) {
        uint64_t mq[8]{};
        if (ReadMem(pyMeadow, mq, sizeof(mq))) {
          for (int i = 0; i < 8; ++i)
            Logf("    pyMeadow[+0x%02X]=0x%llX\n", i * 8,
                 static_cast<unsigned long long>(mq[i]));
        }
        uint64_t mTp = 0;
        if (Read(pyMeadow + 0x08, mTp) && PlausiblePointer(mTp)) {
          inspectTypeDict("MeadowType", mTp, true);
        }
      }
    }
  } else {
    Logf("  camReg/cppScene unresolved (camReg=0x%llX cppScene=0x%llX)\n",
         static_cast<unsigned long long>(camReg),
         static_cast<unsigned long long>(cppScene));
  }

  // 7. Follow g_renderSystem = *(base + 0x32C9C08) -> +0x88 -> vtbl+0x90
  // (Water)
  uint64_t rSys = 0;
  if (Read(g_base + 0x32C9C08, rSys) && PlausiblePointer(rSys)) {
    uint64_t r88 = 0;
    Read(rSys + 0x88, r88);
    Logf("\n  g_renderSystem=0x%llX  rSys+0x88=0x%llX\n",
         static_cast<unsigned long long>(rSys),
         static_cast<unsigned long long>(r88));
    if (PlausiblePointer(r88)) {
      uint64_t r88Vt = 0, fnGetWater = 0;
      Read(r88, r88Vt);
      if (PlausiblePointer(r88Vt))
        Read(r88Vt + 0x90, fnGetWater);
      Logf(
          "  r88Vt=base+0x%llX  fnGetWater(vt+0x90)=base+0x%llX\n",
          static_cast<unsigned long long>(r88Vt >= g_base ? r88Vt - g_base : 0),
          static_cast<unsigned long long>(
              fnGetWater >= g_base ? fnGetWater - g_base : 0));
      if (fnGetWater >= g_base)
        DumpCodeHex("r88::GetWaterMgr(vt+0x90)", fnGetWater);
    }
  }

  FlushLogs();
}

void RunSpeedTest(uint64_t globalsModVa, int seconds) {
  Logf("=== GROUND SPEED LIVE TEST (%ds) ===\n", seconds);
  Logf("F7: toggle ON/OFF (starts ON at 1.5x)  |  F9: cycle 1.3x -> 1.5x -> "
       "1.8x -> 2.0x  |  F12: quit\n");
  Logf("Only active on ground poses (0=Stand, 1=Squat, 2=Crawl). Leaves "
       "SpeedManager untouched.\n");
  FlushLogs();

  const ULONGLONG startMs = GetTickCount64();
  const ULONGLONG endMs = startMs + static_cast<ULONGLONG>(seconds) * 1000ull;

  static const float kMults[] = {1.3f, 1.5f, 1.8f, 2.0f};
  int multIdx = 1; // 1.5x default
  bool enabled = true;
  bool prevF7 = false, prevF9 = false;

  uint64_t cachedGo = 0, moveDict = 0, cppChar = 0;
  ULONGLONG lastResolveMs = 0, lastLogMs = 0;

  bool hasWritten = false;
  float baseWalk[3]{};
  float lastWritten[3]{};
  float prevPos[3]{};
  ULONGLONG prevPosMs = 0;

  auto restoreWalk = [&]() {
    if (hasWritten && cppChar) {
      float cur[3]{};
      if (ReadMem(cppChar + 0x13C, cur, sizeof(cur))) {
        const float dx = cur[0] - lastWritten[0];
        const float dz = cur[2] - lastWritten[2];
        if (dx * dx + dz * dz < 1.0f) {
          WriteMem(cppChar + 0x13C, &baseWalk[0], 4);
          WriteMem(cppChar + 0x144, &baseWalk[2], 4);
        }
      }
    }
    hasWritten = false;
  };

  while (GetTickCount64() < endMs) {
    if ((GetAsyncKeyState(VK_F12) & 0x8000) != 0) {
      Logf("[F12] exiting speed test\n");
      break;
    }
    const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7 && !prevF7) {
      enabled = !enabled;
      if (!enabled)
        restoreWalk();
      Logf("[t=%llus] SPEED TEST %s (mult=%.2fx)\n",
           static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                           1000ull),
           enabled ? "ON" : "OFF", kMults[multIdx]);
      FlushLogs();
    }
    prevF7 = f7;

    const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (f9 && !prevF9) {
      multIdx = (multIdx + 1) % 4;
      Logf("[t=%llus] MULT -> %.2fx\n",
           static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                           1000ull),
           kMults[multIdx]);
      FlushLogs();
    }
    prevF9 = f9;

    const ULONGLONG now = GetTickCount64();
    if (!cppChar || now - lastResolveMs >= 500) {
      lastResolveMs = now;
      uint64_t go = 0, md = 0, cc = 0;
      if (ResolveLocalMoveUnit(globalsModVa, go, md, cc)) {
        if (go != cachedGo || cc != cppChar) {
          cachedGo = go;
          moveDict = md;
          cppChar = cc;
          hasWritten = false;
          prevPosMs = 0;
          Logf("[t=%llus] bound MoveUnit dict=0x%llX cppChar=0x%llX\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull),
               static_cast<unsigned long long>(moveDict),
               static_cast<unsigned long long>(cppChar));
          FlushLogs();
        }
      } else {
        if (cppChar) {
          Logf("[t=%llus] left match / MoveUnit gone\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull));
          FlushLogs();
        }
        cachedGo = moveDict = cppChar = 0;
        hasWritten = false;
        Sleep(100);
        continue;
      }
    }

    int pose = -1;
    uint64_t poseVa = 0;
    double poseD = -1.0;
    if (DictLookup(moveDict, "_pose", poseVa) &&
        ReadPyIntOrFloat(poseVa, poseD)) {
      pose = static_cast<int>(poseD);
    }

    const bool onGround = (pose == 0 || pose == 1 || pose == 2);
    float walk[3]{};
    const bool gotWalk = ReadMem(cppChar + 0x13C, walk, sizeof(walk));
    const float horiz =
        gotWalk ? std::sqrt(walk[0] * walk[0] + walk[2] * walk[2]) : 0.0f;

    if (enabled && onGround && gotWalk && horiz > 1.0f && horiz < 400.0f) {
      const bool matchesLast = hasWritten &&
                               std::fabs(walk[0] - lastWritten[0]) < 0.35f &&
                               std::fabs(walk[2] - lastWritten[2]) < 0.35f;
      if (!matchesLast) {
        std::memcpy(baseWalk, walk, sizeof(baseWalk));
      }
      const float baseH =
          std::sqrt(baseWalk[0] * baseWalk[0] + baseWalk[2] * baseWalk[2]);
      const float mult = kMults[multIdx];
      if (baseH > 1.0f && baseH < 120.0f) {
        const float targetX = baseWalk[0] * mult;
        const float targetZ = baseWalk[2] * mult;
        if (!matchesLast || std::fabs(targetX - lastWritten[0]) > 0.25f ||
            std::fabs(targetZ - lastWritten[2]) > 0.25f) {
          WriteMem(cppChar + 0x13C, &targetX, 4);
          WriteMem(cppChar + 0x144, &targetZ, 4);
          lastWritten[0] = targetX;
          lastWritten[1] = baseWalk[1];
          lastWritten[2] = targetZ;
          hasWritten = true;
        }
      }
    } else if (hasWritten && (!enabled || !onGround || horiz < 1.0f)) {
      restoreWalk();
    }

    if (onGround && horiz > 1.0f && now - lastLogMs >= 500) {
      lastLogMs = now;
      float pos[3]{};
      ReadMem(cppChar + 0x30, pos, sizeof(pos));
      float measSpeed = 0.0f;
      if (prevPosMs > 0 && now > prevPosMs) {
        const float dt = static_cast<float>(now - prevPosMs) / 1000.0f;
        const float dx = pos[0] - prevPos[0];
        const float dz = pos[2] - prevPos[2];
        measSpeed = std::sqrt(dx * dx + dz * dz) / dt;
      }
      std::memcpy(prevPos, pos, sizeof(pos));
      prevPosMs = now;
      const float baseH =
          std::sqrt(baseWalk[0] * baseWalk[0] + baseWalk[2] * baseWalk[2]);
      const float curH = hasWritten
                             ? std::sqrt(lastWritten[0] * lastWritten[0] +
                                         lastWritten[2] * lastWritten[2])
                             : horiz;
      Logf("[t=%.1fs] on=%d pose=%d mult=%.2fx baseW=%.1f writeW=%.1f "
           "measSpd=%.1f u/s pos=(%.1f,%.1f)\n",
           static_cast<double>(now - startMs) / 1000.0, enabled ? 1 : 0, pose,
           kMults[multIdx], baseH, curH, measSpeed, pos[0], pos[2]);
      FlushLogs();
    }

    Sleep(8);
  }

  restoreWalk();
  FlushLogs();
}

void RunGrassTest(uint64_t modsVa, int seconds) {
  Logf("=== LIVE NO-GRASS TEST (%ds) ===\n", seconds);
  Logf("F7: toggle ON/OFF (starts ON)  |  F8: cycle mode (ALL / Meadow / Veg)  "
       "|  F12: quit & restore\n");
  FlushLogs();

  const ULONGLONG startMs = GetTickCount64();
  const ULONGLONG endMs = startMs + static_cast<ULONGLONG>(seconds) * 1000ull;

  bool enabled = true;
  int mode = 0; // 0 = Meadow+Veg, 1 = Meadow only, 2 = Veg only
  static const char *const kModeNames[] = {"ALL (Meadow+Veg)", "Meadow Only",
                                           "3D Veg Only"};
  bool prevF7 = false, prevF8 = false;

  // Resolve helpers.graphic_settings.ANTI_CHEATING_MEADOW_VIEW_* PyFloatObjects
  uint64_t pyFull = 0, pyDetail = 0, pyFade = 0;
  double origPyFull = 3500.0, origPyDetail = 300.0, origPyFade = 800.0;
  bool havePyFloats = false;
  {
    uint64_t gsMod = 0, gsDict = 0;
    if (DictLookup(modsVa, "helpers.graphic_settings", gsMod) &&
        PlausiblePointer(gsMod) && Read(gsMod + kPyModuleDictOff, gsDict) &&
        PlausiblePointer(gsDict)) {
      DictLookup(gsDict, "ANTI_CHEATING_MEADOW_VIEW_FULL_RANGE", pyFull);
      DictLookup(gsDict, "ANTI_CHEATING_MEADOW_VIEW_DETAIL_RANGE", pyDetail);
      DictLookup(gsDict, "ANTI_CHEATING_MEADOW_VIEW_FADE_RANGE", pyFade);
      if (PlausiblePointer(pyFull) && PlausiblePointer(pyDetail) &&
          PlausiblePointer(pyFade)) {
        double d1 = 0, d2 = 0, d3 = 0;
        if (Read(pyFull + 0x10, d1) && Read(pyDetail + 0x10, d2) &&
            Read(pyFade + 0x10, d3) && d1 > 10.0 && d2 > 10.0 && d3 > 10.0) {
          origPyFull = d1;
          origPyDetail = d2;
          origPyFade = d3;
          havePyFloats = true;
          Logf("bound graphic_settings floats: full=%.2f detail=%.2f "
               "fade=%.2f\n",
               origPyFull, origPyDetail, origPyFade);
        }
      }
    }
  }

  auto writeXorFloat = [&](uint64_t mData, uint32_t valOff, uint32_t keyOff,
                           float val) {
    uint64_t kp = 0, kv = 0;
    if (Read(mData + keyOff, kp) && PlausiblePointer(kp) && Read(kp, kv)) {
      uint32_t bits = 0;
      std::memcpy(&bits, &val, 4);
      uint32_t enc = bits ^ static_cast<uint32_t>(kv & 0xFFFFFFFFull);
      WriteMem(mData + valOff, &enc, 4);
    }
  };
  auto readXorFloat = [&](uint64_t mData, uint32_t valOff, uint32_t keyOff,
                          float &out) -> bool {
    uint32_t enc = 0;
    uint64_t kp = 0, kv = 0;
    if (!Read(mData + valOff, enc) || !Read(mData + keyOff, kp) ||
        !PlausiblePointer(kp) || !Read(kp, kv))
      return false;
    uint32_t bits = enc ^ static_cast<uint32_t>(kv & 0xFFFFFFFFull);
    std::memcpy(&out, &bits, 4);
    return std::isfinite(out) != 0;
  };

  uint64_t lastScene = 0, veg1 = 0, veg2 = 0, mData = 0;
  uint8_t origVe1 = 1, origVe2 = 1;
  float origVr1 = 1000.0f, origVr2 = 500.0f;
  float origMf = 3500.0f, origMd = 300.0f, origMfa = 800.0f, origM4 = 3500.0f;
  bool savedSceneVals = false;

  auto applyState = [&](bool on, int curMode) {
    const bool hideMeadow = on && (curMode == 0 || curMode == 1);
    const bool hideVeg = on && (curMode == 0 || curMode == 2);

    if (havePyFloats) {
      double z = 0.0;
      WriteMem(pyFull + 0x10, hideMeadow ? &z : &origPyFull, sizeof(double));
      WriteMem(pyDetail + 0x10, hideMeadow ? &z : &origPyDetail,
               sizeof(double));
      WriteMem(pyFade + 0x10, hideMeadow ? &z : &origPyFade, sizeof(double));
    }
    if (PlausiblePointer(mData)) {
      writeXorFloat(mData, 0x98, 0xA0, hideMeadow ? 0.0f : origMf);
      writeXorFloat(mData, 0xB8, 0xC0, hideMeadow ? 0.0f : origMd);
      writeXorFloat(mData, 0xA8, 0xB0, hideMeadow ? 0.0f : origMfa);
      writeXorFloat(mData, 0xC8, 0xD0, hideMeadow ? 0.0f : origM4);
    }
    if (PlausiblePointer(veg1)) {
      uint8_t e = hideVeg ? 0 : origVe1;
      float r = hideVeg ? 0.0f : origVr1;
      WriteMem(veg1 + 0x48, &e, 1);
      WriteMem(veg1 + 0x4C, &r, 4);
    }
    if (PlausiblePointer(veg2)) {
      uint8_t e = hideVeg ? 0 : origVe2;
      float r = hideVeg ? 0.0f : origVr2;
      WriteMem(veg2 + 0x48, &e, 1);
      WriteMem(veg2 + 0x4C, &r, 4);
    }
  };

  ULONGLONG lastLogMs = 0;
  while (GetTickCount64() < endMs) {
    if ((GetAsyncKeyState(VK_F12) & 0x8000) != 0) {
      Logf("[F12] exiting grass test\n");
      break;
    }
    const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7 && !prevF7) {
      enabled = !enabled;
      applyState(enabled, mode);
      Logf("[t=%llus] NO-GRASS %s (mode=%s)\n",
           static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                           1000ull),
           enabled ? "ON" : "OFF", kModeNames[mode]);
      FlushLogs();
    }
    prevF7 = f7;

    const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (f8 && !prevF8) {
      mode = (mode + 1) % 3;
      applyState(enabled, mode);
      Logf("[t=%llus] MODE -> %s (enabled=%d)\n",
           static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                           1000ull),
           kModeNames[mode], enabled ? 1 : 0);
      FlushLogs();
    }
    prevF8 = f8;

    uint64_t camReg = 0, cppScene = 0;
    if (Read(g_base + 0x3202B70, camReg) && PlausiblePointer(camReg) &&
        Read(camReg + 0x10, cppScene) && PlausiblePointer(cppScene)) {
      if (cppScene != lastScene || !savedSceneVals) {
        lastScene = cppScene;
        veg1 = veg2 = mData = 0;
        Read(cppScene + 0x928, veg1);
        Read(cppScene + 0x930, veg2);
        uint64_t cppLand = 0, cppMeadow = 0;
        if (Read(cppScene + 0xBE0, cppLand) && PlausiblePointer(cppLand) &&
            Read(cppLand + 0x1F0, cppMeadow) && PlausiblePointer(cppMeadow)) {
          Read(cppMeadow + 0x90, mData);
        }
        if (PlausiblePointer(veg1)) {
          uint8_t e = 1;
          float r = 1000.0f;
          if (Read(veg1 + 0x48, e) && e == 1)
            origVe1 = e;
          if (Read(veg1 + 0x4C, r) && r > 10.0f)
            origVr1 = r;
        }
        if (PlausiblePointer(veg2)) {
          uint8_t e = 1;
          float r = 500.0f;
          if (Read(veg2 + 0x48, e) && e == 1)
            origVe2 = e;
          if (Read(veg2 + 0x4C, r) && r > 10.0f)
            origVr2 = r;
        }
        if (PlausiblePointer(mData)) {
          float f1 = 0, f2 = 0, f3 = 0, f4 = 0;
          if (readXorFloat(mData, 0x98, 0xA0, f1) && f1 > 10.0f)
            origMf = f1;
          if (readXorFloat(mData, 0xB8, 0xC0, f2) && f2 > 10.0f)
            origMd = f2;
          if (readXorFloat(mData, 0xA8, 0xB0, f3) && f3 > 10.0f)
            origMfa = f3;
          if (readXorFloat(mData, 0xC8, 0xD0, f4) && f4 > 10.0f)
            origM4 = f4;
        }
        savedSceneVals = true;
        Logf("[t=%llus] bound scene=0x%llX veg1=0x%llX(%.0f) veg2=0x%llX(%.0f) "
             "mData=0x%llX(%.0f/%.0f/%.0f)\n",
             static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                             1000ull),
             static_cast<unsigned long long>(cppScene),
             static_cast<unsigned long long>(veg1), origVr1,
             static_cast<unsigned long long>(veg2), origVr2,
             static_cast<unsigned long long>(mData), origMf, origMd, origMfa);
        FlushLogs();
      }
      if (enabled)
        applyState(true, mode);
    }

    const ULONGLONG now = GetTickCount64();
    if (now - lastLogMs >= 3000) {
      lastLogMs = now;
      float curMf = -1.0f;
      if (PlausiblePointer(mData))
        readXorFloat(mData, 0x98, 0xA0, curMf);
      uint8_t curVe1 = 9, curVe2 = 9;
      if (PlausiblePointer(veg1))
        Read(veg1 + 0x48, curVe1);
      if (PlausiblePointer(veg2))
        Read(veg2 + 0x48, curVe2);
      Logf("[t=%llus] on=%d mode=%s liveMeadowFull=%.1f veg1En=%u veg2En=%u\n",
           static_cast<unsigned long long>((now - startMs) / 1000ull),
           enabled ? 1 : 0, kModeNames[mode], curMf,
           static_cast<unsigned>(curVe1), static_cast<unsigned>(curVe2));
      FlushLogs();
    }
    Sleep(50);
  }

  applyState(false, 0);
  Logf("restored all stock grass & vegetation values\n");
  FlushLogs();
}

void DumpSwimAndFall(uint64_t modsVa) {
  auto getFuncNamesAndConsts = [&](uint64_t fnVa, std::string &outConsts,
                                   std::string &outNames) -> bool {
    outConsts.clear();
    outNames.clear();
    if (!PlausiblePointer(fnVa))
      return false;
    if (ReadPyObjectTypeName(fnVa) != "function")
      return false;
    uint64_t codeVa = 0;
    if (!Read(fnVa + 0x10, codeVa) || !PlausiblePointer(codeVa))
      return false;
    if (ReadPyObjectTypeName(codeVa) != "code")
      return false;
    uint64_t slots[8]{};
    if (!ReadMem(codeVa + 0x20, slots, sizeof(slots)))
      return false;
    int tupleIdx = 0;
    for (int i = 0; i < 8 && tupleIdx < 2; ++i) {
      if (!PlausiblePointer(slots[i]))
        continue;
      if (ReadPyObjectTypeName(slots[i]) != "tuple")
        continue;
      uint64_t th[3]{};
      if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 512)
        continue;
      const size_t n = static_cast<size_t>(th[2]);
      std::vector<uint64_t> items(n);
      if (n > 0 &&
          !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
        continue;
      std::string &dst = (tupleIdx == 0) ? outConsts : outNames;
      for (size_t j = 0; j < n; ++j) {
        if (!PlausiblePointer(items[j]))
          continue;
        uint64_t q[3]{};
        if (!ReadMem(items[j], q, sizeof(q)))
          continue;
        if (tupleIdx == 0) {
          if (q[1] == g_base + kPyFloatTypeRva) {
            double d = 0.0;
            std::memcpy(&d, &q[2], sizeof(d));
            char b[64];
            std::snprintf(b, sizeof(b), "%.6g ", d);
            dst += b;
          } else if (q[1] == g_base + kPyIntTypeRva) {
            char b[64];
            std::snprintf(b, sizeof(b), "%d ",
                          static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
            dst += b;
          } else if (q[1] == g_base + kPyStrTypeRva) {
            std::string s = ReadPyStringEx(items[j], 64);
            if (!s.empty() && s.find('\n') == std::string::npos)
              dst += "\"" + s + "\" ";
          }
        } else {
          std::string s = ReadPyStringEx(items[j], 64);
          if (!s.empty())
            dst += s + " ";
        }
        if (dst.size() > 600) {
          dst += "...";
          break;
        }
      }
      ++tupleIdx;
    }
    return true;
  };

  auto dumpClassMethods = [&](const char *label, uint64_t clsVa,
                              bool allMethods,
                              const std::vector<const char *> &filter) {
    const uint64_t cdict = FindPyObjectDict(clsVa);
    if (!cdict)
      return;
    std::vector<PyDictEntry> ce;
    ReadPyDictEntriesPageChunked(cdict, 4096u, ce);
    Logf("\n[CLASS] %s (attrs=%zu)\n", label, ce.size());
    for (const auto &x : ce) {
      if (!PlausiblePointer(x.me_key) || !PlausiblePointer(x.me_value))
        continue;
      const std::string xk = ReadPyStringEx(x.me_key, 128);
      if (xk.empty() || (xk.size() >= 2 && xk[0] == '_' && xk[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(x.me_value);
      std::string cs, ns;
      const bool isFn =
          (tn == "function") && getFuncNamesAndConsts(x.me_value, cs, ns);
      const bool match =
          allMethods || ContainsAny(xk, filter) ||
          (isFn && (ContainsAny(ns, filter) || ContainsAny(cs, filter)));
      if (!match)
        continue;
      Logf("  .%s = %s\n", xk.c_str(), FormatPyValue(x.me_value).c_str());
      if (isFn) {
        if (!cs.empty())
          Logf("      consts: %s\n", cs.c_str());
        if (!ns.empty())
          Logf("      names: %s\n", ns.c_str());
      }
    }
  };

  // 1. const.PlayerPose + relevant const values
  uint64_t constMod = 0;
  if (DictLookup(modsVa, "const", constMod) && PlausiblePointer(constMod)) {
    uint64_t cDict = 0;
    if (Read(constMod + kPyModuleDictOff, cDict) && PlausiblePointer(cDict)) {
      uint64_t poseCls = 0;
      if (DictLookup(cDict, "PlayerPose", poseCls) &&
          PlausiblePointer(poseCls)) {
        dumpClassMethods("const.PlayerPose", poseCls, true, {});
      }
      std::vector<PyDictEntry> entries;
      ReadPyDictEntriesPageChunked(cDict, 8192u, entries);
      Logf("\n=== const (swim/water/fall/damage/speed) ===\n");
      for (const auto &e : entries) {
        if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
          continue;
        const std::string k = ReadPyStringEx(e.me_key, 128);
        if (k.empty())
          continue;
        if (ContainsAny(k, {"swim", "water", "fall", "drop_dmg", "hurt",
                            "top_speed", "speed", "dive", "land_dmg",
                            "fall_dmg", "fall_height"})) {
          Logf("  const.%s = %s\n", k.c_str(),
               FormatPyValue(e.me_value).c_str());
        }
      }
    }
  }

  // 2. helpers.move_unit.MoveUnit (full
  // swim/water/fall/touch/ground/land/damage)
  uint64_t muMod = 0;
  if (DictLookup(modsVa, "helpers.move_unit", muMod) &&
      PlausiblePointer(muMod)) {
    uint64_t mDict = 0, muCls = 0;
    if (Read(muMod + kPyModuleDictOff, mDict) &&
        DictLookup(mDict, "MoveUnit", muCls) && PlausiblePointer(muCls)) {
      dumpClassMethods("MoveUnit", muCls, false,
                       {"swim", "water", "fall", "touch", "ground", "land",
                        "dmg", "damage", "hurt", "dive", "walk", "speed",
                        "height", "vertical"});
    }
  }

  // 3. PlayerStatesV2: PlayerSwim, PlayerSwimSing, PlayerNormal
  uint64_t psMod = 0;
  if (DictLookup(modsVa, "player.logic_ctrls.PlayerStatesV2", psMod) &&
      PlausiblePointer(psMod)) {
    uint64_t pDict = 0;
    if (Read(psMod + kPyModuleDictOff, pDict) && PlausiblePointer(pDict)) {
      const char *clsNames[] = {"PlayerSwim", "PlayerSwimSing", "PlayerState",
                                "PlayerNormal"};
      for (const char *cn : clsNames) {
        uint64_t cVa = 0;
        if (DictLookup(pDict, cn, cVa) && PlausiblePointer(cVa)) {
          const bool dumpAll = (std::strcmp(cn, "PlayerSwim") == 0 ||
                                std::strcmp(cn, "PlayerSwimSing") == 0);
          dumpClassMethods(cn, cVa, dumpAll,
                           {"swim", "water", "fall", "touch", "ground", "land",
                            "dmg", "damage", "hurt", "speed", "vel", "walk",
                            "height"});
        }
      }
    }
  }

  // 4. Scan all sys.modules for fall damage & swim speed
  // modules/classes/functions
  std::vector<PyDictEntry> modTbl;
  ReadPyDictEntriesPageChunked(modsVa, 32768u, modTbl);
  Logf("\n=== sys.modules scan for fall-damage / swim / SpeedManager "
       "(total=%zu) ===\n",
       modTbl.size());
  const std::vector<const char *> hotFallSwim = {
      "falldamage",     "fall_damage",     "falldmg",     "fall_dmg",
      "fallhurt",       "fall_hurt",       "dropdamage",  "drop_damage",
      "ontouchground",  "on_touch_ground", "fallheight",  "fall_height",
      "landheight",     "land_height",     "swimspeed",   "swim_speed",
      "waterspeed",     "water_speed",     "swim_vel",    "swimvel",
      "calcfall",       "calc_fall",       "reportfall",  "onfalldamage",
      "on_fall_damage", "fall_down_dmg",   "falldowndmg", "takesfall",
      "hurtbyfall"};
  for (const auto &me : modTbl) {
    if (!PlausiblePointer(me.me_key) || !PlausiblePointer(me.me_value))
      continue;
    const std::string mname = ReadPyStringEx(me.me_key, 160);
    if (mname.empty())
      continue;
    if (ReadPyObjectTypeName(me.me_value) != "module")
      continue;
    const bool interestingMod = ContainsAny(
        mname, {"speed",   "swim",    "water",   "fall",    "damage", "hurt",
                "move",    "avatar",  "player.", "combat",  "battle", "dts",
                "phys",    "state",   "ctrl",    "ihealth", "ihurt",  "ifall",
                "iavatar", "iaction", "imove",   "ibattle", "icheat"});
    if (!interestingMod)
      continue;

    uint64_t mDict = 0;
    if (!Read(me.me_value + kPyModuleDictOff, mDict) ||
        !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 2048u, entries);
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string ek = ReadPyStringEx(e.me_key, 128);
      if (ek.empty() || (ek.size() >= 2 && ek[0] == '_' && ek[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(e.me_value);
      if (tn == "function") {
        std::string cs, ns;
        if (getFuncNamesAndConsts(e.me_value, cs, ns)) {
          if (ContainsAny(ek, hotFallSwim) || ContainsAny(ns, hotFallSwim) ||
              ContainsAny(cs, hotFallSwim)) {
            Logf("  [FN] %s.%s\n", mname.c_str(), ek.c_str());
            if (!cs.empty())
              Logf("      consts: %s\n", cs.c_str());
            if (!ns.empty())
              Logf("      names: %s\n", ns.c_str());
          }
        }
      } else if (tn == "type" || tn == "classobj" || tn == "MetaCObject" ||
                 tn == "ClientEntityMeta" || tn == "MetaState") {
        const bool isSpeedMgr =
            (ek == "SpeedManager" || ContainsAny(ek, {"swim", "fall"}));
        const uint64_t cdict = FindPyObjectDict(e.me_value);
        if (!cdict)
          continue;
        std::vector<PyDictEntry> ce;
        ReadPyDictEntriesPageChunked(cdict, 2048u, ce);
        for (const auto &x : ce) {
          if (!PlausiblePointer(x.me_key) || !PlausiblePointer(x.me_value))
            continue;
          const std::string xk = ReadPyStringEx(x.me_key, 128);
          if (xk.empty() || (xk.size() >= 2 && xk[0] == '_' && xk[1] == '_'))
            continue;
          if (ReadPyObjectTypeName(x.me_value) != "function")
            continue;
          std::string cs, ns;
          if (!getFuncNamesAndConsts(x.me_value, cs, ns))
            continue;
          const bool hit = isSpeedMgr || ContainsAny(xk, hotFallSwim) ||
                           ContainsAny(ns, hotFallSwim) ||
                           ContainsAny(cs, hotFallSwim);
          if (!hit)
            continue;
          Logf("  [METH] %s.%s.%s\n", mname.c_str(), ek.c_str(), xk.c_str());
          if (!cs.empty())
            Logf("      consts: %s\n", cs.c_str());
          if (!ns.empty())
            Logf("      names: %s\n", ns.c_str());
        }
      }
    }
  }

  // 5. If in match, dump live MoveUnit & SpeedManager instance dicts
  uint64_t globalsModVa = 0;
  if (DictLookup(modsVa, "Globals", globalsModVa) &&
      PlausiblePointer(globalsModVa)) {
    uint64_t gDict = 0, goVa = 0;
    if (Read(globalsModVa + kPyModuleDictOff, gDict) &&
        DictLookup(gDict, "player", goVa) && PlausiblePointer(goVa) &&
        ReadPyObjectTypeName(goVa) == "GameObject") {
      const uint64_t goDict = FindPyObjectDict(goVa);
      uint64_t compsVa = 0;
      if (goDict && DictLookup(goDict, "____components__", compsVa)) {
        uint64_t lh[4]{};
        if (ReadMem(compsVa, lh, sizeof(lh)) &&
            lh[1] == g_base + kPyListTypeRva && lh[2] <= 256) {
          const size_t n = static_cast<size_t>(lh[2]);
          std::vector<uint64_t> comps(n);
          if (n > 0 && PlausiblePointer(lh[3]) &&
              ReadMem(lh[3], comps.data(), n * sizeof(uint64_t))) {
            Logf("\n=== LIVE COMPONENTS (count=%zu) ===\n", n);
            for (uint64_t c : comps) {
              const std::string tn = ReadPyObjectTypeName(c);
              if (tn == "MoveUnit" || tn == "SpeedManager" ||
                  ContainsAny(tn, {"swim", "fall", "hurt", "dmg"})) {
                Logf("  [INST] %s @0x%llX\n", tn.c_str(),
                     static_cast<unsigned long long>(c));
                DumpSubDictRecursive(c, "    ", 120, 0);
              }
            }
          }
        }
      }
    }
  }
  FlushLogs();
}

void DumpFallDetail(uint64_t modsVa) {
  auto dumpPyFunctionFull = [&](const char *label, uint64_t fnVa) {
    if (!PlausiblePointer(fnVa) || ReadPyObjectTypeName(fnVa) != "function")
      return;
    uint64_t codeVa = 0;
    if (!Read(fnVa + 0x10, codeVa) || !PlausiblePointer(codeVa))
      return;
    if (ReadPyObjectTypeName(codeVa) != "code")
      return;
    Logf("\n[FUNC] %s fn=0x%llX code=0x%llX\n", label,
         static_cast<unsigned long long>(fnVa),
         static_cast<unsigned long long>(codeVa));
    // CPython 2.7 PyCodeObject on x64:
    // +0x00 refcnt, +0x08 type, +0x10 argcount(int), +0x14 nlocals(int),
    // +0x18 stacksize(int), +0x1C flags(int), +0x20 co_code(str),
    // +0x28 co_consts(tuple), +0x30 co_names(tuple), +0x38 co_varnames(tuple)
    uint64_t slots[10]{};
    if (!ReadMem(codeVa + 0x20, slots, sizeof(slots)))
      return;
    // co_code bytes
    for (int i = 0; i < 4; ++i) {
      if (!PlausiblePointer(slots[i]))
        continue;
      if (ReadPyObjectTypeName(slots[i]) == "str") {
        uint64_t q[3]{};
        if (ReadMem(slots[i], q, sizeof(q)) && q[2] > 0 && q[2] <= 2048) {
          std::vector<uint8_t> bc(static_cast<size_t>(q[2]));
          if (ReadMem(slots[i] + 0x20, bc.data(), bc.size())) {
            Logf("  co_code (%zu bytes):", bc.size());
            for (size_t b = 0; b < bc.size(); ++b) {
              if (b % 24 == 0)
                Logf("\n    +%03zu:", b);
              Logf(" %02X", bc[b]);
            }
            Logf("\n");
          }
        }
        break;
      }
    }
    const char *tlabels[3] = {"co_consts", "co_names", "co_varnames"};
    int tidx = 0;
    for (int i = 0; i < 10 && tidx < 3; ++i) {
      if (!PlausiblePointer(slots[i]))
        continue;
      if (ReadPyObjectTypeName(slots[i]) != "tuple")
        continue;
      uint64_t th[3]{};
      if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 256)
        continue;
      const size_t n = static_cast<size_t>(th[2]);
      std::vector<uint64_t> items(n);
      if (n > 0 &&
          !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
        continue;
      Logf("  %s[%zu]:\n", tlabels[tidx], n);
      for (size_t j = 0; j < n; ++j) {
        Logf("    [%zu] %s\n", j, FormatPyValue(items[j]).c_str());
      }
      ++tidx;
    }
  };

  auto checkFuncHotNames =
      [&](uint64_t fnVa, const std::vector<const char *> &needles) -> bool {
    if (!PlausiblePointer(fnVa) || ReadPyObjectTypeName(fnVa) != "function")
      return false;
    uint64_t codeVa = 0;
    if (!Read(fnVa + 0x10, codeVa) || !PlausiblePointer(codeVa))
      return false;
    if (ReadPyObjectTypeName(codeVa) != "code")
      return false;
    uint64_t slots[8]{};
    if (!ReadMem(codeVa + 0x20, slots, sizeof(slots)))
      return false;
    for (int i = 0; i < 8; ++i) {
      if (!PlausiblePointer(slots[i]))
        continue;
      if (ReadPyObjectTypeName(slots[i]) != "tuple")
        continue;
      uint64_t th[3]{};
      if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 512)
        continue;
      const size_t n = static_cast<size_t>(th[2]);
      std::vector<uint64_t> items(n);
      if (n > 0 &&
          !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
        continue;
      for (size_t j = 0; j < n; ++j) {
        std::string s = ReadPyStringEx(items[j], 80);
        if (!s.empty() && ContainsAny(s, needles))
          return true;
      }
    }
    return false;
  };

  // 1. Scan all sys.modules for onGetFallDamage, getJumpEndPhase,
  // setIgnoreJumpHeight, ignoreJumpHeight, inEnhanceJumpMode,
  // setEnhanceJumpMode, onTouchGround
  std::vector<PyDictEntry> modTbl;
  ReadPyDictEntriesPageChunked(modsVa, 32768u, modTbl);
  const std::vector<const char *> hot = {
      "ongetfalldamage",      "getjumpendphase",   "setignorejumpheight",
      "ignorejumpheight",     "inenhancejumpmode", "setenhancejumpmode",
      "avatarspeedphasedata", "highest_jump_phase"};
  Logf("=== Full scan for fall-damage call sites (mods=%zu) ===\n",
       modTbl.size());
  std::unordered_map<uint64_t, bool> seenFn;
  for (const auto &me : modTbl) {
    if (!PlausiblePointer(me.me_key) || !PlausiblePointer(me.me_value))
      continue;
    const std::string mname = ReadPyStringEx(me.me_key, 160);
    if (mname.empty() || ReadPyObjectTypeName(me.me_value) != "module")
      continue;
    uint64_t mDict = 0;
    if (!Read(me.me_value + kPyModuleDictOff, mDict) ||
        !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 4096u, entries);
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string ek = ReadPyStringEx(e.me_key, 128);
      if (ek.empty() || (ek.size() >= 2 && ek[0] == '_' && ek[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(e.me_value);
      if (tn == "function") {
        if (!seenFn[e.me_value] &&
            (ContainsAny(ek, hot) || checkFuncHotNames(e.me_value, hot))) {
          seenFn[e.me_value] = true;
          dumpPyFunctionFull((mname + "." + ek).c_str(), e.me_value);
        }
      } else if (tn == "type" || tn == "classobj" || tn == "MetaCObject" ||
                 tn == "ClientEntityMeta" || tn == "MetaState") {
        const uint64_t cdict = FindPyObjectDict(e.me_value);
        if (!cdict)
          continue;
        std::vector<PyDictEntry> ce;
        ReadPyDictEntriesPageChunked(cdict, 2048u, ce);
        for (const auto &x : ce) {
          if (!PlausiblePointer(x.me_key) || !PlausiblePointer(x.me_value))
            continue;
          const std::string xk = ReadPyStringEx(x.me_key, 128);
          if (xk.empty() || (xk.size() >= 2 && xk[0] == '_' && xk[1] == '_'))
            continue;
          if (ReadPyObjectTypeName(x.me_value) != "function")
            continue;
          if (!seenFn[x.me_value] &&
              (ContainsAny(xk, hot) || checkFuncHotNames(x.me_value, hot))) {
            seenFn[x.me_value] = true;
            dumpPyFunctionFull((mname + "." + ek + "." + xk).c_str(),
                               x.me_value);
          }
        }
      }
    }
  }

  // 2. Dump MoveUnit.onTouchGround / onFall / startSwimming / stopSwimming if
  // loaded
  uint64_t muMod = 0;
  if (DictLookup(modsVa, "helpers.move_unit", muMod) &&
      PlausiblePointer(muMod)) {
    uint64_t mDict = 0, muCls = 0;
    if (Read(muMod + kPyModuleDictOff, mDict) &&
        DictLookup(mDict, "MoveUnit", muCls) && PlausiblePointer(muCls)) {
      const uint64_t cdict = FindPyObjectDict(muCls);
      const char *mnames[] = {"onTouchGround",         "onFall",
                              "leaveJumpAndFallState", "startSwimming",
                              "stopSwimming",          "readySwimming",
                              "updateWalkDirection",   "onPosChanged"};
      for (const char *mn : mnames) {
        uint64_t fn = 0;
        if (cdict && DictLookup(cdict, mn, fn) && PlausiblePointer(fn)) {
          dumpPyFunctionFull((std::string("MoveUnit.") + mn).c_str(), fn);
        }
      }
    }
  } else {
    Logf("\n[NOTE] helpers.move_unit not loaded yet (lobby)\n");
  }

  // 3. Dump data_avatar_speed_phase table if loaded
  uint64_t propMod = 0;
  if (DictLookup(modsVa, "shared.lib.gametoolslib.properties", propMod) &&
      PlausiblePointer(propMod)) {
    uint64_t pDict = 0, sc = 0, tbl = 0;
    if (Read(propMod + kPyModuleDictOff, pDict) &&
        DictLookup(pDict, "staticDataCache", sc) && PlausiblePointer(sc) &&
        DictLookup(sc, "data_avatar_speed_phase", tbl) &&
        PlausiblePointer(tbl)) {
      Logf("\n=== data_avatar_speed_phase ===\n");
      std::vector<PyDictEntry> rows;
      ReadPyDictEntriesPageChunked(tbl, 64u, rows);
      for (const auto &r : rows) {
        if (!PlausiblePointer(r.me_key) || !PlausiblePointer(r.me_value))
          continue;
        Logf("  row[%s] = %s\n", FormatPyValue(r.me_key).c_str(),
             FormatPyValue(r.me_value).c_str());
        DumpSubDictRecursive(r.me_value, "    ", 32, 1);
      }
    }
  }
  FlushLogs();
}

void RunSwimFallTest(uint64_t globalsModVa, int seconds) {
  constexpr uint64_t kPyFalseRva = 0x2E615E8;
  constexpr uint64_t kPyTrueRva = 0x2E61600;
  const uint64_t pyFalseVa = g_base + kPyFalseRva;
  const uint64_t pyTrueVa = g_base + kPyTrueRva;

  uint64_t fq[3]{}, tq[3]{};
  const bool falseOk = ReadMem(pyFalseVa, fq, sizeof(fq)) &&
                       fq[1] == g_base + kPyBoolTypeRva &&
                       static_cast<int32_t>(fq[2] & 0xFFFFFFFFull) == 0;
  const bool trueOk = ReadMem(pyTrueVa, tq, sizeof(tq)) &&
                      tq[1] == g_base + kPyBoolTypeRva &&
                      static_cast<int32_t>(tq[2] & 0xFFFFFFFFull) == 1;
  Logf("=== SWIM SPEED + NO FALL DAMAGE LIVE TEST (%ds) ===\n", seconds);
  Logf("Py_False @0x%llX ok=%d refcnt=%llu  |  Py_True @0x%llX ok=%d "
       "refcnt=%llu\n",
       static_cast<unsigned long long>(pyFalseVa), falseOk ? 1 : 0,
       static_cast<unsigned long long>(fq[0]),
       static_cast<unsigned long long>(pyTrueVa), trueOk ? 1 : 0,
       static_cast<unsigned long long>(tq[0]));
  Logf("F7: toggle ON/OFF (starts ON at 2.5x ground+swim + NoFall) | F12: quit "
       "& restore\n");
  FlushLogs();
  if (!falseOk || !trueOk) {
    Logf("ERROR: Py_False / Py_True RVA verification failed; aborting.\n");
    FlushLogs();
    return;
  }

  auto findDictEntryValueSlot = [&](uint64_t dictVa, const char *key,
                                    uint64_t &outSlotVa,
                                    uint64_t &outCurVal) -> bool {
    outSlotVa = 0;
    outCurVal = 0;
    if (!PlausiblePointer(dictVa))
      return false;
    uint64_t hdr[10]{};
    if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
      return false;
    const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
    const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
    const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
    const uint64_t tblVa = hdr[5];
    const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
    if (used == 0 || mask > 65536 || fill > mask + 1 ||
        !PlausiblePointer(tblVa))
      return false;
    const bool isCompact =
        PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
    const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 4096u);
    std::vector<PyDictEntry> tbl;
    if (!ReadPyDictEntriesPageChunked(dictVa, cnt, tbl))
      return false;
    for (size_t i = 0; i < tbl.size(); ++i) {
      if (!PlausiblePointer(tbl[i].me_key))
        continue;
      if (ReadPyStringEx(tbl[i].me_key, 128) == key) {
        outSlotVa =
            tblVa + static_cast<uint64_t>(i) * sizeof(PyDictEntry) + 0x10ull;
        outCurVal = tbl[i].me_value;
        return true;
      }
    }
    return false;
  };

  auto resolveAll = [&](uint64_t &outGo, uint64_t &outMoveDict,
                        uint64_t &outCppChar, uint64_t &outFpDict) -> bool {
    outGo = outMoveDict = outCppChar = outFpDict = 0;
    uint64_t gDict = 0, goVa = 0;
    if (!Read(globalsModVa + kPyModuleDictOff, gDict) ||
        !PlausiblePointer(gDict))
      return false;
    if (!DictLookup(gDict, "player", goVa) || !PlausiblePointer(goVa))
      return false;
    if (ReadPyObjectTypeName(goVa) != "GameObject")
      return false;
    const uint64_t goDict = FindPyObjectDict(goVa);
    uint64_t compsVa = 0;
    if (!goDict || !DictLookup(goDict, "____components__", compsVa))
      return false;
    uint64_t lh[4]{};
    if (!ReadMem(compsVa, lh, sizeof(lh)) || lh[1] != g_base + kPyListTypeRva ||
        lh[2] == 0 || lh[2] > 256 || !PlausiblePointer(lh[3]))
      return false;
    const size_t n = static_cast<size_t>(lh[2]);
    std::vector<uint64_t> comps(n);
    if (!ReadMem(lh[3], comps.data(), n * sizeof(uint64_t)))
      return false;
    for (uint64_t c : comps) {
      const std::string tn = ReadPyObjectTypeName(c);
      if (tn == "MoveUnit") {
        const uint64_t md = FindPyObjectDict(c);
        uint64_t chVa = 0, cc = 0;
        if (md && DictLookup(md, "character", chVa) && PlausiblePointer(chVa) &&
            Read(chVa + 0x10, cc) && PlausiblePointer(cc)) {
          outGo = goVa;
          outMoveDict = md;
          outCppChar = cc;
        }
      } else if (tn == "PlayerFPAppear") {
        outFpDict = FindPyObjectDict(c);
      }
    }
    return outCppChar != 0;
  };

  const ULONGLONG startMs = GetTickCount64();
  const ULONGLONG endMs = startMs + static_cast<ULONGLONG>(seconds) * 1000ull;
  bool enabled = true;
  bool prevF7 = false;
  const float mult = 2.5f;

  uint64_t goVa = 0, moveDict = 0, cppChar = 0, fpDict = 0;
  ULONGLONG lastResolveMs = 0, lastPoseMs = 0, lastNoFallMs = 0, lastLogMs = 0;
  int pose = -1, lastPose = -999;
  int fallTriggers = 0;

  bool hasWrittenWalk = false;
  float baseWalk[3]{}, lastWrittenWalk[3]{};
  float prevPos[3]{};
  bool havePrevPos = false;
  ULONGLONG prevPosMs = 0;

  auto writeBoolKey = [&](uint64_t dictVa, const char *key,
                          uint64_t targetBoolVa, bool &outChanged) -> bool {
    outChanged = false;
    uint64_t slotVa = 0, curVal = 0;
    if (!findDictEntryValueSlot(dictVa, key, slotVa, curVal))
      return false;
    if (curVal == targetBoolVa)
      return true;
    SIZE_T w = 0;
    if (WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(slotVa),
                           &targetBoolVa, sizeof(targetBoolVa), &w) &&
        w == sizeof(targetBoolVa)) {
      outChanged = true;
      return true;
    }
    return false;
  };

  while (GetTickCount64() < endMs) {
    if (GetAsyncKeyState(VK_F12) & 0x8000) {
      Logf("[t=%llus] F12 quit\n", static_cast<unsigned long long>(
                                       (GetTickCount64() - startMs) / 1000ull));
      break;
    }
    const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7 && !prevF7) {
      enabled = !enabled;
      Logf("[t=%llus] TOGGLE -> %s\n",
           static_cast<unsigned long long>((GetTickCount64() - startMs) /
                                           1000ull),
           enabled ? "ON" : "OFF");
      if (!enabled && fpDict) {
        bool ch1 = false, ch2 = false;
        writeBoolKey(fpDict, "inEnhanceJumpMode", pyFalseVa, ch1);
        writeBoolKey(fpDict, "ignoreJumpHeight", pyFalseVa, ch2);
      }
      FlushLogs();
    }
    prevF7 = f7;

    const ULONGLONG now = GetTickCount64();
    if (!cppChar || now - lastResolveMs >= 500) {
      lastResolveMs = now;
      uint64_t ng = 0, nm = 0, nc = 0, nf = 0;
      if (resolveAll(ng, nm, nc, nf)) {
        if (nc != cppChar || nf != fpDict) {
          goVa = ng;
          moveDict = nm;
          cppChar = nc;
          fpDict = nf;
          hasWrittenWalk = false;
          uint64_t s1 = 0, v1 = 0, s2 = 0, v2 = 0;
          const bool ok1 =
              findDictEntryValueSlot(fpDict, "inEnhanceJumpMode", s1, v1);
          const bool ok2 =
              findDictEntryValueSlot(fpDict, "ignoreJumpHeight", s2, v2);
          Logf("[t=%llus] bound cppChar=0x%llX fpDict=0x%llX "
               "enhanceSlot=%d(%s) ignoreSlot=%d(%s)\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull),
               static_cast<unsigned long long>(cppChar),
               static_cast<unsigned long long>(fpDict), ok1 ? 1 : 0,
               ok1 ? FormatPyValue(v1).c_str() : "missing", ok2 ? 1 : 0,
               ok2 ? FormatPyValue(v2).c_str() : "missing");
          FlushLogs();
        }
      } else {
        if (cppChar) {
          Logf("[t=%llus] left match\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull));
          FlushLogs();
        }
        goVa = moveDict = cppChar = fpDict = 0;
        hasWrittenWalk = false;
        Sleep(100);
        continue;
      }
    }

    if (now - lastPoseMs >= 16) {
      lastPoseMs = now;
      uint64_t poseVa = 0;
      double pd = -1.0;
      if (DictLookup(moveDict, "_pose", poseVa) &&
          ReadPyIntOrFloat(poseVa, pd)) {
        pose = static_cast<int>(pd);
      }
      if (pose != lastPose) {
        Logf("[t=%llus] POSE %d -> %d\n",
             static_cast<unsigned long long>((now - startMs) / 1000ull),
             lastPose, pose);
        lastPose = pose;
        FlushLogs();
      }
    }

    // No Fall Damage maintenance (~16ms)
    if (enabled && fpDict && now - lastNoFallMs >= 16) {
      lastNoFallMs = now;
      bool chEnh = false, chIgn = false;
      writeBoolKey(fpDict, "inEnhanceJumpMode", pyTrueVa, chEnh);
      writeBoolKey(fpDict, "ignoreJumpHeight", pyTrueVa, chIgn);
      if (chEnh) {
        ++fallTriggers;
        float pos[3]{};
        ReadMem(cppChar + 0x30, pos, sizeof(pos));
        Logf("[t=%.2fs] inEnhanceJumpMode re-armed (#%d) pose=%d "
             "pos=(%.1f,%.1f,%.1f)\n",
             static_cast<double>(now - startMs) / 1000.0, fallTriggers, pose,
             pos[0], pos[1], pos[2]);
        FlushLogs();
      }
    }

    // Ground + Swim speed boost (poses 0=STAND, 1=SQUAT, 2=CRAWL, 7=SWIM)
    const bool movablePose = (pose == 0 || pose == 1 || pose == 2 || pose == 7);
    if (enabled && movablePose && cppChar) {
      float walk[3]{};
      if (ReadMem(cppChar + 0x13C, walk, sizeof(walk)) &&
          std::isfinite(walk[0]) && std::isfinite(walk[2])) {
        const float horiz = std::sqrt(walk[0] * walk[0] + walk[2] * walk[2]);
        if (horiz < 1.0f) {
          hasWrittenWalk = false;
        } else {
          const bool matchesOurs =
              hasWrittenWalk &&
              std::fabs(walk[0] - lastWrittenWalk[0]) < 1.0f &&
              std::fabs(walk[2] - lastWrittenWalk[2]) < 1.0f;
          bool okBase = matchesOurs;
          if (!matchesOurs) {
            if (horiz <= 115.0f) {
              baseWalk[0] = walk[0];
              baseWalk[1] = walk[1];
              baseWalk[2] = walk[2];
              okBase = true;
            } else if (hasWrittenWalk) {
              const float oldH = std::sqrt(baseWalk[0] * baseWalk[0] +
                                           baseWalk[2] * baseWalk[2]);
              if (oldH >= 1.0f && oldH <= 115.0f) {
                const float s = oldH / horiz;
                baseWalk[0] = walk[0] * s;
                baseWalk[1] = walk[1];
                baseWalk[2] = walk[2] * s;
                okBase = true;
              }
            }
          }
          if (okBase) {
            const float baseH = std::sqrt(baseWalk[0] * baseWalk[0] +
                                          baseWalk[2] * baseWalk[2]);
            const float wantH = (std::min)(baseH * mult, 600.0f);
            const float sc = wantH / baseH;
            const float outX = baseWalk[0] * sc;
            const float outZ = baseWalk[2] * sc;
            if (!matchesOurs || std::fabs(outX - lastWrittenWalk[0]) >= 0.25f ||
                std::fabs(outZ - lastWrittenWalk[2]) >= 0.25f) {
              float outVec[3] = {outX, walk[1], outZ};
              SIZE_T w = 0;
              WriteProcessMemory(g_proc,
                                 reinterpret_cast<LPVOID>(cppChar + 0x13C),
                                 outVec, sizeof(outVec), &w);
              lastWrittenWalk[0] = outX;
              lastWrittenWalk[1] = walk[1];
              lastWrittenWalk[2] = outZ;
            }
            hasWrittenWalk = true;
          }
        }
      }
    } else {
      hasWrittenWalk = false;
    }

    if (now - lastLogMs >= 500) {
      lastLogMs = now;
      float pos[3]{}, walk[3]{}, vy = 0.0f;
      ReadMem(cppChar + 0x30, pos, sizeof(pos));
      ReadMem(cppChar + 0x13C, walk, sizeof(walk));
      Read(cppChar + 0x118, vy);
      float measH = 0.0f;
      if (havePrevPos && now > prevPosMs) {
        const float dt = static_cast<float>(now - prevPosMs) / 1000.0f;
        const float dx = pos[0] - prevPos[0], dz = pos[2] - prevPos[2];
        measH = std::sqrt(dx * dx + dz * dz) / dt;
      }
      prevPos[0] = pos[0];
      prevPos[1] = pos[1];
      prevPos[2] = pos[2];
      prevPosMs = now;
      havePrevPos = true;
      const float walkH = std::sqrt(walk[0] * walk[0] + walk[2] * walk[2]);
      if (walkH > 1.0f || pose == 7 || std::fabs(vy) > 50.0f) {
        Logf("[t=%.1fs] on=%d pose=%d baseW=%.1f writeW=%.1f measSpd=%.1f u/s "
             "y=%.1f vy=%.1f fallArm=%d\n",
             static_cast<double>(now - startMs) / 1000.0, enabled ? 1 : 0, pose,
             hasWrittenWalk ? std::sqrt(baseWalk[0] * baseWalk[0] +
                                        baseWalk[2] * baseWalk[2])
                            : walkH,
             walkH, measH, pos[1], vy, fallTriggers);
        FlushLogs();
      }
    }
    Sleep(1);
  }

  if (fpDict) {
    bool c1 = false, c2 = false;
    writeBoolKey(fpDict, "inEnhanceJumpMode", pyFalseVa, c1);
    writeBoolKey(fpDict, "ignoreJumpHeight", pyFalseVa, c2);
  }
  Logf("restored PlayerFPAppear flags cleanly\n");
  FlushLogs();
}

void DumpTeleportAndHitPaths(uint64_t modsVa) {
  // 1. Inspect Character.position getter/setter native code
  uint64_t colMod = 0;
  if (DictLookup(modsVa, "collision", colMod) && PlausiblePointer(colMod)) {
    uint64_t colDict = 0, charTp = 0;
    if (Read(colMod + kPyModuleDictOff, colDict) &&
        DictLookup(colDict, "Character", charTp) && PlausiblePointer(charTp)) {
      const uint64_t tdict = FindPyObjectDict(charTp);
      uint64_t posDesc = 0;
      if (tdict && DictLookup(tdict, "position", posDesc) &&
          PlausiblePointer(posDesc)) {
        uint64_t gdef = 0, getFn = 0, setFn = 0;
        if (Read(posDesc + 0x20, gdef) && PlausiblePointer(gdef)) {
          Read(gdef + 0x08, getFn);
          Read(gdef + 0x10, setFn);
          Logf("Character.position get=0x%llX (base+0x%llX) set=0x%llX "
               "(base+0x%llX)\n",
               static_cast<unsigned long long>(getFn),
               static_cast<unsigned long long>(getFn >= g_base ? getFn - g_base
                                                               : 0),
               static_cast<unsigned long long>(setFn),
               static_cast<unsigned long long>(setFn >= g_base ? setFn - g_base
                                                               : 0));
          if (setFn >= g_base)
            DumpCodeHex("Character.position.set", setFn);
        }
      }
    }
  }

  // Dump vtable at base+0x1D22F88 (cppChar+0x18 PhysX actor): +0xA0
  // (getGlobalPose) and +0xA8 (setGlobalPose)
  uint64_t vt = g_base + 0x1D22F88;
  uint64_t fnGet = 0, fnSet = 0, fn30 = 0, fnB0 = 0;
  Read(vt + 0x30, fn30);
  Read(vt + 0xA0, fnGet);
  Read(vt + 0xA8, fnSet);
  Read(vt + 0xB0, fnB0);
  Logf("actor vt=0x%llX +0x30=base+0x%llX +0xA0=base+0x%llX +0xA8=base+0x%llX "
       "+0xB0=base+0x%llX\n",
       static_cast<unsigned long long>(vt),
       static_cast<unsigned long long>(fn30 >= g_base ? fn30 - g_base : 0),
       static_cast<unsigned long long>(fnGet >= g_base ? fnGet - g_base : 0),
       static_cast<unsigned long long>(fnSet >= g_base ? fnSet - g_base : 0),
       static_cast<unsigned long long>(fnB0 >= g_base ? fnB0 - g_base : 0));
  if (fnGet >= g_base)
    DumpCodeHex("actor::getGlobalPose(+0xA0)", fnGet);
  if (fnSet >= g_base) {
    DumpCodeHex("actor::setGlobalPose(+0xA8)", fnSet);
    DumpCodeHex("actor::setGlobalPose+0x70", fnSet + 0x70);
  }
  // Dump Character::setPosition helpers: sub_820FD0 and sub_81FFA0
  DumpCodeHex("sub_820FD0", g_base + 0x820FD0);
  DumpCodeHex("sub_81FFA0", g_base + 0x81FFA0);
  DumpCodeHex("sub_81FFA0+0x70", g_base + 0x81FFA0 + 0x70);
  // Also inspect live cppChar +0x210..+0x240 and *[cppChar+0x218]
  uint64_t gMod = 0;
  if (DictLookup(modsVa, "Globals", gMod) && PlausiblePointer(gMod)) {
    uint64_t go = 0, md = 0, cc = 0;
    if (ResolveLocalMoveUnit(gMod, go, md, cc)) {
      float p30[3]{}, p230[3]{};
      uint64_t actor = 0;
      ReadMem(cc + 0x30, p30, sizeof(p30));
      ReadMem(cc + 0x230, p230, sizeof(p230));
      Read(cc + 0x218, actor);
      Logf("LIVE cppChar=0x%llX pos30=(%.2f,%.2f,%.2f) pos230=(%.2f,%.2f,%.2f) "
           "actor218=0x%llX\n",
           static_cast<unsigned long long>(cc), p30[0], p30[1], p30[2], p230[0],
           p230[1], p230[2], static_cast<unsigned long long>(actor));
      if (PlausiblePointer(actor)) {
        uint64_t vt = 0;
        Read(actor, vt);
        Logf("  actor vt=0x%llX (base+0x%llX)\n",
             static_cast<unsigned long long>(vt),
             static_cast<unsigned long long>(vt >= g_base ? vt - g_base : 0));
        // Scan actor 0x00..0x200 for floats/doubles matching p30[0]
        uint8_t buf[0x240]{};
        if (ReadMem(actor, buf, sizeof(buf))) {
          for (size_t off = 0; off + 12 <= sizeof(buf); off += 4) {
            float f[3]{};
            std::memcpy(f, buf + off, 12);
            if (std::fabs(f[0] - p30[0]) < 1.0f &&
                std::fabs(f[2] - p30[2]) < 1.0f) {
              Logf("  actor+0x%03zX float3=(%.2f,%.2f,%.2f)\n", off, f[0], f[1],
                   f[2]);
            }
          }
          for (size_t off = 0; off + 24 <= sizeof(buf); off += 8) {
            double d[3]{};
            std::memcpy(d, buf + off, 24);
            if (std::fabs(d[0] - p30[0]) < 1.0 &&
                std::fabs(d[2] - p30[2]) < 1.0) {
              Logf("  actor+0x%03zX double3=(%.2f,%.2f,%.2f)\n", off, d[0],
                   d[1], d[2]);
            }
          }
        }
      }
    }
  }
  uint64_t avMod = 0;
  if (DictLookup(modsVa, "Avatar", avMod) && PlausiblePointer(avMod)) {
    uint64_t aDict = 0, paCls = 0;
    if (Read(avMod + kPyModuleDictOff, aDict) &&
        DictLookup(aDict, "PlayerAvatar", paCls) && PlausiblePointer(paCls)) {
      const uint64_t cdict = FindPyObjectDict(paCls);
      uint64_t fn = 0;
      if (cdict && DictLookup(cdict, "onHitEnemy", fn) &&
          PlausiblePointer(fn)) {
        uint64_t codeVa = 0;
        if (Read(fn + 0x10, codeVa) && PlausiblePointer(codeVa)) {
          uint64_t slots[10]{};
          if (ReadMem(codeVa + 0x20, slots, sizeof(slots))) {
            Logf("\n[PlayerAvatar.onHitEnemy]\n");
            const char *lbl[3] = {"consts", "names", "varnames"};
            int t = 0;
            for (int i = 0; i < 10 && t < 3; ++i) {
              if (!PlausiblePointer(slots[i]) ||
                  ReadPyObjectTypeName(slots[i]) != "tuple")
                continue;
              uint64_t th[3]{};
              if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 128)
                continue;
              const size_t n = static_cast<size_t>(th[2]);
              std::vector<uint64_t> items(n);
              if (n > 0 &&
                  !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
                continue;
              Logf("  %s[%zu]: ", lbl[t], n);
              for (size_t j = 0; j < n; ++j)
                Logf("%s | ", FormatPyValue(items[j]).c_str());
              Logf("\n");
              ++t;
            }
          }
        }
      }
    }
  }

  // 2. Scan sys.modules for shoot/hit/teleport/position-sync RPCs
  auto getFuncNamesAndConsts = [&](uint64_t fnVa, std::string &outConsts,
                                   std::string &outNames) -> bool {
    outConsts.clear();
    outNames.clear();
    if (!PlausiblePointer(fnVa) || ReadPyObjectTypeName(fnVa) != "function")
      return false;
    uint64_t codeVa = 0;
    if (!Read(fnVa + 0x10, codeVa) || !PlausiblePointer(codeVa))
      return false;
    if (ReadPyObjectTypeName(codeVa) != "code")
      return false;
    uint64_t slots[8]{};
    if (!ReadMem(codeVa + 0x20, slots, sizeof(slots)))
      return false;
    int tidx = 0;
    for (int i = 0; i < 8 && tidx < 2; ++i) {
      if (!PlausiblePointer(slots[i]) ||
          ReadPyObjectTypeName(slots[i]) != "tuple")
        continue;
      uint64_t th[3]{};
      if (!ReadMem(slots[i], th, sizeof(th)) || th[2] > 512)
        continue;
      const size_t n = static_cast<size_t>(th[2]);
      std::vector<uint64_t> items(n);
      if (n > 0 &&
          !ReadMem(slots[i] + 0x18, items.data(), n * sizeof(uint64_t)))
        continue;
      std::string &dst = (tidx == 0) ? outConsts : outNames;
      for (size_t j = 0; j < n; ++j) {
        if (!PlausiblePointer(items[j]))
          continue;
        std::string s = ReadPyStringEx(items[j], 64);
        if (!s.empty() && s.find('\n') == std::string::npos)
          dst += s + " ";
        if (dst.size() > 500) {
          dst += "...";
          break;
        }
      }
      ++tidx;
    }
    return true;
  };

  const std::vector<const char *> hot = {
      "bullethit",  "hittarget",   "onhit",        "shootverify", "shootcheck",
      "clienthit",  "reportshoot", "raycastshoot", "doshot",      "doshoot",
      "firebullet", "sendshoot",   "onshoot",      "synpos",      "syncpos",
      "teleport",   "pullback",    "correctpos",   "setpos",      "onserverpos",
      "checkpos",   "hitinfo",     "hitpos",       "shooterpos"};
  std::vector<PyDictEntry> modTbl;
  ReadPyDictEntriesPageChunked(modsVa, 32768u, modTbl);
  Logf("\n=== sys.modules scan for hit-reg & teleport/position sync (mods=%zu) "
       "===\n",
       modTbl.size());
  int printed = 0;
  for (const auto &me : modTbl) {
    if (!PlausiblePointer(me.me_key) || !PlausiblePointer(me.me_value))
      continue;
    const std::string mname = ReadPyStringEx(me.me_key, 160);
    if (mname.empty() || ReadPyObjectTypeName(me.me_value) != "module")
      continue;
    if (!ContainsAny(mname,
                     {"shoot", "weapon", "gun", "bullet", "hit", "combat",
                      "fire", "avatar", "move", "phys", "dts", "sync", "pos"}))
      continue;
    uint64_t mDict = 0;
    if (!Read(me.me_value + kPyModuleDictOff, mDict) ||
        !PlausiblePointer(mDict))
      continue;
    std::vector<PyDictEntry> entries;
    ReadPyDictEntriesPageChunked(mDict, 2048u, entries);
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      const std::string ek = ReadPyStringEx(e.me_key, 128);
      if (ek.empty() || (ek.size() >= 2 && ek[0] == '_' && ek[1] == '_'))
        continue;
      const std::string tn = ReadPyObjectTypeName(e.me_value);
      if (tn == "type" || tn == "classobj" || tn == "MetaCObject" ||
          tn == "ClientEntityMeta") {
        const uint64_t cdict = FindPyObjectDict(e.me_value);
        if (!cdict)
          continue;
        std::vector<PyDictEntry> ce;
        ReadPyDictEntriesPageChunked(cdict, 2048u, ce);
        for (const auto &x : ce) {
          if (!PlausiblePointer(x.me_key) || !PlausiblePointer(x.me_value))
            continue;
          const std::string xk = ReadPyStringEx(x.me_key, 128);
          if (xk.empty() || (xk.size() >= 2 && xk[0] == '_' && xk[1] == '_'))
            continue;
          if (ReadPyObjectTypeName(x.me_value) != "function")
            continue;
          std::string cs, ns;
          if (!getFuncNamesAndConsts(x.me_value, cs, ns))
            continue;
          if (ContainsAny(xk, hot) ||
              ContainsAny(ns, {"cell", "teleport", "onHit", "shoot", "hitPos",
                               "bulletHit"})) {
            if (!ContainsAny(xk, hot) && !ContainsAny(ns, hot))
              continue;
            Logf("  [METH] %s.%s.%s\n", mname.c_str(), ek.c_str(), xk.c_str());
            if (!ns.empty())
              Logf("      names: %s\n", ns.c_str());
            if (++printed >= 140)
              break;
          }
        }
      }
      if (printed >= 140)
        break;
    }
    if (printed >= 140)
      break;
  }
  FlushLogs();
}

void RunTeleportTest(uint64_t globalsModVa, int seconds) {
  Logf("=== TELEPORT LIVE TEST (%ds) ===\n", seconds);
  Logf("F8: hop +50u (5m) forward  |  F9: hop to nearest enemy (20u behind)  | "
       " F12: quit\n");
  FlushLogs();

  const ULONGLONG startMs = GetTickCount64();
  const ULONGLONG endMs = startMs + static_cast<ULONGLONG>(seconds) * 1000ull;
  uint64_t goVa = 0, moveDict = 0, cppChar = 0;
  ULONGLONG lastResolveMs = 0, lastTraceMs = 0, traceUntilMs = 0;
  bool prevF8 = false, prevF9 = false;

  auto doTeleport = [&](float tx, float ty, float tz, const char *reason) {
    if (!cppChar)
      return;
    float before[3]{};
    ReadMem(cppChar + 0x30, before, sizeof(before));
    float target[3] = {tx, ty, tz};
    uint8_t dirty = 1;
    SIZE_T w1 = 0, w2 = 0;
    WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(cppChar + 0x30), target,
                       sizeof(target), &w1);
    WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(cppChar + 0x248),
                       &dirty, sizeof(dirty), &w2);
    Logf("[t=%.2fs] TP [%s] (%.1f,%.1f,%.1f) -> (%.1f,%.1f,%.1f) w1=%zu "
         "w2=%zu\n",
         static_cast<double>(GetTickCount64() - startMs) / 1000.0, reason,
         before[0], before[1], before[2], tx, ty, tz, w1, w2);
    FlushLogs();
    traceUntilMs = GetTickCount64() + 2500;
  };

  while (GetTickCount64() < endMs) {
    if (GetAsyncKeyState(VK_F12) & 0x8000) {
      Logf("F12 quit\n");
      break;
    }
    const ULONGLONG now = GetTickCount64();
    if (!cppChar || now - lastResolveMs >= 500) {
      lastResolveMs = now;
      uint64_t ng = 0, nm = 0, nc = 0;
      if (ResolveLocalMoveUnit(globalsModVa, ng, nm, nc)) {
        if (nc != cppChar) {
          goVa = ng;
          moveDict = nm;
          cppChar = nc;
          float p[3]{};
          ReadMem(cppChar + 0x30, p, sizeof(p));
          uint64_t actor = 0;
          Read(cppChar + 0x18, actor);
          Logf("[t=%llus] bound cppChar=0x%llX actor=0x%llX "
               "pos=(%.1f,%.1f,%.1f)\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull),
               static_cast<unsigned long long>(cppChar),
               static_cast<unsigned long long>(actor), p[0], p[1], p[2]);
          FlushLogs();
        }
      } else {
        cppChar = 0;
        Sleep(100);
        continue;
      }
    }

    const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (f8 && !prevF8 && cppChar) {
      float p[3]{};
      if (ReadMem(cppChar + 0x30, p, sizeof(p))) {
        doTeleport(p[0] + 50.0f, p[1] + 5.0f, p[2], "+50u_X");
      }
    }
    if (f9 && !prevF9 && cppChar) {
      float myPos[3]{};
      ReadMem(cppChar + 0x30, myPos, sizeof(myPos));
      // Find nearest other player entity (proper sentinel->next + *slot deref)
      uint64_t client = 0, sent = 0;
      uint32_t count = 0;
      float bestDist = 1e9f;
      float bestPos[3]{};
      uint32_t bestId = 0;
      if (Read(g_base + kMainAppRva + kMainAppClient, client) && PlausiblePointer(client) &&
          Read(client + kClientEntityMap + kMapSentinel, sent) && PlausiblePointer(sent) &&
          Read(client + kClientEntityMap + kMapCount, count) && count > 0) {
        uint64_t node = 0;
        Read(sent + kNodeNext, node);
        for (int i = 0; i < 16384 && PlausiblePointer(node) && node != sent; ++i) {
          uint64_t next = 0, key = 0, slot = 0, v = 0;
          uint32_t id = 0;
          if (!Read(node + kNodeNext, next)) break;
          Read(node + kNodeId, id);
          Read(node + kNodeKey, key);
          Read(node + kNodeSlot, slot);
          if (PlausiblePointer(slot) && Read(slot, v)) {
            const uint64_t obj = DeobfuscatePointer(v, key);
            if (PlausiblePointer(obj)) {
              float ep[3]{}, h = 0.0f;
              uint64_t dictVa = 0;
              if (ReadMem(obj + kEntityPosition, ep, sizeof(ep)) &&
                  Read(obj + kEntityHeight, h) && h >= 10.0f && h <= 24.0f &&
                  Read(obj + kEntityPyDict, dictVa) && PlausiblePointer(dictVa)) {
                uint64_t dh[4]{};
                if (ReadMem(dictVa, dh, sizeof(dh)) && dh[1] == g_base + kPyDictTypeRva &&
                    static_cast<uint32_t>(dh[3] & 0xFFFFFFFFull) >= 250) {
                  const float dx = ep[0] - myPos[0], dy = ep[1] - myPos[1], dz = ep[2] - myPos[2];
                  const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                  if (d > 25.0f && d < bestDist) {
                    bestDist = d;
                    bestPos[0] = ep[0]; bestPos[1] = ep[1]; bestPos[2] = ep[2];
                    bestId = id;
                  }
                }
              }
            }
          }
          node = next;
        }
      }
      if (bestId != 0) {
        char lbl[64];
        std::snprintf(lbl, sizeof(lbl), "ent_%u_dist%.0f", bestId, bestDist);
        doTeleport(bestPos[0], bestPos[1] + 5.0f, bestPos[2] - 18.0f, lbl);
      } else {
        Logf("[t=%.2fs] F9: no target entity found\n",
             static_cast<double>(now - startMs) / 1000.0);
        FlushLogs();
      }
    }
    prevF8 = f8;
    prevF9 = f9;

    if (now < traceUntilMs && now - lastTraceMs >= 150 && cppChar) {
      lastTraceMs = now;
      float p30[3]{}, p164[3]{};
      uint8_t d248 = 0;
      ReadMem(cppChar + 0x30, p30, sizeof(p30));
      ReadMem(cppChar + 0x164, p164, sizeof(p164));
      Read(cppChar + 0x248, d248);
      Logf("  [+%.2fs] p30=(%.1f,%.1f,%.1f) p164=(%.1f,%.1f,%.1f) dirty=%u\n",
           static_cast<double>(now - startMs) / 1000.0, p30[0], p30[1], p30[2],
           p164[0], p164[1], p164[2], static_cast<unsigned>(d248));
      FlushLogs();
    }
    Sleep(10);
  }
  FlushLogs();
}

} // namespace

int main(int argc, char **argv) {
  int watchSeconds = 0;
  bool inspectMods = false;
  bool inspectChar = false;
  bool inspectWalk = false;
  bool inspectWorld = false;
  bool inspectSwimFall = false;
  bool inspectFallDetail = false;
  bool inspectTp = false;
  bool tpTest = false;
  bool swimFallTest = false;
  bool grassTest = false;
  bool fastDropTest = false;
  bool speedTest = false;
  float paraSpeed = 500.0f;
  float freefallSpeed = 680.0f;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--watch") == 0 && i + 1 < argc) {
      watchSeconds = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--inspect-mods") == 0) {
      inspectMods = true;
    } else if (std::strcmp(argv[i], "--inspect-char") == 0) {
      inspectChar = true;
    } else if (std::strcmp(argv[i], "--inspect-walk") == 0) {
      inspectWalk = true;
    } else if (std::strcmp(argv[i], "--inspect-world") == 0) {
      inspectWorld = true;
    } else if (std::strcmp(argv[i], "--inspect-swim-fall") == 0) {
      inspectSwimFall = true;
    } else if (std::strcmp(argv[i], "--inspect-fall-detail") == 0) {
      inspectFallDetail = true;
    } else if (std::strcmp(argv[i], "--inspect-tp") == 0) {
      inspectTp = true;
    } else if (std::strcmp(argv[i], "--tptest") == 0) {
      tpTest = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        watchSeconds = std::atoi(argv[++i]);
      } else if (watchSeconds <= 0) {
        watchSeconds = 600;
      }
    } else if (std::strcmp(argv[i], "--swimfalltest") == 0) {
      swimFallTest = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        watchSeconds = std::atoi(argv[++i]);
      } else if (watchSeconds <= 0) {
        watchSeconds = 600;
      }
    } else if (std::strcmp(argv[i], "--grasstest") == 0) {
      grassTest = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        watchSeconds = std::atoi(argv[++i]);
      } else if (watchSeconds <= 0) {
        watchSeconds = 600;
      }
    } else if (std::strcmp(argv[i], "--speedtest") == 0) {
      speedTest = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        watchSeconds = std::atoi(argv[++i]);
      } else if (watchSeconds <= 0) {
        watchSeconds = 600;
      }
    } else if (std::strcmp(argv[i], "--fastdrop") == 0) {
      fastDropTest = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        watchSeconds = std::atoi(argv[++i]);
      } else if (watchSeconds <= 0) {
        watchSeconds = 300;
      }
    } else if (std::strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
      paraSpeed = static_cast<float>(std::atof(argv[++i]));
    }
  }

  g_logFile = std::fopen(
      tpTest
          ? "c:\\Users\\valmo\\Desktop\\tools\\Workspace\\ros\\out\\tp_test.log"
          : (inspectTp
                 ? "c:\\Users\\valmo\\Desktop\\tools\\Workspace\\ros\\out\\tp_"
                   "probe.log"
                 : (swimFallTest
                        ? "c:"
                          "\\Users\\valmo\\Desktop\\tools\\Workspace\\ros\\out"
                          "\\swimfall_test.log"
                        : (grassTest
                               ? "c:"
                                 "\\Users\\valmo\\Desktop\\tools\\Workspace\\ro"
                                 "s\\out\\grass_test.log"
                               : (inspectFallDetail
                                      ? "c:"
                                        "\\Users\\valmo\\Desktop\\tools\\Worksp"
                                        "ace\\ros\\out\\fall_detail_probe.log"
                                      : (inspectSwimFall
                                             ? "c:"
                                               "\\Users\\valmo\\Desktop\\tools"
                                               "\\Workspace\\ros\\out\\swim_"
                                               "fall_probe.log"
                                             : (inspectWorld
                                                    ? "c:"
                                                      "\\Users\\valmo\\Desktop"
                                                      "\\tools\\Workspace\\ros"
                                                      "\\out\\world_probe.log"
                                                    : (speedTest
                                                           ? "c:"
                                                             "\\Users\\valmo\\D"
                                                             "esktop\\tools\\Wo"
                                                             "rkspace\\ros\\out"
                                                             "\\speed_test.log"
                                                           : (fastDropTest
                                                                  ? "c:"
                                                                    "\\Users\\v"
                                                                    "almo\\Desk"
                                                                    "top\\tools"
                                                                    "\\Workspac"
                                                                    "e\\ros\\ou"
                                                                    "t\\droppro"
                                                                    "be_test."
                                                                    "log"
                                                                  : (inspectChar
                                                                         ? "c:"
                                                                           "\\U"
                                                                           "ser"
                                                                           "s\\"
                                                                           "val"
                                                                           "mo"
                                                                           "\\D"
                                                                           "esk"
                                                                           "top"
                                                                           "\\t"
                                                                           "ool"
                                                                           "s\\"
                                                                           "Wor"
                                                                           "ksp"
                                                                           "ace"
                                                                           "\\r"
                                                                           "os"
                                                                           "\\o"
                                                                           "ut"
                                                                           "\\d"
                                                                           "rop"
                                                                           "pro"
                                                                           "be_"
                                                                           "cha"
                                                                           "r."
                                                                           "log"
                                                                         : (inspectMods
                                                                                ? "c:\\Users\\valmo\\Desktop\\tools\\Workspace\\ros\\out\\dropprobe_mods.log"
                                                                                : "c:\\Users\\valmo\\Desktop\\tools\\Workspace\\ros\\out\\dropprobe.log")))))))))),
      "w");

  EnableDebugPrivilege();
  const DWORD pid = FindProcessId(L"ros64.exe");
  if (!pid) {
    Logf("ros64.exe not found\n");
    FlushLogs();
    return 1;
  }
  const DWORD access =
      (fastDropTest || speedTest || grassTest || swimFallTest || tpTest)
          ? (PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
             PROCESS_QUERY_INFORMATION)
          : (PROCESS_VM_READ | PROCESS_QUERY_INFORMATION);
  g_proc = OpenProcess(access, FALSE, pid);
  if (!g_proc) {
    Logf("OpenProcess(access=0x%lX) failed (%lu)\n", access, GetLastError());
    FlushLogs();
    return 1;
  }
  g_base = ModuleBase(pid, L"ros64.exe");
  if (!g_base) {
    Logf("ModuleBase failed\n");
    CloseHandle(g_proc);
    FlushLogs();
    return 1;
  }
  Logf("attached ros64.exe pid=%lu base=0x%llX access=0x%lX watch=%ds "
       "fastDrop=%d speedTest=%d\n",
       static_cast<unsigned long>(pid), static_cast<unsigned long long>(g_base),
       access, watchSeconds, fastDropTest ? 1 : 0, speedTest ? 1 : 0);

  uint64_t interp = 0, modsVa = 0, propModVa = 0, globalsModVa = 0;
  if (Read(g_base + kPyInterpHeadRva, interp) && PlausiblePointer(interp) &&
      Read(interp + kPyInterpModulesOff, modsVa) && PlausiblePointer(modsVa)) {
    DictLookup(modsVa, "shared.lib.gametoolslib.properties", propModVa);
    DictLookup(modsVa, "Globals", globalsModVa);
  }

  if (tpTest) {
    RunTeleportTest(globalsModVa, watchSeconds > 0 ? watchSeconds : 600);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectTp) {
    DumpTeleportAndHitPaths(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (swimFallTest) {
    RunSwimFallTest(globalsModVa, watchSeconds > 0 ? watchSeconds : 600);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (grassTest) {
    RunGrassTest(modsVa, watchSeconds > 0 ? watchSeconds : 600);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (speedTest) {
    RunSpeedTest(globalsModVa, watchSeconds > 0 ? watchSeconds : 600);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (fastDropTest) {
    RunFastDropTest(globalsModVa, paraSpeed, freefallSpeed,
                    watchSeconds > 0 ? watchSeconds : 300);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectFallDetail) {
    DumpFallDetail(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectSwimFall) {
    DumpSwimAndFall(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectWorld) {
    DumpWorldGrassWater(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectWalk) {
    DumpWalkDirectionCode(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectChar) {
    DumpCharacterNativeLayout(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  if (inspectMods) {
    DumpLoadedParachuteModules(modsVa);
    if (g_logFile)
      std::fclose(g_logFile);
    CloseHandle(g_proc);
    return 0;
  }

  DumpFullMatchSnapshot(modsVa, propModVa, globalsModVa, "init", false);

  if (watchSeconds > 0) {
    Logf("\n=== WATCH MODE (%ds) â€” auto-captures match entry, "
         "plane/freefall/chute transitions, + F8 manual ===\n",
         watchSeconds);
    FlushLogs();
    const ULONGLONG startMs = GetTickCount64();
    const ULONGLONG endMs =
        startMs + static_cast<ULONGLONG>(watchSeconds) * 1000ull;
    bool prevF8 = false;
    bool didEnterMatch = false;
    int lastFallPhase = -999;
    float lastY = -99999.0f;
    ULONGLONG lastSampleMs = 0;

    while (GetTickCount64() < endMs) {
      const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
      if (f8 && !prevF8) {
        DumpFullMatchSnapshot(modsVa, propModVa, globalsModVa, "F8", true);
      }
      prevF8 = f8;

      const ULONGLONG now = GetTickCount64();
      if (now - lastSampleMs >= 1000) {
        lastSampleMs = now;
        uint64_t localObj = 0;
        uint32_t localId = 0, entCount = 0;
        float pos[3]{};
        const bool found = FindLocalEntity(localObj, localId, pos, entCount);
        if (entCount > 0 && !didEnterMatch) {
          didEnterMatch = true;
          DumpFullMatchSnapshot(modsVa, propModVa, globalsModVa,
                                "match_entered", true);
        }
        if (found) {
          uint64_t dictVa = 0;
          int fallPhase = -1;
          if (Read(localObj + kEntityPyDict, dictVa) &&
              PlausiblePointer(dictVa)) {
            uint64_t fpVa = 0;
            double d = -1.0;
            if (DictLookup(dictVa, "clientFallPhase", fpVa) &&
                ReadPyIntOrFloat(fpVa, d)) {
              fallPhase = static_cast<int>(d);
            } else if (DictLookup(dictVa, "fallPhase", fpVa) &&
                       ReadPyIntOrFloat(fpVa, d)) {
              fallPhase = static_cast<int>(d);
            }
          }
          const float vy = (lastY > -90000.0f) ? (pos[1] - lastY) : 0.0f;
          lastY = pos[1];
          Logf("[t=%llus] ent=%u pos=(%.1f,%.1f,%.1f) vy=%.1f/s fallPhase=%d\n",
               static_cast<unsigned long long>((now - startMs) / 1000ull),
               entCount, pos[0], pos[1], pos[2], vy, fallPhase);
          FlushLogs();
          if (fallPhase != lastFallPhase && fallPhase >= 0) {
            lastFallPhase = fallPhase;
            char tag[64];
            std::snprintf(tag, sizeof(tag), "fallPhase_%d", fallPhase);
            DumpFullMatchSnapshot(modsVa, propModVa, globalsModVa, tag, false);
          }
        }
      }
      Sleep(50);
    }
  }

  if (g_logFile)
    std::fclose(g_logFile);
  CloseHandle(g_proc);
  return 0;
}
