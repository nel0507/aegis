// ---------------------------------------------------------------------------
// rosep - external ESP for ROS Legacy.
//
// There is no kernel component here on purpose. MiraeAC is usermode only: no
// service, no driver, no scheduled task. The only thing standing between an
// external reader and the game is a deny-everything DACL on ros64.exe, and an
// elevated process with SeDebugPrivilege explicitly enabled walks straight
// through it. ReadProcessMemory is enough, so this stays a plain user process
// and nothing has to be signed, loaded, or unloaded.
//
// Layout, all verified against a live match:
//
//   MainApp          base + 0x31F53C0 (static singleton, 0x1431F53C0 in the
//                    dumped image; the RVA is what matters)
//   ClientApp        *(MainApp + 0x18)
//   entity map       ClientApp + 0xFC0
//                      +0x00  float load factor (1.0, not a count)
//                      +0x08  sentinel node
//                      +0x10  count
//   node             +0x00 next, +0x10 id, +0x18 key, +0x20 ptr to slot
//   entity           slot value is obfuscated; see DeobfuscatePointer
//   position         entity + 0x1C, three floats
//
//   camera chain     base + 0x3202B70 -> +0x10 -> +0x900 -> +0x18 -> +0x38
//   eye              holder + 0xC8
//   basis            holder + 0xE0   right, up, forward, stride 12
//
// The matrix at holder + 0x188 is NOT used. It is the transpose of the world
// matrix at holder + 0x148 and it is only refreshed when the dirty byte at
// +0x1C9 is clear, so it is frequently a frame or more stale. Worse, at the
// moment it was first read it belonged to a completely different camera -
// solving its translation back against the eye put it thirty thousand units
// away. Building the view from the eye and the basis is exact and costs
// nothing.
//
// Build: build.ps1
// ---------------------------------------------------------------------------

// clang-format off
#include <windows.h>
// clang-format on
#include <mmsystem.h>
#include <psapi.h>
#include <tlhelp32.h>

#pragma comment(lib, "winmm.lib")

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "nl_ui.hpp"
#include "rosesp_logic.hpp"
#include "solis_logo.hpp"
#include "solis_wordmark.hpp"
#ifdef ROS_REQUIRE_KEYAUTH
#include "loader/keyauth_client.hpp"
#include "loader/loader_config.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd,
                                                             UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace {

constexpr uint64_t kMainAppRva = 0x31F53C0;  // 0x1431F53C0 - image base
constexpr uint64_t kRegistryRva = 0x3202B70; // 0x14202B70  + image base

constexpr uint64_t kMainAppClient = 0x18;
constexpr uint64_t kClientEntityMap = 0xFC0;
constexpr uint64_t kMapSentinel = 0x08;
constexpr uint64_t kMapCount = 0x10;
constexpr uint64_t kNodeNext = 0x00;
constexpr uint64_t kNodeId = 0x10;
constexpr uint64_t kNodeKey = 0x18;
constexpr uint64_t kNodeSlot = 0x20;
constexpr uint64_t kEntityShared = 0x08; // per-entity shared heap block
constexpr uint64_t kEntityPosition = 0x1C;
constexpr uint64_t kEntityVelocity = 0x28;
constexpr uint64_t kEntityYaw = 0x44;
constexpr uint64_t kEntityPitch = 0x48;
constexpr uint64_t kEntityType = 0x50;
constexpr uint64_t kEntityFlagA = 0x5C;
constexpr uint64_t kEntityFlagB = 0x60;
constexpr uint64_t kEntityResource =
    0x10; // -> archetype descriptor, holds the model name

// entity+0x1A4 is the character's own height in world units, live. A standing
// player reads 20, the same player crouched reads 14, so the box tracks posture
// without a slider and without a constant to re-guess per model.
constexpr uint64_t kEntityHeight = 0x1A4;

// Embedded CPython 2.7 instance __dict__ pointer inside the 0x1E0-byte
// ClientEntity slab, sitting 12 bytes past the capsule height. Player dicts
// hold live "hp", "maxHp", "deadInGame", and "nickname" entries.
constexpr uint64_t kEntityPyDict = 0x1B0;
constexpr uint64_t kPyStrTypeRva = 0x2E56650;
constexpr uint64_t kPyIntTypeRva = 0x2E59CC0;
constexpr uint64_t kPyFloatTypeRva = 0x2E5B570;
constexpr uint64_t kPyBoolTypeRva = 0x2E61460;
constexpr uint64_t kPyFalseRva = 0x2E615E8;
constexpr uint64_t kPyTrueRva = 0x2E61600;
constexpr uint64_t kPyListTypeRva = 0x2E58280;
constexpr uint64_t kPyDictTypeRva = 0x2E650F0;
constexpr uint64_t kClaudiaVector3TypeRva = 0x2D137B0;

// Verified CPython interpreter & DamageTextJumpComp damage-tracking chain:
//   *(base + 0x3ACCB28) + 0x10 -> sys.modules
//   sys.modules["Globals"] -> uiMgr -> UIBattlegroundsInGame -> gameObject ->
//   ____components__ -> DamageTextJumpComp._usingList -> DamageTextJump(V2):
//     srcPos (claudia.Vector3): float[3] at pyObj - 0x10 (RVA 0x341BE0)
//     _damage_text / _head_text -> ____ccwidget__ + 0x10 -> ccui::Widget*:
//       TextAtlas: *(w + 0x478) + 0x480 / 0x4A0 (std::string, RVA 0xDF71F0 /
//       0x6C6150) Text:      *(w + 0x4B0) + 0x480 / 0x4A0 (std::string, RVA
//       0xDF5BA0 / 0x6C6150) TextBMFont: w + 0x4A8 (std::string, RVA 0xE05FB0)
constexpr uint64_t kPyInterpHeadRva = 0x3ACCB28;
constexpr uint64_t kPyInterpModulesOff = 0x10;
constexpr uint64_t kPyModuleDictOff = 0x10;
constexpr uint64_t kCcWidgetCppPtrOff = 0x10;
constexpr uint64_t kTextAtlasLabelOff = 0x478;
constexpr uint64_t kTextAtlasStrValOff =
    0x480; // TextAtlas::_stringValue (RVA 0xDF73D0/0xDF7510)
constexpr uint64_t kTextLabelOff = 0x4B0;
constexpr uint64_t kLabelTextFlagRva = 0x32BDC28;
constexpr uint64_t kLabelModeOff = 0x2B4;
constexpr uint64_t kLabelUtf8StrOff = 0x480;
constexpr uint64_t kLabelAltStrOff = 0x4A0;
constexpr uint64_t kLabelLegacyStrOff = 0x460;
constexpr uint64_t kTextBMFontStrOff = 0x4A8;
constexpr uint64_t kClaudiaVec3NegOff = 0x10;

// Verified NeoX animated skeleton chain (derived live from world::Model vtable
// 0x141C1ACE0: GetBoneCount +0x530, GetBoneName +0x558, GetBoneMatrix +0x580,
// and modelNode vtable 0x141C137C8: GetWorldMatrix +0x230).
//   entity.__dict__["_mesh"] -> Mesh (MetaCObject, __dict__ at +0x68)
//   Mesh.__dict__["____model__"] -> world.model (C++ world::Model* at +0x30)
constexpr uint64_t kMetaCObjectDict = 0x68;
constexpr uint64_t kPyModelCppPtr = 0x30;
constexpr uint64_t kCppModelNode = 0x38;
constexpr uint64_t kCppModelSkel = 0x660;
constexpr uint64_t kSkelBoneCount = 0x30;  // uint16_t
constexpr uint64_t kSkelBoneNames = 0x438; // char[boneCount][32]
constexpr uint64_t kSkelAnimVecBegin = 0xCB0;
constexpr uint64_t kSkelAnimVecEnd = 0xCB8;
constexpr uint64_t kSkelBoneMats = 0xCE0;   // float[boneCount][16] row-vector
constexpr uint64_t kSkelActiveAnim = 0xE40; // uint16_t
constexpr uint64_t kModelNodeTRS = 0xC8;    // pos[3], scale[3], rot3x3[9]
constexpr uint64_t kModelNodeWorldMat = 0x148; // cached 4x4 row-vector matrix
constexpr uint64_t kModelNodeMatReady = 0x1C8; // uint8_t ready flag

// The aim angles the engine actually uses are kEntityYaw / kEntityPitch above.
// The camera follows them, so writing them turns the character and the view
// together - which is the whole aimbot.

// Where the entity origin sits in the body. It is the ground contact point, not
// the middle: the local player's camera sits 18.8 units above it against a
// 20-unit body, which is eye level, and the terrain vertices under a standing
// player sit a fraction of a unit below it. The box therefore starts exactly at
// the origin and runs up by the entity's own height.
constexpr float kOriginFraction = 0.0f;

constexpr uint64_t kRegistrySpace = 0x10;
constexpr uint64_t kSpaceCamera = 0x900;
// NeoX world.model.in_sight (RVA 0x363000 -> space vt+0x6D0 RVA 0x434AC0):
// *(*(space + 0xF40)) + 0x108 holds std::vector<world::Model*> of models that
// passed frustum + occlusion culling this frame.
constexpr uint64_t kSpaceVisCtxPtr = 0xF40;
constexpr uint64_t kVisCtxModelVec = 0x108;
constexpr uint64_t kCameraFromSpace = 0x18;
constexpr uint64_t kHolderFromCamera = 0x38;
constexpr uint64_t kHolderBasis1 = 0x60;
constexpr uint64_t kHolderEye = 0xC8;
constexpr uint64_t kHolderBasis = 0xE0;
constexpr uint64_t kHolderWorldMat = 0x148;
constexpr uint64_t kHolderViewMat = 0x188;
constexpr uint64_t kHolderWorldReady = 0x1C8;
constexpr uint64_t kHolderViewReady = 0x1C9;

// The render camera owns the projection it is actually drawing with. Chasing
// this instead of rebuilding it from a hard-coded 50 degrees is what makes
// scopes and zoom work: aiming down sights rewrites m[0] and m[5] every frame,
// and any box placed with the old value slides off the target.
constexpr uint64_t kCameraProjectionObj = 0x78;
constexpr uint64_t kProjectionMatrix = 0x88;

constexpr float kFovYDegrees = 50.0f;
constexpr float kNearPlane = 5.0f;
constexpr float kFarPlane = 100000.0f;

// Guard rails. The entity map is walked through a sentinel-terminated list
// that lives in the target's heap, so every hop is bounded and every pointer
// is range-checked before it is dereferenced. Dense ROS Reborn cities can
// exceed 4,096 world props/loot + players, so allow up to 16,384 nodes.
constexpr int kMaxEntities = 16384;

// ---------------------------------------------------------------------------
// Memory access
// ---------------------------------------------------------------------------

HANDLE g_proc = nullptr;
bool g_canWriteProc = false;
uint64_t g_base = 0;
uint64_t g_imageLo = 0;
uint64_t g_imageHi = 0;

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

bool WriteMem(uint64_t va, const void *in, size_t len) {
  if (!g_proc || !g_canWriteProc || !va)
    return false;
  SIZE_T put = 0;
  if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), in, len, &put))
    return false;
  return put == len;
}

// A pointer that survives the range check is either inside the module image or
// somewhere in the process heap. Both are above 0x10000 and below the user
// address limit; anything else is corruption or a stale node.
// Set by --seconds; zero means run until the game exits or F12 is pressed.
int g_runSeconds = 0;

// --force keeps the overlay visible even when the game does not have focus.
// Only for verification runs, where a screenshot has to show the boxes while
// another window owns the foreground.
bool g_forceOverlay = false;

// --debug prints one line per classified character each second, so a wrong box
// can be traced back to the id, tag and signal that put it on the screen.
bool g_debugEntities = false;

// Heartbeat state: how many boxes went to the screen last frame, and when the
// last report line was written.
int g_lastOnScreen = 0;
ULONGLONG g_lastReport = 0;
ULONGLONG g_lastDiag = 0;

bool PlausiblePointer(uint64_t p) {
  return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull && (p & 3) == 0;
}

// The entity pointer is stored obfuscated. The game computes it identically in
// ClientApp::enterEntity (0x1401AAB80) and in BigWorld::entitiesInCamera
// (0x1401C6C80), so there is exactly one correct inverse:
//
//   obf = ((((~v << 1) ^ (v >> 1)) & 0x5555555555555555) ^ (~v << 1)) ^ key
//
// with v the slot value and key the node's key. Note the masks operate on the
// pre-shift value; reproducing the shift order matters, a reordered version
// produces plausible-looking pointers that read as garbage.
uint64_t DeobfuscatePointer(uint64_t v, uint64_t key) {
  const uint64_t doubled = ~v << 1;
  const uint64_t mixed =
      ((doubled ^ (v >> 1)) & 0x5555555555555555ull) ^ doubled;
  return mixed ^ key;
}

// ---------------------------------------------------------------------------
// Process setup
// ---------------------------------------------------------------------------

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

  // Present is not the same as enabled. The DACL on ros64.exe checks the
  // enabled state, so a process that merely holds the privilege still gets
  // ERROR_ACCESS_DENIED.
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

uint64_t ModuleBase(DWORD pid, const wchar_t *name, uint64_t *sizeOut) {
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
        if (sizeOut)
          *sizeOut = me.modBaseSize;
        break;
      }
    } while (Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return base;
}

// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------

struct Camera {
  float eye[3]{};
  float basis[9]{}; // right, up, forward, each three floats
  float view[16]{}; // row-vector world -> view
  float proj[16]{};
  uint64_t spaceVa = 0;
  uint64_t cameraVa = 0;
  uint64_t holderVa = 0;
  uint64_t projectionObject = 0; // camera+0x78, owns the live projection
  bool projFromEngine = false;
  bool valid = false;
};

// Row-vector convention: v_view[c] = sum over r of v[r] * m[r * 4 + c].
// The basis vector for output axis c therefore belongs in COLUMN c. Writing
// the triple into the rows instead transposes the camera, which still produces
// a coherent-looking scene but puts everything in the wrong place.
void BuildView(Camera &cam) {
  std::memset(cam.view, 0, sizeof(cam.view));
  for (int c = 0; c < 3; ++c)
    for (int r = 0; r < 3; ++r)
      cam.view[r * 4 + c] = cam.basis[c * 3 + r];

  cam.view[15] = 1.0f;
  for (int c = 0; c < 3; ++c) {
    cam.view[12 + c] = -(cam.eye[0] * cam.basis[c * 3 + 0] +
                         cam.eye[1] * cam.basis[c * 3 + 1] +
                         cam.eye[2] * cam.basis[c * 3 + 2]);
  }
}

void BuildProjection(Camera &cam, int width, int height) {
  const float fov = kFovYDegrees * 3.14159265358979f / 180.0f;
  const float aspect =
      height > 0 ? static_cast<float>(width) / static_cast<float>(height)
                 : 16.0f / 9.0f;
  const float ph = 1.0f / std::tan(fov * 0.5f);
  const float pw = ph / aspect;

  std::memset(cam.proj, 0, sizeof(cam.proj));
  cam.proj[0] = pw;
  cam.proj[5] = ph;
  cam.proj[10] = kFarPlane / (kFarPlane - kNearPlane);
  cam.proj[11] = 1.0f;
  cam.proj[14] = -kNearPlane * kFarPlane / (kFarPlane - kNearPlane);
}

bool ReadEngineProjection(const Camera &cam, float out[16]) {
  if (!cam.projectionObject)
    return false;
  if (!ReadMem(cam.projectionObject + kProjectionMatrix, out,
               sizeof(float) * 16))
    return false;

  for (int i = 0; i < 16; ++i)
    if (!std::isfinite(out[i]))
      return false;

  // Same shape the engine builds: w lands in m[11], m[15] is zero, and the
  // two fov terms are positive. Anything else means the object moved or the
  // camera is mid-rebuild, and a stale projection is worse than a fallback.
  if (std::fabs(out[11] - 1.0f) > 0.05f || std::fabs(out[15]) > 0.05f)
    return false;
  if (out[0] < 0.05f || out[5] < 0.05f || out[0] > 20.0f || out[5] > 20.0f)
    return false;
  return true;
}

bool ResolveCamera(Camera &cam) {
  uint64_t reg = 0, space = 0, a9 = 0, camera = 0, holder = 0;
  if (!Read(g_base + kRegistryRva, reg) || !PlausiblePointer(reg))
    return false;
  if (!Read(reg + kRegistrySpace, space) || !PlausiblePointer(space))
    return false;
  if (!Read(space + kSpaceCamera, a9) || !PlausiblePointer(a9))
    return false;
  if (!Read(a9 + kCameraFromSpace, camera) || !PlausiblePointer(camera))
    return false;
  if (!Read(camera + kHolderFromCamera, holder) || !PlausiblePointer(holder))
    return false;

  cam.spaceVa = space;
  cam.cameraVa = camera;
  cam.holderVa = holder;

  uint64_t projectionObject = 0;
  if (Read(camera + kCameraProjectionObj, projectionObject) &&
      PlausiblePointer(projectionObject))
    cam.projectionObject = projectionObject;

  if (!ReadMem(holder + kHolderEye, cam.eye, sizeof(cam.eye)))
    return false;
  if (!ReadMem(holder + kHolderBasis, cam.basis, sizeof(cam.basis)))
    return false;

  if (!rosesp_logic::NormalizeCameraBasis(cam.basis))
    return false;

  BuildView(cam);
  cam.valid = true;
  return true;
}

// ---------------------------------------------------------------------------
// Projection
// ---------------------------------------------------------------------------

struct ScreenPoint {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  bool behind = true;
};

ScreenPoint WorldToScreen(const Camera &cam, const float world[3]) {
  ScreenPoint sp;
  const float v[4] = {world[0], world[1], world[2], 1.0f};

  float view[4]{};
  for (int c = 0; c < 4; ++c)
    view[c] = v[0] * cam.view[0 * 4 + c] + v[1] * cam.view[1 * 4 + c] +
              v[2] * cam.view[2 * 4 + c] + v[3] * cam.view[3 * 4 + c];

  sp.w = view[2];
  if (view[2] <= 0.001f)
    return sp;

  float clip[4]{};
  for (int c = 0; c < 4; ++c)
    clip[c] = view[0] * cam.proj[0 * 4 + c] + view[1] * cam.proj[1 * 4 + c] +
              view[2] * cam.proj[2 * 4 + c] + view[3] * cam.proj[3 * 4 + c];

  if (clip[3] <= 0.001f)
    return sp;

  sp.behind = false;
  sp.x = clip[0] / clip[3];
  sp.y = clip[1] / clip[3];
  return sp;
}

// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------

struct Entity {
  uint32_t id = 0;
  uint32_t tag = 0; // entity+0x00. Not a class id - see the classifier note.
  uint64_t address = 0;
  float pos[3]{};
  float vel[3]{}; // entity+0x28, world units per second
  float speed = 0.0f;
  float yaw = 0.0f;   // entity+0x44, radians
  float pitch = 0.0f; // entity+0x48, radians
  float distance = 0.0f;
  uint32_t type = 0;       // entity+0x50. Reads 1 or 2 - candidate class byte.
  uint32_t flagA = 0;      // entity+0x5C
  uint32_t flagB = 0;      // entity+0x60
  std::string model;       // model name from the descriptor at entity+0x10
  std::string name;        // account handle, when the process ever holds one
  float bodyHeight = 0.0f; // capsule height from the descriptor, 0 if unread
  int pose = -1;           // live Python __dict__["pose"] (0=stand, 3=prone)
  uint32_t teamId = 0;     // live Python team/squad ID (for squad tracker)
  uint32_t bgTeamId = 0;   // exact __dict__["battleGroundTeamID"] only
  uint64_t teamToken =
      0;                 // 64-bit team token (PyInt / PyLong / hashed PyString)
  uint32_t driverId = 0; // vehicle __dict__["driverID"]
  uint32_t ownerId = 0;  // vehicle __dict__["ownerID"]
  uint32_t vehicleEntId = 0;  // player __dict__["vehicleEntID"]
  uint32_t riderEntityId = 0; // resolved player id for synthetic vehicle riders
  bool hasDriver = false;     // vehicle __dict__["hasDriver"]
  float hp = -1.0f;           // live Python __dict__["hp"] or damage-tracked HP
  float maxHp = -1.0f;        // live Python __dict__["maxHp"]
  float hpTrail = -1.0f;      // smooth post-hit damage drain trail
  float shieldHp = 0.0f;      // live Python __dict__["shieldHp"] when present
  float maxShieldHp = 0.0f;   // live Python __dict__["maxShieldHp"]
  bool hasShieldRead =
      false;          // true only when shieldHp was actually read this tick
  int lastHitDmg = 0; // last confirmed hit damage on this enemy
  ULONGLONG lastHitMs = 0;  // timestamp of last confirmed hit
  bool deadInGame = false;  // live Python __dict__["deadInGame"]
  bool outOfAoi = false;    // explicit destroyed / leave-AOI flag in __dict__
  bool staleGhost = false;  // ROS Reborn 2.0 frozen sky / out-of-AOI ghost
  bool isHealing = false;   // live Python __dict__["isHealing"]
  bool hasHealth = false;   // true when both hp and maxHp (> 0) resolved
  uint64_t appearObjVa = 0; // live Python __dict__["appear"] (PlayerTPAppear)
  uint64_t gunDataVa = 0;   // live Python __dict__["gunData"]
  int curWeaponSlot = 0;    // live Python __dict__["dtsCurWeapon"]
  int curRailId = 0;        // live Python __dict__["dtsCurRailID"]
  bool isPutgun = false;    // live Python __dict__["isPutgun"]
  std::string heldWeaponName;
  rosesp_logic::HeldWeaponKind heldWeaponKind =
      rosesp_logic::HeldWeaponKind::Unknown;
  int squadNumber = 0; // stable per-match enemy squad index (1, 2, 3...)
  int squadSize = 0;   // currently streamed members in this squad
  bool isVehicle = false;
  bool isProp = false;
  // A rider box invented from a vehicle, because the client never replicated
  // a pawn for him. It is a character for drawing and nothing else.
  bool synthetic = false;
  // Co-located with a vehicle body. A seated player's record loses its own
  // yaw and travel - the vehicle owns both - so the classifier has to be
  // told he is a rider or it rejects him the moment he gets in.
  bool riding = false;
  // The account handle matched the friend list. Set once, at read time, so
  // every consumer - box, aim, trigger, silent - agrees on who is a friend.
  bool friendly = false;
  // Threat state: computed once per frame from verified enemy yaw/pitch.
  bool aimingAtMe = false;
  float aimAngleDeg = 180.0f;
  // Vehicle occupancy: set in ResolveRiders from driver metadata / live motion
  // / co-located character.
  bool occupied = false;
  // Live NeoX animated skeleton (resolved via entity.__dict__["_mesh"] ->
  // Mesh.__dict__["____model__"] -> world::Model -> skeleton).
  uint64_t meshObjVa = 0;
  uint64_t cppModelVa = 0;
  bool inSight = false; // engine-native world.model.in_sight occlusion check
  bool hasSkeleton = false;
  // GetTickCount64 of the last pose that actually came off the model. Used to
  // retire a skeleton the read budget could not reach, so a distant player gets
  // no skeleton at all instead of one standing where he used to be.
  ULONGLONG skelMs = 0;
  uint32_t boneMask = 0;
  float bones[rosesp_logic::SKEL_SLOT_COUNT][3]{};
  bool hasHeadBone = false;
  float headPos[3]{};
  bool hasNeckBone = false;
  float neckPos[3]{};
  bool hasChestBone = false;
  float chestPos[3]{};
  bool hasStomachBone = false;
  float stomachPos[3]{};
  bool hasPelvisBone = false;
  float pelvisPos[3]{};
};

struct LootItem {
  uint32_t id = 0;
  uint64_t address = 0;
  float pos[3]{};
  float distance = 0.0f;
  int propId = 0;
  int propType = 0;
  int quality = 0;
  int count = 0;
  rosesp_logic::LootCategory category = rosesp_logic::LootCategory::Unknown;
  int tier = 1;
  std::string label;
  std::string model;
  bool isAirdrop = false;
  bool resolved = false;
};

struct EntityList {
  std::vector<Entity> items;
  std::vector<LootItem> loot;
  uint64_t clientApp = 0;
};

// entity+0x10 points at the resource descriptor for the entity's archetype, and
// that descriptor holds the model name as plain text. The pointer is shared
// between every entity of the same archetype - fifty scenery props all point at
// one address - so the name is cached per pointer and the string scan runs once
// per archetype rather than once per entity per frame.
std::unordered_map<uint64_t, std::string> g_modelNames;

std::string ReadModelName(uint64_t descriptor) {
  if (!descriptor)
    return std::string();

  auto cached = g_modelNames.find(descriptor);
  if (cached != g_modelNames.end())
    return cached->second;

  std::string name;
  uint8_t buf[0x600]{};
  if (ReadMem(descriptor, buf, sizeof(buf))) {
    for (size_t i = 0; i + 5 <= sizeof(buf);) {
      if (buf[i] < 0x20 || buf[i] >= 0x7F) {
        ++i;
        continue;
      }
      size_t j = i;
      while (j < sizeof(buf) && buf[j] >= 0x20 && buf[j] < 0x7F)
        ++j;

      // A model name is letters, digits, underscore and dash. A run of
      // punctuation is a float bit pattern or an encrypted block.
      size_t good = 0;
      for (size_t k = i; k < j; ++k) {
        const uint8_t ch = buf[k];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
          ++good;
      }
      if (j - i >= 5 && good * 10 >= (j - i) * 8) {
        name.assign(reinterpret_cast<const char *>(buf + i), j - i);
        break;
      }
      i = j + 1;
    }
  }

  if (g_modelNames.size() < 4096)
    g_modelNames.emplace(descriptor, name);
  return name;
}

// ---------------------------------------------------------------------------
// Player names
//
// The engine keeps no roster object. A sweep of every private page for the
// account field comes back with exactly one record - the local player's own,
// left over from the login packet - so there is nothing to read a name out of
// unless the server has actually sent one. What the packets do carry is the
// pair that matters:
//
//   "eid": 1162203 ... "info": "{\"account\":\"nel666\", ...}"
//
// so a background sweep for that pattern is the only route to a name. It runs
// once, off the render thread, and caches whatever it finds. When the match
// never puts another account in memory every lookup misses and the label falls
// back to the id, which is the honest answer rather than a guess.
// ---------------------------------------------------------------------------

std::mutex g_nameMutex;
std::unordered_map<uint32_t, std::string> g_names;
std::atomic<bool> g_nameScanRunning{false};
std::atomic<int> g_nameScansDone{0};

std::string LookupName(uint32_t id) {
  std::lock_guard<std::mutex> lock(g_nameMutex);
  auto it = g_names.find(id);
  return it == g_names.end() ? std::string() : it->second;
}

// ---------------------------------------------------------------------------
// Friend marking
//
// A team-mate has to be identified by something the client actually gives up,
// and the account handle is the only per-player string that is stable for a
// whole match. So the friend list is a list of names, matched
// case-insensitively against the handle once it resolves.
//
// It is deliberately not a team field. No team field has been found, and the
// aim paths were shipping with no friendly gate at all - which meant silent aim
// would happily redirect a shot into a team-mate's chest. A name list fixes the
// case that matters (the people you actually play with) without waiting on an
// offset that may not exist.
// ---------------------------------------------------------------------------
std::vector<std::string> g_friendNames;

std::string LowerAscii(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);
  return out;
}

// Comma separated, spaces trimmed. Rebuilt only when the field is edited.
void SetFriendSpec(const char *spec) {
  std::vector<std::string> list;
  std::string cur;
  for (const char *p = spec;; ++p) {
    if (*p == ',' || *p == '\0') {
      const size_t a = cur.find_first_not_of(" \t");
      const size_t b = cur.find_last_not_of(" \t");
      if (a != std::string::npos && b != std::string::npos)
        list.push_back(LowerAscii(cur.substr(a, b - a + 1)));
      cur.clear();
      if (*p == '\0')
        break;
      continue;
    }
    cur.push_back(*p);
  }
  std::lock_guard<std::mutex> lock(g_nameMutex);
  g_friendNames.swap(list);
}

bool IsFriendName(const std::string &name) {
  if (name.empty())
    return false;
  const std::string low = LowerAscii(name);
  std::lock_guard<std::mutex> lock(g_nameMutex);
  for (const auto &f : g_friendNames)
    if (f == low)
      return true;
  return false;
}

// ---------------------------------------------------------------------------
// Manual friend marking
//
// The handle list above only covers players whose account string the client
// holds, and a full sweep of the private pages says that is nobody but the
// local player - the server never sends anyone else's handle down. So the
// handle list is a nice-to-have and this is the feature: point at a team-mate,
// press the key, and his entity id is marked for the rest of the match.
//
// Per match is the correct scope. Entity ids are reissued every match, so a
// mark that outlived one would eventually land on a stranger - which is worse
// than having to press the key again.
//
// Main thread only: CollectEntities reads it, the key handler writes it. No
// mutex, because there is no second thread.
// ---------------------------------------------------------------------------
std::unordered_set<uint32_t> g_manualFriends;
std::unordered_set<uint32_t> g_autoTeamIds;
std::unordered_map<uint32_t, std::string> g_matchNicks;

bool IsAutoTeammate(uint32_t id) {
  return id != 0 && g_autoTeamIds.count(id) != 0;
}

bool IsManualFriend(uint32_t id) { return g_manualFriends.count(id) != 0; }

void ToggleManualFriend(uint32_t id) {
  if (!id)
    return;
  if (g_manualFriends.erase(id)) {
    std::printf("friend unmarked: %u  (%zu marked)\n", id,
                g_manualFriends.size());
    return;
  }
  if (g_manualFriends.size() >= 128)
    return;
  g_manualFriends.insert(id);
  std::printf("friend marked: %u  (%zu marked)\n", id, g_manualFriends.size());
}

size_t ManualFriendCount() { return g_manualFriends.size(); }

// Pull every "account":"handle" out of a buffer, paired with the "eid": that
// precedes it in the same packet. A name without an id is not usable: the map
// is keyed by entity id, and guessing the pairing is how a wrong handle ends up
// on the wrong box.
struct NameHit {
  uint32_t eid;
  std::string name;
};

void ScanChunkForAccounts(const uint8_t *buf, size_t got,
                          std::vector<NameHit> &out) {
  static const char *kMarkers[] = {"account\":\"", "account\\\":\\\""};
  static const size_t kLengths[] = {10, 12};

  for (int m = 0; m < 2; ++m) {
    const size_t mlen = kLengths[m];
    for (size_t i = 0; i + mlen < got; ++i) {
      if (std::memcmp(buf + i, kMarkers[m], mlen) != 0)
        continue;

      size_t j = i + mlen;
      std::string name;
      while (j < got && name.size() < 32) {
        const uint8_t ch = buf[j];
        if (ch == '"' || ch == '\\' || ch == '&' || ch < 0x20 || ch >= 0x7F)
          break;
        name.push_back(static_cast<char>(ch));
        ++j;
      }
      if (name.size() < 2)
        continue;

      // The entity id sits in the same packet, before the account and
      // within a few hundred bytes of it.
      uint32_t eid = 0;
      const size_t lo = (i > 0x400) ? i - 0x400 : 0;
      for (size_t k = lo; k + 6 < i; ++k) {
        if (std::memcmp(buf + k, "eid\":", 5) != 0)
          continue;
        uint32_t v = 0;
        size_t q = k + 5;
        while (q < i && (buf[q] == ' ' || buf[q] == '"'))
          ++q;
        while (q < i && buf[q] >= '0' && buf[q] <= '9') {
          v = v * 10 + static_cast<uint32_t>(buf[q] - '0');
          ++q;
        }
        if (v)
          eid = v;
      }
      if (!eid)
        continue;
      out.push_back({eid, std::move(name)});
    }
  }
}

void StoreNames(const std::vector<NameHit> &hits) {
  if (hits.empty())
    return;
  std::lock_guard<std::mutex> lock(g_nameMutex);
  for (const auto &h : hits) {
    if (g_names.size() >= 512)
      break;
    g_names[h.eid] = h.name;
  }
}

size_t NameCount() {
  std::lock_guard<std::mutex> lock(g_nameMutex);
  return g_names.size();
}

// The entity's own page, before the sweep. A blob that sits inside the pawn
// belongs to that pawn, so it needs no "eid" pairing and it resolves in one
// frame instead of one heap walk.
//
// Bounded on purpose: two 8 KB windows, and a hard cap on attempts per id so a
// player whose blob never arrives costs a few reads and then stops.
void ProbeEntityName(uint32_t id, uint64_t address) {
  if (!id || !address)
    return;

  static std::unordered_map<uint32_t, uint8_t> attempts;
  static std::vector<uint8_t> buf;
  {
    std::lock_guard<std::mutex> lock(g_nameMutex);
    if (g_names.count(id))
      return;
    uint8_t &n = attempts[id];
    if (n >= 300)
      return;
    ++n;
  }

  constexpr SIZE_T kWindow = 0x2000;
  buf.resize(kWindow);

  uint64_t targets[2] = {address, 0};
  uint64_t shared = 0;
  if (Read(address + kEntityShared, shared) && PlausiblePointer(shared))
    targets[1] = shared;

  std::vector<NameHit> hits;
  for (uint64_t at : targets) {
    if (!at)
      continue;
    SIZE_T got = 0;
    ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(at), buf.data(),
                      kWindow, &got);
    if (got < 16)
      continue;
    hits.clear();
    ScanChunkForAccounts(buf.data(), static_cast<size_t>(got), hits);
    for (const auto &h : hits) {
      if (h.eid != id)
        continue;
      std::lock_guard<std::mutex> lock(g_nameMutex);
      if (g_names.size() < 512)
        g_names[id] = h.name;
      return;
    }
  }
}

void NameScanOnce() {
  SYSTEM_INFO si{};
  GetNativeSystemInfo(&si);
  const uint64_t lo =
      reinterpret_cast<uint64_t>(si.lpMinimumApplicationAddress);
  const uint64_t hi =
      reinterpret_cast<uint64_t>(si.lpMaximumApplicationAddress);
  const uint64_t budget = 2500ull * 1024 * 1024;

  std::vector<uint8_t> buf(4u << 20);
  std::vector<NameHit> hits;
  uint64_t addr = lo, scanned = 0;

  while (addr < hi && scanned < budget) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQueryEx(g_proc, reinterpret_cast<LPCVOID>(addr), &mbi,
                       sizeof(mbi)) != sizeof(mbi)) {
      addr += 0x1000;
      continue;
    }
    const uint64_t base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    const uint64_t next = base + mbi.RegionSize;
    if (next <= addr) {
      addr += 0x1000;
      continue;
    }

    const DWORD prot = mbi.Protect;
    if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE ||
        (prot & (PAGE_GUARD | PAGE_NOACCESS))) {
      addr = next;
      continue;
    }

    uint64_t cur = base;
    while (cur < next && scanned < budget) {
      const size_t want = static_cast<size_t>(
          (std::min)(next - cur, static_cast<uint64_t>(buf.size())));
      SIZE_T got = 0;
      if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(cur), buf.data(),
                             want, &got) ||
          got < 64) {
        cur += want;
        scanned += want;
        continue;
      }
      scanned += got;
      hits.clear();
      ScanChunkForAccounts(buf.data(), got, hits);
      StoreNames(hits);
      cur += got;
    }
    addr = next;
  }
}

// The sweep is expensive - a couple of gigabytes of reads - so it runs on its
// own thread, one at a time, and only when something asks for it.
//
// It used to run twice at process start, a minute apart. On a launcher that
// sits idle for two minutes before a match loads, both passes finished before
// a single session packet existed and every lookup missed. It is triggered by
// entities appearing now, and the names tab has a rescan for late arrivals.
void StartNameScan() {
  if (g_nameScanRunning.exchange(true))
    return;
  std::thread([] {
    NameScanOnce();
    g_nameScansDone.fetch_add(1);
    g_nameScanRunning.store(false);
  }).detach();
}

// ---------------------------------------------------------------------------
// Per-entity Python __dict__ health reader (entity + 0x1B0)
//
// CPython 2.7 stores numeric attributes as immutable PyIntObject /
// PyFloatObject pointers inside a PyDictEntry array (24 bytes per slot). For
// each player entity, the dict table address and slot indices stay constant
// until rehash, so after a one-time page-safe table scan, every frame reads
// just 20-48 bytes.
// ---------------------------------------------------------------------------

struct PyDictEntry {
  int64_t me_hash;
  uint64_t me_key;
  uint64_t me_value;
};

struct PyDictCacheEntry {
  uint64_t objVa = 0;
  uint64_t dictVa = 0;
  uint64_t tblVa = 0;
  uint32_t tblCap = 0;
  uint32_t hpSlot = UINT32_MAX;
  uint32_t maxHpSlot = UINT32_MAX;
  uint32_t shieldSlot = UINT32_MAX;
  uint32_t maxShieldSlot = UINT32_MAX;
  uint32_t deadSlot = UINT32_MAX;
  uint32_t aoiSlot = UINT32_MAX;
  bool aoiSlotInverted = false; // true when key is isInAOI (0 = out of AOI)
  uint32_t poseSlot = UINT32_MAX;
  uint32_t teamIdSlot = UINT32_MAX;
  bool teamIdIsBgTeam = false;
  uint32_t teamListSlot = UINT32_MAX;
  uint32_t fixedTeamSlot = UINT32_MAX;
  uint32_t clientTeamSlot = UINT32_MAX;
  uint32_t driverSlot = UINT32_MAX;
  uint32_t ownerSlot = UINT32_MAX;
  uint32_t hasDriverSlot = UINT32_MAX;
  uint32_t dispNickSlot = UINT32_MAX;
  uint32_t nickSlot = UINT32_MAX;
  uint32_t vehEntSlot = UINT32_MAX;
  uint32_t meshSlot = UINT32_MAX;
  uint32_t healSlot = UINT32_MAX;
  uint32_t appearSlot = UINT32_MAX;
  uint32_t gunDataSlot = UINT32_MAX;
  uint32_t putgunSlot = UINT32_MAX;
  uint32_t curWeaponSlot = UINT32_MAX;
  uint32_t curRailSlot = UINT32_MAX;
  uint64_t hpKeyVa = 0;
  uint64_t maxHpKeyVa = 0;
  uint64_t shieldKeyVa = 0;
  uint64_t maxShieldKeyVa = 0;
  uint64_t deadKeyVa = 0;
  uint64_t aoiKeyVa = 0;
  uint64_t poseKeyVa = 0;
  uint64_t teamIdKeyVa = 0;
  uint64_t teamListKeyVa = 0;
  uint64_t fixedTeamKeyVa = 0;
  uint64_t clientTeamKeyVa = 0;
  uint64_t driverKeyVa = 0;
  uint64_t ownerKeyVa = 0;
  uint64_t hasDriverKeyVa = 0;
  uint64_t dispNickKeyVa = 0;
  uint64_t nickKeyVa = 0;
  uint64_t vehEntKeyVa = 0;
  uint64_t meshKeyVa = 0;
  uint64_t healKeyVa = 0;
  uint64_t appearKeyVa = 0;
  uint64_t gunDataKeyVa = 0;
  uint64_t putgunKeyVa = 0;
  uint64_t curWeaponKeyVa = 0;
  uint64_t curRailKeyVa = 0;
  std::string nick;
  ULONGLONG lastMissScan = 0;
  ULONGLONG lastSeen = 0;
};

std::unordered_map<uint32_t, PyDictCacheEntry> g_pyDictCache;

struct SkelCacheEntry {
  uint64_t meshObjVa = 0;
  uint64_t pyModelVa = 0;
  uint64_t cppModelVa = 0;
  uint64_t skelVa = 0;
  uint64_t namesPtr = 0;
  uint16_t boneCount = 0;
  int16_t slotToBone[rosesp_logic::SKEL_SLOT_COUNT]{};
  ULONGLONG lastResolveFail = 0;
  ULONGLONG lastSeen = 0;

  // Short-lived fallback pose so a 1-2 frame animation/LOD hiccup never causes
  // the drawn skeleton or head bone to blink out.
  bool hasLastPose = false;
  uint32_t lastBoneMask = 0;
  float lastBones[rosesp_logic::SKEL_SLOT_COUNT][3]{};
  float lastEntPos[3]{};
  ULONGLONG lastPoseMs = 0;

  SkelCacheEntry() {
    for (int i = 0; i < rosesp_logic::SKEL_SLOT_COUNT; ++i)
      slotToBone[i] = -1;
  }
};

std::unordered_map<uint32_t, SkelCacheEntry> g_skelCache;
// Per-match cache of confirmed non-loot static prop entity IDs (isplay, ammate,
// DtsZipLine, Entity, Plane, etc.). Reborn 2.0's extended render distance
// streams 1,700+ static scenery nodes; skipping ReadProcessMemory on confirmed
// scenery keeps entity collection under ~1.5 ms.
// Map id -> slotPtr so if ROS Reborn recycles a prop/loot entity ID onto a
// player mid-match or across matches, the changed slotPtr immediately busts
// the cache with zero extra RPM calls.
std::unordered_map<uint32_t, uint64_t> g_propIdCache;

struct PropTableEntry {
  std::string name;
  std::string propTypeName;
  std::string modelHint;
  int propType = 0;
  int quality = 0;
};

struct LootCacheEntry {
  uint64_t objVa = 0;
  uint64_t slotPtr = 0;
  float pos[3]{};
  std::string model;
  rosesp_logic::LootMeta meta;
  int propId = 0;
  int propType = 0;
  int quality = 0;
  int count = 0;
  bool isAirdrop = false;
  bool resolved = false;
  int attempts = 0;
  ULONGLONG lastTryMs = 0;
  ULONGLONG lastSeen = 0;
};

struct WeaponTableEntry {
  std::string name;
  std::string propTypeName;
};

struct GunDataSlotCache {
  uint64_t dictVa = 0;
  uint64_t tblVa = 0;
  uint32_t tblCap = 0;
  uint32_t gunIdSlot = UINT32_MAX;
  uint64_t gunIdKeyVa = 0;
  std::string typeName;
  ULONGLONG lastSeen = 0;
};

std::unordered_map<uint32_t, LootCacheEntry> g_lootCache;
std::unordered_map<int, PropTableEntry> g_propTable;
std::unordered_map<int, WeaponTableEntry> g_weaponByGunId;
std::unordered_map<uint64_t, GunDataSlotCache> g_gunDataCache;
bool g_propTableLoaded = false;
int g_propTableAttempts = 0;
ULONGLONG g_propTableLastTryMs = 0;
bool g_lootDiagLogged = false;

struct RemoteMatesCacheEntry {
  std::vector<uint32_t> mateIds;
  ULONGLONG lastReadMs = 0;
  ULONGLONG lastSeen = 0;
};

rosesp_logic::MatchSquadTracker g_squadTracker;
std::unordered_map<uint32_t, RemoteMatesCacheEntry> g_remoteMatesCache;
std::string g_discoveredTeamKey;
ULONGLONG g_lastTeamKeyDiscoveryMs = 0;
int g_matchTeamSizeHint = 0; // 0=unknown, 1=Solo, 2..5=Duo..Fireteam
ULONGLONG g_lastMatchModeScanMs = 0;
rosesp_logic::SquadMatchMode g_squadMatchMode =
    rosesp_logic::SquadMatchMode::Unknown;
bool g_squadDiagLogged = false;

void ResetSquadState() {
  g_squadTracker.Reset();
  g_remoteMatesCache.clear();
  g_discoveredTeamKey.clear();
  g_lastTeamKeyDiscoveryMs = 0;
  g_matchTeamSizeHint = 0;
  g_lastMatchModeScanMs = 0;
  g_squadMatchMode = rosesp_logic::SquadMatchMode::Unknown;
  g_squadDiagLogged = false;
}

inline ImU32 SquadColorU32(int squadNumber, uint8_t alpha = 255) {
  uint8_t r = 72, g = 224, b = 255;
  rosesp_logic::SquadPaletteRgb(squadNumber, r, g, b);
  return IM_COL32(r, g, b, alpha);
}

void ResetLootCaches(bool clearStaticTable = false) {
  g_lootCache.clear();
  g_gunDataCache.clear();
  g_lootDiagLogged = false;
  if (clearStaticTable) {
    g_propTable.clear();
    g_weaponByGunId.clear();
    g_propTableLoaded = false;
    g_propTableAttempts = 0;
    g_propTableLastTryMs = 0;
  }
}

void PyDictCachePrune() {
  const ULONGLONG now = GetTickCount64();
  for (auto it = g_pyDictCache.begin(); it != g_pyDictCache.end();) {
    if (now - it->second.lastSeen > 30000)
      it = g_pyDictCache.erase(it);
    else
      ++it;
  }
  for (auto it = g_skelCache.begin(); it != g_skelCache.end();) {
    if (now - it->second.lastSeen > 30000)
      it = g_skelCache.erase(it);
    else
      ++it;
  }
  for (auto it = g_lootCache.begin(); it != g_lootCache.end();) {
    if (now - it->second.lastSeen > 45000)
      it = g_lootCache.erase(it);
    else
      ++it;
  }
  for (auto it = g_gunDataCache.begin(); it != g_gunDataCache.end();) {
    if (now - it->second.lastSeen > 30000)
      it = g_gunDataCache.erase(it);
    else
      ++it;
  }
  for (auto it = g_remoteMatesCache.begin(); it != g_remoteMatesCache.end();) {
    if (now - it->second.lastSeen > 30000)
      it = g_remoteMatesCache.erase(it);
    else
      ++it;
  }
}

std::string ReadPyString(uint64_t va) {
  if (!PlausiblePointer(va))
    return std::string();
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)) || q[1] != g_base + kPyStrTypeRva || q[2] > 64)
    return std::string();
  char buf[68]{};
  if (q[2] > 0 && !ReadMem(va + 0x20, buf, static_cast<SIZE_T>(q[2])))
    return std::string();
  return std::string(buf, static_cast<size_t>(q[2]));
}

bool ReadPyNumber(uint64_t va, float &out) {
  if (!PlausiblePointer(va))
    return false;
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)))
    return false;
  if (q[1] == g_base + kPyIntTypeRva || q[1] == g_base + kPyBoolTypeRva) {
    out = static_cast<float>(static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
    return true;
  }
  if (q[1] == g_base + kPyFloatTypeRva) {
    double d = 0.0;
    std::memcpy(&d, &q[2], sizeof(d));
    if (!std::isfinite(d))
      return false;
    out = static_cast<float>(d);
    return true;
  }
  return false;
}

bool ReadPyEntryNum(uint64_t tblVa, uint32_t slot, uint64_t expectedKeyVa,
                    float &out, bool *keyMatched = nullptr) {
  if (keyMatched)
    *keyMatched = false;
  PyDictEntry entry{};
  if (!ReadMem(tblVa + static_cast<uint64_t>(slot) * sizeof(PyDictEntry),
               &entry, sizeof(entry)))
    return false;
  if (entry.me_key != expectedKeyVa)
    return false;
  if (keyMatched)
    *keyMatched = true;
  return ReadPyNumber(entry.me_value, out);
}

bool ReadPyEntryPtr(uint64_t tblVa, uint32_t slot, uint64_t expectedKeyVa,
                    uint64_t &outPtr) {
  outPtr = 0;
  PyDictEntry entry{};
  if (!ReadMem(tblVa + static_cast<uint64_t>(slot) * sizeof(PyDictEntry),
               &entry, sizeof(entry)))
    return false;
  if (entry.me_key != expectedKeyVa)
    return false;
  outPtr = entry.me_value;
  return true;
}

bool ReadPyEntryUint32(uint64_t tblVa, uint32_t slot, uint64_t expectedKeyVa,
                       uint32_t &outVal, bool *keyMatched = nullptr) {
  if (keyMatched)
    *keyMatched = false;
  uint64_t valVa = 0;
  if (!ReadPyEntryPtr(tblVa, slot, expectedKeyVa, valVa))
    return false;
  if (keyMatched)
    *keyMatched = true;
  if (!PlausiblePointer(valVa))
    return false;
  uint64_t q[3]{};
  if (!ReadMem(valVa, q, sizeof(q)) ||
      (q[1] != g_base + kPyIntTypeRva && q[1] != g_base + kPyBoolTypeRva))
    return false;
  outVal = static_cast<uint32_t>(q[2] & 0xFFFFFFFFull);
  return true;
}

std::string ReadPyObjectTypeName(uint64_t pyObj);

bool ReadPyTeamToken(uint64_t valVa, uint64_t &outToken) {
  outToken = 0;
  if (!PlausiblePointer(valVa))
    return false;
  uint64_t q[4]{};
  if (!ReadMem(valVa, q, sizeof(q)))
    return false;
  if (q[1] == g_base + kPyIntTypeRva) {
    const uint32_t v = static_cast<uint32_t>(q[2] & 0xFFFFFFFFull);
    outToken = v;
    return true;
  }
  if (q[1] == g_base + kPyStrTypeRva) {
    const std::string s = ReadPyString(valVa);
    if (s.empty() || s == "0" || s == "None" || s == "none" || s == "null") {
      outToken = 0;
      return true;
    }
    outToken = rosesp_logic::HashTeamStringToken(s);
    return true;
  }
  const std::string tn = ReadPyObjectTypeName(valVa);
  if (tn == "long") {
    // CPython 2.7 PyLongObject on x64: ob_size at +0x10, 15-bit uint16 digits
    // at +0x18
    const int64_t obSize = static_cast<int64_t>(q[2]);
    const int64_t mag = (obSize < 0) ? -obSize : obSize;
    if (mag == 0) {
      outToken = 0;
      return true;
    }
    if (mag > 0 && mag <= 6) {
      uint16_t digits[6]{};
      if (ReadMem(valVa + 0x18, digits,
                  static_cast<SIZE_T>(mag) * sizeof(uint16_t))) {
        uint64_t acc = 0;
        for (int64_t i = mag - 1; i >= 0; --i) {
          acc = (acc << 15) | static_cast<uint64_t>(digits[i] & 0x7FFFu);
        }
        outToken = acc;
        return true;
      }
    }
  }
  return false;
}

bool ReadPyEntryTeamToken(uint64_t tblVa, uint32_t slot, uint64_t expectedKeyVa,
                          uint64_t &outToken, bool *keyMatched = nullptr) {
  outToken = 0;
  if (keyMatched)
    *keyMatched = false;
  uint64_t valVa = 0;
  if (!ReadPyEntryPtr(tblVa, slot, expectedKeyVa, valVa))
    return false;
  if (keyMatched)
    *keyMatched = true;
  return ReadPyTeamToken(valVa, outToken);
}

bool IsFallbackTeamKeyName(const std::string &kn) {
  if (!g_discoveredTeamKey.empty() && kn == g_discoveredTeamKey)
    return true;
  return kn == "battleGroundTeamID" || kn == "battleTeamID" || kn == "teamID" ||
         kn == "teamId" || kn == "dtsTeamID" || kn == "squadID" ||
         kn == "squadId" || kn == "groupID" || kn == "groupId" ||
         kn == "teamLeaderID" || kn == "teamLeaderId" || kn == "battleGroupID";
}

bool HasVehicleDriverMeta(uint32_t id) {
  auto cit = g_pyDictCache.find(id);
  if (cit == g_pyDictCache.end())
    return false;
  const auto &c = cit->second;
  return (c.driverSlot < c.tblCap || c.hasDriverSlot < c.tblCap);
}

std::string LookupPlayerName(uint32_t id) {
  if (!id)
    return std::string();
  std::string n = LookupName(id);
  if (!n.empty())
    return n;
  auto mit = g_matchNicks.find(id);
  if (mit != g_matchNicks.end() && !mit->second.empty())
    return mit->second;
  auto cit = g_pyDictCache.find(id);
  if (cit != g_pyDictCache.end() && !cit->second.nick.empty())
    return cit->second.nick;
  return std::string();
}

void ReadPyIntListIds(uint64_t listVa, std::unordered_set<uint32_t> &outIds) {
  if (!PlausiblePointer(listVa))
    return;
  uint64_t hdr[4]{};
  if (!ReadMem(listVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyListTypeRva)
    return;
  const uint64_t sz = hdr[2];
  const uint64_t itemsPtr = hdr[3];
  if (sz == 0 || sz > 64 || !PlausiblePointer(itemsPtr))
    return;
  std::vector<uint64_t> items(static_cast<size_t>(sz));
  if (!ReadMem(itemsPtr, items.data(), items.size() * sizeof(uint64_t)))
    return;
  for (uint64_t itemVa : items) {
    if (!PlausiblePointer(itemVa))
      continue;
    uint64_t q[3]{};
    if (ReadMem(itemVa, q, sizeof(q)) && q[1] == g_base + kPyIntTypeRva) {
      const uint32_t eid = static_cast<uint32_t>(q[2] & 0xFFFFFFFFull);
      if (eid != 0)
        outIds.insert(eid);
    }
  }
}

void ReadPyDictIntKeys(uint64_t dictVa, std::unordered_set<uint32_t> &outIds) {
  if (!PlausiblePointer(dictVa))
    return;
  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return;
  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  if (fill == 0 || fill > 64 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return;
  std::vector<PyDictEntry> tbl(fill);
  if (!ReadMem(tblVa, tbl.data(), tbl.size() * sizeof(PyDictEntry)))
    return;
  for (const auto &e : tbl) {
    if (!PlausiblePointer(e.me_key) || !e.me_value)
      continue;
    uint64_t q[3]{};
    if (ReadMem(e.me_key, q, sizeof(q)) && q[1] == g_base + kPyIntTypeRva) {
      const uint32_t eid = static_cast<uint32_t>(q[2] & 0xFFFFFFFFull);
      if (eid != 0)
        outIds.insert(eid);
    }
  }
}

// ---------------------------------------------------------------------------
// Python-state refresh cadence
//
// ReadEntityPyState is a CPython dict walk: validate the header, read the entry
// array, then chase a value per interesting key. That is dozens of cross-process
// reads per character per frame, and it is the largest fixed cost in a busy
// scene — a 30 fps report lives here more often than in the renderer.
//
// Nothing it returns changes faster than a few hundred milliseconds: a nickname
// never changes, health changes on a hit, team on a respawn. So the walk runs on
// its own cadence and the frames in between apply the last answer from a
// snapshot. Position, bones and occlusion stay per-frame, because those are the
// reads where one frame of lag is visible on screen.
// ---------------------------------------------------------------------------
inline constexpr ULONGLONG kPyStateRefreshMs = rosesp_logic::kPyStateRefreshMs;

struct PyStateSnapshot {
  bool valid = false;
  std::string name;
  uint32_t driverId = 0;
  uint32_t ownerId = 0;
  bool hasDriver = false;
  float hp = 0.0f;
  float maxHp = 0.0f;
  bool hasHealth = false;
  bool deadInGame = false;
  bool outOfAoi = false;
  int pose = 0;
  uint64_t teamToken = 0;
  uint32_t teamId = 0;
  uint32_t bgTeamId = 0;
  uint32_t vehicleEntId = 0;
  uint64_t meshObjVa = 0;
  float shieldHp = 0.0f;
  float maxShieldHp = 0.0f;
  bool hasShieldRead = false;
  bool isHealing = false;
  uint64_t appearObjVa = 0;
  uint64_t gunDataVa = 0;
  bool isPutgun = false;
  int curWeaponSlot = 0;
  int curRailId = 0;
};

std::unordered_map<uint32_t, PyStateSnapshot> g_pyStateCache;
std::unordered_map<uint32_t, ULONGLONG> g_pyStateMs;

inline void StorePyState(uint32_t id, const Entity &e) {
  PyStateSnapshot &s = g_pyStateCache[id];
  s.valid = true;
  s.name = e.name;
  s.driverId = e.driverId;
  s.ownerId = e.ownerId;
  s.hasDriver = e.hasDriver;
  s.hp = e.hp;
  s.maxHp = e.maxHp;
  s.hasHealth = e.hasHealth;
  s.deadInGame = e.deadInGame;
  s.outOfAoi = e.outOfAoi;
  s.pose = e.pose;
  s.teamToken = e.teamToken;
  s.teamId = e.teamId;
  s.bgTeamId = e.bgTeamId;
  s.vehicleEntId = e.vehicleEntId;
  s.meshObjVa = e.meshObjVa;
  s.shieldHp = e.shieldHp;
  s.maxShieldHp = e.maxShieldHp;
  s.hasShieldRead = e.hasShieldRead;
  s.isHealing = e.isHealing;
  s.appearObjVa = e.appearObjVa;
  s.gunDataVa = e.gunDataVa;
  s.isPutgun = e.isPutgun;
  s.curWeaponSlot = e.curWeaponSlot;
  s.curRailId = e.curRailId;
}

// Applies the last walk to a fresh Entity. Every field is overwritten, so a
// stale snapshot can never leave a value from a different id behind.
inline void LoadPyState(uint32_t id, Entity &e) {
  auto it = g_pyStateCache.find(id);
  if (it == g_pyStateCache.end() || !it->second.valid)
    return;
  const PyStateSnapshot &s = it->second;
  e.name = s.name;
  e.driverId = s.driverId;
  e.ownerId = s.ownerId;
  e.hasDriver = s.hasDriver;
  e.hp = s.hp;
  e.maxHp = s.maxHp;
  e.hasHealth = s.hasHealth;
  e.deadInGame = s.deadInGame;
  e.outOfAoi = s.outOfAoi;
  e.pose = s.pose;
  e.teamToken = s.teamToken;
  e.teamId = s.teamId;
  e.bgTeamId = s.bgTeamId;
  e.vehicleEntId = s.vehicleEntId;
  e.meshObjVa = s.meshObjVa;
  e.shieldHp = s.shieldHp;
  e.maxShieldHp = s.maxShieldHp;
  e.hasShieldRead = s.hasShieldRead;
  e.isHealing = s.isHealing;
  e.appearObjVa = s.appearObjVa;
  e.gunDataVa = s.gunDataVa;
  e.isPutgun = s.isPutgun;
  e.curWeaponSlot = s.curWeaponSlot;
  e.curRailId = s.curRailId;
}

inline void PrunePyStateCache() {
  const ULONGLONG now = GetTickCount64();
  for (auto it = g_pyStateMs.begin(); it != g_pyStateMs.end();) {
    if (now - it->second > 30000) {
      g_pyStateCache.erase(it->first);
      it = g_pyStateMs.erase(it);
    } else {
      ++it;
    }
  }
}

void ReadEntityPyState(uint32_t id, uint64_t obj, Entity &out,
                       bool isVehicle = false) {
  if (!id || !obj)
    return;

  uint64_t dictVa = 0;
  if (!Read(obj + kEntityPyDict, dictVa) || !PlausiblePointer(dictVa))
    return;

  // NeoX backports CPython 3.6 compact dicts onto 2.7: hdr[2] (ma_fill) holds
  // the dense entry count [0..fill-1] in ma_table (hdr[5]), hdr[9] (+0x48)
  // holds the entry array capacity, and hdr[7] (+0x38) holds the hash index
  // table sized to mask+1 (hdr[4]+1). Scanning past fill reads adjacent heap
  // memory belonging to other entities.
  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return;

  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
  const uint32_t minUsed = 80u;
  const uint32_t minMask = 63u;
  if (used < minUsed || fill < used || mask < minMask || mask > 16383 ||
      fill > mask + 1 || !PlausiblePointer(tblVa))
    return;

  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t scanCount = isCompact ? fill : (mask + 1);

  const ULONGLONG now = GetTickCount64();
  PyDictCacheEntry &cache = g_pyDictCache[id];
  cache.lastSeen = now;

  bool needScan =
      (cache.objVa != obj || cache.dictVa != dictVa || cache.tblVa != tblVa ||
       cache.tblCap != scanCount ||
       (!isVehicle &&
        (cache.hpSlot >= scanCount || cache.maxHpSlot >= scanCount)) ||
       (isVehicle && cache.driverSlot >= scanCount &&
        cache.ownerSlot >= scanCount && cache.hasDriverSlot >= scanCount));

  if (!needScan) {
    bool slotOk = true;
    if (isVehicle) {
      if (cache.driverSlot < scanCount) {
        bool km = false;
        uint32_t v = 0;
        if (ReadPyEntryUint32(tblVa, cache.driverSlot, cache.driverKeyVa, v,
                              &km))
          out.driverId = v;
        else if (!km)
          slotOk = false;
      }
      if (cache.ownerSlot < scanCount) {
        bool km = false;
        uint32_t v = 0;
        if (ReadPyEntryUint32(tblVa, cache.ownerSlot, cache.ownerKeyVa, v, &km))
          out.ownerId = v;
        else if (!km)
          slotOk = false;
      }
      if (cache.hasDriverSlot < scanCount) {
        bool km = false;
        uint32_t v = 0;
        if (ReadPyEntryUint32(tblVa, cache.hasDriverSlot, cache.hasDriverKeyVa,
                              v, &km))
          out.hasDriver = (v != 0);
        else if (!km)
          slotOk = false;
      }
      if (cache.hpSlot < scanCount && cache.maxHpSlot < scanCount) {
        float vhp = -1.0f, vmax = -1.0f;
        bool km1 = false, km2 = false;
        if (ReadPyEntryNum(tblVa, cache.hpSlot, cache.hpKeyVa, vhp, &km1) &&
            ReadPyEntryNum(tblVa, cache.maxHpSlot, cache.maxHpKeyVa, vmax,
                           &km2) &&
            vmax > 0.0f) {
          out.hp = vhp;
          out.maxHp = vmax;
          out.hasHealth = true;
        } else if (!km1 || !km2) {
          slotOk = false;
        }
      }
      if (out.driverId != 0 || out.hasDriver) {
        uint64_t strPtr = 0;
        std::string vnick;
        if (cache.dispNickSlot < scanCount &&
            ReadPyEntryPtr(tblVa, cache.dispNickSlot, cache.dispNickKeyVa,
                           strPtr))
          vnick = ReadPyString(strPtr);
        if (vnick.empty() && cache.nickSlot < scanCount &&
            ReadPyEntryPtr(tblVa, cache.nickSlot, cache.nickKeyVa, strPtr))
          vnick = ReadPyString(strPtr);
        if (!vnick.empty())
          out.name = vnick;
      }
      if (slotOk)
        return;
    } else {
      float hpVal = -1.0f, maxHpVal = -1.0f;
      if (ReadPyEntryNum(tblVa, cache.hpSlot, cache.hpKeyVa, hpVal) &&
          ReadPyEntryNum(tblVa, cache.maxHpSlot, cache.maxHpKeyVa, maxHpVal) &&
          maxHpVal > 0.0f) {
        if (cache.deadSlot < scanCount) {
          float deadVal = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.deadSlot, cache.deadKeyVa, deadVal,
                             &km))
            out.deadInGame = (deadVal != 0.0f);
          else if (!km)
            slotOk = false;
        }
        if (cache.aoiSlot < scanCount) {
          float av = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.aoiSlot, cache.aoiKeyVa, av, &km)) {
            out.outOfAoi = cache.aoiSlotInverted ? (av == 0.0f) : (av != 0.0f);
          } else if (!km) {
            slotOk = false;
          }
        }
        if (cache.poseSlot < scanCount) {
          float poseVal = -1.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.poseSlot, cache.poseKeyVa, poseVal,
                             &km))
            out.pose = static_cast<int>(std::lround(poseVal));
          else if (!km)
            slotOk = false;
        }
        if (cache.teamIdSlot < scanCount) {
          bool km = false;
          uint64_t tok = 0;
          if (ReadPyEntryTeamToken(tblVa, cache.teamIdSlot, cache.teamIdKeyVa,
                                   tok, &km)) {
            out.teamToken = tok;
            out.teamId = static_cast<uint32_t>(tok & 0xFFFFFFFFull);
            if (cache.teamIdIsBgTeam)
              out.bgTeamId = out.teamId;
          } else if (!km) {
            slotOk = false;
          }
        }
        if (cache.vehEntSlot < scanCount) {
          bool km = false;
          uint32_t v = 0;
          if (ReadPyEntryUint32(tblVa, cache.vehEntSlot, cache.vehEntKeyVa, v,
                                &km))
            out.vehicleEntId = v;
          else if (!km)
            slotOk = false;
        }
        if (cache.meshSlot < scanCount) {
          uint64_t mp = 0;
          if (ReadPyEntryPtr(tblVa, cache.meshSlot, cache.meshKeyVa, mp))
            out.meshObjVa = PlausiblePointer(mp) ? mp : 0;
          else
            slotOk = false;
        }
        if (cache.shieldSlot < scanCount) {
          float sv = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.shieldSlot, cache.shieldKeyVa, sv,
                             &km)) {
            out.shieldHp = (std::max)(0.0f, sv);
            out.hasShieldRead = true;
          } else if (!km) {
            slotOk = false;
          }
        }
        if (cache.maxShieldSlot < scanCount) {
          float msv = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.maxShieldSlot, cache.maxShieldKeyVa,
                             msv, &km))
            out.maxShieldHp = (std::max)(0.0f, msv);
          else if (!km)
            slotOk = false;
        }
        if (cache.healSlot < scanCount) {
          float hv = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.healSlot, cache.healKeyVa, hv, &km))
            out.isHealing = (hv != 0.0f);
          else if (!km)
            slotOk = false;
        }
        if (cache.appearSlot < scanCount) {
          uint64_t ap = 0;
          if (ReadPyEntryPtr(tblVa, cache.appearSlot, cache.appearKeyVa, ap))
            out.appearObjVa = PlausiblePointer(ap) ? ap : 0;
          else
            slotOk = false;
        }
        if (cache.gunDataSlot < scanCount) {
          uint64_t gp = 0;
          if (ReadPyEntryPtr(tblVa, cache.gunDataSlot, cache.gunDataKeyVa, gp))
            out.gunDataVa = PlausiblePointer(gp) ? gp : 0;
          else
            slotOk = false;
        }
        if (cache.putgunSlot < scanCount) {
          float pv = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.putgunSlot, cache.putgunKeyVa, pv,
                             &km))
            out.isPutgun = (pv != 0.0f);
          else if (!km)
            slotOk = false;
        }
        if (cache.curWeaponSlot < scanCount) {
          float cw = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.curWeaponSlot, cache.curWeaponKeyVa,
                             cw, &km))
            out.curWeaponSlot = static_cast<int>(std::lround(cw));
          else if (!km)
            slotOk = false;
        }
        if (cache.curRailSlot < scanCount) {
          float cr = 0.0f;
          bool km = false;
          if (ReadPyEntryNum(tblVa, cache.curRailSlot, cache.curRailKeyVa, cr,
                             &km))
            out.curRailId = static_cast<int>(std::lround(cr));
          else if (!km)
            slotOk = false;
        }
        if (slotOk) {
          out.hp = hpVal;
          out.maxHp = maxHpVal;
          out.hasHealth = true;
          if (cache.nick.empty() && cache.nickSlot < scanCount) {
            uint64_t strPtr = 0;
            if (ReadPyEntryPtr(tblVa, cache.nickSlot, cache.nickKeyVa,
                               strPtr)) {
              std::string nk = ReadPyString(strPtr);
              if (!nk.empty()) {
                cache.nick = nk;
                g_matchNicks[id] = nk;
              }
            }
          }
          if (out.name.empty() && !cache.nick.empty())
            out.name = cache.nick;
          return;
        }
      }
    }
    needScan = true;
  }

  if (needScan && cache.objVa == obj && cache.dictVa == dictVa &&
      cache.tblVa == tblVa && cache.tblCap == scanCount &&
      ((!isVehicle && cache.hpSlot == UINT32_MAX) ||
       (isVehicle && cache.driverSlot == UINT32_MAX &&
        cache.ownerSlot == UINT32_MAX && cache.hasDriverSlot == UINT32_MAX)) &&
      now - cache.lastMissScan < 250)
    return;

  cache = PyDictCacheEntry{};
  cache.objVa = obj;
  cache.dictVa = dictVa;
  cache.tblVa = tblVa;
  cache.tblCap = scanCount;
  cache.lastSeen = now;
  cache.lastMissScan = now;

  std::vector<PyDictEntry> tbl(scanCount);
  const size_t totalBytes = tbl.size() * sizeof(PyDictEntry);
  uint8_t *dst = reinterpret_cast<uint8_t *>(tbl.data());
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
  const size_t validEntries = readBytes / sizeof(PyDictEntry);

  float hpVal = -1.0f, maxHpVal = -1.0f;
  bool gotHp = false, gotMaxHp = false, gotDead = false, gotPose = false;
  std::string dispNick;
  for (uint32_t i = 0; i < static_cast<uint32_t>(validEntries); ++i) {
    const auto &e = tbl[i];
    if (!e.me_key || !e.me_value)
      continue;
    const std::string kn = ReadPyString(e.me_key);
    if (kn.empty())
      continue;
    if (isVehicle) {
      if (cache.driverSlot == UINT32_MAX && kn == "driverID") {
        cache.driverSlot = i;
        cache.driverKeyVa = e.me_key;
        ReadPyEntryUint32(tblVa, i, e.me_key, out.driverId);
      } else if (cache.ownerSlot == UINT32_MAX && kn == "ownerID") {
        cache.ownerSlot = i;
        cache.ownerKeyVa = e.me_key;
        ReadPyEntryUint32(tblVa, i, e.me_key, out.ownerId);
      } else if (cache.hasDriverSlot == UINT32_MAX && kn == "hasDriver") {
        cache.hasDriverSlot = i;
        cache.hasDriverKeyVa = e.me_key;
        uint32_t v = 0;
        if (ReadPyEntryUint32(tblVa, i, e.me_key, v))
          out.hasDriver = (v != 0);
      } else if (!gotHp && kn == "hp") {
        if (ReadPyNumber(e.me_value, hpVal)) {
          cache.hpSlot = i;
          cache.hpKeyVa = e.me_key;
          gotHp = true;
        }
      } else if (!gotMaxHp && kn == "maxHp") {
        if (ReadPyNumber(e.me_value, maxHpVal)) {
          cache.maxHpSlot = i;
          cache.maxHpKeyVa = e.me_key;
          gotMaxHp = true;
        }
      } else if (cache.dispNickSlot == UINT32_MAX && kn == "displayNickname") {
        cache.dispNickSlot = i;
        cache.dispNickKeyVa = e.me_key;
        dispNick = ReadPyString(e.me_value);
      } else if (cache.nickSlot == UINT32_MAX && kn == "nickname") {
        cache.nickSlot = i;
        cache.nickKeyVa = e.me_key;
        cache.nick = ReadPyString(e.me_value);
      }
      continue;
    }

    if (!gotHp && kn == "hp") {
      if (ReadPyNumber(e.me_value, hpVal)) {
        cache.hpSlot = i;
        cache.hpKeyVa = e.me_key;
        gotHp = true;
      }
    } else if (!gotMaxHp && kn == "maxHp") {
      if (ReadPyNumber(e.me_value, maxHpVal)) {
        cache.maxHpSlot = i;
        cache.maxHpKeyVa = e.me_key;
        gotMaxHp = true;
      }
    } else if (cache.shieldSlot == UINT32_MAX && kn == "shieldHp") {
      float sv = 0.0f;
      if (ReadPyNumber(e.me_value, sv)) {
        cache.shieldSlot = i;
        cache.shieldKeyVa = e.me_key;
        out.shieldHp = (std::max)(0.0f, sv);
        out.hasShieldRead = true;
      }
    } else if (cache.maxShieldSlot == UINT32_MAX && kn == "maxShieldHp") {
      float msv = 0.0f;
      if (ReadPyNumber(e.me_value, msv)) {
        cache.maxShieldSlot = i;
        cache.maxShieldKeyVa = e.me_key;
        out.maxShieldHp = (std::max)(0.0f, msv);
      }
    } else if (!gotDead && kn == "deadInGame") {
      float deadVal = 0.0f;
      if (ReadPyNumber(e.me_value, deadVal)) {
        cache.deadSlot = i;
        cache.deadKeyVa = e.me_key;
        out.deadInGame = (deadVal != 0.0f);
        gotDead = true;
      }
    } else if (cache.aoiSlot == UINT32_MAX &&
               (kn == "isDestroyed" || kn == "is_destroyed" ||
                kn == "isLeaveAOI" || kn == "isOutOfAOI" || kn == "isInAOI")) {
      float av = 0.0f;
      if (ReadPyNumber(e.me_value, av)) {
        cache.aoiSlot = i;
        cache.aoiKeyVa = e.me_key;
        cache.aoiSlotInverted = (kn == "isInAOI");
        out.outOfAoi = cache.aoiSlotInverted ? (av == 0.0f) : (av != 0.0f);
      }
    } else if (!gotPose && kn == "pose") {
      float poseVal = -1.0f;
      if (ReadPyNumber(e.me_value, poseVal)) {
        cache.poseSlot = i;
        cache.poseKeyVa = e.me_key;
        out.pose = static_cast<int>(std::lround(poseVal));
        gotPose = true;
      }
    } else if (IsFallbackTeamKeyName(kn)) {
      const bool isBgKey = (kn == "battleGroundTeamID");
      const bool isPrimaryKey =
          (!g_discoveredTeamKey.empty() ? (kn == g_discoveredTeamKey)
                                        : isBgKey);
      uint64_t tok = 0;
      if (ReadPyTeamToken(e.me_value, tok)) {
        if (isBgKey && tok != 0)
          out.bgTeamId = static_cast<uint32_t>(tok & 0xFFFFFFFFull);
        if (cache.teamIdSlot == UINT32_MAX || (isPrimaryKey && tok != 0) ||
            (out.teamToken == 0 && tok != 0)) {
          cache.teamIdSlot = i;
          cache.teamIdKeyVa = e.me_key;
          cache.teamIdIsBgTeam = isBgKey;
          out.teamToken = tok;
          out.teamId = static_cast<uint32_t>(tok & 0xFFFFFFFFull);
        }
      }
    } else if (cache.vehEntSlot == UINT32_MAX && kn == "vehicleEntID") {
      cache.vehEntSlot = i;
      cache.vehEntKeyVa = e.me_key;
      ReadPyEntryUint32(tblVa, i, e.me_key, out.vehicleEntId);
    } else if (cache.meshSlot == UINT32_MAX && kn == "_mesh") {
      cache.meshSlot = i;
      cache.meshKeyVa = e.me_key;
      out.meshObjVa = PlausiblePointer(e.me_value) ? e.me_value : 0;
    } else if (cache.healSlot == UINT32_MAX && kn == "isHealing") {
      float hv = 0.0f;
      if (ReadPyNumber(e.me_value, hv)) {
        cache.healSlot = i;
        cache.healKeyVa = e.me_key;
        out.isHealing = (hv != 0.0f);
      }
    } else if (cache.appearSlot == UINT32_MAX && kn == "appear") {
      cache.appearSlot = i;
      cache.appearKeyVa = e.me_key;
      out.appearObjVa = PlausiblePointer(e.me_value) ? e.me_value : 0;
    } else if (cache.gunDataSlot == UINT32_MAX && kn == "gunData") {
      cache.gunDataSlot = i;
      cache.gunDataKeyVa = e.me_key;
      out.gunDataVa = PlausiblePointer(e.me_value) ? e.me_value : 0;
    } else if (cache.putgunSlot == UINT32_MAX && kn == "isPutgun") {
      float pv = 0.0f;
      if (ReadPyNumber(e.me_value, pv)) {
        cache.putgunSlot = i;
        cache.putgunKeyVa = e.me_key;
        out.isPutgun = (pv != 0.0f);
      }
    } else if (cache.curWeaponSlot == UINT32_MAX && kn == "dtsCurWeapon") {
      float cw = 0.0f;
      if (ReadPyNumber(e.me_value, cw)) {
        cache.curWeaponSlot = i;
        cache.curWeaponKeyVa = e.me_key;
        out.curWeaponSlot = static_cast<int>(std::lround(cw));
      }
    } else if (cache.curRailSlot == UINT32_MAX && kn == "dtsCurRailID") {
      float cr = 0.0f;
      if (ReadPyNumber(e.me_value, cr)) {
        cache.curRailSlot = i;
        cache.curRailKeyVa = e.me_key;
        out.curRailId = static_cast<int>(std::lround(cr));
      }
    } else if (cache.teamListSlot == UINT32_MAX &&
               (kn == "battleTeamEntIDs" || kn == "teamMemberIds" ||
                kn == "teamMembers" || kn == "teammates" ||
                kn == "squadMemberIds")) {
      cache.teamListSlot = i;
      cache.teamListKeyVa = e.me_key;
    } else if (cache.fixedTeamSlot == UINT32_MAX &&
               kn == "fixedBattleTeamMateIds") {
      cache.fixedTeamSlot = i;
      cache.fixedTeamKeyVa = e.me_key;
    } else if (cache.clientTeamSlot == UINT32_MAX && kn == "clientTeammates") {
      cache.clientTeamSlot = i;
      cache.clientTeamKeyVa = e.me_key;
    } else if (cache.nickSlot == UINT32_MAX && kn == "nickname") {
      cache.nickSlot = i;
      cache.nickKeyVa = e.me_key;
      cache.nick = ReadPyString(e.me_value);
      if (!cache.nick.empty())
        g_matchNicks[id] = cache.nick;
    }
  }
  if (isVehicle) {
    if (gotHp && gotMaxHp && maxHpVal > 0.0f) {
      out.hp = hpVal;
      out.maxHp = maxHpVal;
      out.hasHealth = true;
    }
    if (!dispNick.empty())
      out.name = dispNick;
    else if (!cache.nick.empty() && (out.driverId != 0 || out.hasDriver))
      out.name = cache.nick;
    return;
  }
  if (gotHp && gotMaxHp && maxHpVal > 0.0f) {
    out.hp = hpVal;
    out.maxHp = maxHpVal;
    out.hasHealth = true;
  }
  if (out.name.empty() && !cache.nick.empty())
    out.name = cache.nick;
}

bool ReadPyDictLookupLarge(uint64_t dictVa, const char *targetKey,
                           uint64_t &outVal);

bool ReadPyDictLookupPtr(uint64_t dictVa, const char *targetKey,
                         uint64_t &outVal) {
  return ReadPyDictLookupLarge(dictVa, targetKey, outVal);
}

std::string ReadPyObjectTypeName(uint64_t pyObj) {
  if (!PlausiblePointer(pyObj))
    return std::string();
  uint64_t tp = 0, namePtr = 0;
  if (!Read(pyObj + 0x08, tp) || !PlausiblePointer(tp))
    return std::string();
  if (!Read(tp + 0x18, namePtr) || namePtr < 0x10000 ||
      namePtr >= 0x00007FFFFFFFFFFFull)
    return std::string();
  char buf[48]{};
  SIZE_T got = 0;
  if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(namePtr), buf,
                         sizeof(buf) - 1, &got) ||
      got == 0)
    return std::string();
  size_t len = 0;
  while (len < got && buf[len] >= 0x20 && buf[len] < 0x7F)
    ++len;
  return std::string(buf, len);
}

// Page-chunked lookup supporting large CPython 2.7 dicts (e.g. sys.modules).
bool ReadPyDictLookupLarge(uint64_t dictVa, const char *targetKey,
                           uint64_t &outVal) {
  outVal = 0;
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
  const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 32768u);
  if (cnt == 0)
    return false;
  std::vector<PyDictEntry> tbl(cnt);
  uint8_t *dst = reinterpret_cast<uint8_t *>(tbl.data());
  const size_t totalBytes = tbl.size() * sizeof(PyDictEntry);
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
  const size_t n = readBytes / sizeof(PyDictEntry);
  for (size_t i = 0; i < n; ++i) {
    if (!tbl[i].me_key || !tbl[i].me_value)
      continue;
    if (ReadPyString(tbl[i].me_key) == targetKey) {
      outVal = tbl[i].me_value;
      return true;
    }
  }
  return false;
}

uint64_t FindPyObjectDict(uint64_t objVa) {
  if (!PlausiblePointer(objVa))
    return 0;
  // Fast check at standard MetaCObject / Claudia __dict__ slot (+0x68)
  uint64_t fastDict = 0;
  if (Read(objVa + kMetaCObjectDict, fastDict) && PlausiblePointer(fastDict)) {
    uint64_t dh[2]{};
    if (ReadMem(fastDict, dh, sizeof(dh)) && dh[1] == g_base + kPyDictTypeRva)
      return fastDict;
  }
  for (int i = 2; i < 32; ++i) {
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

std::string ReadPyStringEx(uint64_t va, size_t maxLen = 160) {
  if (!PlausiblePointer(va))
    return std::string();
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)) || q[1] != g_base + kPyStrTypeRva)
    return std::string();
  if (q[2] == 0 || q[2] > maxLen)
    return std::string();
  std::string out(static_cast<size_t>(q[2]), '\0');
  if (!ReadMem(va + 0x20, &out[0], static_cast<SIZE_T>(q[2])))
    return std::string();
  return out;
}

bool ReadPyIntExact(uint64_t va, int &out) {
  if (!PlausiblePointer(va))
    return false;
  uint64_t q[3]{};
  if (!ReadMem(va, q, sizeof(q)))
    return false;
  if (q[1] == g_base + kPyIntTypeRva || q[1] == g_base + kPyBoolTypeRva) {
    out = static_cast<int>(static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
    return true;
  }
  if (q[1] == g_base + kPyFloatTypeRva) {
    double d = 0.0;
    std::memcpy(&d, &q[2], sizeof(d));
    if (!std::isfinite(d) || d < -2.0e9 || d > 2.0e9)
      return false;
    out = static_cast<int>(std::llround(d));
    return true;
  }
  return false;
}

std::string ReadPyClassOrTypeName(uint64_t va) {
  if (!PlausiblePointer(va))
    return std::string();
  const std::string directStr = ReadPyStringEx(va, 96);
  if (!directStr.empty())
    return directStr;

  const std::string tn = ReadPyObjectTypeName(va);
  if (tn == "type") {
    uint64_t namePtr = 0;
    if (Read(va + 0x18, namePtr) && namePtr >= 0x10000 &&
        namePtr < 0x00007FFFFFFFFFFFull) {
      char buf[64]{};
      SIZE_T got = 0;
      if (ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(namePtr), buf,
                            sizeof(buf) - 1, &got) &&
          got > 0) {
        size_t len = 0;
        while (len < got && buf[len] >= 0x20 && buf[len] < 0x7F)
          ++len;
        if (len >= 2)
          return std::string(buf, len);
      }
    }
  } else if (tn == "classobj") {
    uint64_t nameObj = 0;
    if (Read(va + 0x20, nameObj)) {
      const std::string cn = ReadPyStringEx(nameObj, 64);
      if (!cn.empty())
        return cn;
    }
  }
  if (!tn.empty() && tn != "int" && tn != "float" && tn != "str" &&
      tn != "NoneType" && tn != "dict" && tn != "list" && tn != "tuple")
    return tn;
  return std::string();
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

void ExtractPropMetaFromDict(uint64_t dictVa, std::string &name,
                             std::string &hint, std::string &propTypeName,
                             int &propType, int &quality) {
  std::vector<PyDictEntry> tbl;
  if (!ReadPyDictEntriesPageChunked(dictVa, 96u, tbl))
    return;
  for (const auto &entry : tbl) {
    if (!PlausiblePointer(entry.me_key) || !PlausiblePointer(entry.me_value))
      continue;
    const std::string k = ReadPyString(entry.me_key);
    if (k.empty())
      continue;
    if (name.empty() && (k == "NAME" || k == "name" || k == "enName" ||
                         k == "name_en" || k == "propName" || k == "itemName" ||
                         k == "displayName" || k == "showName")) {
      const std::string s = ReadPyStringEx(entry.me_value, 96);
      if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2)
        name = s;
    } else if (propTypeName.empty() &&
               (k == "PROP_TYPE" || k == "propTypeName" || k == "className")) {
      int iv = 0;
      if (ReadPyIntExact(entry.me_value, iv)) {
        if (propType == 0 && iv > 0)
          propType = iv;
      } else {
        const std::string tn = ReadPyClassOrTypeName(entry.me_value);
        if (!tn.empty())
          propTypeName = tn;
      }
    } else if (propType == 0 &&
               (k == "propType" || k == "prop_type" || k == "itemType" ||
                k == "item_type" || k == "type" || k == "TYPE" ||
                k == "subType")) {
      int iv = 0;
      if (ReadPyIntExact(entry.me_value, iv) && iv > 0)
        propType = iv;
      else if (propTypeName.empty()) {
        const std::string tn = ReadPyClassOrTypeName(entry.me_value);
        if (!tn.empty())
          propTypeName = tn;
      }
    } else if (quality == 0 &&
               (k == "QUALITY" || k == "quality" || k == "level" ||
                k == "LEVEL" || k == "grade" || k == "tier")) {
      int iv = 0;
      if (ReadPyIntExact(entry.me_value, iv) && iv > 0 && iv <= 10)
        quality = iv;
    } else if (hint.empty() &&
               (k == "MODEL" || k == "model" || k == "modelName" ||
                k == "GIM" || k == "gim" || k == "gimPath" || k == "RES_PATH" ||
                k == "resPath" || k == "res_path" || k == "ICON" ||
                k == "icon" || k == "iconPath" || k == "meshPath")) {
      const std::string s = ReadPyStringEx(entry.me_value, 140);
      if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2)
        hint = s;
    }
  }
}

void LoadBattleGroundPropTableOnce(ULONGLONG nowMs) {
  if (g_propTableLoaded || g_propTableAttempts >= 6)
    return;
  if (g_propTableLastTryMs != 0 && nowMs - g_propTableLastTryMs < 3000)
    return;
  g_propTableLastTryMs = nowMs;
  ++g_propTableAttempts;

  uint64_t interp = 0, mods = 0;
  if (!Read(g_base + kPyInterpHeadRva, interp) || !PlausiblePointer(interp))
    return;
  if (!Read(interp + kPyInterpModulesOff, mods) || !PlausiblePointer(mods))
    return;

  // Primary verified path in ros64.exe:
  //   sys.modules["shared.lib.gametoolslib.properties"]
  //     .__dict__["staticDataCache"]["data_battle_ground_prop"] -> dict[3764]
  //   Each entry value is a Composite `Prop` instance with __slots__ whose
  //   offsets are read dynamically from Prop.__dict__ member_descriptors.
  uint64_t propMod = 0, propModDict = 0, staticCache = 0, dataDict = 0;
  if (ReadPyDictLookupLarge(mods, "shared.lib.gametoolslib.properties",
                            propMod) &&
      PlausiblePointer(propMod) &&
      Read(propMod + kPyModuleDictOff, propModDict) &&
      PlausiblePointer(propModDict) &&
      ReadPyDictLookupLarge(propModDict, "staticDataCache", staticCache) &&
      PlausiblePointer(staticCache) &&
      ReadPyDictLookupLarge(staticCache, "data_battle_ground_prop", dataDict) &&
      PlausiblePointer(dataDict)) {
    std::vector<PyDictEntry> rows;
    if (ReadPyDictEntriesPageChunked(dataDict, 8192u, rows)) {
      // Discover slot byte offsets from the first Prop instance's tp_dict
      // (fallback to live-verified offsets: NAME +0xA0, PROP_TYPE +0xB0,
      // QUALITY +0xB8, MODEL_PATH +0x90, TYPE_DES +0x100).
      uint64_t offName = 0xA0;
      uint64_t offPropType = 0xB0;
      uint64_t offQuality = 0xB8;
      uint64_t offModelPath = 0x90;
      uint64_t offTypeDes = 0x100;
      uint64_t propBasicSize = 0x130;

      for (const auto &row : rows) {
        if (!PlausiblePointer(row.me_key) || !PlausiblePointer(row.me_value))
          continue;
        int pid = 0;
        if (!ReadPyIntExact(row.me_key, pid) || pid <= 0)
          continue;
        uint64_t tp = 0;
        if (!Read(row.me_value + 0x08, tp) || !PlausiblePointer(tp))
          continue;
        uint64_t bs = 0;
        if (Read(tp + 0x20, bs) && bs >= 0x120 && bs <= 0x400)
          propBasicSize = bs;
        uint64_t tpDict = 0;
        for (uint64_t off = 0xD0; off <= 0x180; off += 8) {
          uint64_t cand = 0;
          if (Read(tp + off, cand) && PlausiblePointer(cand)) {
            uint64_t dh[2]{};
            if (ReadMem(cand, dh, sizeof(dh)) &&
                dh[1] == g_base + kPyDictTypeRva) {
              tpDict = cand;
              break;
            }
          }
        }
        if (tpDict) {
          std::vector<PyDictEntry> td;
          if (ReadPyDictEntriesPageChunked(tpDict, 512u, td)) {
            for (const auto &te : td) {
              if (!PlausiblePointer(te.me_key) ||
                  !PlausiblePointer(te.me_value))
                continue;
              if (ReadPyObjectTypeName(te.me_value) != "member_descriptor")
                continue;
              const std::string sk = ReadPyString(te.me_key);
              uint64_t memDef = 0, mOff = 0;
              if (!Read(te.me_value + 0x20, memDef) ||
                  !PlausiblePointer(memDef) || !Read(memDef + 0x10, mOff) ||
                  mOff + 8 > propBasicSize)
                continue;
              if (sk == "NAME")
                offName = mOff;
              else if (sk == "PROP_TYPE")
                offPropType = mOff;
              else if (sk == "QUALITY")
                offQuality = mOff;
              else if (sk == "MODEL_PATH")
                offModelPath = mOff;
              else if (sk == "TYPE_DES")
                offTypeDes = mOff;
            }
          }
        }
        break;
      }

      std::vector<uint8_t> propBuf(static_cast<size_t>(propBasicSize));
      std::unordered_map<uint64_t, uint64_t> itemIndexOffByType;
      auto findItemIndexOffset = [&](uint64_t ptObjVa,
                                     const std::string &ptName) -> uint64_t {
        uint64_t ptTp = 0;
        if (!Read(ptObjVa + 0x08, ptTp) || !PlausiblePointer(ptTp))
          return 0;
        auto it = itemIndexOffByType.find(ptTp);
        if (it != itemIndexOffByType.end())
          return it->second;
        uint64_t found = 0;
        uint64_t ptTpDict = 0;
        for (uint64_t off = 0xD0; off <= 0x180; off += 8) {
          uint64_t cand = 0;
          if (Read(ptTp + off, cand) && PlausiblePointer(cand)) {
            uint64_t dh[2]{};
            if (ReadMem(cand, dh, sizeof(dh)) &&
                dh[1] == g_base + kPyDictTypeRva) {
              ptTpDict = cand;
              break;
            }
          }
        }
        if (ptTpDict) {
          std::vector<PyDictEntry> td;
          if (ReadPyDictEntriesPageChunked(ptTpDict, 256u, td)) {
            for (const auto &te : td) {
              if (!PlausiblePointer(te.me_key) ||
                  !PlausiblePointer(te.me_value))
                continue;
              if (ReadPyString(te.me_key) != "ITEM_INDEX")
                continue;
              if (ReadPyObjectTypeName(te.me_value) != "member_descriptor")
                continue;
              uint64_t memDef = 0, mOff = 0;
              if (Read(te.me_value + 0x20, memDef) &&
                  PlausiblePointer(memDef) && Read(memDef + 0x10, mOff) &&
                  mOff >= 0x10 && mOff <= 0x180) {
                found = mOff;
                break;
              }
            }
          }
        }
        if (found == 0) {
          if (ptName == "PropTypeGun")
            found = 0x68;
          else if (ptName == "PropTypeColdWeapon" ||
                   ptName == "PropTypeBombWeapon")
            found = 0x50;
        }
        itemIndexOffByType[ptTp] = found;
        return found;
      };

      size_t loaded = 0;
      size_t loadedWeapons = 0;
      for (const auto &row : rows) {
        if (!PlausiblePointer(row.me_key) || !PlausiblePointer(row.me_value))
          continue;
        int pid = 0;
        if (!ReadPyIntExact(row.me_key, pid) || pid <= 0)
          continue;
        if (!ReadMem(row.me_value, propBuf.data(), propBuf.size()))
          continue;

        auto slotPtrAt = [&](uint64_t off) -> uint64_t {
          if (off + 8 > propBuf.size())
            return 0;
          uint64_t v = 0;
          std::memcpy(&v, propBuf.data() + off, sizeof(v));
          return v;
        };

        PropTableEntry pe;
        const uint64_t nameVa = slotPtrAt(offName);
        if (PlausiblePointer(nameVa)) {
          const std::string s = ReadPyStringEx(nameVa, 96);
          if (rosesp_logic::IsUsableLootDisplayName(s))
            pe.name = s;
        }
        const uint64_t ptVa = slotPtrAt(offPropType);
        if (PlausiblePointer(ptVa)) {
          pe.propTypeName = ReadPyClassOrTypeName(ptVa);
          if (!pe.name.empty() && (pe.propTypeName == "PropTypeGun" ||
                                   pe.propTypeName == "PropTypeColdWeapon" ||
                                   pe.propTypeName == "PropTypeBombWeapon")) {
            const uint64_t idxOff = findItemIndexOffset(ptVa, pe.propTypeName);
            if (idxOff != 0) {
              uint64_t idxObjVa = 0;
              int gunId = 0;
              if (Read(ptVa + idxOff, idxObjVa) &&
                  ReadPyIntExact(idxObjVa, gunId) && gunId > 0) {
                auto wit = g_weaponByGunId.find(gunId);
                if (wit == g_weaponByGunId.end()) {
                  g_weaponByGunId[gunId] = {pe.name, pe.propTypeName};
                  ++loadedWeapons;
                }
              }
            }
          }
        }
        const uint64_t qVa = slotPtrAt(offQuality);
        if (PlausiblePointer(qVa)) {
          int qv = 0;
          if (ReadPyIntExact(qVa, qv) && qv > 0 && qv <= 10)
            pe.quality = qv;
        }
        const uint64_t mpVa = slotPtrAt(offModelPath);
        if (PlausiblePointer(mpVa)) {
          const std::string s = ReadPyStringEx(mpVa, 140);
          if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2)
            pe.modelHint = s;
        }
        const uint64_t tdVa = slotPtrAt(offTypeDes);
        if (PlausiblePointer(tdVa)) {
          const std::string s = ReadPyStringEx(tdVa, 64);
          if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2) {
            if (!pe.modelHint.empty())
              pe.modelHint += " ";
            pe.modelHint += s;
          }
        }

        if (!pe.name.empty() || !pe.propTypeName.empty() ||
            !pe.modelHint.empty() || pe.quality > 0) {
          g_propTable[pid] = std::move(pe);
          ++loaded;
        }
      }

      if (loaded > 0) {
        g_propTableLoaded = true;
        std::printf("[loot] loaded %zu prop entries, %zu weapon ids from "
                    "staticDataCache[data_battle_ground_prop]\n",
                    loaded, loadedWeapons);
        std::fflush(stdout);
        return;
      }
    }
  }

  // Fallback path for legacy module layout (sys.modules["BattleGroundProp"]).
  std::vector<PyDictEntry> modTbl;
  if (!ReadPyDictEntriesPageChunked(mods, 16384u, modTbl))
    return;

  uint64_t bestModVa = 0;
  int bestScore = 0;
  std::string bestModName;
  for (const auto &me : modTbl) {
    if (!PlausiblePointer(me.me_key) || !PlausiblePointer(me.me_value))
      continue;
    const std::string mname = ReadPyStringEx(me.me_key, 96);
    if (mname.empty())
      continue;
    int score = 0;
    if (mname == "data.BattleGroundProp" || mname == "BattleGroundProp")
      score = 100;
    else if (mname.find("BattleGroundProp") != std::string::npos)
      score = 90;
    if (score > bestScore) {
      bestScore = score;
      bestModVa = me.me_value;
      bestModName = mname;
      if (score == 100)
        break;
    }
  }
  if (!bestModVa)
    return;

  uint64_t modDict = 0;
  if (!Read(bestModVa + kPyModuleDictOff, modDict) ||
      !PlausiblePointer(modDict))
    return;

  const char *kTableKeys[] = {"data", "DATA", "_data", "propData", "props"};
  uint64_t legDict = 0;
  for (const char *tk : kTableKeys) {
    uint64_t cand = 0;
    if (ReadPyDictLookupLarge(modDict, tk, cand) && PlausiblePointer(cand)) {
      uint64_t dh[2]{};
      if (ReadMem(cand, dh, sizeof(dh)) && dh[1] == g_base + kPyDictTypeRva) {
        legDict = cand;
        break;
      }
    }
  }
  if (!legDict)
    return;

  std::vector<PyDictEntry> rows;
  if (!ReadPyDictEntriesPageChunked(legDict, 8192u, rows))
    return;

  size_t loaded = 0;
  for (const auto &row : rows) {
    if (!PlausiblePointer(row.me_key) || !PlausiblePointer(row.me_value))
      continue;
    int pid = 0;
    if (!ReadPyIntExact(row.me_key, pid) || pid <= 0)
      continue;
    uint64_t rh[2]{};
    if (!ReadMem(row.me_value, rh, sizeof(rh)) ||
        rh[1] != g_base + kPyDictTypeRva)
      continue;

    PropTableEntry pe;
    ExtractPropMetaFromDict(row.me_value, pe.name, pe.modelHint,
                            pe.propTypeName, pe.propType, pe.quality);
    if (!pe.name.empty() || !pe.propTypeName.empty() || !pe.modelHint.empty() ||
        pe.propType > 0 || pe.quality > 0) {
      g_propTable[pid] = std::move(pe);
      ++loaded;
    }
  }

  if (loaded > 0) {
    g_propTableLoaded = true;
    std::printf("[loot] loaded %zu prop entries from sys.modules[%s]\n", loaded,
                bestModName.c_str());
    std::fflush(stdout);
  }
}

void ReadLootEntityDict(uint32_t id, uint64_t objVa, LootCacheEntry &entry,
                        ULONGLONG nowMs) {
  entry.lastTryMs = nowMs;
  ++entry.attempts;

  LoadBattleGroundPropTableOnce(nowMs);

  std::string rawName;
  std::string rawHint = rosesp_logic::IsAirdropOrCrateModel(entry.model)
                            ? entry.model
                            : std::string();
  std::string propTypeName;
  int propId = 0;
  int propType = 0;
  int quality = 0;
  int count = 0;

  uint64_t dictVa = 0;
  bool readDictOk = false;
  if (PlausiblePointer(objVa) && Read(objVa + kEntityPyDict, dictVa) &&
      PlausiblePointer(dictVa)) {
    std::vector<PyDictEntry> tbl;
    if (ReadPyDictEntriesPageChunked(dictVa, 256u, tbl)) {
      readDictOk = true;
      uint64_t nestedDictVa = 0;
      for (const auto &de : tbl) {
        if (!PlausiblePointer(de.me_key) || !PlausiblePointer(de.me_value))
          continue;
        const std::string k = ReadPyString(de.me_key);
        if (k.empty())
          continue;
        if (k == "propID" || k == "prop_id" || k == "propId" || k == "itemID" ||
            k == "item_id" || k == "itemId" || k == "goodsId" ||
            k == "goods_id" || k == "templateId" || k == "boxId" ||
            k == "box_id") {
          int iv = 0;
          if (ReadPyIntExact(de.me_value, iv) && iv > 0 &&
              static_cast<uint32_t>(iv) != id) {
            propId = iv;
          }
        } else if (k == "propType" || k == "prop_type" || k == "itemType" ||
                   k == "item_type" || k == "PROP_TYPE" || k == "subType") {
          int iv = 0;
          if (ReadPyIntExact(de.me_value, iv) && iv > 0) {
            propType = iv;
          } else if (propTypeName.empty()) {
            const std::string tn = ReadPyClassOrTypeName(de.me_value);
            if (!tn.empty())
              propTypeName = tn;
          }
        } else if (k == "count" || k == "num" || k == "propNum" ||
                   k == "itemNum" || k == "stackNum" || k == "amount" ||
                   k == "bulletNum") {
          int iv = 0;
          if (ReadPyIntExact(de.me_value, iv) && iv > 0 && iv < 10000)
            count = iv;
        } else if (k == "quality" || k == "QUALITY" || k == "level" ||
                   k == "grade") {
          int iv = 0;
          if (ReadPyIntExact(de.me_value, iv) && iv > 0 && iv <= 10)
            quality = iv;
        } else if (rawName.empty() &&
                   (k == "name" || k == "NAME" || k == "propName" ||
                    k == "itemName" || k == "displayName" || k == "showName")) {
          const std::string s = ReadPyStringEx(de.me_value, 96);
          if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2)
            rawName = s;
        } else if (k == "modelName" || k == "resPath" || k == "res_path" ||
                   k == "gimPath" || k == "icon" || k == "iconPath" ||
                   k == "MODEL" || k == "GIM") {
          const std::string s = ReadPyStringEx(de.me_value, 140);
          if (rosesp_logic::IsPrintableAscii(s) && s.size() >= 2) {
            if (!rawHint.empty())
              rawHint += " ";
            rawHint += s;
          }
        } else if (nestedDictVa == 0 &&
                   (k == "propData" || k == "prop_data" || k == "_propData" ||
                    k == "itemData" || k == "item_data" || k == "propCfg" ||
                    k == "itemCfg" || k == "cfg" || k == "config" ||
                    k == "proto" || k == "data")) {
          uint64_t dh[2]{};
          if (ReadMem(de.me_value, dh, sizeof(dh)) &&
              dh[1] == g_base + kPyDictTypeRva) {
            nestedDictVa = de.me_value;
          } else {
            const uint64_t od = FindPyObjectDict(de.me_value);
            if (od)
              nestedDictVa = od;
          }
        }
      }
      if (nestedDictVa) {
        std::string nHint;
        ExtractPropMetaFromDict(nestedDictVa, rawName, nHint, propTypeName,
                                propType, quality);
        if (!nHint.empty()) {
          if (!rawHint.empty())
            rawHint += " ";
          rawHint += nHint;
        }
      }
    }
  }

  if (propId > 0) {
    auto tit = g_propTable.find(propId);
    if (tit != g_propTable.end()) {
      const PropTableEntry &pe = tit->second;
      if (rawName.empty() && !pe.name.empty())
        rawName = pe.name;
      if (propTypeName.empty() && !pe.propTypeName.empty())
        propTypeName = pe.propTypeName;
      if (propType == 0 && pe.propType > 0)
        propType = pe.propType;
      if (quality == 0 && pe.quality > 0)
        quality = pe.quality;
      if (!pe.modelHint.empty()) {
        if (!rawHint.empty())
          rawHint += " ";
        rawHint += pe.modelHint;
      }
    }
  }

  entry.propId = propId;
  entry.propType = propType;
  entry.quality = quality;
  entry.count = count;
  entry.meta = rosesp_logic::ClassifyLootItem(propId, propType, rawName,
                                              rawHint, propTypeName, quality);
  if (entry.meta.category == rosesp_logic::LootCategory::AirdropCrate)
    entry.isAirdrop = true;

  if (readDictOk &&
      (propId > 0 || !rawName.empty() ||
       entry.meta.category != rosesp_logic::LootCategory::Unknown)) {
    entry.resolved = true;
    if (!g_lootDiagLogged) {
      g_lootDiagLogged = true;
      std::printf("[loot] first resolved id=%u model=%s propId=%d cat=%u "
                  "tier=%d label=\"%s\" count=%d (table=%zu)\n",
                  id, entry.model.c_str(), propId,
                  static_cast<unsigned>(entry.meta.category), entry.meta.tier,
                  entry.meta.label.c_str(), count, g_propTable.size());
      std::fflush(stdout);
    }
  }
}

LootItem MakeLootItem(uint32_t id, const LootCacheEntry &entry, float dist) {
  LootItem li;
  li.id = id;
  li.address = entry.objVa;
  std::memcpy(li.pos, entry.pos, sizeof(li.pos));
  li.distance = dist;
  li.propId = entry.propId;
  li.propType = entry.propType;
  li.quality = entry.quality;
  li.count = entry.count;
  li.category = entry.meta.category;
  li.tier = entry.meta.tier;
  li.label = entry.meta.label;
  li.model = entry.model;
  li.isAirdrop = entry.isAirdrop;
  li.resolved = entry.resolved;
  return li;
}

bool ReadGunDataIdAndType(uint64_t gunDataVa, ULONGLONG nowMs, int &outGunId,
                          std::string &outTypeName) {
  outGunId = 0;
  outTypeName.clear();
  if (!PlausiblePointer(gunDataVa))
    return false;

  GunDataSlotCache &gc = g_gunDataCache[gunDataVa];
  gc.lastSeen = nowMs;

  if (PlausiblePointer(gc.tblVa) && gc.gunIdSlot < gc.tblCap) {
    uint64_t valVa = 0;
    if (ReadPyEntryPtr(gc.tblVa, gc.gunIdSlot, gc.gunIdKeyVa, valVa)) {
      if (ReadPyIntExact(valVa, outGunId) && outGunId > 0) {
        outTypeName = gc.typeName;
        return true;
      }
    }
    gc.gunIdSlot = UINT32_MAX;
  }

  const std::string tn = ReadPyObjectTypeName(gunDataVa);
  if (tn.empty() || tn == "NoneType")
    return false;
  gc.typeName = tn;
  outTypeName = tn;

  const uint64_t dictVa = FindPyObjectDict(gunDataVa);
  if (!dictVa)
    return false;
  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return false;
  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
  if (used == 0 || mask > 512 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return false;
  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 64u);
  std::vector<PyDictEntry> tbl(cnt);
  if (!ReadMem(tblVa, tbl.data(), tbl.size() * sizeof(PyDictEntry)))
    return false;

  for (uint32_t i = 0; i < cnt; ++i) {
    if (!PlausiblePointer(tbl[i].me_key) || !PlausiblePointer(tbl[i].me_value))
      continue;
    const std::string k = ReadPyString(tbl[i].me_key);
    if (k == "_gunId" || k == "_gunID" || k == "gunId" || k == "gunID") {
      int gid = 0;
      if (ReadPyIntExact(tbl[i].me_value, gid) && gid > 0) {
        gc.dictVa = dictVa;
        gc.tblVa = tblVa;
        gc.tblCap = cnt;
        gc.gunIdSlot = i;
        gc.gunIdKeyVa = tbl[i].me_key;
        outGunId = gid;
        return true;
      }
    }
  }
  return false;
}

void ResolveEntityHeldWeapon(Entity &e, ULONGLONG nowMs) {
  if (e.isProp || e.isVehicle || e.synthetic || e.deadInGame)
    return;

  int gunId = 0;
  std::string gunDataType;
  if (PlausiblePointer(e.gunDataVa)) {
    ReadGunDataIdAndType(e.gunDataVa, nowMs, gunId, gunDataType);
  }
  if (gunId <= 0 && e.curRailId > 0)
    gunId = e.curRailId;

  std::string tableName;
  std::string tablePropType;
  if (gunId > 0) {
    auto wit = g_weaponByGunId.find(gunId);
    if (wit != g_weaponByGunId.end()) {
      tableName = wit->second.name;
      tablePropType = wit->second.propTypeName;
    } else {
      auto pit = g_propTable.find(gunId);
      if (pit != g_propTable.end()) {
        tableName = pit->second.name;
        tablePropType = pit->second.propTypeName;
      }
    }
  }

  e.heldWeaponName = rosesp_logic::ResolveHeldWeaponDisplay(
      gunId, gunDataType, e.isPutgun, e.curWeaponSlot, tableName, tablePropType,
      e.heldWeaponKind);
}

// ---------------------------------------------------------------------------
// Live local player inventory reader (feeds Smart Loot priority filtering)
// ---------------------------------------------------------------------------
rosesp_logic::PlayerInventoryState g_localInv;
std::unordered_map<int, rosesp_logic::EquippedWeaponInfo> g_localSlotWeapons;
uint32_t g_localInvOwnerId = 0;
ULONGLONG g_localInvLastReadMs = 0;
bool g_localInvDiagLogged = false;

void ResetLocalInventoryState() {
  g_localInv = rosesp_logic::PlayerInventoryState{};
  g_localSlotWeapons.clear();
  g_localInvOwnerId = 0;
  g_localInvLastReadMs = 0;
  g_localInvDiagLogged = false;
}

bool ResolveInventoryPropId(int propId, rosesp_logic::LootMeta &outMeta,
                            rosesp_logic::LootItemProfile &outProf) {
  if (propId <= 0)
    return false;
  auto pit = g_propTable.find(propId);
  if (pit != g_propTable.end()) {
    const PropTableEntry &pe = pit->second;
    outMeta = rosesp_logic::ClassifyLootItem(propId, pe.propType, pe.name,
                                             pe.modelHint, pe.propTypeName,
                                             pe.quality);
  } else {
    auto wit = g_weaponByGunId.find(propId);
    if (wit != g_weaponByGunId.end()) {
      outMeta = rosesp_logic::ClassifyLootItem(propId, 0, wit->second.name, "",
                                               wit->second.propTypeName, 0);
    } else {
      outMeta = rosesp_logic::ClassifyLootItem(propId, 0, "", "");
    }
  }
  if (outMeta.category == rosesp_logic::LootCategory::Unknown)
    return false;
  outProf = rosesp_logic::AnalyzeLootItem(propId, outMeta.category,
                                          outMeta.tier, outMeta.label);
  return true;
}

void ApplyAttachmentIdToWeapon(int attachPropId,
                               rosesp_logic::EquippedWeaponInfo &w) {
  if (attachPropId <= 0)
    return;
  rosesp_logic::LootMeta meta;
  rosesp_logic::LootItemProfile prof;
  if (!ResolveInventoryPropId(attachPropId, meta, prof))
    return;
  switch (prof.subSlot) {
  case rosesp_logic::LootSubSlot::Scope:
    w.scopeRank = (std::max)(w.scopeRank, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Muzzle:
    w.muzzleRank = (std::max)(w.muzzleRank, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Magazine:
    w.magRank = (std::max)(w.magRank, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Grip:
    w.gripRank = (std::max)(w.gripRank, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Stock:
    w.stockRank = (std::max)(w.stockRank, prof.rank);
    break;
  default:
    break;
  }
}

bool ReadBoundedPyDictEntries(uint64_t dictVa, uint32_t maxEntries,
                              std::vector<PyDictEntry> &out) {
  out.clear();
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
  if (used == 0 || mask > 4095 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return false;
  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), maxEntries);
  if (cnt == 0)
    return false;
  out.resize(cnt);
  if (!ReadMem(tblVa, out.data(), out.size() * sizeof(PyDictEntry))) {
    out.clear();
    return false;
  }
  return true;
}

bool ReadBoundedPyListItems(uint64_t listVa, uint32_t maxItems,
                            std::vector<uint64_t> &out) {
  out.clear();
  if (!PlausiblePointer(listVa))
    return false;
  uint64_t hdr[4]{};
  if (!ReadMem(listVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyListTypeRva)
    return false;
  const uint64_t sz = hdr[2];
  const uint64_t itemsPtr = hdr[3];
  if (sz == 0 || sz > 512 || !PlausiblePointer(itemsPtr))
    return false;
  const size_t cnt =
      (std::min)(static_cast<size_t>(sz), static_cast<size_t>(maxItems));
  out.resize(cnt);
  if (!ReadMem(itemsPtr, out.data(), out.size() * sizeof(uint64_t))) {
    out.clear();
    return false;
  }
  return true;
}

void InspectWeaponObjectAttachments(uint64_t weaponObjVa,
                                    rosesp_logic::EquippedWeaponInfo &w,
                                    std::unordered_set<uint64_t> &visited) {
  if (!PlausiblePointer(weaponObjVa) || !visited.insert(weaponObjVa).second)
    return;
  const uint64_t dictVa = FindPyObjectDict(weaponObjVa);
  if (!dictVa)
    return;
  std::vector<PyDictEntry> entries;
  if (!ReadBoundedPyDictEntries(dictVa, 48, entries))
    return;
  for (const auto &e : entries) {
    if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
      continue;
    const std::string kn =
        rosesp_logic::ToLowerAsciiStr(ReadPyString(e.me_key));
    if (kn.empty())
      continue;
    const bool isAttachKey = rosesp_logic::ContainsToken(kn, "rail") ||
                             rosesp_logic::ContainsToken(kn, "scope") ||
                             rosesp_logic::ContainsToken(kn, "sight") ||
                             rosesp_logic::ContainsToken(kn, "muzzle") ||
                             rosesp_logic::ContainsToken(kn, "mag") ||
                             rosesp_logic::ContainsToken(kn, "grip") ||
                             rosesp_logic::ContainsToken(kn, "stock") ||
                             rosesp_logic::ContainsToken(kn, "comp") ||
                             rosesp_logic::ContainsToken(kn, "attach") ||
                             rosesp_logic::ContainsToken(kn, "part");
    if (!isAttachKey)
      continue;

    int directId = 0;
    if (ReadPyIntExact(e.me_value, directId) && directId > 0) {
      ApplyAttachmentIdToWeapon(directId, w);
      continue;
    }
    std::vector<PyDictEntry> subDict;
    if (ReadBoundedPyDictEntries(e.me_value, 16, subDict)) {
      for (const auto &se : subDict) {
        int valId = 0;
        if (ReadPyIntExact(se.me_value, valId) && valId > 0)
          ApplyAttachmentIdToWeapon(valId, w);
        else {
          int keyId = 0;
          if (ReadPyIntExact(se.me_key, keyId) && keyId > 0)
            ApplyAttachmentIdToWeapon(keyId, w);
        }
      }
      continue;
    }
    std::vector<uint64_t> subList;
    if (ReadBoundedPyListItems(e.me_value, 16, subList)) {
      for (uint64_t itemVa : subList) {
        int valId = 0;
        if (ReadPyIntExact(itemVa, valId) && valId > 0)
          ApplyAttachmentIdToWeapon(valId, w);
      }
    }
  }
}

void RecordInventoryItem(int propId, int count, bool isEquippedContainer,
                         rosesp_logic::PlayerInventoryState &inv) {
  if (propId <= 0 || count <= 0)
    return;
  rosesp_logic::LootMeta meta;
  rosesp_logic::LootItemProfile prof;
  if (!ResolveInventoryPropId(propId, meta, prof))
    return;

  switch (prof.subSlot) {
  case rosesp_logic::LootSubSlot::Helmet:
    inv.helmetLevel = (std::max)(inv.helmetLevel, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Vest:
    inv.vestLevel = (std::max)(inv.vestLevel, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::Backpack:
    inv.backpackLevel = (std::max)(inv.backpackLevel, prof.rank);
    break;
  case rosesp_logic::LootSubSlot::SpecialGear:
    if (prof.canonicalKey == "ghillie")
      inv.hasGhillie = true;
    else if (prof.canonicalKey == "jetpack")
      inv.hasJetpack = true;
    break;
  case rosesp_logic::LootSubSlot::Scope:
    if (!isEquippedContainer && inv.spareScopeRanks.size() < 8)
      inv.spareScopeRanks.push_back(prof.rank);
    break;
  case rosesp_logic::LootSubSlot::AmmoStack: {
    const int addCnt = (std::min)(count, 999);
    switch (prof.ammoKind) {
    case rosesp_logic::AmmoKind::Rifle:
      inv.ammoRifle += addCnt;
      break;
    case rosesp_logic::AmmoKind::Sniper:
      inv.ammoSniper += addCnt;
      break;
    case rosesp_logic::AmmoKind::SMG:
      inv.ammoSmg += addCnt;
      break;
    case rosesp_logic::AmmoKind::Shotgun:
      inv.ammoShotgun += addCnt;
      break;
    case rosesp_logic::AmmoKind::Pistol:
      inv.ammoPistol += addCnt;
      break;
    default:
      break;
    }
    break;
  }
  case rosesp_logic::LootSubSlot::HealFull:
    inv.fullMeds += (std::min)(count, 20);
    break;
  case rosesp_logic::LootSubSlot::HealBoost:
    inv.boosts += (std::min)(count, 20);
    break;
  case rosesp_logic::LootSubSlot::HealLight:
    inv.bandages += (std::min)(count, 30);
    break;
  case rosesp_logic::LootSubSlot::Frag:
    inv.frags += (std::min)(count, 15);
    break;
  case rosesp_logic::LootSubSlot::Smoke:
    inv.smokes += (std::min)(count, 15);
    break;
  case rosesp_logic::LootSubSlot::Molotov:
    inv.molotovs += (std::min)(count, 15);
    break;
  case rosesp_logic::LootSubSlot::Flash:
    inv.flashes += (std::min)(count, 15);
    break;
  case rosesp_logic::LootSubSlot::MeleeWeapon:
    inv.hasMelee = true;
    break;
  case rosesp_logic::LootSubSlot::SecondaryPistol:
    inv.hasPistol = true;
    break;
  default:
    break;
  }
}

bool TryReadItemPropIdAndCount(uint64_t objVa, int &outPropId, int &outCount) {
  outPropId = 0;
  outCount = 1;
  if (!PlausiblePointer(objVa))
    return false;
  if (ReadPyIntExact(objVa, outPropId) && outPropId > 0)
    return true;

  std::vector<PyDictEntry> entries;
  if (!ReadBoundedPyDictEntries(objVa, 24, entries)) {
    const uint64_t dVa = FindPyObjectDict(objVa);
    if (!dVa || !ReadBoundedPyDictEntries(dVa, 24, entries))
      return false;
  }
  for (const auto &e : entries) {
    if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
      continue;
    const std::string kn =
        rosesp_logic::ToLowerAsciiStr(ReadPyString(e.me_key));
    if (kn.empty())
      continue;
    if (outPropId <= 0 &&
        (kn == "propid" || kn == "prop_id" || kn == "_propid" ||
         kn == "itemid" || kn == "item_id" || kn == "_itemid" ||
         kn == "gunid" || kn == "_gunid" || kn == "id" || kn == "typeid")) {
      int iv = 0;
      if (ReadPyIntExact(e.me_value, iv) && iv > 0)
        outPropId = iv;
    } else if (kn == "count" || kn == "num" || kn == "cnt" || kn == "amount" ||
               kn == "stack" || kn == "propnum" || kn == "itemnum") {
      int cv = 0;
      if (ReadPyIntExact(e.me_value, cv) && cv > 0)
        outCount = cv;
    }
  }
  return outPropId > 0;
}

void ScanPyInventoryContainer(uint64_t va, bool isEquipSlot, int depth,
                              rosesp_logic::PlayerInventoryState &inv,
                              std::unordered_set<uint64_t> &visited) {
  if (depth > 2 || !PlausiblePointer(va) || !visited.insert(va).second)
    return;

  int directId = 0;
  if (ReadPyIntExact(va, directId) && directId > 0) {
    RecordInventoryItem(directId, 1, isEquipSlot, inv);
    return;
  }

  std::vector<PyDictEntry> entries;
  if (ReadBoundedPyDictEntries(va, 96, entries)) {
    inv.hasBackpackScan = true;
    for (const auto &e : entries) {
      if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
        continue;
      int keyInt = 0;
      int valInt = 0;
      if (ReadPyIntExact(e.me_key, keyInt) && keyInt > 0) {
        if (ReadPyIntExact(e.me_value, valInt) && valInt > 0) {
          // Case A: {propId: count} (e.g., {1102: 120} or {103: 3})
          // Case B: {slotIndex: propId} (e.g., {1: 3} for helmet)
          if (keyInt >= 10 || g_propTable.count(keyInt) != 0) {
            RecordInventoryItem(keyInt, valInt, isEquipSlot, inv);
          } else {
            RecordInventoryItem(valInt, 1, true, inv);
          }
          continue;
        }
        int itemPropId = 0, itemCnt = 1;
        if (TryReadItemPropIdAndCount(e.me_value, itemPropId, itemCnt)) {
          RecordInventoryItem(itemPropId, itemCnt, isEquipSlot, inv);
          continue;
        }
        ScanPyInventoryContainer(e.me_value, isEquipSlot, depth + 1, inv,
                                 visited);
      } else {
        int itemPropId = 0, itemCnt = 1;
        if (TryReadItemPropIdAndCount(e.me_value, itemPropId, itemCnt)) {
          RecordInventoryItem(itemPropId, itemCnt, isEquipSlot, inv);
        } else {
          ScanPyInventoryContainer(e.me_value, isEquipSlot, depth + 1, inv,
                                   visited);
        }
      }
    }
    return;
  }

  std::vector<uint64_t> items;
  if (ReadBoundedPyListItems(va, 96, items)) {
    inv.hasBackpackScan = true;
    for (uint64_t itemVa : items) {
      int itemPropId = 0, itemCnt = 1;
      if (TryReadItemPropIdAndCount(itemVa, itemPropId, itemCnt)) {
        RecordInventoryItem(itemPropId, itemCnt, isEquipSlot, inv);
      } else {
        ScanPyInventoryContainer(itemVa, isEquipSlot, depth + 1, inv, visited);
      }
    }
    return;
  }

  int itemPropId = 0, itemCnt = 1;
  if (TryReadItemPropIdAndCount(va, itemPropId, itemCnt))
    RecordInventoryItem(itemPropId, itemCnt, isEquipSlot, inv);
}

void UpdateLocalPlayerInventory(EntityList &entities, uint32_t localPlayerId,
                                ULONGLONG nowMs) {
  if (!localPlayerId) {
    if (g_localInv.valid)
      ResetLocalInventoryState();
    return;
  }
  if (g_localInvOwnerId != localPlayerId) {
    ResetLocalInventoryState();
    g_localInvOwnerId = localPlayerId;
  }
  if (g_localInv.valid && nowMs - g_localInvLastReadMs < 250)
    return;

  Entity *localEnt = nullptr;
  for (auto &e : entities.items) {
    if (e.id == localPlayerId && !e.synthetic) {
      localEnt = &e;
      break;
    }
  }
  if (!localEnt)
    return;

  g_localInvLastReadMs = nowMs;

  // Ensure local held weapon is resolved even if player weapon ESP is off.
  if (localEnt->heldWeaponName.empty() &&
      (PlausiblePointer(localEnt->gunDataVa) || localEnt->curRailId > 0)) {
    ResolveEntityHeldWeapon(*localEnt, nowMs);
  }

  rosesp_logic::PlayerInventoryState next;
  next.valid = true;

  // 1. Shield HP floor -> vest tier (Lv.1 ~ 150, Lv.2 ~ 200, Lv.3 ~ 250+)
  const float shieldRef = (localEnt->maxShieldHp > 1.0f) ? localEnt->maxShieldHp
                                                         : localEnt->shieldHp;
  if (shieldRef >= 240.0f)
    next.vestLevel = 3;
  else if (shieldRef >= 175.0f)
    next.vestLevel = 2;
  else if (shieldRef > 10.0f)
    next.vestLevel = 1;

  // 2. Active held weapon + gunData attachments -> slot memory across switches
  std::unordered_set<uint64_t> visited;
  if (localEnt->heldWeaponKind == rosesp_logic::HeldWeaponKind::Melee) {
    next.hasMelee = true;
  } else if (localEnt->heldWeaponKind == rosesp_logic::HeldWeaponKind::Gun &&
             !localEnt->heldWeaponName.empty() && !localEnt->isPutgun) {
    const auto prof = rosesp_logic::AnalyzeLootItem(
        0, rosesp_logic::LootCategory::Weapon, 2, localEnt->heldWeaponName);
    if (prof.subSlot == rosesp_logic::LootSubSlot::SecondaryPistol) {
      next.hasPistol = true;
    } else if (prof.subSlot == rosesp_logic::LootSubSlot::PrimaryWeapon) {
      const int slotIdx =
          (localEnt->curWeaponSlot >= 0 && localEnt->curWeaponSlot <= 2)
              ? localEnt->curWeaponSlot
              : 0;
      rosesp_logic::EquippedWeaponInfo &w = g_localSlotWeapons[slotIdx];
      w.slotIndex = slotIdx;
      w.weaponClass = prof.weaponClass;
      w.ammoKind = prof.ammoKind;
      w.weaponRank = prof.rank;
      w.canonicalKey = prof.canonicalKey;
      w.displayName = localEnt->heldWeaponName;
      if (localEnt->curRailId > 0)
        ApplyAttachmentIdToWeapon(localEnt->curRailId, w);
      if (PlausiblePointer(localEnt->gunDataVa))
        InspectWeaponObjectAttachments(localEnt->gunDataVa, w, visited);
    }
  }

  // 3. Bounded scan of local entity Python __dict__ for armor, bag, weapons,
  //    ammo, meds, throwables, and bag weight/capacity.
  auto cit = g_pyDictCache.find(localPlayerId);
  if (cit != g_pyDictCache.end() && PlausiblePointer(cit->second.dictVa)) {
    std::vector<PyDictEntry> topEntries;
    if (ReadBoundedPyDictEntries(cit->second.dictVa, 1024, topEntries)) {
      for (const auto &e : topEntries) {
        if (!PlausiblePointer(e.me_key) || !PlausiblePointer(e.me_value))
          continue;
        const std::string kn =
            rosesp_logic::ToLowerAsciiStr(ReadPyString(e.me_key));
        if (kn.empty())
          continue;

        // Bag capacity / weight numbers
        if (rosesp_logic::ContainsToken(kn, "weight") ||
            rosesp_logic::ContainsToken(kn, "bagcap") ||
            rosesp_logic::ContainsToken(kn, "maxbag") ||
            rosesp_logic::ContainsToken(kn, "curbag") ||
            rosesp_logic::ContainsToken(kn, "bagvol") ||
            rosesp_logic::ContainsToken(kn, "baglimit")) {
          float fv = 0.0f;
          if (ReadPyNumber(e.me_value, fv) && fv >= 0.0f && fv < 100000.0f) {
            if (rosesp_logic::ContainsToken(kn, "max") ||
                rosesp_logic::ContainsToken(kn, "cap") ||
                rosesp_logic::ContainsToken(kn, "limit")) {
              if (fv > 1.0f)
                next.bagMax = (std::max)(next.bagMax, fv);
            } else {
              next.bagUsed = (std::max)(next.bagUsed, fv);
            }
            continue;
          }
        }

        // Direct armor / helmet / backpack level or propId fields
        if (rosesp_logic::ContainsToken(kn, "helmet") ||
            rosesp_logic::ContainsToken(kn, "vest") ||
            rosesp_logic::ContainsToken(kn, "armor") ||
            rosesp_logic::ContainsToken(kn, "backpack")) {
          int iv = 0;
          if (ReadPyIntExact(e.me_value, iv) && iv > 0) {
            if (iv <= 3 && rosesp_logic::ContainsToken(kn, "lv")) {
              if (rosesp_logic::ContainsToken(kn, "helmet"))
                next.helmetLevel = (std::max)(next.helmetLevel, iv);
              else if (rosesp_logic::ContainsToken(kn, "backpack"))
                next.backpackLevel = (std::max)(next.backpackLevel, iv);
              else
                next.vestLevel = (std::max)(next.vestLevel, iv);
            } else {
              RecordInventoryItem(iv, 1, true, next);
            }
            continue;
          }
        }

        // Weapon slot containers (gunList / weaponDict / dtsWeapons)
        if ((rosesp_logic::ContainsToken(kn, "gun") ||
             rosesp_logic::ContainsToken(kn, "weapon")) &&
            (rosesp_logic::ContainsToken(kn, "list") ||
             rosesp_logic::ContainsToken(kn, "dict") ||
             rosesp_logic::ContainsToken(kn, "slot") ||
             rosesp_logic::ContainsToken(kn, "map") || kn == "weapons" ||
             kn == "guns")) {
          std::vector<PyDictEntry> wEntries;
          if (ReadBoundedPyDictEntries(e.me_value, 12, wEntries)) {
            for (const auto &we : wEntries) {
              int slotKey = -1;
              ReadPyIntExact(we.me_key, slotKey);
              int gid = 0, dummyCnt = 1;
              if (TryReadItemPropIdAndCount(we.me_value, gid, dummyCnt) &&
                  gid > 0) {
                rosesp_logic::LootMeta wm;
                rosesp_logic::LootItemProfile wp;
                if (ResolveInventoryPropId(gid, wm, wp) &&
                    wp.subSlot == rosesp_logic::LootSubSlot::PrimaryWeapon) {
                  const int sIdx = (slotKey >= 0 && slotKey <= 3) ? slotKey : 0;
                  rosesp_logic::EquippedWeaponInfo &w =
                      g_localSlotWeapons[sIdx];
                  w.slotIndex = sIdx;
                  w.propId = gid;
                  w.weaponClass = wp.weaponClass;
                  w.ammoKind = wp.ammoKind;
                  w.weaponRank = wp.rank;
                  w.canonicalKey = wp.canonicalKey;
                  w.displayName = wm.label;
                  InspectWeaponObjectAttachments(we.me_value, w, visited);
                }
              }
            }
            continue;
          }
        }

        // Backpack / equipment / ammo / prop containers
        const bool isBagKey = rosesp_logic::ContainsToken(kn, "bag") ||
                              rosesp_logic::ContainsToken(kn, "pack") ||
                              rosesp_logic::ContainsToken(kn, "equip") ||
                              rosesp_logic::ContainsToken(kn, "prop") ||
                              rosesp_logic::ContainsToken(kn, "inventory") ||
                              rosesp_logic::ContainsToken(kn, "bullet") ||
                              rosesp_logic::ContainsToken(kn, "ammo");
        if (isBagKey && !rosesp_logic::ContainsToken(kn, "skin") &&
            !rosesp_logic::ContainsToken(kn, "appear") &&
            !rosesp_logic::ContainsToken(kn, "fashion")) {
          const bool equipHint = rosesp_logic::ContainsToken(kn, "equip");
          ScanPyInventoryContainer(e.me_value, equipHint, 0, next, visited);
        }
      }
    }
  }

  // Merge tracked primary weapon slots (sorted by slotIndex, max 2 primaries)
  std::vector<int> slotKeys;
  slotKeys.reserve(g_localSlotWeapons.size());
  for (const auto &kv : g_localSlotWeapons)
    slotKeys.push_back(kv.first);
  std::sort(slotKeys.begin(), slotKeys.end());
  for (int sk : slotKeys) {
    const auto &w = g_localSlotWeapons[sk];
    if (w.weaponRank <= 0)
      continue;
    next.primaryWeapons.push_back(w);
    if (next.primaryWeapons.size() >= 2)
      break;
  }

  g_localInv = std::move(next);
  if (!g_localInvDiagLogged &&
      (g_localInv.vestLevel > 0 || g_localInv.helmetLevel > 0 ||
       !g_localInv.primaryWeapons.empty() || g_localInv.hasBackpackScan)) {
    g_localInvDiagLogged = true;
    std::printf("[smart-loot] local inv active: H=%d V=%d B=%d guns=%zu "
                "bagScan=%d\n",
                g_localInv.helmetLevel, g_localInv.vestLevel,
                g_localInv.backpackLevel, g_localInv.primaryWeapons.size(),
                g_localInv.hasBackpackScan ? 1 : 0);
  }
}

void DiscoverRemoteSquadKey(const EntityList &entities, uint32_t localPlayerId,
                            ULONGLONG nowMs) {
  if (!g_discoveredTeamKey.empty())
    return;
  if (g_lastTeamKeyDiscoveryMs != 0 && nowMs - g_lastTeamKeyDiscoveryMs < 3000)
    return;

  std::vector<uint32_t> playerIds;
  playerIds.reserve(32);
  for (const auto &e : entities.items) {
    if (e.isVehicle || e.isProp || e.synthetic || e.deadInGame)
      continue;
    if (e.id == 0)
      continue;
    auto pc = g_pyDictCache.find(e.id);
    if (pc == g_pyDictCache.end() || !PlausiblePointer(pc->second.dictVa))
      continue;
    playerIds.push_back(e.id);
    if (playerIds.size() >= 24)
      break;
  }
  if (playerIds.size() < 3)
    return;

  g_lastTeamKeyDiscoveryMs = nowMs;

  auto isCandidateTeamKey = [](const std::string &kn) -> bool {
    const std::string low = rosesp_logic::ToLowerAsciiStr(kn);
    const bool hasRoot = rosesp_logic::ContainsToken(low, "team") ||
                         rosesp_logic::ContainsToken(low, "squad") ||
                         rosesp_logic::ContainsToken(low, "group") ||
                         rosesp_logic::ContainsToken(low, "camp") ||
                         rosesp_logic::ContainsToken(low, "leader") ||
                         rosesp_logic::ContainsToken(low, "troop") ||
                         rosesp_logic::ContainsToken(low, "party");
    if (!hasRoot)
      return false;
    static const char *const kNoise[] = {
        "voice",  "chat",   "mark",   "skin",  "kill",  "rank",  "score",
        "damage", "dmg",    "mode",   "size",  "count", "num",   "state",
        "status", "isteam", "flag",   "icon",  "color", "pos",   "time",
        "idx",    "slot",   "invite", "apply", "ready", "alive", "dead",
        "hp",     "shield", "dist",   "mute",  "mic",   "speak", "sign",
        "show",   "hide",   "enable", "open",  "type",  "level", "lv"};
    for (const char *n : kNoise) {
      if (rosesp_logic::ContainsToken(low, n))
        return false;
    }
    return true;
  };

  // keyName -> (entityId -> non-zero 64-bit token)
  std::unordered_map<std::string, std::unordered_map<uint32_t, uint64_t>>
      keyVals;
  std::vector<PyDictEntry> entries;
  for (uint32_t pid : playerIds) {
    auto pc = g_pyDictCache.find(pid);
    if (pc == g_pyDictCache.end() || !PlausiblePointer(pc->second.dictVa))
      continue;
    if (!ReadBoundedPyDictEntries(pc->second.dictVa, 1024, entries))
      continue;
    for (const auto &de : entries) {
      if (!PlausiblePointer(de.me_key) || !PlausiblePointer(de.me_value))
        continue;
      const std::string kn = ReadPyString(de.me_key);
      if (kn.empty() || !isCandidateTeamKey(kn))
        continue;
      uint64_t tok = 0;
      if (ReadPyTeamToken(de.me_value, tok) && tok != 0)
        keyVals[kn][pid] = tok;
    }
  }

  std::string bestKey;
  int bestScore = 0;
  for (const auto &kv : keyVals) {
    const auto &entMap = kv.second;
    if (entMap.size() < 2)
      continue;

    std::unordered_map<uint64_t, int> valCounts;
    int remoteNonZero = 0;
    for (const auto &em : entMap) {
      valCounts[em.second]++;
      if (em.first != localPlayerId && !IsAutoTeammate(em.first))
        ++remoteNonZero;
    }
    if (remoteNonZero < 2)
      continue;

    int maxCluster = 0;
    int pairClusters = 0;
    for (const auto &vc : valCounts) {
      if (vc.second > maxCluster)
        maxCluster = vc.second;
      if (vc.second >= 2 &&
          vc.second <= rosesp_logic::MatchSquadTracker::kMaxSquadSize)
        ++pairClusters;
    }
    // Reject constant flags (everyone shares 1 value) or giant factions (> 5)
    if (maxCluster > rosesp_logic::MatchSquadTracker::kMaxSquadSize)
      continue;
    if (valCounts.size() < 2 && pairClusters == 0)
      continue;

    int score = remoteNonZero * 4 + pairClusters * 25 +
                static_cast<int>(valCounts.size()) * 6;

    // Golden oracle: if local player & known teammates share this exact token
    // while remote enemies have different tokens, boost heavily.
    if (localPlayerId != 0 && !g_autoTeamIds.empty()) {
      auto lit = entMap.find(localPlayerId);
      if (lit != entMap.end() && lit->second != 0) {
        int matchedMates = 0;
        bool conflict = false;
        for (uint32_t mateId : g_autoTeamIds) {
          auto mit = entMap.find(mateId);
          if (mit != entMap.end()) {
            if (mit->second == lit->second)
              ++matchedMates;
            else
              conflict = true;
          }
        }
        if (conflict)
          continue;
        score += matchedMates * 60;
      }
    }

    if (score > bestScore) {
      bestScore = score;
      bestKey = kv.first;
    }
  }

  if (!bestKey.empty()) {
    g_discoveredTeamKey = bestKey;
    // Invalidate teamIdSlot on cached entries so entities immediately bind it.
    for (auto &ckv : g_pyDictCache) {
      ckv.second.teamIdSlot = UINT32_MAX;
      ckv.second.teamIdKeyVa = 0;
    }
    std::printf("[squad] discovered live team key: \"%s\" (score=%d)\n",
                g_discoveredTeamKey.c_str(), bestScore);
    std::fflush(stdout);
  }
}

void DetectMatchTeamMode(uint32_t localPlayerId, ULONGLONG nowMs) {
  if (!localPlayerId || g_matchTeamSizeHint != 0)
    return;
  if (g_lastMatchModeScanMs != 0 && nowMs - g_lastMatchModeScanMs < 1500)
    return;

  auto pc = g_pyDictCache.find(localPlayerId);
  if (pc == g_pyDictCache.end() || !PlausiblePointer(pc->second.dictVa))
    return;

  g_lastMatchModeScanMs = nowMs;
  std::vector<PyDictEntry> entries;
  if (!ReadBoundedPyDictEntries(pc->second.dictVa, 1024, entries))
    return;

  for (const auto &de : entries) {
    if (!PlausiblePointer(de.me_key) || !PlausiblePointer(de.me_value))
      continue;
    const std::string kn =
        rosesp_logic::ToLowerAsciiStr(ReadPyString(de.me_key));
    if (kn.empty())
      continue;

    if (kn == "issolo" || kn == "issingle" || kn == "solomode" ||
        kn == "is_solo") {
      int iv = 0;
      if (ReadPyIntExact(de.me_value, iv) && iv != 0) {
        g_matchTeamSizeHint = 1;
        return;
      }
    } else if (kn == "teammode" || kn == "battleteammode" || kn == "teamsize" ||
               kn == "teammaxnum" || kn == "maxteamnum" ||
               kn == "maxteamsize" || kn == "teammaxsize" ||
               kn == "battlemaxteamnum" || kn == "groupmaxnum" ||
               kn == "team_mode" || kn == "max_team_num") {
      int iv = 0;
      if (ReadPyIntExact(de.me_value, iv) && iv >= 1 && iv <= 5) {
        g_matchTeamSizeHint = iv;
        std::printf("[squad] detected match team size hint: %d (%s)\n", iv,
                    kn.c_str());
        std::fflush(stdout);
        return;
      }
    }
  }
}

bool ReadMsvcStdString(uint64_t strVa, std::string &out) {
  out.clear();
  if (!PlausiblePointer(strVa))
    return false;
  uint64_t q[4]{};
  if (!ReadMem(strVa, q, sizeof(q)))
    return false;
  const uint64_t sz = q[2];
  const uint64_t cap = q[3];
  if (sz == 0 || sz > 64 || cap < 15 || cap > 4096 || sz > cap)
    return false;
  if (cap < 16) {
    out.assign(reinterpret_cast<const char *>(q), static_cast<size_t>(sz));
    return true;
  }
  if (q[0] < 0x10000 || q[0] >= 0x00007FFFFFFFFFFFull)
    return false;
  out.resize(static_cast<size_t>(sz));
  if (!ReadMem(q[0], &out[0], static_cast<size_t>(sz))) {
    out.clear();
    return false;
  }
  return true;
}

bool ReadCcWidgetDamageText(uint64_t wrapperVa, std::string &out) {
  out.clear();
  if (!PlausiblePointer(wrapperVa))
    return false;

  uint64_t ccw = 0;
  const uint64_t wDict = FindPyObjectDict(wrapperVa);
  if (wDict)
    ReadPyDictLookupPtr(wDict, "____ccwidget__", ccw);

  if (!PlausiblePointer(ccw)) {
    const std::string directTn = ReadPyObjectTypeName(wrapperVa);
    if (directTn == "TextAtlas" || directTn == "ccui.TextAtlas" ||
        directTn == "Text" || directTn == "ccui.Text" ||
        directTn == "TextBMFont" || directTn == "ccui.TextBMFont") {
      ccw = wrapperVa;
    } else {
      return false;
    }
  }

  uint64_t cppWidget = 0;
  if (!Read(ccw + kCcWidgetCppPtrOff, cppWidget) ||
      !PlausiblePointer(cppWidget))
    return false;

  std::string fallbackStr;
  auto acceptStr = [&](const std::string &cand) -> bool {
    if (cand.empty())
      return false;
    if (rosesp_logic::ParseDamageNumber(cand) > 0) {
      out = cand;
      return true;
    }
    if (fallbackStr.empty())
      fallbackStr = cand;
    return false;
  };

  auto tryStdStr = [&](uint64_t va) -> bool {
    std::string tmp;
    return ReadMsvcStdString(va, tmp) && acceptStr(tmp);
  };

  auto tryLabelOff = [&](uint64_t labelPtrOff) -> bool {
    uint64_t label = 0;
    if (!Read(cppWidget + labelPtrOff, label) || !PlausiblePointer(label))
      return false;
    uint8_t flag = 0;
    uint32_t mode = 1;
    Read(g_base + kLabelTextFlagRva, flag);
    Read(label + kLabelModeOff, mode);
    const uint64_t primary =
        (flag != 0 && mode == 0) ? kLabelAltStrOff : kLabelUtf8StrOff;
    const uint64_t secondary =
        (primary == kLabelAltStrOff) ? kLabelUtf8StrOff : kLabelAltStrOff;
    if (tryStdStr(label + primary))
      return true;
    if (tryStdStr(label + secondary))
      return true;
    return tryStdStr(label + kLabelLegacyStrOff);
  };

  const std::string tn = ReadPyObjectTypeName(ccw);
  if (tn == "TextAtlas" || tn == "ccui.TextAtlas") {
    if (tryStdStr(cppWidget + kTextAtlasStrValOff))
      return true;
    if (tryLabelOff(kTextAtlasLabelOff))
      return true;
  } else if (tn == "Text" || tn == "ccui.Text") {
    if (tryLabelOff(kTextLabelOff))
      return true;
  } else if (tn == "TextBMFont" || tn == "ccui.TextBMFont") {
    if (tryStdStr(cppWidget + kTextBMFontStrOff))
      return true;
  } else {
    if (tryStdStr(cppWidget + kTextAtlasStrValOff))
      return true;
    if (tryLabelOff(kTextAtlasLabelOff))
      return true;
    if (tryLabelOff(kTextLabelOff))
      return true;
    if (tryStdStr(cppWidget + kTextBMFontStrOff))
      return true;
  }

  if (!fallbackStr.empty()) {
    out = fallbackStr;
    return true;
  }
  return false;
}

void ReadEntitySkeleton(Entity &out) {
  if (!out.id || !PlausiblePointer(out.meshObjVa) || out.deadInGame ||
      out.isVehicle || out.isProp || out.synthetic)
    return;

  const ULONGLONG now = GetTickCount64();
  SkelCacheEntry &sc = g_skelCache[out.id];
  sc.lastSeen = now;

  // Populates head/neck/chest/stomach/pelvis helpers from out.bones + boneMask.
  auto populateAimBones = [&]() {
    const uint32_t m = out.boneMask;
    const bool hasRawHead = (m & (1u << rosesp_logic::SKEL_HEAD)) != 0;
    const bool hasNeck = (m & (1u << rosesp_logic::SKEL_NECK)) != 0;
    const bool hasSpine2 = (m & (1u << rosesp_logic::SKEL_SPINE2)) != 0;
    const bool hasSpine1 = (m & (1u << rosesp_logic::SKEL_SPINE1)) != 0;
    const bool hasSpine = (m & (1u << rosesp_logic::SKEL_SPINE)) != 0;
    const bool hasPelvis = (m & (1u << rosesp_logic::SKEL_PELVIS)) != 0;

    if (hasNeck) {
      out.hasNeckBone = true;
      std::memcpy(out.neckPos, out.bones[rosesp_logic::SKEL_NECK],
                  sizeof(out.neckPos));
    }
    if (hasRawHead) {
      out.hasHeadBone = true;
      const bool hasRef = hasSpine2 || hasNeck;
      const float *refPt = hasSpine2 ? out.bones[rosesp_logic::SKEL_SPINE2]
                                     : out.bones[rosesp_logic::SKEL_NECK];
      rosesp_logic::ComputeHeadAimCenter(out.bones[rosesp_logic::SKEL_HEAD],
                                         refPt, hasRef, 0.50f, out.headPos);
    }
    if (hasSpine2) {
      out.hasChestBone = true;
      std::memcpy(out.chestPos, out.bones[rosesp_logic::SKEL_SPINE2],
                  sizeof(out.chestPos));
    } else if (hasSpine1) {
      out.hasChestBone = true;
      std::memcpy(out.chestPos, out.bones[rosesp_logic::SKEL_SPINE1],
                  sizeof(out.chestPos));
    } else if (hasSpine) {
      out.hasChestBone = true;
      std::memcpy(out.chestPos, out.bones[rosesp_logic::SKEL_SPINE],
                  sizeof(out.chestPos));
    }
    if (hasSpine1) {
      out.hasStomachBone = true;
      std::memcpy(out.stomachPos, out.bones[rosesp_logic::SKEL_SPINE1],
                  sizeof(out.stomachPos));
    } else if (hasSpine) {
      out.hasStomachBone = true;
      std::memcpy(out.stomachPos, out.bones[rosesp_logic::SKEL_SPINE],
                  sizeof(out.stomachPos));
    }
    if (hasPelvis) {
      out.hasPelvisBone = true;
      std::memcpy(out.pelvisPos, out.bones[rosesp_logic::SKEL_PELVIS],
                  sizeof(out.pelvisPos));
    }
  };

  // Fallback helper: translate last valid pose by entity displacement for up to
  // 90 ms when an animation/LOD transition causes a transient single-frame
  // miss.
  auto tryApplyLastPose = [&]() {
    if (!sc.hasLastPose || now < sc.lastPoseMs || (now - sc.lastPoseMs) > 90)
      return;
    const float dx = out.pos[0] - sc.lastEntPos[0];
    const float dy = out.pos[1] - sc.lastEntPos[1];
    const float dz = out.pos[2] - sc.lastEntPos[2];
    if (dx * dx + dy * dy + dz * dz > 24.0f * 24.0f)
      return;
    for (int s = 0; s < rosesp_logic::SKEL_SLOT_COUNT; ++s) {
      if ((sc.lastBoneMask & (1u << s)) == 0)
        continue;
      out.bones[s][0] = sc.lastBones[s][0] + dx;
      out.bones[s][1] = sc.lastBones[s][1] + dy;
      out.bones[s][2] = sc.lastBones[s][2] + dz;
    }
    out.boneMask = sc.lastBoneMask;
    out.hasSkeleton = true;
    out.skelMs = sc.lastPoseMs; // age of the pose, not of this call
    populateAimBones();
  };

  // Resolve Mesh -> ____model__ -> world::Model* whenever _mesh changes or
  // wasn't resolved yet (rate-limit misses to 250 ms).
  if (sc.meshObjVa != out.meshObjVa || !PlausiblePointer(sc.cppModelVa)) {
    if (sc.meshObjVa == out.meshObjVa && now - sc.lastResolveFail < 250) {
      tryApplyLastPose();
      return;
    }
    const bool keepPose = sc.hasLastPose;
    const uint32_t prevMask = sc.lastBoneMask;
    const ULONGLONG prevMs = sc.lastPoseMs;
    float prevBones[rosesp_logic::SKEL_SLOT_COUNT][3]{};
    float prevPos[3]{};
    if (keepPose) {
      std::memcpy(prevBones, sc.lastBones, sizeof(prevBones));
      std::memcpy(prevPos, sc.lastEntPos, sizeof(prevPos));
    }
    sc = SkelCacheEntry{};
    if (keepPose) {
      sc.hasLastPose = true;
      sc.lastBoneMask = prevMask;
      sc.lastPoseMs = prevMs;
      std::memcpy(sc.lastBones, prevBones, sizeof(prevBones));
      std::memcpy(sc.lastEntPos, prevPos, sizeof(prevPos));
    }
    sc.meshObjVa = out.meshObjVa;
    sc.lastSeen = now;
    sc.lastResolveFail = now;

    if (ReadPyObjectTypeName(out.meshObjVa) != "Mesh") {
      tryApplyLastPose();
      return;
    }
    uint64_t meshDictVa = 0;
    if (!Read(out.meshObjVa + kMetaCObjectDict, meshDictVa) ||
        !PlausiblePointer(meshDictVa)) {
      tryApplyLastPose();
      return;
    }
    uint64_t pyModelVa = 0;
    if (!ReadPyDictLookupPtr(meshDictVa, "____model__", pyModelVa) ||
        !PlausiblePointer(pyModelVa)) {
      tryApplyLastPose();
      return;
    }
    if (ReadPyObjectTypeName(pyModelVa) != "world.model") {
      tryApplyLastPose();
      return;
    }
    uint64_t cppModelVa = 0;
    if (!Read(pyModelVa + kPyModelCppPtr, cppModelVa) ||
        !PlausiblePointer(cppModelVa)) {
      tryApplyLastPose();
      return;
    }
    sc.pyModelVa = pyModelVa;
    sc.cppModelVa = cppModelVa;
  }

  // Re-verify pyModel->cppModel in case the model was recreated in place.
  uint64_t liveCppModel = 0;
  if (!Read(sc.pyModelVa + kPyModelCppPtr, liveCppModel) ||
      !PlausiblePointer(liveCppModel)) {
    sc.cppModelVa = 0;
    tryApplyLastPose();
    return;
  }
  if (liveCppModel != sc.cppModelVa) {
    sc.cppModelVa = liveCppModel;
    sc.skelVa = 0;
  }
  out.cppModelVa = sc.cppModelVa;

  uint64_t skelVa = 0, modelNodeVa = 0;
  if (!Read(sc.cppModelVa + kCppModelSkel, skelVa) ||
      !PlausiblePointer(skelVa) ||
      !Read(sc.cppModelVa + kCppModelNode, modelNodeVa) ||
      !PlausiblePointer(modelNodeVa)) {
    tryApplyLastPose();
    return;
  }

  // Mirror GetBoneCount / GetBoneMatrix validity check from 0x1403DED50:
  // animation pointer vector non-empty and active animation slot non-null.
  uint8_t animSlab[0x38]{};
  uint64_t namesPtr = 0;
  uint16_t activeAnim = 0, boneCount = 0;
  if (!ReadMem(skelVa + kSkelAnimVecBegin, animSlab, sizeof(animSlab)) ||
      !Read(skelVa + kSkelActiveAnim, activeAnim) ||
      !Read(skelVa + kSkelBoneCount, boneCount) ||
      !Read(skelVa + kSkelBoneNames, namesPtr)) {
    tryApplyLastPose();
    return;
  }

  uint64_t animBegin = 0, animEnd = 0, matsPtr = 0;
  std::memcpy(&animBegin, animSlab + 0, sizeof(animBegin));
  std::memcpy(&animEnd, animSlab + (kSkelAnimVecEnd - kSkelAnimVecBegin),
              sizeof(animEnd));
  std::memcpy(&matsPtr, animSlab + (kSkelBoneMats - kSkelAnimVecBegin),
              sizeof(matsPtr));
  if (!PlausiblePointer(animBegin) || animEnd <= animBegin ||
      (animEnd - animBegin) < 8 || boneCount == 0 || boneCount > 256 ||
      !PlausiblePointer(namesPtr) || !PlausiblePointer(matsPtr)) {
    tryApplyLastPose();
    return;
  }
  const uint64_t animSlots = (animEnd - animBegin) / 8;
  if (activeAnim >= animSlots) {
    tryApplyLastPose();
    return;
  }
  uint64_t activeAnimPtr = 0;
  if (!Read(animBegin + static_cast<uint64_t>(activeAnim) * 8, activeAnimPtr) ||
      !PlausiblePointer(activeAnimPtr)) {
    tryApplyLastPose();
    return;
  }

  // Rebuild bone-name -> SkelSlot map only when the skeleton or name table
  // changes (supports 64-bone, 68-bone, or any future player rig).
  if (sc.skelVa != skelVa || sc.namesPtr != namesPtr ||
      sc.boneCount != boneCount) {
    sc.skelVa = skelVa;
    sc.namesPtr = namesPtr;
    sc.boneCount = boneCount;
    for (int i = 0; i < rosesp_logic::SKEL_SLOT_COUNT; ++i)
      sc.slotToBone[i] = -1;
    char namesBuf[256 * 32]{};
    if (!ReadMem(namesPtr, namesBuf, static_cast<size_t>(boneCount) * 32)) {
      tryApplyLastPose();
      return;
    }
    for (uint16_t bi = 0; bi < boneCount; ++bi) {
      char nm[33]{};
      std::memcpy(nm, namesBuf + static_cast<size_t>(bi) * 32, 32);
      nm[32] = '\0';
      const int slot = rosesp_logic::MatchSkeletonBoneSlot(nm);
      if (slot >= 0 && slot < rosesp_logic::SKEL_SLOT_COUNT &&
          sc.slotToBone[slot] < 0) {
        sc.slotToBone[slot] = static_cast<int16_t>(bi);
      }
    }
  }

  // Batch-read modelNode TRS, cached worldMat, and ready flag in one syscall.
  uint8_t nodeBuf[kModelNodeMatReady - kModelNodeTRS + 1]{};
  if (!ReadMem(modelNodeVa + kModelNodeTRS, nodeBuf, sizeof(nodeBuf))) {
    tryApplyLastPose();
    return;
  }
  float worldMat[16]{};
  const uint8_t matReady = nodeBuf[kModelNodeMatReady - kModelNodeTRS];
  if (matReady != 0) {
    std::memcpy(worldMat, nodeBuf + (kModelNodeWorldMat - kModelNodeTRS),
                sizeof(worldMat));
  } else {
    float trs[15]{};
    std::memcpy(trs, nodeBuf, sizeof(trs));
    rosesp_logic::BuildNodeWorldMatrixFromTRS(&trs[0], &trs[3], &trs[6],
                                              worldMat);
  }
  if (!rosesp_logic::IsBonePlausibleForEntity(&worldMat[12], out.pos, 28.0f)) {
    tryApplyLastPose();
    return;
  }

  // Batch-read all bone matrices in one ReadProcessMemory call (~4.3 KB).
  float matsBuf[256 * 16];
  if (!ReadMem(matsPtr, matsBuf,
               static_cast<size_t>(boneCount) * 16 * sizeof(float))) {
    tryApplyLastPose();
    return;
  }

  uint32_t mask = 0;
  int validCount = 0;
  for (int s = 0; s < rosesp_logic::SKEL_SLOT_COUNT; ++s) {
    const int16_t bi = sc.slotToBone[s];
    if (bi < 0 || bi >= static_cast<int16_t>(boneCount))
      continue;
    float wp[3]{};
    if (rosesp_logic::TransformBoneRow3(matsBuf + static_cast<size_t>(bi) * 16,
                                        worldMat, wp) &&
        rosesp_logic::IsBonePlausibleForEntity(wp, out.pos, 26.0f)) {
      out.bones[s][0] = wp[0];
      out.bones[s][1] = wp[1];
      out.bones[s][2] = wp[2];
      mask |= (1u << s);
      ++validCount;
    }
  }

  if (validCount < 4) {
    tryApplyLastPose();
    return;
  }
  out.boneMask = mask;
  out.hasSkeleton = true;
  out.skelMs = now;
  sc.hasLastPose = true;
  sc.lastBoneMask = mask;
  sc.lastPoseMs = now;
  std::memcpy(sc.lastBones, out.bones, sizeof(sc.lastBones));
  std::memcpy(sc.lastEntPos, out.pos, sizeof(sc.lastEntPos));
  populateAimBones();
}

std::unordered_set<uint64_t> g_visibleModels;

void ReadVisibleModels(uint64_t spaceVa) {
  g_visibleModels.clear();
  if (!PlausiblePointer(spaceVa))
    return;
  uint64_t holder = 0, ctx = 0;
  if (!Read(spaceVa + kSpaceVisCtxPtr, holder) || !PlausiblePointer(holder))
    return;
  if (!Read(holder, ctx) || !PlausiblePointer(ctx))
    return;
  uint64_t vecBegin = 0, vecEnd = 0;
  if (!Read(ctx + kVisCtxModelVec, vecBegin) ||
      !Read(ctx + kVisCtxModelVec + 8, vecEnd))
    return;
  if (!PlausiblePointer(vecBegin) || vecEnd <= vecBegin)
    return;
  const uint64_t byteLen = vecEnd - vecBegin;
  if ((byteLen & 7ull) != 0)
    return;
  const size_t count = static_cast<size_t>(byteLen / 8);
  if (count == 0 || count > 16384)
    return;
  static std::vector<uint64_t> ptrs;
  ptrs.resize(count);
  if (!ReadMem(vecBegin, ptrs.data(), count * sizeof(uint64_t)))
    return;
  g_visibleModels.reserve(count);
  for (uint64_t p : ptrs) {
    if (PlausiblePointer(p))
      g_visibleModels.insert(p);
  }
}

bool CollectEntities(EntityList &out, const Camera &cam, bool wantSkeletons,
                     bool wantVisModels, float maxSkelDist,
                     bool wantLoot = false, float maxLootDist = 1200.0f,
                     bool wantWeapon = false, int skelBudget = 0) {
  out.items.clear();
  out.loot.clear();
  if (wantVisModels)
    ReadVisibleModels(cam.spaceVa);
  else
    g_visibleModels.clear();

  const ULONGLONG nowMs = GetTickCount64();
  if (wantLoot || wantWeapon)
    LoadBattleGroundPropTableOnce(nowMs);
  int lootResolvedThisFrame = 0;
  constexpr int kMaxLootResolvePerFrame = 16;
  const float effLootDist = (maxLootDist <= 0.0f) ? 1.0e6f : maxLootDist;
  const float airdropMaxDist = (std::max)(effLootDist, 6500.0f);

  // MainApp is a statically allocated object at the module global, not a
  // pointer to one: its first qword is its own vtable, and the ClientApp
  // reference sits at MainApp+0x18. Reading the global as if it were the
  // ClientApp yields the vtable and every later hop fails.
  const uint64_t mainApp = g_base + kMainAppRva;
  uint64_t clientApp = 0;
  if (!Read(mainApp + kMainAppClient, clientApp) ||
      !PlausiblePointer(clientApp))
    return false;

  uint64_t count = 0, sentinel = 0;
  if (!Read(clientApp + kClientEntityMap + kMapCount, count))
    return false;
  if (!Read(clientApp + kClientEntityMap + kMapSentinel, sentinel))
    return false;
  if (!PlausiblePointer(sentinel))
    return false;
  if (count > static_cast<uint64_t>(kMaxEntities))
    count = kMaxEntities;

  out.clientApp = clientApp;

  uint64_t node = 0;
  if (!Read(sentinel, node) || !PlausiblePointer(node))
    return true; // empty map is not an error

  for (int guard = 0; guard < kMaxEntities; ++guard) {
    if (!node || node == sentinel || !PlausiblePointer(node))
      break;

    uint8_t nodeBuf[0x28]{};
    if (!ReadMem(node, nodeBuf, sizeof(nodeBuf)))
      break;
    uint64_t next = 0, key = 0, slotPtr = 0;
    uint32_t id = 0;
    std::memcpy(&next, nodeBuf + kNodeNext, sizeof(next));
    std::memcpy(&id, nodeBuf + kNodeId, sizeof(id));
    std::memcpy(&key, nodeBuf + kNodeKey, sizeof(key));
    std::memcpy(&slotPtr, nodeBuf + kNodeSlot, sizeof(slotPtr));

    // Skip already-identified static scenery props only while their slotPtr is
    // unchanged (prevents recycled ROS Reborn entity IDs from hiding players).
    if (id != 0) {
      auto pit = g_propIdCache.find(id);
      if (pit != g_propIdCache.end()) {
        if (pit->second == slotPtr) {
          if (next == node)
            break;
          node = next;
          continue;
        }
        g_propIdCache.erase(pit);
      }
    }

    // Fast path for cached ground loot & supply crates (verified by slotPtr so
    // an entity ID recycled onto a player immediately busts the loot cache).
    if (id != 0) {
      auto lit = g_lootCache.find(id);
      if (lit != g_lootCache.end()) {
        if (lit->second.slotPtr == slotPtr) {
          if (wantLoot) {
            LootCacheEntry &le = lit->second;
            le.lastSeen = nowMs;
            if (le.isAirdrop && PlausiblePointer(le.objVa)) {
              float freshPos[3]{};
              if (ReadMem(le.objVa + kEntityPosition, freshPos,
                          sizeof(freshPos)) &&
                  rosesp_logic::IsEntityWorldPosValid(freshPos)) {
                std::memcpy(le.pos, freshPos, sizeof(le.pos));
              }
            }
            const float dx = le.pos[0] - cam.eye[0];
            const float dy = le.pos[1] - cam.eye[1];
            const float dz = le.pos[2] - cam.eye[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float limit = le.isAirdrop ? airdropMaxDist : effLootDist;
            if (dist <= limit + 200.0f && !le.resolved && le.attempts < 3 &&
                (le.lastTryMs == 0 || nowMs - le.lastTryMs >= 1500) &&
                lootResolvedThisFrame < kMaxLootResolvePerFrame) {
              ReadLootEntityDict(id, le.objVa, le, nowMs);
              ++lootResolvedThisFrame;
            }
            const float drawLimit = le.isAirdrop ? airdropMaxDist : effLootDist;
            if (dist <= drawLimit)
              out.loot.push_back(MakeLootItem(id, le, dist));
          }
          if (next == node)
            break;
          node = next;
          continue;
        }
        g_lootCache.erase(lit);
      }
    }

    if (PlausiblePointer(slotPtr)) {
      uint64_t slot = 0;
      if (Read(slotPtr, slot) && slot) {
        const uint64_t obj = DeobfuscatePointer(slot, key);
        if (PlausiblePointer(obj)) {
          uint8_t slab[0x64]{};
          if (ReadMem(obj, slab, sizeof(slab))) {
            Entity e;
            e.id = id;
            e.address = obj;
            std::memcpy(&e.tag, slab, sizeof(e.tag));
            std::memcpy(e.pos, slab + kEntityPosition, sizeof(e.pos));
            if (rosesp_logic::IsEntityWorldPosValid(e.pos)) {
              std::memcpy(e.vel, slab + kEntityVelocity, sizeof(e.vel));
              if (std::isfinite(e.vel[0]) && std::isfinite(e.vel[1]) &&
                  std::isfinite(e.vel[2])) {
                e.speed = std::sqrt(e.vel[0] * e.vel[0] + e.vel[1] * e.vel[1] +
                                    e.vel[2] * e.vel[2]);
                if (!std::isfinite(e.speed) || e.speed > 1.0e5f)
                  e.speed = 0.0f;
              }
              std::memcpy(&e.yaw, slab + kEntityYaw, sizeof(e.yaw));
              if (!std::isfinite(e.yaw))
                e.yaw = 0.0f;
              std::memcpy(&e.pitch, slab + kEntityPitch, sizeof(e.pitch));
              if (!std::isfinite(e.pitch))
                e.pitch = 0.0f;
              std::memcpy(&e.type, slab + kEntityType, sizeof(e.type));
              std::memcpy(&e.flagA, slab + kEntityFlagA, sizeof(e.flagA));
              std::memcpy(&e.flagB, slab + kEntityFlagB, sizeof(e.flagB));

              uint64_t descriptor = 0;
              std::memcpy(&descriptor, slab + kEntityResource,
                          sizeof(descriptor));
              if (PlausiblePointer(descriptor))
                e.model = ReadModelName(descriptor);

              // LandCar, LandMotor, LandExpress, etc. are vehicles.
              // Dts* and known world/marker archetypes are scenery/non-player
              // entities; mon* (monWing) and players are characters.
              if (e.model.rfind("Land", 0) == 0)
                e.isVehicle = true;
              else if (e.model.rfind("Dts", 0) == 0 ||
                       e.model == "AutoRoyaleProp" ||
                       e.model == "LinePropBase" ||
                       e.model == "ChallengeSpace" || e.model == "isplay" ||
                       e.model == "lPointRe" || e.model == "ammate" ||
                       e.model == "ClientTeammate" || e.model == "Plane" ||
                       e.model == "Entity" || e.model == "eloapN" ||
                       e.model == "?PayC" || e.model == "oOperation")
                e.isProp = true;

              if (e.isProp) {
                if (e.id != 0 && rosesp_logic::IsLootArchetypeModel(e.model)) {
                  LootCacheEntry &le = g_lootCache[e.id];
                  le.objVa = obj;
                  le.slotPtr = slotPtr;
                  std::memcpy(le.pos, e.pos, sizeof(le.pos));
                  le.model = e.model;
                  le.isAirdrop = rosesp_logic::IsAirdropOrCrateModel(e.model);
                  le.lastSeen = nowMs;
                  const float dx = e.pos[0] - cam.eye[0];
                  const float dy = e.pos[1] - cam.eye[1];
                  const float dz = e.pos[2] - cam.eye[2];
                  const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                  if (wantLoot) {
                    const float resolveLimit =
                        le.isAirdrop ? airdropMaxDist : (effLootDist + 200.0f);
                    if (dist <= resolveLimit &&
                        lootResolvedThisFrame < kMaxLootResolvePerFrame) {
                      ReadLootEntityDict(e.id, obj, le, nowMs);
                      ++lootResolvedThisFrame;
                    }
                    const float drawLimit =
                        le.isAirdrop ? airdropMaxDist : effLootDist;
                    if (dist <= drawLimit)
                      out.loot.push_back(MakeLootItem(e.id, le, dist));
                  }
                  if (next == node)
                    break;
                  node = next;
                  continue;
                }
                if (e.id != 0 && g_propIdCache.size() < 16384)
                  g_propIdCache[e.id] = slotPtr;
              } else {
                // The character's own height, straight off the entity.
                // Accept 2..40 so prone/crouch postures are preserved
                // instead of falling back to standing height.
                ReadMem(obj + kEntityHeight, &e.bodyHeight,
                        sizeof(e.bodyHeight));
                if (!(e.bodyHeight >= 2.0f && e.bodyHeight <= 40.0f))
                  e.bodyHeight = 0.0f;
              }

              // Names, cheapest source first: a handle already paired
              // to this id, then the entity's own page, then the
              // background sweep, and the Python __dict__ nickname /
              // health fields for character entities. Friendly is
              // resolved here, once, so the box, the radar, the
              // aimbot, the triggerbot and the silent aim all read
              // the same answer.
              if (!e.isProp && !e.isVehicle)
                ProbeEntityName(e.id, obj);
              if (!e.isProp) {
                ULONGLONG &lastWalk = g_pyStateMs[e.id];
                if (lastWalk == 0 || nowMs - lastWalk >= kPyStateRefreshMs) {
                  ReadEntityPyState(e.id, obj, e, e.isVehicle);
                  lastWalk = nowMs;
                  StorePyState(e.id, e);
                } else {
                  LoadPyState(e.id, e);
                }
              }
              if (!e.isVehicle && !e.isProp) {
                const std::string resolved = LookupPlayerName(e.id);
                if (!resolved.empty())
                  e.name = resolved;
                if (wantWeapon)
                  ResolveEntityHeldWeapon(e, nowMs);
              }
              e.friendly = IsFriendName(e.name) || IsManualFriend(e.id) ||
                           IsAutoTeammate(e.id);
              const float dx = e.pos[0] - cam.eye[0];
              const float dy = e.pos[1] - cam.eye[1];
              const float dz = e.pos[2] - cam.eye[2];
              e.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
              if (!e.isProp && !e.isVehicle && e.meshObjVa != 0) {
                if (wantVisModels && e.cppModelVa != 0 &&
                    !g_visibleModels.empty()) {
                  e.inSight = (g_visibleModels.count(e.cppModelVa) > 0);
                }
              }
              out.items.push_back(e);
            }
          }
        }
      }
    }

    if (next == node)
      break;
    node = next;
  }

  std::sort(
      out.items.begin(), out.items.end(),
      [](const Entity &a, const Entity &b) { return a.distance < b.distance; });
  std::sort(out.loot.begin(), out.loot.end(),
            [](const LootItem &a, const LootItem &b) {
              return a.distance < b.distance;
            });

  // Skeleton reads, budgeted and rotated.
  //
  // The walk above finds entities; this pass decides which poses get re-read. It
  // runs after the distance sort so the nearest bodies win the budget, and the
  // cursor carries over between frames so a player outside the budget is still
  // refreshed on the next frame instead of starving. A pose that misses its turn
  // keeps its age and is retired by SyncFreshEntityPositions once it passes
  // kSkelPoseMaxAgeMs — no skeleton is better than a skeleton left behind.
  if (wantSkeletons) {
    static size_t cursor = 0;
    const int budget =
        skelBudget > 0
            ? skelBudget
            : static_cast<int>(out.items.size()); // caller did not set one: read all
    size_t idx = out.items.empty() ? 0 : (cursor % out.items.size());
    int read = 0;
    const size_t total = out.items.size();
    for (size_t n = 0; n < total && read < budget; ++n) {
      Entity &e = out.items[idx];
      if (!e.isProp && !e.isVehicle && !e.deadInGame && !e.synthetic &&
          e.meshObjVa != 0 && e.distance <= maxSkelDist) {
        ReadEntitySkeleton(e);
        ++read;
      }
      idx = (idx + 1) % total;
    }
    cursor = idx;
  }

  return true;
}

// ---------------------------------------------------------------------------
// Character classifier
//
// The class tag at entity+0x00 was used here for a long time and it is dead.
// On one 40-second capture it took ten distinct values in sequence (0x96 to
// 0x9F) on the local player alone. It is a counter, not a type. Every grouping
// that relied on it was coincidence.
//
// Two signals survived measurement, and they cover each other's gap:
//
//   yaw     entity+0x44. A character controller owns a facing. A prop
//           instantiated from a prefab keeps the prefab's rotation, which for
//           the scenery in this game is exactly 0.0. Across four captures -
//           3, 35, 145 and 140 entities - every entity that ever moved had a
//           non-zero yaw, and no entity with yaw 0.0 ever moved. The one
//           archetype that does carry a non-zero pitch with a zero yaw is the
//           prefab group (a dozen copies of yaw 0, pitch 0.343612), which is
//           why the test is on yaw alone and not on either component.
//
//   travel  cumulative |pos - last_pos|. Covers the one case yaw cannot: a
//           player aimed exactly due north reads yaw 0.0, the same as a crate.
//           Once they move a centimetre the travel term catches them.
//
// entity+0x28 is NOT a velocity. It read 46-101 on players and 0.00 on props in
// one capture, but a later run showed two entities holding 101.0 there for
// fifteen seconds without moving. It is a per-entity constant.
//
// Sticky per entity id, so a player seen moving keeps their box while they
// stand still to shoot.
// ---------------------------------------------------------------------------

// Travel is measured as NET displacement from an anchor, not as a cumulative
// sum of per-frame steps. The cumulative version was quietly useless twice
// over. First a settle jump: an entity streams in at a placeholder position and
// its real position resolves a frame or two later, so the first delta is worth
// ~20 units for free - a 489-sample capture had a median travel of 20.7 and a
// maximum of 25.6, with props frozen at exactly 20.4. Second, per-frame jitter:
// at 125 fps a 0.05-unit wobble accumulates to 60 units in ten seconds, so even
// with the settle window skipped every entity still crossed a 60-unit bar.
// Net displacement from a one-second anchor is immune to both - a wobbling prop
// returns to where it started, a walking player does not.
constexpr float kTravelThreshold = 15.0f; // world units (~2.2 m) in 1 s
constexpr ULONGLONG kAnchorMs = 1000;
constexpr ULONGLONG kSettleMs = 1500;
constexpr float kYawThreshold = 1.0e-4f; // radians; 0.006 degrees
constexpr float kHalfPi = 1.57079633f;
// A prefab is authored facing a cardinal direction, so its yaw lands on a
// multiple of pi/2 exactly: 0, pi/2, pi, 3pi/2. A live capture showed an object
// reading +3.1416 - exactly pi - which yaw != 0 alone happily accepted. A
// player's facing is continuous and never sits on an axis.
constexpr float kAxisTolerance = 2.0e-3f; // radians; 0.11 degrees

bool YawIsPlayerLike(float yaw) {
  const float a = std::fabs(yaw);
  if (a <= kYawThreshold)
    return false;
  const float m = std::fmod(a, kHalfPi);
  if (m < kAxisTolerance || (kHalfPi - m) < kAxisTolerance)
    return false;
  return true;
}

struct Track {
  float last[3]{};
  float anchor[3]{};      // position at the last anchor tick
  float lastLivePos[3]{}; // last position that actually moved (>0.25u)
  float lastLiveYaw = 0.0f;
  float travel = 0.0f; // net displacement since the anchor, world units
  float yaw = 0.0f;    // last observed facing, for id-only lookups
  ULONGLONG firstSeen = 0;
  ULONGLONG lastSeen = 0;
  ULONGLONG anchorTime = 0;
  ULONGLONG lastPosChangeMs = 0;
  ULONGLONG lastYawChangeMs = 0;
  int mountLock = 0; // consecutive frames spent inside the local player
  bool moved = false;
  bool mounted = false; // this is the vehicle the local player is riding
};

std::unordered_map<uint32_t, Track> g_tracks;

// How many entities the classifier currently believes are characters. Zero
// means it has nothing to filter on yet, which is the only situation where
// drawing every entity beats drawing none: an empty screen at match start is
// indistinguishable from a broken overlay.
int g_characterCount = 0;

// A vehicle you are sitting on moves with you, carries a facing, and passes
// every test a character passes - so it draws a box on your own head. Matching
// its per-frame displacement against yours was the first attempt and it fails
// exactly when it matters: a parked bike has no displacement to match. What
// does hold in every state is that it is *inside you* - the seat and the
// vehicle origin are the same point, and collision keeps every other character
// further away than that. Sustained proximity is the test.
constexpr float kMountRadius =
    14.0f; // world units, ~1.4 m (covers high-speed interpolation)
constexpr int kMountLockFrames = 60; // ~0.5 s at the render tick

// How close a character has to be to a vehicle body to be riding it. Collision
// keeps every standing character further away than this, so co-location is a
// rider whatever the record says about his facing or his model name.
//
// Horizontal and vertical are separate because the vehicle origin is the ground
// contact point and the seat is above it: on a truck the driver sits more than
// two metres up, which a single sphere would reject.
constexpr float kRiderRadius = 30.0f; // horizontal, ~3.0 m
constexpr float kRiderUp = 60.0f;     // vertical, ~6 m
// A vehicle that has not moved or turned for this long is assumed parked.
constexpr ULONGLONG kRiderHoldMs = 5000;

// The entity's own +0x1A4 height is the cleanest class signal in the whole
// record: a character is 20 units standing and 14 crouched, and nothing else in
// the world carries those numbers. Scenery reads 15, vehicles read 15, and a
// body that has not streamed in yet reads 0.
//
// Zero means "not read", not "not a character", so it passes.
bool IsCharacterHeight(float h) {
  return rosesp_logic::IsCharacterHeightOrUnread(h);
}

bool HasPlayerDictEvidence(const Entity &e) {
  return e.hasHealth || e.pose >= 0 || e.meshObjVa != 0 ||
         e.vehicleEntId != 0 || !e.name.empty();
}

bool LooksLikeCharacter(const Entity &e) {
  auto it = g_tracks.find(e.id);
  rosesp_logic::CharacterClassInput in;
  in.synthetic = e.synthetic;
  in.isVehicle = e.isVehicle;
  in.isProp = e.isProp;
  in.riding = e.riding;
  in.isMonModel = (e.model.rfind("mon", 0) == 0);
  in.hasPlayerDictState = HasPlayerDictEvidence(e);
  in.bodyHeight = e.bodyHeight;
  in.mounted = (it != g_tracks.end() && it->second.mounted);
  in.yawPlayerLike = YawIsPlayerLike(e.yaw);
  in.moved = (it != g_tracks.end() && it->second.moved);
  return rosesp_logic::ClassifyCharacterEntity(in);
}

void UpdateClassifier(EntityList &entities, uint32_t localId) {
  const ULONGLONG now = GetTickCount64();

  // The local player's position and linked vehicle, needed before the loop so
  // every candidate can be measured against it.
  float localPos[3] = {0.0f, 0.0f, 0.0f};
  uint32_t localVehId = 0;
  bool haveLocal = false;
  if (localId) {
    for (const auto &e : entities.items) {
      if (e.id != localId)
        continue;
      std::memcpy(localPos, e.pos, sizeof(localPos));
      localVehId = e.vehicleEntId;
      haveLocal = true;
      break;
    }
  }

  for (auto &e : entities.items) {
    auto it = g_tracks.find(e.id);
    if (it == g_tracks.end()) {
      Track t;
      std::memcpy(t.last, e.pos, sizeof(t.last));
      std::memcpy(t.anchor, e.pos, sizeof(t.anchor));
      std::memcpy(t.lastLivePos, e.pos, sizeof(t.lastLivePos));
      t.yaw = e.yaw;
      t.lastLiveYaw = e.yaw;
      t.firstSeen = now;
      t.lastSeen = now;
      t.anchorTime = now;
      // Pre-age distant unrendered / skybox entities so frozen ROS Reborn 2.0
      // out-of-AOI ghosts never flash on screen; real moving players update
      // lastPosChangeMs immediately on the next frame.
      const bool suspiciousFar =
          (!e.hasSkeleton && e.distance > 6200.0f) ||
          (haveLocal && (e.pos[1] - localPos[1]) > 1200.0f &&
           e.distance > 5200.0f);
      const ULONGLONG initMs =
          (suspiciousFar && now > 2000) ? (now - 2000) : now;
      t.lastPosChangeMs = initMs;
      t.lastYawChangeMs = initMs;
      it = g_tracks.emplace(e.id, t).first;
    } else {
      Track &t = it->second;
      t.yaw = e.yaw;
      t.lastSeen = now;

      const float ldx = e.pos[0] - t.lastLivePos[0];
      const float ldy = e.pos[1] - t.lastLivePos[1];
      const float ldz = e.pos[2] - t.lastLivePos[2];
      if (ldx * ldx + ldy * ldy + ldz * ldz > 0.25f * 0.25f) {
        std::memcpy(t.lastLivePos, e.pos, sizeof(t.lastLivePos));
        t.lastPosChangeMs = now;
      }
      float ldyaw = std::fabs(e.yaw - t.lastLiveYaw);
      if (ldyaw > 3.14159265f)
        ldyaw = std::fabs(ldyaw - 6.28318531f);
      if (ldyaw > 0.005f) {
        t.lastLiveYaw = e.yaw;
        t.lastYawChangeMs = now;
      }

      // Skip the settle window: an entity streams in at a placeholder position
      // and its real one resolves a moment later.
      if (now - t.firstSeen >= kSettleMs) {
        if (now - t.anchorTime >= kAnchorMs) {
          const float ax = e.pos[0] - t.anchor[0];
          const float ay = e.pos[1] - t.anchor[1];
          const float az = e.pos[2] - t.anchor[2];
          t.travel = std::sqrt(ax * ax + ay * ay + az * az);
          if (t.travel > kTravelThreshold)
            t.moved = true;
          std::memcpy(t.anchor, e.pos, sizeof(t.anchor));
          t.anchorTime = now;
        }

        // Riding detection: explicit Python vehicle link, driverID, or
        // sustained co-location with the local player.
        if (haveLocal && e.id != localId) {
          const bool directMount =
              e.isVehicle && ((localVehId != 0 && e.id == localVehId) ||
                              e.driverId == localId);
          if (directMount) {
            t.mountLock = kMountLockFrames;
            t.mounted = true;
          } else {
            const float tx = e.pos[0] - localPos[0];
            const float ty = e.pos[1] - localPos[1];
            const float tz = e.pos[2] - localPos[2];
            const float toLocal = std::sqrt(tx * tx + ty * ty + tz * tz);
            if (toLocal < kMountRadius) {
              if (t.mountLock < kMountLockFrames)
                ++t.mountLock;
            } else {
              t.mountLock = 0;
            }
            t.mounted = t.mountLock >= kMountLockFrames;
          }
        } else {
          t.mountLock = 0;
          t.mounted = false;
        }
      }
      std::memcpy(t.last, e.pos, sizeof(t.last));
    }

    e.staleGhost = false;
    if (!e.isVehicle && !e.isProp && (!localId || e.id != localId)) {
      const Track &tr = it->second;
      rosesp_logic::StaleAoiInput stIn;
      stIn.distance = e.distance;
      stIn.altAboveLocal = haveLocal ? (e.pos[1] - localPos[1]) : 0.0f;
      stIn.hasLocalPos = haveLocal;
      stIn.hasSkeleton = e.hasSkeleton;
      stIn.inSight = e.inSight;
      stIn.explicitOutOfAoi = e.outOfAoi;
      stIn.ridingOrSynthetic = e.riding || e.synthetic;
      stIn.posFrozenMs =
          (now >= tr.lastPosChangeMs) ? (now - tr.lastPosChangeMs) : 0;
      stIn.yawFrozenMs =
          (now >= tr.lastYawChangeMs) ? (now - tr.lastYawChangeMs) : 0;
      e.staleGhost = rosesp_logic::IsStaleAoiGhost(stIn);
    }
  }

  g_characterCount = 0;
  for (const auto &e : entities.items)
    if (LooksLikeCharacter(e))
      ++g_characterCount;

  // Forget anything that has not been seen for a while, so a map change does
  // not leave the previous world's roster in place.
  for (auto it = g_tracks.begin(); it != g_tracks.end();) {
    if (now - it->second.lastSeen > 30000)
      it = g_tracks.erase(it);
    else
      ++it;
  }
}

bool IsCharacter(const Entity &e, uint32_t localId) {
  if (localId && e.id == localId)
    return true;
  return LooksLikeCharacter(e);
}

// ---------------------------------------------------------------------------
// Overlay
// ---------------------------------------------------------------------------

struct WindowSearch {
  DWORD pid = 0;
  HWND best = nullptr;
  LONG area = 0;
};

BOOL CALLBACK FindGameWindow(HWND hwnd, LPARAM lp) {
  auto *ws = reinterpret_cast<WindowSearch *>(lp);
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid != ws->pid || !IsWindowVisible(hwnd))
    return TRUE;

  RECT r{};
  if (!GetClientRect(hwnd, &r))
    return TRUE;
  const LONG w = r.right - r.left, h = r.bottom - r.top;
  if (w <= 0 || h <= 0)
    return TRUE;
  if (w * h > ws->area) {
    ws->area = w * h;
    ws->best = hwnd;
  }
  return TRUE;
}

// The overlay renders through Direct3D 11 + DirectComposition (premultiplied
// alpha flip-model swapchain in a WS_EX_NOREDIRECTIONBITMAP window) so Dear
// ImGui gets true per-pixel alpha without color-key punch-through artifacts.
// If DirectComposition cannot initialize, it falls back cleanly to a layered
// color-keyed swapchain.
struct Overlay {
  HWND hwnd = nullptr;
  HINSTANCE instance = nullptr;
  ID3D11Device *device = nullptr;
  ID3D11DeviceContext *ctx = nullptr;
  IDXGISwapChain1 *swap = nullptr;
  ID3D11RenderTargetView *rtv = nullptr;
  ID3D11ShaderResourceView *logoSrv = nullptr;
  ID3D11ShaderResourceView *wordmarkSrv = nullptr;
  IDCompositionDevice *dcompDevice = nullptr;
  IDCompositionTarget *dcompTarget = nullptr;
  IDCompositionVisual *dcompVisual = nullptr;
  int width = 0;
  int height = 0;
  bool useDComp = false;
  bool imgui = false;
};

constexpr wchar_t kOverlayClass[] = L"SolisOverlay";

// The menu is the only thing that ever needs the mouse, so the window is
// click-through and unfocusable until it opens.
bool g_menuOpen = true;
float g_menuAnim = 0.0f;

// ---------------------------------------------------------------------------
// Who is signed in
//
// The rail card prints the Discord tag the key was claimed with and the licence
// counting down beside it. Both arrive on /api/check, which the heartbeat thread
// polls, so the copies live behind a mutex: the render thread reads them every
// frame and the heartbeat writes them every interval. Empty holder means no
// session yet, and the card falls back to the process name.
// ---------------------------------------------------------------------------
std::mutex g_authMetaMtx;
std::string g_authHolder;
int64_t g_authExpiry = 0;
int64_t g_authSkew = 0;

struct AuthMeta {
  std::string holder;
  int64_t expiry;
  int64_t skew;
};

AuthMeta ReadAuthMeta() {
  std::lock_guard<std::mutex> lk(g_authMetaMtx);
  return AuthMeta{g_authHolder, g_authExpiry, g_authSkew};
}


// ---------------------------------------------------------------------------
// Aim key binding
//
// The old control was a raw VK slider, which meant knowing that 0x05 is mouse 4
// and 0x02 is the right button. This arms a capture instead: click bind, press
// whatever you want, and the overlay reads it out of the keyboard state. The
// armed flag is one-shot UI state, so it lives here rather than in Settings -
// nothing about it should survive a save.
// ---------------------------------------------------------------------------

bool g_bindArmed = false;
int g_bindTarget =
    0; // 0 = aim key, 3 = friend key, 5 = radar zoom, 6 = bone cycle
bool g_bindRelease = false; // swallow the click that armed the capture
bool g_bindDown[256] = {};  // keys already held when the capture armed
int g_bindCapturedVk = 0;   // captured directly via WM_KEYDOWN / WM_SYSKEYDOWN

void ArmKeyBind(int target) {
  g_bindTarget = target;
  g_bindArmed = true;
  g_bindRelease = true;
  g_bindCapturedVk = 0;
  // Drain stale 0x0001 toggle latches and snapshot keys already held so an
  // earlier keypress or held modifier cannot bind itself accidentally.
  for (int vk = 0; vk < 256; ++vk)
    g_bindDown[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool IsBindKeyDown(int vk) {
  if (vk <= 0 || vk >= 255)
    return false;
  if (vk == VK_SHIFT) {
    return ((GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_LSHIFT) |
             GetAsyncKeyState(VK_RSHIFT)) &
            0x8000) != 0;
  }
  if (vk == VK_CONTROL) {
    return ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_LCONTROL) |
             GetAsyncKeyState(VK_RCONTROL)) &
            0x8000) != 0;
  }
  if (vk == VK_MENU) {
    return ((GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_LMENU) |
             GetAsyncKeyState(VK_RMENU)) &
            0x8000) != 0;
  }
  return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

const char *KeyName(int vk) {
  switch (vk) {
  case 0x00:
    return "none";
  case VK_LBUTTON:
    return "left mouse";
  case VK_RBUTTON:
    return "right mouse";
  case VK_MBUTTON:
    return "middle mouse";
  case VK_XBUTTON1:
    return "mouse 4";
  case VK_XBUTTON2:
    return "mouse 5";
  case VK_BACK:
    return "backspace";
  case VK_TAB:
    return "tab";
  case VK_RETURN:
    return "enter";
  case VK_SHIFT:
    return "shift";
  case VK_CONTROL:
    return "ctrl";
  case VK_MENU:
    return "alt";
  case VK_LSHIFT:
    return "left shift";
  case VK_RSHIFT:
    return "right shift";
  case VK_LCONTROL:
    return "left ctrl";
  case VK_RCONTROL:
    return "right ctrl";
  case VK_LMENU:
    return "left alt";
  case VK_RMENU:
    return "right alt";
  case VK_SPACE:
    return "space";
  case VK_CAPITAL:
    return "caps lock";
  case VK_INSERT:
    return "insert";
  case VK_DELETE:
    return "delete";
  case VK_HOME:
    return "home";
  case VK_END:
    return "end";
  case VK_PRIOR:
    return "page up";
  case VK_NEXT:
    return "page down";
  case VK_LEFT:
    return "left";
  case VK_RIGHT:
    return "right";
  case VK_UP:
    return "up";
  case VK_DOWN:
    return "down";
  case VK_OEM_1:
    return ";";
  case VK_OEM_PLUS:
    return "=";
  case VK_OEM_COMMA:
    return ",";
  case VK_OEM_MINUS:
    return "-";
  case VK_OEM_PERIOD:
    return ".";
  case VK_OEM_2:
    return "/";
  case VK_OEM_3:
    return "`";
  case VK_OEM_4:
    return "[";
  case VK_OEM_5:
    return "\\";
  case VK_OEM_6:
    return "]";
  case VK_OEM_7:
    return "'";
  default:
    break;
  }
  // One static buffer: every caller uses the string before calling again.
  static char buf[32];
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
    std::snprintf(buf, sizeof(buf), "%c", static_cast<char>(vk));
  else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
    std::snprintf(buf, sizeof(buf), "num %d", vk - VK_NUMPAD0);
  else if (vk >= VK_F1 && vk <= VK_F24)
    std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
  else
    std::snprintf(buf, sizeof(buf), "vk 0x%02X", vk);
  return buf;
}

// Called once per frame. Returns the VK that was pressed, or 0 if nothing was.
// Supports both WM_KEYDOWN character/keyboard captures and GetAsyncKeyState
// polling for mouse buttons and keys pressed while the game has focus.
int PollAimKeyBind() {
  if (!g_bindArmed)
    return 0;

  // The mouse button that armed the capture is still held on the first
  // frames. Waiting for it to come up is what stops the bind button from
  // binding itself.
  if (g_bindRelease) {
    if (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
      return 0;
    g_bindRelease = false;
    g_bindDown[VK_LBUTTON] = false;
    g_bindCapturedVk = 0;
  }

  if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
    g_bindArmed = false;
    g_bindCapturedVk = 0;
    return 0;
  }

  // Prefer direct WM_KEYDOWN / WM_SYSKEYDOWN capture so quick character taps
  // (A-Z, 0-9, punctuation, etc.) never drop between frames at 60 FPS.
  if (g_bindCapturedVk != 0) {
    const int vk = rosesp_logic::NormalizeBindVirtualKey(g_bindCapturedVk);
    g_bindCapturedVk = 0;
    if (vk != 0) {
      g_bindArmed = false;
      return vk;
    }
  }

  // Check specific left/right modifiers before generic VK_SHIFT/CONTROL/MENU.
  static const int kSpecificMods[] = {VK_LSHIFT,   VK_RSHIFT, VK_LCONTROL,
                                      VK_RCONTROL, VK_LMENU,  VK_RMENU};
  for (int vk : kSpecificMods) {
    const SHORT st = GetAsyncKeyState(vk);
    if (g_bindDown[vk]) {
      if ((st & 0x8000) == 0)
        g_bindDown[vk] = false;
      continue;
    }
    if ((st & 0x8001) != 0) {
      g_bindArmed = false;
      return vk;
    }
  }

  for (int vk = 1; vk < 255; ++vk) {
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU)
      continue; // handled above via specific left/right modifier VKs
    const int normVk = rosesp_logic::NormalizeBindVirtualKey(vk);
    if (normVk == 0)
      continue;
    const SHORT st = GetAsyncKeyState(vk);
    if (g_bindDown[vk]) {
      if ((st & 0x8000) == 0)
        g_bindDown[vk] = false;
      continue;
    }
    if ((st & 0x8001) != 0) {
      g_bindArmed = false;
      return normVk;
    }
  }
  return 0;
}

void ReleaseTarget(Overlay &ov) {
  if (ov.rtv) {
    ov.rtv->Release();
    ov.rtv = nullptr;
  }
}

bool CreateDevice(Overlay &ov) {
  static const D3D_FEATURE_LEVEL want[] = {
      D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
  const HRESULT hr =
      D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, want,
                        static_cast<UINT>(sizeof(want) / sizeof(want[0])),
                        D3D11_SDK_VERSION, &ov.device, &got, &ov.ctx);
  return SUCCEEDED(hr) && ov.device && ov.ctx;
}

bool CreateComposition(Overlay &ov) {
  IDXGIDevice *dxgiDevice = nullptr;
  if (FAILED(ov.device->QueryInterface(
          __uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgiDevice))) ||
      !dxgiDevice)
    return false;

  HRESULT hr =
      DCompositionCreateDevice(dxgiDevice, __uuidof(IDCompositionDevice),
                               reinterpret_cast<void **>(&ov.dcompDevice));
  dxgiDevice->Release();
  if (FAILED(hr) || !ov.dcompDevice)
    return false;

  if (FAILED(ov.dcompDevice->CreateTargetForHwnd(ov.hwnd, TRUE,
                                                 &ov.dcompTarget)) ||
      !ov.dcompTarget)
    return false;
  if (FAILED(ov.dcompDevice->CreateVisual(&ov.dcompVisual)) || !ov.dcompVisual)
    return false;
  if (FAILED(ov.dcompTarget->SetRoot(ov.dcompVisual)))
    return false;
  return SUCCEEDED(ov.dcompDevice->Commit());
}

void ReleaseComposition(Overlay &ov) {
  if (ov.dcompVisual) {
    ov.dcompVisual->Release();
    ov.dcompVisual = nullptr;
  }
  if (ov.dcompTarget) {
    ov.dcompTarget->Release();
    ov.dcompTarget = nullptr;
  }
  if (ov.dcompDevice) {
    ov.dcompDevice->Release();
    ov.dcompDevice = nullptr;
  }
}

bool CreateTarget(Overlay &ov, int width, int height) {
  if (width <= 0 || height <= 0)
    return false;
  if (ov.swap && ov.rtv && ov.width == width && ov.height == height)
    return true;

  ReleaseTarget(ov);

  if (ov.swap) {
    const HRESULT rhr = ov.swap->ResizeBuffers(0, static_cast<UINT>(width),
                                               static_cast<UINT>(height),
                                               DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(rhr))
      return false;
  } else {
    IDXGIDevice *dxgiDevice = nullptr;
    if (FAILED(ov.device->QueryInterface(
            __uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgiDevice))))
      return false;
    IDXGIAdapter *adapter = nullptr;
    dxgiDevice->GetAdapter(&adapter);
    IDXGIFactory2 *factory = nullptr;
    if (adapter)
      adapter->GetParent(__uuidof(IDXGIFactory2),
                         reinterpret_cast<void **>(&factory));

    bool ok = false;
    if (factory) {
      DXGI_SWAP_CHAIN_DESC1 sd{};
      sd.Width = static_cast<UINT>(width);
      sd.Height = static_cast<UINT>(height);
      sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      sd.SampleDesc.Count = 1;
      sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      if (ov.useDComp) {
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        ok = SUCCEEDED(factory->CreateSwapChainForComposition(
            ov.device, &sd, nullptr, &ov.swap));
        if (ok && ov.dcompVisual && ov.dcompDevice) {
          ok = SUCCEEDED(ov.dcompVisual->SetContent(ov.swap)) &&
               SUCCEEDED(ov.dcompDevice->Commit());
        }
      } else {
        sd.BufferCount = 1;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        ok = SUCCEEDED(factory->CreateSwapChainForHwnd(
            ov.device, ov.hwnd, &sd, nullptr, nullptr, &ov.swap));
      }
      factory->Release();
    }
    if (adapter)
      adapter->Release();
    if (dxgiDevice)
      dxgiDevice->Release();
    if (!ok)
      return false;
  }

  ID3D11Texture2D *back = nullptr;
  if (FAILED(ov.swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                reinterpret_cast<void **>(&back))) ||
      !back)
    return false;
  const HRESULT hr = ov.device->CreateRenderTargetView(back, nullptr, &ov.rtv);
  back->Release();
  if (FAILED(hr))
    return false;

  ov.width = width;
  ov.height = height;
  return true;
}

void DestroySurface(Overlay &ov) {
  nl::g_gui.logo_tex = 0;
  if (ov.logoSrv) {
    ov.logoSrv->Release();
    ov.logoSrv = nullptr;
  }
  nl::g_gui.wordmark_tex = 0;
  nl::g_gui.wordmark_aspect = 0.0f;
  if (ov.wordmarkSrv) {
    ov.wordmarkSrv->Release();
    ov.wordmarkSrv = nullptr;
  }
  if (ov.imgui) {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    ov.imgui = false;
  }
  ReleaseTarget(ov);
  ReleaseComposition(ov);
  if (ov.swap) {
    ov.swap->Release();
    ov.swap = nullptr;
  }
  if (ov.ctx) {
    ov.ctx->Release();
    ov.ctx = nullptr;
  }
  if (ov.device) {
    ov.device->Release();
    ov.device = nullptr;
  }
  ov.width = 0;
  ov.height = 0;
}

bool InitOverlayImGui(Overlay &ov);

bool RecreateOverlayDevice(Overlay &ov) {
  if (!ov.hwnd)
    return false;
  nl::g_gui.logo_tex = 0;
  if (ov.logoSrv) {
    ov.logoSrv->Release();
    ov.logoSrv = nullptr;
  }
  nl::g_gui.wordmark_tex = 0;
  nl::g_gui.wordmark_aspect = 0.0f;
  if (ov.wordmarkSrv) {
    ov.wordmarkSrv->Release();
    ov.wordmarkSrv = nullptr;
  }
  if (ov.imgui) {
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    ov.imgui = false;
  }
  ReleaseTarget(ov);
  ReleaseComposition(ov);
  if (ov.swap) {
    ov.swap->Release();
    ov.swap = nullptr;
  }
  if (ov.ctx) {
    ov.ctx->Release();
    ov.ctx = nullptr;
  }
  if (ov.device) {
    ov.device->Release();
    ov.device = nullptr;
  }
  ov.width = 0;
  ov.height = 0;

  if (!CreateDevice(ov))
    return false;
  if (ov.useDComp && !CreateComposition(ov)) {
    ReleaseComposition(ov);
    ov.useDComp = false;
  }
  return InitOverlayImGui(ov);
}

// True when the game window, or any window owned by the same process, has
// focus. Checking the exact HWND alone is not enough: the engine creates and
// focuses child windows of its own while the top-level one stays the parent.
bool IsGameForeground(HWND game) {
  HWND fg = GetForegroundWindow();
  if (!fg)
    return false;
  if (fg == game)
    return true;

  DWORD fgPid = 0, gamePid = 0;
  GetWindowThreadProcessId(fg, &fgPid);
  GetWindowThreadProcessId(game, &gamePid);
  return fgPid && fgPid == gamePid;
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_bindArmed && !g_bindRelease &&
      (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
    int vk = static_cast<int>(wp);
    if (vk == VK_ESCAPE) {
      g_bindArmed = false;
      g_bindCapturedVk = 0;
      return 1;
    }
    if (vk == VK_SHIFT) {
      const UINT sc = static_cast<UINT>((lp >> 16) & 0xFF);
      vk = static_cast<int>(MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX));
      if (vk != VK_LSHIFT && vk != VK_RSHIFT)
        vk = VK_LSHIFT;
    } else if (vk == VK_CONTROL) {
      vk = (lp & (1ll << 24)) ? VK_RCONTROL : VK_LCONTROL;
    } else if (vk == VK_MENU) {
      vk = (lp & (1ll << 24)) ? VK_RMENU : VK_LMENU;
    }
    const int norm = rosesp_logic::NormalizeBindVirtualKey(vk);
    if (norm != 0) {
      g_bindCapturedVk = norm;
      return 1;
    }
  }

  if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
    return 1;

  switch (msg) {
  case WM_NCHITTEST:
    // Click-through while the menu is shut, a normal client area while it
    // is open. Anything else and either the game loses clicks or the menu
    // cannot receive them.
    return g_menuOpen ? HTCLIENT : HTTRANSPARENT;
  case WM_ERASEBKGND:
    return 1;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

ImFont *g_espFont = nullptr;

bool InitOverlayImGui(Overlay &ov) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr; // the config lives in our own file
  io.LogFilename = nullptr;
  ImGui::StyleColorsDark();

  // Load Neverlose UI typography (Museo Sans 500 + FontAwesome icons + Museo
  // Sans 900 brand header), then keep a separate crisp TrueType font for
  // in-world ESP labels so world rendering stays unchanged.
  nl::LoadFonts(io);

  g_espFont = nullptr;
  const char *fontCandidates[] = {
      "C:\\Windows\\Fonts\\seguisb.ttf",
      "C:\\Windows\\Fonts\\segoeui.ttf",
      "C:\\Windows\\Fonts\\arialbd.ttf",
  };
  for (const char *path : fontCandidates) {
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
      ImFontConfig espCfg;
      espCfg.OversampleH = 2;
      espCfg.OversampleV = 2;
      espCfg.PixelSnapH = true;
      g_espFont = io.Fonts->AddFontFromFileTTF(path, 13.5f, &espCfg);
      if (g_espFont)
        break;
    }
  }

  nl::ApplyStyle(ov.useDComp);

  if (!ImGui_ImplWin32_Init(ov.hwnd))
    return false;
  if (!ImGui_ImplDX11_Init(ov.device, ov.ctx))
    return false;
  ov.logoSrv = solis_logo::CreateSRV(ov.device);
  nl::g_gui.logo_tex = reinterpret_cast<ImTextureID>(ov.logoSrv);
  ov.wordmarkSrv = solis_wordmark::CreateSRV(ov.device);
  nl::g_gui.wordmark_tex = reinterpret_cast<ImTextureID>(ov.wordmarkSrv);
  nl::g_gui.wordmark_aspect = solis_wordmark::kAspect;
  ov.imgui = true;
  return true;
}

bool CreateOverlay(Overlay &ov, HINSTANCE instance) {
  ov.instance = instance;
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = OverlayProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kOverlayClass;
  if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    return false;

  // Prefer DirectComposition (WS_EX_NOREDIRECTIONBITMAP) for clean per-pixel
  // premultiplied alpha. WS_EX_LAYERED must be paired with WS_EX_TRANSPARENT
  // (without calling SetLayeredWindowAttributes) so Windows passes mouse input
  // through to the game process beneath while DComp owns the visual surface.
  ov.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP |
                                WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                                WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                            kOverlayClass, L"ros esp", WS_POPUP, 0, 0, 100, 100,
                            nullptr, nullptr, instance, nullptr);
  if (!ov.hwnd)
    return false;
  SetLayeredWindowAttributes(ov.hwnd, 0, 255, LWA_ALPHA);

  if (!CreateDevice(ov))
    return false;

  if (CreateComposition(ov)) {
    ov.useDComp = true;
    std::printf("overlay backend: DirectComposition (premultiplied alpha)\n");
  } else {
    ReleaseComposition(ov);
    DestroyWindow(ov.hwnd);
    ov.hwnd =
        CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                            WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                        kOverlayClass, L"ros esp", WS_POPUP, 0, 0, 100, 100,
                        nullptr, nullptr, instance, nullptr);
    if (!ov.hwnd)
      return false;
    SetLayeredWindowAttributes(ov.hwnd, RGB(0, 0, 0), 255, LWA_COLORKEY);
    ov.useDComp = false;
    std::printf("overlay backend: layered color-key fallback\n");
  }

  return InitOverlayImGui(ov);
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

struct Settings {
  bool enabled = true;
  bool showAll = true;
  bool showHud = false;
  bool drawSelf = false; // your own box; off unless asked for
  bool drawBox = true;
  bool cornerBox = false;    // solid full-outline boxes by default
  float boxFillAlpha = 0.0f; // interior fill disabled (outlines only)
  bool drawLabel = true;     // organized player name badge above box
  bool drawWeapon = false;   // live held weapon tag beside name / above head
  float weaponColor[4] = {1.00f, 0.78f, 0.28f, 1.00f};
  bool drawDistance = true; // clean distance + posture tag below feet
  bool drawHeadDot =
      false; // extra standalone head ring (skeleton already draws head)
  bool drawSkeleton = true; // live animated bone skeleton from world::Model
  float skeletonThickness = 1.6f;
  bool drawSkeletonJoints = false;
  float skeletonColor[4] = {1.00f, 1.00f, 1.00f, 0.92f};
  bool drawHpBar = true;      // vertical health bar on left edge of box
  bool drawHpText = true;     // numeric health text beside the box
  bool drawVehicles = false;  // vehicles are named, not mistaken for players
  bool drawVehicleHp = false; // vehicle HP bar & readout from vehicle __dict__
  bool noGrass = false;       // hide terrain meadow grass (NeoX Meadow)
  bool noBushes = false;      // hide 3D bushes / vegetation (VegMgr/VegSystem)
  bool hideDead = false;      // hide downed / 0 HP player entities
  bool showSquads = false;    // enemy squad tags [S1], [S2]... & minimap rings
  bool squadColorBoxes = false; // color enemy boxes/skeletons by squad palette

  // Looking-at-you highlight (requires live engine in_sight visibility) + view
  // rays
  bool threatAlert = false;
  float threatAngleDeg = 8.0f;   // tight sightline half-angle in degrees
  float threatMaxDist = 1800.0f; // world units (180 m)
  float threatColor[4] = {1.00f, 0.15f, 0.25f, 1.00f};
  bool drawViewRays = false;
  float viewRayLength = 35.0f; // world units (3.5 m)

  // Tactical HUD, active target card, and custom crosshair
  bool showTacticalHud = false;
  bool showTargetCard = false;
  bool drawCrosshair = false;
  float crosshairSize = 7.0f;
  float crosshairGap = 3.0f;
  float crosshairColor[4] = {0.25f, 1.00f, 0.65f, 0.90f};
  // Capsule descriptor sets height per archetype and posture; offset stays
  // automatic so boxes lock onto player feet/head without manual tuning.
  float boxOffset = 0.0f;    // automatic world alignment (always 0 baseline)
  float boxHeight = 20.0f;   // fallback only, used when no capsule is present
  float crouchScale = 0.90f; // visual height scale for crouched 14u capsule
  int maxDistance = 8000;    // world units (800 m)

  // Aimbot. The engine's own yaw/pitch sit on the local entity at +0x44 and
  // +0x48 and the camera follows them, so writing there turns the character
  // and the view together. The target point is a fraction of the target's own
  // height, so the head lands correctly standing or crouched.
  bool aimbot = true;
  bool stickyAim = true; // keep lock on current target while key is held
  int aimKey = 0x05;     // mouse 4; 0 means always on
  float aimFov = 240.0f; // pixels from screen centre
  // Smooth at 0.30 meant the aim only closed 30% of the gap per frame, and
  // with a 90 px cap on top of it a target across the screen took most of a
  // second to reach. Both numbers were tuned for looking smooth on a
  // screenshot and read as "the aimbot is asleep" in a fight.
  float aimSmooth = 0.90f;  // fraction of the remaining distance per frame
  float aimGain = 1.50f;    // mouse counts per pixel of error
  float aimHead = 0.88f;    // fraction of body height, measured from the ground
  float riderHead = 0.76f;  // aim height fraction for vehicle riders (20u box)
  int aimMaxDistance = 800; // world units, 80 m
  bool showFov = true;      // the search radius, drawn where it applies
  float fovColor[4] = {1.00f, 0.35f, 0.35f, 0.85f};
  // Lead. Aim where the target will be, not where he is. If aimProjSpeed > 0,
  // lead time is computed as distance / aimProjSpeed; otherwise aimLead is
  // used. aimGravity adds vertical ballistic drop (uncalibrated per weapon).
  int aimPriority = 0; // 0=Crosshair, 1=Lowest HP, 2=Closest, 3=Threat
  int aimBone = 0;     // 0=Head, 1=Neck, 2=Upper Chest, 3=Stomach, 4=Pelvis,
                       // 5=Nearest Bone, 6=Box Height
  float aimHeadBias = 0.50f; // skull center advance along leaning spine->head
                             // axis (world units)
  int aimBoneKey = VK_F6;    // cycle aim hitbox hotkey (0 = disabled)
  float aimLead = 0.00f;
  float aimProjSpeed = 0.0f; // world units/s (0 = use manual aimLead)
  float aimGravity = 0.0f;   // world units/s^2 (0 = off, uncalibrated)
  float aimDeadzone = 1.5f;  // pixel deadzone near target center (anti-shake)
  bool aimZoomComp = true;   // scale gain down automatically when scoped

  // Radar. A top-down picture of the same entity list the boxes come from,
  // rotated so the camera's forward points up. Every dot is a position that
  // was read this frame, so the radar and the boxes cannot disagree.
  bool showRadar = false;
  float radarRange = 600.0f; // world units, 60 m
  float radarSize = 190.0f;  // diameter in pixels
  float radarPosX = 16.0f;   // top-left X offset
  float radarPosY = 16.0f;   // top-left Y offset
  bool radarShowFacing = true;
  bool radarShowHeight = true;
  bool radarShowRingLabels = true;
  int radarZoomKey = VK_F4;
  float radarColor[4] = {0.20f, 0.85f, 0.45f, 1.00f};
  // Snaplines: one line from the bottom edge of the screen to the foot of each
  // box. At range the box is a few pixels and the label is unreadable, but the
  // angle of the line still says exactly where to turn.
  bool showSnaplines = false;
  int snaplineOrigin = 2; // 0 = Top, 1 = Middle, 2 = Bottom
  float snaplineColor[4] = {0.20f, 0.85f, 0.45f, 0.55f};
  // Off-screen arrows. An enemy outside the view is otherwise only a dot on
  // the radar; the arrow puts him on the edge of the screen, in the direction
  // the projection already computed.
  bool showOffscreen = false;
  float offscreenColor[4] = {1.00f, 0.45f, 0.20f, 0.95f};
  float boxColor[4] = {0.10f, 0.90f, 0.40f, 1.00f};
  float targetColor[4] = {1.00f, 0.45f, 0.20f, 1.00f};
  float textColor[4] = {0.95f, 0.95f, 0.95f, 1.00f};
  float localColor[4] = {0.30f, 0.65f, 1.00f, 1.00f};
  float vehicleColor[4] = {0.85f, 0.75f, 0.20f, 1.00f};
  float vehicleOccupiedColor[4] = {1.00f, 0.45f, 0.15f, 1.00f};
  uint32_t localPlayerId = 0;

  // Menu theme, privacy, hotkeys, and HUD widgets
  float menuAccent[4] = {0.565f, 0.376f, 0.976f, 1.00f}; // Solis violet
  float menuOpacity = 0.96f;
  bool streamproof = false; // WDA_EXCLUDEFROMCAPTURE (OBS / Discord hide)
  int menuKey = VK_INSERT;  // toggle menu hotkey
  int panicKey = VK_END;    // instant hide/disable hotkey (0 = disabled)
  bool showWatermark = false;
  bool showKeybinds = false;

  // Friend marking. There is no team field in this client - six hunts and a
  // string sweep found nothing keyed by team - so the account handle is the
  // only per-player identity it gives up that is stable for a whole match.
  // The list is comma separated and matched case-insensitively.
  char friendSpec[256] = "";
  bool teamCheckEsp = true;  // hide auto/marked teammates from visual overlay
  bool friendSkipAim = true; // exclude teammates/marked friends from aim assist
  float friendColor[4] = {0.35f, 0.72f, 1.00f, 1.00f};
  int friendKey = 0x77; // F8; marks whoever is nearest the crosshair

  // Ground loot & supply crate overlay (DtsProp / DtsPlayerHeritage)
  bool drawLoot = false;
  int lootFilterMode = 0; // derived automatically from lootSelectedItems
  std::vector<std::string> lootSelectedItems;
  float lootMaxDistance = 1200.0f; // world units (120 m); crates draw farther
  bool lootHighTierOnly = false;
  bool lootShowDistance = true;
  bool lootShowCount = true;
  bool lootShowWeapons = true;
  bool lootShowArmor = true;
  bool lootShowMedical = true;
  bool lootShowScopes = true;
  bool lootShowAmmo = true;
  bool lootShowThrowables = true;
  bool lootShowCrates = true;
  bool lootShowUnknown = true;
  float lootWeaponColor[4] = {1.00f, 0.52f, 0.22f, 0.96f};
  float lootArmorColor[4] = {0.32f, 0.76f, 1.00f, 0.96f};
  float lootMedColor[4] = {0.30f, 0.92f, 0.56f, 0.96f};
  float lootScopeColor[4] = {0.78f, 0.48f, 1.00f, 0.96f};
  float lootAmmoColor[4] = {0.82f, 0.84f, 0.88f, 0.85f};
  float lootThrowableColor[4] = {0.98f, 0.36f, 0.42f, 0.96f};
  float lootCrateColor[4] = {1.00f, 0.84f, 0.24f, 1.00f};
  float lootLv3Color[4] = {1.00f, 0.92f, 0.16f, 1.00f};

  // Smart Loot priority & inventory-aware filtering (opt-in)
  bool lootSmartEnabled = false;
  bool lootSmartHideDowngrades = true;
  bool lootSmartMatchWeapons = true;
  bool lootSmartRespectCapacity = true;
  int lootCapRifleAmmo = 180;
  int lootCapSniperAmmo = 50;
  int lootCapSmgAmmo = 180;
  int lootCapShotgunAmmo = 36;
  int lootCapFullMeds = 4;
  int lootCapBoosts = 4;
  int lootCapBandages = 5;
  int lootCapFrags = 3;
  int lootCapSmokes = 3;
  int lootCapOtherThrowables = 2;
  std::unordered_map<std::string, int> lootItemPriorities;

  // FPS Boost (essential overlay pacing + safe game CPU priority)
  bool fpsBoostEnabled = false;
  int fpsOverlayCap = 90; // 0 = auto (90 boosted / 240 normal), or 60..240
  bool fpsLowOverheadOverlay = true;
  bool fpsBoostGamePriority = true;

  // Fast Drop (parachute / glider vertical descent boost while key held)
  bool fastDropEnabled = false;
  int fastDropKey = VK_LSHIFT;  // hold key (0 = always active in air)
  float fastDropSpeed = 550.0f; // target parachute descent (150..680 u/s)
  bool fastDropFreefall = true; // also accelerate freefall pose 5 (up to 680)

  // Ground & Water Speed Boost (dedicated 1ms walk-vector scaling: Stand/Squat/Crawl/Swim)
  bool speedBoostEnabled = false;
  int speedBoostKey = 0;        // hold key (0 = always on while enabled)
  float speedBoostMult = 1.50f; // walk/swim multiplier 1.00..6.00
  bool speedBoostSafeCap = false; // optional 138 u/s server cap
  // No Fall Damage (PlayerFPAppear.inEnhanceJumpMode + ignoreJumpHeight)
  bool noFallDamage = false;
  // Telekill (Character::syncTransform dirty-flag teleport + gated 360 aim)
  bool telekillEnabled = false;
  int telekillKey = 'T';          // hold key (0x54 'T' default)
  bool telekillUseAimbot = false; // auto-TP behind active aimbot target
  bool telekillAutoShoot = true;  // 360 aim lock + LMB auto-fire on arrival
  bool telekillReturn = false;    // return to pre-telekill pos on key release
  bool telekillAutoChain = true;  // auto-switch to next enemy after kill
  bool telekillPredict = true;    // lead enemy horizontal velocity on TP
  int telekillMode = 0;           // 0=Behind, 1=Above, 2=Orbit
  int telekillPriority = 0;       // 0=Closest, 1=Crosshair, 2=Lowest HP
  float telekillBehindDist = 22.0f; // horizontal offset from target (12..45)
  float telekillHeight = 4.0f;      // vertical offset above feet (0..24)
  float telekillMaxRange = 3000.0f; // max search distance in u (0 = unlimited)
  // Freefall boost tick rate: the drop is written from the same 1 ms worker as
  // the ground boost, so it no longer depends on the overlay frame rate.
  bool fastDropWorker = true;

  // Silent Aim (redirects weapon.MechanicalEvaluator.ZAxis in camera-local space
  // onto the locked target inside silentAimFov without moving the crosshair)
  bool silentAim = false;
  int silentAimKey = 0;            // hold key (0 = always active while enabled)
  float silentAimFov = 120.0f;     // pixels from screen center
  int silentAimBone = 0;           // 0=Head, 1=Neck, 2=Upper Chest, 3=Stomach,
                                   // 4=Pelvis, 5=Nearest
  int silentAimPriority = 0;       // 0=Crosshair, 1=Lowest HP, 2=Closest, 3=Threat
  int silentAimMaxDistance = 1200; // world units (120 m; 0 = unlimited)
  bool silentAimVisOnly = false;   // require engine in_sight visibility
  bool showSilentFov = true;       // draw dedicated Silent Aim FOV ring
  float silentFovColor[4] = {0.65f, 0.42f, 1.00f, 0.85f};
  bool silentAimSnapline = true;   // draw lock tether + target bone ring
};

rosesp_logic::LootCategoryFlags MakeLootCategoryFlags(const Settings &s) {
  rosesp_logic::LootCategoryFlags f;
  f.weapons = s.lootShowWeapons;
  f.armor = s.lootShowArmor;
  f.medical = s.lootShowMedical;
  f.scopes = s.lootShowScopes;
  f.ammo = s.lootShowAmmo;
  f.throwables = s.lootShowThrowables;
  f.crates = s.lootShowCrates;
  f.unknown = s.lootShowUnknown;
  return f;
}

rosesp_logic::SmartLootConfig MakeSmartLootConfig(const Settings &s) {
  rosesp_logic::SmartLootConfig c;
  c.enabled = s.lootSmartEnabled;
  c.hideDowngrades = s.lootSmartHideDowngrades;
  c.matchWeaponAmmo = s.lootSmartMatchWeapons;
  c.respectCapacity = s.lootSmartRespectCapacity;
  c.targetRifleAmmo = s.lootCapRifleAmmo;
  c.targetSniperAmmo = s.lootCapSniperAmmo;
  c.targetSmgAmmo = s.lootCapSmgAmmo;
  c.targetShotgunAmmo = s.lootCapShotgunAmmo;
  c.targetFullMeds = s.lootCapFullMeds;
  c.targetBoosts = s.lootCapBoosts;
  c.targetBandages = s.lootCapBandages;
  c.targetFrags = s.lootCapFrags;
  c.targetSmokes = s.lootCapSmokes;
  c.targetOtherThrowables = s.lootCapOtherThrowables;
  c.itemPriorities = s.lootItemPriorities;
  return c;
}

rosesp_logic::LootDisplayDecision
EvaluateLootItemForSettings(const Settings &s, const LootItem &li) {
  const auto mode =
      rosesp_logic::ResolveEffectiveLootFilterMode(s.lootSelectedItems);
  return rosesp_logic::EvaluateLootFilter(
      mode, MakeLootCategoryFlags(s), s.lootHighTierOnly, s.lootSelectedItems,
      li.propId, li.category, li.tier, li.isAirdrop, li.label);
}

void ApplySniperLv3LootPreset(Settings &s) {
  s.drawLoot = true;
  s.lootFilterMode = 2; // Selected Items Only
  s.lootHighTierOnly = false;
  s.lootSelectedItems.clear();
  static const char *const kPicks[] = {
      "AWM",        "Barrett",       "M249",         "AUG",
      "8x Scope",   "4x Scope",      "Suppressor",   "Lv.3 Helmet",
      "Lv.3 Armor", "Lv.3 Backpack", "Ghillie Suit", "First Aid Kit",
      "Med Kit",    "Airdrop",       "Supply Crate"};
  for (const char *name : kPicks)
    rosesp_logic::SetLootItemSelected(s.lootSelectedItems, name, true);
}

// ---------------------------------------------------------------------------
// Config
//
// The overlay runs elevated from a scheduled task, so the working directory is
// not the one it was launched from. The path is resolved next to the binary
// instead, which is the only place guaranteed to be writable and stable.
// ---------------------------------------------------------------------------

std::string ExeDirUtf8() {
  wchar_t path[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (!n)
    return std::string();
  std::wstring w(path, n);
  const size_t slash = w.find_last_of(L"\\/");
  if (slash != std::wstring::npos)
    w.resize(slash + 1);
  char narrow[MAX_PATH * 2]{};
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, narrow, sizeof(narrow),
                      nullptr, nullptr);
  return std::string(narrow);
}

std::string ConfigPath() {
  const std::string dir = ExeDirUtf8();
  return dir.empty() ? std::string("solis.ini") : (dir + "solis.ini");
}

std::string LegacyConfigPath() {
  const std::string dir = ExeDirUtf8();
  return dir.empty() ? std::string("rosesp.ini") : (dir + "rosesp.ini");
}

std::string ConfigPathForPreset(const std::string &presetName) {
  const std::string clean =
      rosesp_logic::SanitizePresetName(presetName.c_str());
  if (clean.empty() || clean == "default")
    return ConfigPath();
  const std::string dir = ExeDirUtf8();
  return dir + "solis_" + clean + ".ini";
}

std::vector<std::string> ListConfigPresets() {
  std::vector<std::string> out;
  out.push_back("default");
  const std::string dir = ExeDirUtf8();
  if (dir.empty())
    return out;

  std::wstring wdir;
  const int wlen = MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0);
  if (wlen <= 1)
    return out;
  wdir.resize(static_cast<size_t>(wlen - 1));
  MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, &wdir[0], wlen);

  const std::wstring pattern = wdir + L"solis_*.ini";
  WIN32_FIND_DATAW fd{};
  HANDLE hf = FindFirstFileW(pattern.c_str(), &fd);
  if (hf == INVALID_HANDLE_VALUE)
    return out;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;
    char narrow[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, narrow, sizeof(narrow),
                        nullptr, nullptr);
    std::string fn(narrow);
    if (fn.size() > 10 && fn.rfind("solis_", 0) == 0 &&
        fn.compare(fn.size() - 4, 4, ".ini") == 0) {
      std::string name = fn.substr(6, fn.size() - 10);
      if (!name.empty() && name != "default" && name != "entities" &&
          name != "models" && name != "teamsnap")
        out.push_back(name);
    }
  } while (FindNextFileW(hf, &fd));
  FindClose(hf);
  std::sort(out.begin() + 1, out.end());
  return out;
}

// Same folder as the config. The dump answers questions the screen cannot: what
// a mounted character's entity record actually contains, and whether it is in
// the list at all.
std::string DumpPath() {
  std::string p = ConfigPath();
  const size_t slash = p.find_last_of("\\/");
  if (slash != std::string::npos)
    p.resize(slash + 1);
  p += "solis_entities.txt";
  return p;
}

void SaveConfig(const Settings &s, const std::string &pathOverride = "") {
  const std::string target = pathOverride.empty() ? ConfigPath() : pathOverride;
  FILE *f = nullptr;
  if (fopen_s(&f, target.c_str(), "w") != 0 || !f)
    return;
  std::fprintf(f, "draw_box %d\n", s.drawBox ? 1 : 0);
  std::fprintf(f, "corner_box %d\n", s.cornerBox ? 1 : 0);
  std::fprintf(f, "box_fill %.3f\n", static_cast<double>(s.boxFillAlpha));
  std::fprintf(f, "draw_label %d\n", s.drawLabel ? 1 : 0);
  std::fprintf(f, "draw_weapon %d\n", s.drawWeapon ? 1 : 0);
  std::fprintf(f, "weapon_color %.3f %.3f %.3f\n", s.weaponColor[0],
               s.weaponColor[1], s.weaponColor[2]);
  std::fprintf(f, "draw_distance %d\n", s.drawDistance ? 1 : 0);
  std::fprintf(f, "draw_head_dot %d\n", s.drawHeadDot ? 1 : 0);
  std::fprintf(f, "draw_skeleton %d\n", s.drawSkeleton ? 1 : 0);
  std::fprintf(f, "skeleton_thickness %.2f\n",
               static_cast<double>(s.skeletonThickness));
  std::fprintf(f, "skeleton_joints %d\n", s.drawSkeletonJoints ? 1 : 0);
  std::fprintf(f, "skeleton_color %.3f %.3f %.3f %.3f\n", s.skeletonColor[0],
               s.skeletonColor[1], s.skeletonColor[2], s.skeletonColor[3]);
  std::fprintf(f, "draw_hp_bar %d\n", s.drawHpBar ? 1 : 0);
  std::fprintf(f, "draw_hp_text %d\n", s.drawHpText ? 1 : 0);
  std::fprintf(f, "draw_self %d\n", s.drawSelf ? 1 : 0);
  std::fprintf(f, "draw_vehicles %d\n", s.drawVehicles ? 1 : 0);
  std::fprintf(f, "draw_vehicle_hp %d\n", s.drawVehicleHp ? 1 : 0);
  std::fprintf(f, "no_grass %d\n", s.noGrass ? 1 : 0);
  std::fprintf(f, "no_bushes %d\n", s.noBushes ? 1 : 0);
  std::fprintf(f, "hide_dead %d\n", s.hideDead ? 1 : 0);
  std::fprintf(f, "show_squads %d\n", s.showSquads ? 1 : 0);
  std::fprintf(f, "squad_color_boxes %d\n", s.squadColorBoxes ? 1 : 0);
  std::fprintf(f, "players_only %d\n", s.showAll ? 1 : 0);
  std::fprintf(f, "show_hud %d\n", s.showHud ? 1 : 0);
  std::fprintf(f, "threat_alert %d\n", s.threatAlert ? 1 : 0);
  std::fprintf(f, "threat_angle %.2f\n", static_cast<double>(s.threatAngleDeg));
  std::fprintf(f, "threat_max_dist %.1f\n",
               static_cast<double>(s.threatMaxDist));
  std::fprintf(f, "threat_color %.3f %.3f %.3f\n", s.threatColor[0],
               s.threatColor[1], s.threatColor[2]);
  std::fprintf(f, "draw_view_rays %d\n", s.drawViewRays ? 1 : 0);
  std::fprintf(f, "view_ray_len %.1f\n", static_cast<double>(s.viewRayLength));
  std::fprintf(f, "show_tactical_hud %d\n", s.showTacticalHud ? 1 : 0);
  std::fprintf(f, "show_target_card %d\n", s.showTargetCard ? 1 : 0);
  std::fprintf(f, "draw_crosshair %d\n", s.drawCrosshair ? 1 : 0);
  std::fprintf(f, "crosshair_size %.1f\n",
               static_cast<double>(s.crosshairSize));
  std::fprintf(f, "crosshair_gap %.1f\n", static_cast<double>(s.crosshairGap));
  std::fprintf(f, "crosshair_color %.3f %.3f %.3f %.3f\n", s.crosshairColor[0],
               s.crosshairColor[1], s.crosshairColor[2], s.crosshairColor[3]);
  std::fprintf(f, "box_height %.3f\n", static_cast<double>(s.boxHeight));
  std::fprintf(f, "box_offset %.3f\n", static_cast<double>(s.boxOffset));
  std::fprintf(f, "crouch_scale %.3f\n", static_cast<double>(s.crouchScale));
  std::fprintf(f, "max_distance %d\n", s.maxDistance);
  std::fprintf(f, "aim_key %d\n", s.aimKey);
  std::fprintf(f, "aimbot %d\n", s.aimbot ? 1 : 0);
  std::fprintf(f, "sticky_aim %d\n", s.stickyAim ? 1 : 0);
  std::fprintf(f, "aim_priority %d\n", s.aimPriority);
  std::fprintf(f, "aim_bone %d\n", s.aimBone);
  std::fprintf(f, "aim_head_bias %.2f\n", static_cast<double>(s.aimHeadBias));
  std::fprintf(f, "aim_bone_key %d\n", s.aimBoneKey);
  std::fprintf(f, "aim_fov %.3f\n", static_cast<double>(s.aimFov));
  std::fprintf(f, "aim_smooth %.3f\n", static_cast<double>(s.aimSmooth));
  std::fprintf(f, "aim_gain %.3f\n", static_cast<double>(s.aimGain));
  std::fprintf(f, "aim_head %.3f\n", static_cast<double>(s.aimHead));
  std::fprintf(f, "rider_head %.3f\n", static_cast<double>(s.riderHead));
  std::fprintf(f, "aim_range %d\n", s.aimMaxDistance);
  std::fprintf(f, "aim_lead %.3f\n", static_cast<double>(s.aimLead));
  std::fprintf(f, "aim_proj_speed %.1f\n", static_cast<double>(s.aimProjSpeed));
  std::fprintf(f, "aim_gravity %.1f\n", static_cast<double>(s.aimGravity));
  std::fprintf(f, "aim_deadzone %.2f\n", static_cast<double>(s.aimDeadzone));
  std::fprintf(f, "aim_zoom_comp %d\n", s.aimZoomComp ? 1 : 0);
  std::fprintf(f, "show_fov %d\n", s.showFov ? 1 : 0);
  std::fprintf(f, "fov_color %.3f %.3f %.3f\n", s.fovColor[0], s.fovColor[1],
               s.fovColor[2]);
  std::fprintf(f, "show_radar %d\n", s.showRadar ? 1 : 0);
  std::fprintf(f, "radar_range %.3f\n", static_cast<double>(s.radarRange));
  std::fprintf(f, "radar_size %.3f\n", static_cast<double>(s.radarSize));
  std::fprintf(f, "radar_pos_x %.1f\n", static_cast<double>(s.radarPosX));
  std::fprintf(f, "radar_pos_y %.1f\n", static_cast<double>(s.radarPosY));
  std::fprintf(f, "radar_facing %d\n", s.radarShowFacing ? 1 : 0);
  std::fprintf(f, "radar_height %d\n", s.radarShowHeight ? 1 : 0);
  std::fprintf(f, "radar_rings %d\n", s.radarShowRingLabels ? 1 : 0);
  std::fprintf(f, "radar_zoom_key %d\n", s.radarZoomKey);
  std::fprintf(f, "radar_color %.3f %.3f %.3f\n", s.radarColor[0],
               s.radarColor[1], s.radarColor[2]);
  std::fprintf(f, "show_snaplines %d\n", s.showSnaplines ? 1 : 0);
  std::fprintf(f, "snapline_origin %d\n", s.snaplineOrigin);
  std::fprintf(f, "snapline_color %.3f %.3f %.3f %.3f\n", s.snaplineColor[0],
               s.snaplineColor[1], s.snaplineColor[2], s.snaplineColor[3]);
  std::fprintf(f, "show_offscreen %d\n", s.showOffscreen ? 1 : 0);
  std::fprintf(f, "offscreen_color %.3f %.3f %.3f\n", s.offscreenColor[0],
               s.offscreenColor[1], s.offscreenColor[2]);
  std::fprintf(f, "box_color %.3f %.3f %.3f\n", s.boxColor[0], s.boxColor[1],
               s.boxColor[2]);
  std::fprintf(f, "target_color %.3f %.3f %.3f\n", s.targetColor[0],
               s.targetColor[1], s.targetColor[2]);
  std::fprintf(f, "text_color %.3f %.3f %.3f\n", s.textColor[0], s.textColor[1],
               s.textColor[2]);
  std::fprintf(f, "vehicle_color %.3f %.3f %.3f\n", s.vehicleColor[0],
               s.vehicleColor[1], s.vehicleColor[2]);
  std::fprintf(f, "vehicle_occ_color %.3f %.3f %.3f\n",
               s.vehicleOccupiedColor[0], s.vehicleOccupiedColor[1],
               s.vehicleOccupiedColor[2]);
  {
    char flat[sizeof(s.friendSpec)]{};
    size_t w = 0;
    for (size_t r = 0; s.friendSpec[r] && w + 1 < sizeof(flat); ++r)
      if (s.friendSpec[r] != ' ' && s.friendSpec[r] != '\t')
        flat[w++] = s.friendSpec[r];
    std::fprintf(f, "friend_list %s\n", flat[0] ? flat : "-");
  }
  std::fprintf(f, "team_check_esp %d\n", s.teamCheckEsp ? 1 : 0);
  std::fprintf(f, "friend_skip_aim %d\n", s.friendSkipAim ? 1 : 0);
  std::fprintf(f, "friend_color %.3f %.3f %.3f\n", s.friendColor[0],
               s.friendColor[1], s.friendColor[2]);
  std::fprintf(f, "friend_key %d\n", s.friendKey);
  std::fprintf(f, "menu_accent %.3f %.3f %.3f\n", s.menuAccent[0],
               s.menuAccent[1], s.menuAccent[2]);
  std::fprintf(f, "menu_opacity %.3f\n", static_cast<double>(s.menuOpacity));
  std::fprintf(f, "streamproof %d\n", s.streamproof ? 1 : 0);
  std::fprintf(f, "menu_key %d\n", s.menuKey);
  std::fprintf(f, "panic_key %d\n", s.panicKey);
  std::fprintf(f, "show_watermark %d\n", s.showWatermark ? 1 : 0);
  std::fprintf(f, "show_keybinds %d\n", s.showKeybinds ? 1 : 0);
  std::fprintf(f, "draw_loot %d\n", s.drawLoot ? 1 : 0);
  std::fprintf(f, "loot_filter_mode %d\n", s.lootFilterMode);
  std::fprintf(f, "loot_max_dist %.0f\n",
               static_cast<double>(s.lootMaxDistance));
  std::fprintf(f, "loot_high_tier %d\n", s.lootHighTierOnly ? 1 : 0);
  std::fprintf(f, "loot_show_dist %d\n", s.lootShowDistance ? 1 : 0);
  std::fprintf(f, "loot_show_count %d\n", s.lootShowCount ? 1 : 0);
  std::fprintf(f, "loot_weapons %d\n", s.lootShowWeapons ? 1 : 0);
  std::fprintf(f, "loot_armor %d\n", s.lootShowArmor ? 1 : 0);
  std::fprintf(f, "loot_med %d\n", s.lootShowMedical ? 1 : 0);
  std::fprintf(f, "loot_scopes %d\n", s.lootShowScopes ? 1 : 0);
  std::fprintf(f, "loot_ammo %d\n", s.lootShowAmmo ? 1 : 0);
  std::fprintf(f, "loot_throwables %d\n", s.lootShowThrowables ? 1 : 0);
  std::fprintf(f, "loot_crates %d\n", s.lootShowCrates ? 1 : 0);
  std::fprintf(f, "loot_unknown %d\n", s.lootShowUnknown ? 1 : 0);
  std::fprintf(f, "loot_smart %d\n", s.lootSmartEnabled ? 1 : 0);
  std::fprintf(f, "loot_smart_downgrades %d\n",
               s.lootSmartHideDowngrades ? 1 : 0);
  std::fprintf(f, "loot_smart_weapons %d\n", s.lootSmartMatchWeapons ? 1 : 0);
  std::fprintf(f, "loot_smart_capacity %d\n",
               s.lootSmartRespectCapacity ? 1 : 0);
  std::fprintf(f, "loot_cap_rifle %d\n", s.lootCapRifleAmmo);
  std::fprintf(f, "loot_cap_sniper %d\n", s.lootCapSniperAmmo);
  std::fprintf(f, "loot_cap_smg %d\n", s.lootCapSmgAmmo);
  std::fprintf(f, "loot_cap_shotgun %d\n", s.lootCapShotgunAmmo);
  std::fprintf(f, "loot_cap_meds %d\n", s.lootCapFullMeds);
  std::fprintf(f, "loot_cap_boosts %d\n", s.lootCapBoosts);
  std::fprintf(f, "loot_cap_bandages %d\n", s.lootCapBandages);
  std::fprintf(f, "loot_cap_frags %d\n", s.lootCapFrags);
  std::fprintf(f, "loot_cap_smokes %d\n", s.lootCapSmokes);
  std::fprintf(f, "loot_cap_other_nades %d\n", s.lootCapOtherThrowables);
  for (const auto &item : s.lootSelectedItems) {
    const std::string clean = rosesp_logic::SanitizeLootSelectionName(item);
    if (!clean.empty())
      std::fprintf(f, "loot_item %s\n", clean.c_str());
  }
  for (const auto &kv : s.lootItemPriorities) {
    if (kv.second > 0 && !kv.first.empty())
      std::fprintf(f, "loot_prio %d %s\n", kv.second, kv.first.c_str());
  }
  std::fprintf(f, "loot_weapon_color %.3f %.3f %.3f\n", s.lootWeaponColor[0],
               s.lootWeaponColor[1], s.lootWeaponColor[2]);
  std::fprintf(f, "loot_armor_color %.3f %.3f %.3f\n", s.lootArmorColor[0],
               s.lootArmorColor[1], s.lootArmorColor[2]);
  std::fprintf(f, "loot_med_color %.3f %.3f %.3f\n", s.lootMedColor[0],
               s.lootMedColor[1], s.lootMedColor[2]);
  std::fprintf(f, "loot_scope_color %.3f %.3f %.3f\n", s.lootScopeColor[0],
               s.lootScopeColor[1], s.lootScopeColor[2]);
  std::fprintf(f, "loot_ammo_color %.3f %.3f %.3f\n", s.lootAmmoColor[0],
               s.lootAmmoColor[1], s.lootAmmoColor[2]);
  std::fprintf(f, "loot_throwable_color %.3f %.3f %.3f\n",
               s.lootThrowableColor[0], s.lootThrowableColor[1],
               s.lootThrowableColor[2]);
  std::fprintf(f, "loot_crate_color %.3f %.3f %.3f\n", s.lootCrateColor[0],
               s.lootCrateColor[1], s.lootCrateColor[2]);
  std::fprintf(f, "loot_lv3_color %.3f %.3f %.3f\n", s.lootLv3Color[0],
               s.lootLv3Color[1], s.lootLv3Color[2]);
  std::fprintf(f, "fps_boost %d\n", s.fpsBoostEnabled ? 1 : 0);
  std::fprintf(f, "fps_overlay_cap %d\n", s.fpsOverlayCap);
  std::fprintf(f, "fps_low_overhead %d\n", s.fpsLowOverheadOverlay ? 1 : 0);
  std::fprintf(f, "fps_game_priority %d\n", s.fpsBoostGamePriority ? 1 : 0);
  std::fprintf(f, "fast_drop %d\n", s.fastDropEnabled ? 1 : 0);
  std::fprintf(f, "fast_drop_key %d\n", s.fastDropKey);
  std::fprintf(f, "fast_drop_speed %.1f\n",
               static_cast<double>(s.fastDropSpeed));
  std::fprintf(f, "fast_drop_freefall %d\n", s.fastDropFreefall ? 1 : 0);
  std::fprintf(f, "speed_boost %d\n", s.speedBoostEnabled ? 1 : 0);
  std::fprintf(f, "speed_boost_key %d\n", s.speedBoostKey);
  std::fprintf(f, "speed_boost_mult %.2f\n",
               static_cast<double>(s.speedBoostMult));
  std::fprintf(f, "speed_boost_safe_cap %d\n",
               s.speedBoostSafeCap ? 1 : 0);
  std::fprintf(f, "no_fall_damage %d\n", s.noFallDamage ? 1 : 0);
  std::fprintf(f, "telekill %d\n", s.telekillEnabled ? 1 : 0);
  std::fprintf(f, "telekill_key %d\n", s.telekillKey);
  std::fprintf(f, "telekill_use_aimbot %d\n", s.telekillUseAimbot ? 1 : 0);
  std::fprintf(f, "telekill_auto_shoot %d\n", s.telekillAutoShoot ? 1 : 0);
  std::fprintf(f, "telekill_return %d\n", s.telekillReturn ? 1 : 0);
  std::fprintf(f, "telekill_auto_chain %d\n", s.telekillAutoChain ? 1 : 0);
  std::fprintf(f, "telekill_predict %d\n", s.telekillPredict ? 1 : 0);
  std::fprintf(f, "telekill_mode %d\n", s.telekillMode);
  std::fprintf(f, "telekill_priority %d\n", s.telekillPriority);
  std::fprintf(f, "telekill_behind_dist %.1f\n",
               static_cast<double>(s.telekillBehindDist));
  std::fprintf(f, "telekill_height %.1f\n",
               static_cast<double>(s.telekillHeight));
  std::fprintf(f, "telekill_max_range %.0f\n",
               static_cast<double>(s.telekillMaxRange));
  std::fprintf(f, "fast_drop_worker %d\n", s.fastDropWorker ? 1 : 0);
  std::fprintf(f, "silent_aim %d\n", s.silentAim ? 1 : 0);
  std::fprintf(f, "silent_aim_key %d\n", s.silentAimKey);
  std::fprintf(f, "silent_aim_fov %.1f\n",
               static_cast<double>(s.silentAimFov));
  std::fprintf(f, "silent_aim_bone %d\n", s.silentAimBone);
  std::fprintf(f, "silent_aim_priority %d\n", s.silentAimPriority);
  std::fprintf(f, "silent_aim_range %d\n", s.silentAimMaxDistance);
  std::fprintf(f, "silent_aim_vis_only %d\n", s.silentAimVisOnly ? 1 : 0);
  std::fprintf(f, "show_silent_fov %d\n", s.showSilentFov ? 1 : 0);
  std::fprintf(f, "silent_fov_color %.3f %.3f %.3f\n", s.silentFovColor[0],
               s.silentFovColor[1], s.silentFovColor[2]);
  std::fprintf(f, "silent_aim_snapline %d\n", s.silentAimSnapline ? 1 : 0);
  std::fclose(f);
}

bool LoadConfig(Settings &s, const std::string &pathOverride = "") {
  const std::string target = pathOverride.empty() ? ConfigPath() : pathOverride;
  FILE *f = nullptr;
  if (fopen_s(&f, target.c_str(), "r") != 0 || !f) {
    if (!pathOverride.empty())
      return false;
    const std::string legacy = LegacyConfigPath();
    if (fopen_s(&f, legacy.c_str(), "r") != 0 || !f)
      return false;
  }

  auto parseInt = [](const std::string &val, int &out) -> bool {
    return !val.empty() && std::sscanf(val.c_str(), "%d", &out) == 1;
  };
  auto parseDouble = [](const std::string &val, double &out) -> bool {
    return !val.empty() && std::sscanf(val.c_str(), "%lf", &out) == 1;
  };
  auto parseColor3 = [](const std::string &val, float c[4]) {
    float r = 0, g = 0, b = 0, a = 1.0f;
    const int n = std::sscanf(val.c_str(), "%f %f %f %f", &r, &g, &b, &a);
    if (n >= 3) {
      c[0] = r;
      c[1] = g;
      c[2] = b;
      if (n == 4)
        c[3] = a;
    }
  };

  s.lootSelectedItems.clear();
  s.lootItemPriorities.clear();
  char lineBuf[4096]{};
  std::string key, val;
  while (std::fgets(lineBuf, sizeof(lineBuf), f)) {
    if (!rosesp_logic::ParseConfigLine(lineBuf, key, val))
      continue;

    int iv = 0;
    double dv = 0.0;
    if (key == "draw_box") {
      if (parseInt(val, iv))
        s.drawBox = iv != 0;
    } else if (key == "corner_box") {
      if (parseInt(val, iv))
        s.cornerBox = iv != 0;
    } else if (key == "box_fill") {
      if (parseDouble(val, dv))
        s.boxFillAlpha =
            (std::max)(0.0f, (std::min)(0.60f, static_cast<float>(dv)));
    } else if (key == "draw_label") {
      if (parseInt(val, iv))
        s.drawLabel = iv != 0;
    } else if (key == "draw_weapon") {
      if (parseInt(val, iv))
        s.drawWeapon = iv != 0;
    } else if (key == "weapon_color") {
      parseColor3(val, s.weaponColor);
    } else if (key == "draw_distance") {
      if (parseInt(val, iv))
        s.drawDistance = iv != 0;
    } else if (key == "draw_head_dot") {
      if (parseInt(val, iv))
        s.drawHeadDot = iv != 0;
    } else if (key == "draw_skeleton") {
      if (parseInt(val, iv))
        s.drawSkeleton = iv != 0;
    } else if (key == "skeleton_thickness") {
      if (parseDouble(val, dv))
        s.skeletonThickness =
            (std::max)(0.8f, (std::min)(4.0f, static_cast<float>(dv)));
    } else if (key == "skeleton_joints") {
      if (parseInt(val, iv))
        s.drawSkeletonJoints = iv != 0;
    } else if (key == "skeleton_color") {
      parseColor3(val, s.skeletonColor);
    } else if (key == "draw_hp_bar") {
      if (parseInt(val, iv))
        s.drawHpBar = iv != 0;
    } else if (key == "draw_hp_text") {
      if (parseInt(val, iv))
        s.drawHpText = iv != 0;
    } else if (key == "draw_self") {
      if (parseInt(val, iv))
        s.drawSelf = iv != 0;
    } else if (key == "draw_vehicles") {
      if (parseInt(val, iv))
        s.drawVehicles = iv != 0;
    } else if (key == "draw_vehicle_hp") {
      if (parseInt(val, iv))
        s.drawVehicleHp = iv != 0;
    } else if (key == "no_grass") {
      if (parseInt(val, iv))
        s.noGrass = iv != 0;
    } else if (key == "no_bushes") {
      if (parseInt(val, iv))
        s.noBushes = iv != 0;
    } else if (key == "hide_dead") {
      if (parseInt(val, iv))
        s.hideDead = iv != 0;
    } else if (key == "show_squads") {
      if (parseInt(val, iv))
        s.showSquads = iv != 0;
    } else if (key == "squad_color_boxes") {
      if (parseInt(val, iv))
        s.squadColorBoxes = iv != 0;
    } else if (key == "players_only") {
      if (parseInt(val, iv))
        s.showAll = iv != 0;
    } else if (key == "show_hud") {
      if (parseInt(val, iv))
        s.showHud = iv != 0;
    } else if (key == "threat_alert") {
      if (parseInt(val, iv))
        s.threatAlert = iv != 0;
    } else if (key == "threat_angle") {
      if (parseDouble(val, dv))
        s.threatAngleDeg =
            (std::max)(2.0f, (std::min)(45.0f, static_cast<float>(dv)));
    } else if (key == "threat_max_dist") {
      if (parseDouble(val, dv))
        s.threatMaxDist =
            (std::max)(100.0f, (std::min)(5000.0f, static_cast<float>(dv)));
    } else if (key == "threat_color") {
      parseColor3(val, s.threatColor);
    } else if (key == "draw_view_rays") {
      if (parseInt(val, iv))
        s.drawViewRays = iv != 0;
    } else if (key == "view_ray_len") {
      if (parseDouble(val, dv))
        s.viewRayLength =
            (std::max)(10.0f, (std::min)(150.0f, static_cast<float>(dv)));
    } else if (key == "show_tactical_hud") {
      if (parseInt(val, iv))
        s.showTacticalHud = iv != 0;
    } else if (key == "show_target_card") {
      if (parseInt(val, iv))
        s.showTargetCard = iv != 0;
    } else if (key == "draw_crosshair") {
      if (parseInt(val, iv))
        s.drawCrosshair = iv != 0;
    } else if (key == "crosshair_size") {
      if (parseDouble(val, dv))
        s.crosshairSize =
            (std::max)(2.0f, (std::min)(30.0f, static_cast<float>(dv)));
    } else if (key == "crosshair_gap") {
      if (parseDouble(val, dv))
        s.crosshairGap =
            (std::max)(0.0f, (std::min)(15.0f, static_cast<float>(dv)));
    } else if (key == "crosshair_color") {
      parseColor3(val, s.crosshairColor);
    } else if (key == "box_height") {
      if (parseDouble(val, dv))
        s.boxHeight = static_cast<float>(dv);
    } else if (key == "box_offset") {
      if (parseDouble(val, dv))
        s.boxOffset = static_cast<float>(dv);
    } else if (key == "crouch_scale") {
      if (parseDouble(val, dv))
        s.crouchScale =
            (std::max)(0.50f, (std::min)(1.00f, static_cast<float>(dv)));
    } else if (key == "max_distance") {
      if (parseInt(val, iv))
        s.maxDistance = iv;
    } else if (key == "aim_key") {
      if (parseInt(val, iv))
        s.aimKey = iv;
    } else if (key == "aimbot") {
      if (parseInt(val, iv))
        s.aimbot = iv != 0;
    } else if (key == "sticky_aim") {
      if (parseInt(val, iv))
        s.stickyAim = iv != 0;
    } else if (key == "aim_priority") {
      if (parseInt(val, iv))
        s.aimPriority = (std::max)(0, (std::min)(3, iv));
    } else if (key == "aim_bone") {
      if (parseInt(val, iv))
        s.aimBone = (std::max)(0, (std::min)(6, iv));
    } else if (key == "aim_head_bias") {
      if (parseDouble(val, dv))
        s.aimHeadBias =
            (std::max)(-1.5f, (std::min)(2.0f, static_cast<float>(dv)));
    } else if (key == "aim_bone_key") {
      if (parseInt(val, iv))
        s.aimBoneKey = iv;
    } else if (key == "aim_fov") {
      if (parseDouble(val, dv))
        s.aimFov = static_cast<float>(dv);
    } else if (key == "aim_smooth") {
      if (parseDouble(val, dv))
        s.aimSmooth = static_cast<float>(dv);
    } else if (key == "aim_gain") {
      if (parseDouble(val, dv))
        s.aimGain = static_cast<float>(dv);
    } else if (key == "aim_head") {
      if (parseDouble(val, dv))
        s.aimHead = static_cast<float>(dv);
    } else if (key == "rider_head") {
      if (parseDouble(val, dv))
        s.riderHead =
            (std::max)(0.40f, (std::min)(1.00f, static_cast<float>(dv)));
    } else if (key == "aim_range") {
      if (parseInt(val, iv))
        s.aimMaxDistance = iv;
    } else if (key == "aim_lead") {
      if (parseDouble(val, dv))
        s.aimLead = static_cast<float>(dv);
    } else if (key == "aim_proj_speed") {
      if (parseDouble(val, dv))
        s.aimProjSpeed = (std::max)(0.0f, static_cast<float>(dv));
    } else if (key == "aim_gravity") {
      if (parseDouble(val, dv))
        s.aimGravity =
            (std::max)(0.0f, (std::min)(3000.0f, static_cast<float>(dv)));
    } else if (key == "aim_on_fire") {
      // Deprecated: activation is controlled solely by aim_key.
    } else if (key == "aim_deadzone") {
      if (parseDouble(val, dv))
        s.aimDeadzone =
            (std::max)(0.0f, (std::min)(10.0f, static_cast<float>(dv)));
    } else if (key == "aim_zoom_comp") {
      if (parseInt(val, iv))
        s.aimZoomComp = iv != 0;
    } else if (key == "show_fov") {
      if (parseInt(val, iv))
        s.showFov = iv != 0;
    } else if (key == "fov_color") {
      parseColor3(val, s.fovColor);
    } else if (key == "hide_vehicles") {
      if (parseInt(val, iv) && iv != 0)
        s.drawVehicles = false;
    } else if (key == "show_radar") {
      if (parseInt(val, iv))
        s.showRadar = iv != 0;
    } else if (key == "radar_range") {
      if (parseDouble(val, dv))
        s.radarRange = static_cast<float>(dv);
    } else if (key == "radar_size") {
      if (parseDouble(val, dv))
        s.radarSize = static_cast<float>(dv);
    } else if (key == "radar_pos_x") {
      if (parseDouble(val, dv))
        s.radarPosX = (std::max)(0.0f, static_cast<float>(dv));
    } else if (key == "radar_pos_y") {
      if (parseDouble(val, dv))
        s.radarPosY = (std::max)(0.0f, static_cast<float>(dv));
    } else if (key == "radar_facing") {
      if (parseInt(val, iv))
        s.radarShowFacing = iv != 0;
    } else if (key == "radar_height") {
      if (parseInt(val, iv))
        s.radarShowHeight = iv != 0;
    } else if (key == "radar_rings") {
      if (parseInt(val, iv))
        s.radarShowRingLabels = iv != 0;
    } else if (key == "radar_zoom_key") {
      if (parseInt(val, iv))
        s.radarZoomKey = iv;
    } else if (key == "radar_color") {
      parseColor3(val, s.radarColor);
    } else if (key == "show_snaplines") {
      if (parseInt(val, iv))
        s.showSnaplines = iv != 0;
    } else if (key == "snapline_origin") {
      if (parseInt(val, iv))
        s.snaplineOrigin = (std::max)(0, (std::min)(2, iv));
    } else if (key == "snapline_color") {
      parseColor3(val, s.snaplineColor);
    } else if (key == "show_offscreen") {
      if (parseInt(val, iv))
        s.showOffscreen = iv != 0;
    } else if (key == "offscreen_color") {
      parseColor3(val, s.offscreenColor);
    } else if (key == "box_color") {
      parseColor3(val, s.boxColor);
    } else if (key == "target_color") {
      parseColor3(val, s.targetColor);
    } else if (key == "text_color") {
      parseColor3(val, s.textColor);
    } else if (key == "vehicle_color") {
      parseColor3(val, s.vehicleColor);
    } else if (key == "vehicle_occ_color") {
      parseColor3(val, s.vehicleOccupiedColor);
    } else if (key == "friend_list") {
      if (val.empty() || val == "-" || val == "friend_skip_aim") {
        s.friendSpec[0] = '\0';
      } else {
        std::snprintf(s.friendSpec, sizeof(s.friendSpec), "%s", val.c_str());
      }
      SetFriendSpec(s.friendSpec);
    } else if (key == "team_check_esp") {
      if (parseInt(val, iv))
        s.teamCheckEsp = iv != 0;
    } else if (key == "friend_skip_aim") {
      if (parseInt(val, iv))
        s.friendSkipAim = iv != 0;
    } else if (key == "friend_color") {
      parseColor3(val, s.friendColor);
    } else if (key == "friend_key") {
      if (parseInt(val, iv))
        s.friendKey = iv;
    } else if (key == "menu_accent") {
      parseColor3(val, s.menuAccent);
    } else if (key == "menu_opacity") {
      if (parseDouble(val, dv))
        s.menuOpacity =
            (std::max)(0.25f, (std::min)(1.00f, static_cast<float>(dv)));
    } else if (key == "streamproof") {
      if (parseInt(val, iv))
        s.streamproof = iv != 0;
    } else if (key == "menu_key") {
      if (parseInt(val, iv))
        s.menuKey = iv;
    } else if (key == "panic_key") {
      if (parseInt(val, iv))
        s.panicKey = iv;
    } else if (key == "show_watermark") {
      if (parseInt(val, iv))
        s.showWatermark = iv != 0;
    } else if (key == "show_keybinds") {
      if (parseInt(val, iv))
        s.showKeybinds = iv != 0;
    }

    if (key == "draw_loot") {
      if (parseInt(val, iv))
        s.drawLoot = iv != 0;
    } else if (key == "loot_filter_mode") {
      if (parseInt(val, iv))
        s.lootFilterMode = (std::max)(0, (std::min)(2, iv));
    } else if (key == "loot_item") {
      rosesp_logic::SetLootItemSelected(s.lootSelectedItems, val, true);
    } else if (key == "loot_selected_items") {
      rosesp_logic::ParseLootSelectionCsv(val, s.lootSelectedItems);
    } else if (key == "loot_max_dist") {
      if (parseDouble(val, dv)) {
        const float v = static_cast<float>(dv);
        s.lootMaxDistance = (v <= 0.0f) ? 0.0f : (std::max)(100.0f, (std::min)(5000.0f, v));
      }
    } else if (key == "loot_high_tier") {
      if (parseInt(val, iv))
        s.lootHighTierOnly = iv != 0;
    } else if (key == "loot_show_dist") {
      if (parseInt(val, iv))
        s.lootShowDistance = iv != 0;
    } else if (key == "loot_show_count") {
      if (parseInt(val, iv))
        s.lootShowCount = iv != 0;
    } else if (key == "loot_weapons") {
      if (parseInt(val, iv))
        s.lootShowWeapons = iv != 0;
    } else if (key == "loot_armor") {
      if (parseInt(val, iv))
        s.lootShowArmor = iv != 0;
    } else if (key == "loot_med") {
      if (parseInt(val, iv))
        s.lootShowMedical = iv != 0;
    } else if (key == "loot_scopes") {
      if (parseInt(val, iv))
        s.lootShowScopes = iv != 0;
    } else if (key == "loot_ammo") {
      if (parseInt(val, iv))
        s.lootShowAmmo = iv != 0;
    } else if (key == "loot_throwables") {
      if (parseInt(val, iv))
        s.lootShowThrowables = iv != 0;
    } else if (key == "loot_crates") {
      if (parseInt(val, iv))
        s.lootShowCrates = iv != 0;
    } else if (key == "loot_unknown") {
      if (parseInt(val, iv))
        s.lootShowUnknown = iv != 0;
    }

    if (key == "loot_smart") {
      if (parseInt(val, iv))
        s.lootSmartEnabled = iv != 0;
    } else if (key == "loot_smart_downgrades") {
      if (parseInt(val, iv))
        s.lootSmartHideDowngrades = iv != 0;
    } else if (key == "loot_smart_weapons") {
      if (parseInt(val, iv))
        s.lootSmartMatchWeapons = iv != 0;
    } else if (key == "loot_smart_capacity") {
      if (parseInt(val, iv))
        s.lootSmartRespectCapacity = iv != 0;
    } else if (key == "loot_cap_rifle") {
      if (parseInt(val, iv))
        s.lootCapRifleAmmo = (std::max)(0, (std::min)(600, iv));
    } else if (key == "loot_cap_sniper") {
      if (parseInt(val, iv))
        s.lootCapSniperAmmo = (std::max)(0, (std::min)(300, iv));
    } else if (key == "loot_cap_smg") {
      if (parseInt(val, iv))
        s.lootCapSmgAmmo = (std::max)(0, (std::min)(600, iv));
    } else if (key == "loot_cap_shotgun") {
      if (parseInt(val, iv))
        s.lootCapShotgunAmmo = (std::max)(0, (std::min)(200, iv));
    } else if (key == "loot_cap_meds") {
      if (parseInt(val, iv))
        s.lootCapFullMeds = (std::max)(0, (std::min)(20, iv));
    } else if (key == "loot_cap_boosts") {
      if (parseInt(val, iv))
        s.lootCapBoosts = (std::max)(0, (std::min)(20, iv));
    } else if (key == "loot_cap_bandages") {
      if (parseInt(val, iv))
        s.lootCapBandages = (std::max)(0, (std::min)(30, iv));
    } else if (key == "loot_cap_frags") {
      if (parseInt(val, iv))
        s.lootCapFrags = (std::max)(0, (std::min)(15, iv));
    } else if (key == "loot_cap_smokes") {
      if (parseInt(val, iv))
        s.lootCapSmokes = (std::max)(0, (std::min)(15, iv));
    } else if (key == "loot_cap_other_nades") {
      if (parseInt(val, iv))
        s.lootCapOtherThrowables = (std::max)(0, (std::min)(15, iv));
    } else if (key == "loot_prio") {
      const size_t sp = val.find(' ');
      if (sp != std::string::npos && sp + 1 < val.size()) {
        int pv = 0;
        if (std::sscanf(val.c_str(), "%d", &pv) == 1 && pv > 0) {
          rosesp_logic::SetSmartLootItemPriority(
              s.lootItemPriorities, val.substr(sp + 1),
              rosesp_logic::ClampSmartLootPriority(pv));
        }
      }
    } else if (key == "loot_weapon_color") {
      parseColor3(val, s.lootWeaponColor);
    } else if (key == "loot_armor_color") {
      parseColor3(val, s.lootArmorColor);
    } else if (key == "loot_med_color") {
      parseColor3(val, s.lootMedColor);
    } else if (key == "loot_scope_color") {
      parseColor3(val, s.lootScopeColor);
    } else if (key == "loot_ammo_color") {
      parseColor3(val, s.lootAmmoColor);
    } else if (key == "loot_throwable_color") {
      parseColor3(val, s.lootThrowableColor);
    } else if (key == "loot_crate_color") {
      parseColor3(val, s.lootCrateColor);
    } else if (key == "loot_lv3_color") {
      parseColor3(val, s.lootLv3Color);
    } else if (key == "fps_boost") {
      if (parseInt(val, iv))
        s.fpsBoostEnabled = iv != 0;
    } else if (key == "fps_overlay_cap") {
      if (parseInt(val, iv))
        s.fpsOverlayCap = (iv == 0) ? 0 : (std::max)(30, (std::min)(240, iv));
    } else if (key == "fps_low_overhead") {
      if (parseInt(val, iv))
        s.fpsLowOverheadOverlay = iv != 0;
    } else if (key == "fps_game_priority") {
      if (parseInt(val, iv))
        s.fpsBoostGamePriority = iv != 0;
    } else if (key == "fast_drop") {
      if (parseInt(val, iv))
        s.fastDropEnabled = iv != 0;
    } else if (key == "fast_drop_key") {
      if (parseInt(val, iv))
        s.fastDropKey = (iv >= 0 && iv < 255) ? iv : VK_LSHIFT;
    } else if (key == "fast_drop_speed") {
      if (parseDouble(val, dv))
        s.fastDropSpeed =
            (std::max)(150.0f, (std::min)(680.0f, static_cast<float>(dv)));
    } else if (key == "fast_drop_freefall") {
      if (parseInt(val, iv))
        s.fastDropFreefall = iv != 0;
    } else if (key == "speed_boost") {
      if (parseInt(val, iv))
        s.speedBoostEnabled = iv != 0;
    } else if (key == "speed_boost_key") {
      if (parseInt(val, iv))
        s.speedBoostKey = (iv >= 0 && iv < 255) ? iv : 0;
    } else if (key == "speed_boost_mult") {
      if (parseDouble(val, dv))
        s.speedBoostMult =
            (std::max)(1.00f, (std::min)(6.00f, static_cast<float>(dv)));
    } else if (key == "speed_boost_safe_cap") {
      if (parseInt(val, iv))
        s.speedBoostSafeCap = iv != 0;
    } else if (key == "no_fall_damage") {
      if (parseInt(val, iv))
        s.noFallDamage = iv != 0;
    } else if (key == "telekill") {
      if (parseInt(val, iv))
        s.telekillEnabled = iv != 0;
    } else if (key == "telekill_key") {
      if (parseInt(val, iv))
        s.telekillKey = (iv >= 0 && iv < 255) ? iv : 'T';
    } else if (key == "telekill_use_aimbot") {
      if (parseInt(val, iv))
        s.telekillUseAimbot = iv != 0;
    } else if (key == "telekill_auto_shoot") {
      if (parseInt(val, iv))
        s.telekillAutoShoot = iv != 0;
    } else if (key == "telekill_return") {
      if (parseInt(val, iv))
        s.telekillReturn = iv != 0;
    } else if (key == "telekill_auto_chain") {
      if (parseInt(val, iv))
        s.telekillAutoChain = iv != 0;
    } else if (key == "telekill_predict") {
      if (parseInt(val, iv))
        s.telekillPredict = iv != 0;
    } else if (key == "telekill_mode") {
      if (parseInt(val, iv))
        s.telekillMode = (std::max)(0, (std::min)(2, iv));
    } else if (key == "telekill_priority") {
      if (parseInt(val, iv))
        s.telekillPriority = (std::max)(0, (std::min)(2, iv));
    } else if (key == "telekill_behind_dist") {
      if (parseDouble(val, dv))
        s.telekillBehindDist =
            (std::max)(12.0f, (std::min)(45.0f, static_cast<float>(dv)));
    } else if (key == "telekill_height") {
      if (parseDouble(val, dv))
        s.telekillHeight =
            (std::max)(0.0f, (std::min)(24.0f, static_cast<float>(dv)));
    } else if (key == "telekill_max_range") {
      if (parseDouble(val, dv))
        s.telekillMaxRange =
            (std::max)(0.0f, (std::min)(6000.0f, static_cast<float>(dv)));
    } else if (key == "fast_drop_worker") {
      if (parseInt(val, iv))
        s.fastDropWorker = iv != 0;
    } else if (key == "silent_aim") {
      if (parseInt(val, iv))
        s.silentAim = iv != 0;
    } else if (key == "silent_aim_key") {
      if (parseInt(val, iv))
        s.silentAimKey = (iv >= 0 && iv < 255) ? iv : 0;
    } else if (key == "silent_aim_fov") {
      if (parseDouble(val, dv))
        s.silentAimFov =
            (std::max)(10.0f, (std::min)(600.0f, static_cast<float>(dv)));
    } else if (key == "silent_aim_bone") {
      if (parseInt(val, iv))
        s.silentAimBone = (std::max)(0, (std::min)(5, iv));
    } else if (key == "silent_aim_priority") {
      if (parseInt(val, iv))
        s.silentAimPriority = (std::max)(0, (std::min)(3, iv));
    } else if (key == "silent_aim_range") {
      if (parseInt(val, iv))
        s.silentAimMaxDistance = (std::max)(0, (std::min)(10000, iv));
    } else if (key == "silent_aim_vis_only") {
      if (parseInt(val, iv))
        s.silentAimVisOnly = iv != 0;
    } else if (key == "show_silent_fov") {
      if (parseInt(val, iv))
        s.showSilentFov = iv != 0;
    } else if (key == "silent_fov_color") {
      parseColor3(val, s.silentFovColor);
    } else if (key == "silent_aim_snapline") {
      if (parseInt(val, iv))
        s.silentAimSnapline = iv != 0;
    }
  }
  std::fclose(f);
  return true;
}

// ---------------------------------------------------------------------------
// FPS Booster (safe game CPU priority + low-overhead overlay pacing)
//
// Zero game-memory writes and zero global OS power/timer side effects.
// Cleanly restores process priorities and EcoQoS state on toggle-off or exit.
// ---------------------------------------------------------------------------
struct FpsBoosterManager {
  struct PowerThrottlingStateCompat {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
  };

  using SetProcessInformationFn = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);

  DWORD boundPid = 0;
  HANDLE hGameInfo = nullptr;

  bool gamePriorityApplied = false;
  DWORD origGamePriority = NORMAL_PRIORITY_CLASS;

  bool ecoQosDisabled = false;

  bool overlayPriorityApplied = false;
  DWORD origOverlayPriority = NORMAL_PRIORITY_CLASS;

  SetProcessInformationFn pSetProcInfo = nullptr;
  bool apisResolved = false;

  void EnsureApis() {
    if (apisResolved)
      return;
    apisResolved = true;
    if (HMODULE hK32 = GetModuleHandleW(L"kernel32.dll")) {
      pSetProcInfo = reinterpret_cast<SetProcessInformationFn>(
          GetProcAddress(hK32, "SetProcessInformation"));
    }
  }

  void EnsureGameHandle(DWORD pid) {
    if (pid == 0)
      return;
    if (hGameInfo && boundPid == pid)
      return;
    RestoreGameTweaks();
    if (hGameInfo) {
      CloseHandle(hGameInfo);
      hGameInfo = nullptr;
    }
    boundPid = pid;
    hGameInfo =
        OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
                    FALSE, pid);
  }

  void ApplyGamePriority(bool want) {
    if (!hGameInfo)
      return;
    if (want && !gamePriorityApplied) {
      const DWORD cur = GetPriorityClass(hGameInfo);
      origGamePriority = cur ? cur : NORMAL_PRIORITY_CLASS;
      if (SetPriorityClass(hGameInfo, ABOVE_NORMAL_PRIORITY_CLASS)) {
        SetProcessPriorityBoost(hGameInfo, FALSE);
        gamePriorityApplied = true;
      }
    } else if (!want && gamePriorityApplied) {
      SetPriorityClass(hGameInfo, origGamePriority);
      gamePriorityApplied = false;
    }
  }

  void ApplyEcoQos(bool wantDisable) {
    if (!hGameInfo || !pSetProcInfo)
      return;
    constexpr int kProcessPowerThrottling = 4;
    constexpr ULONG kVersion = 1;
    constexpr ULONG kExecSpeed = 0x1;
    if (wantDisable && !ecoQosDisabled) {
      PowerThrottlingStateCompat st{};
      st.Version = kVersion;
      st.ControlMask = kExecSpeed;
      st.StateMask = 0;
      if (pSetProcInfo(hGameInfo, kProcessPowerThrottling, &st, sizeof(st)))
        ecoQosDisabled = true;
    } else if (!wantDisable && ecoQosDisabled) {
      PowerThrottlingStateCompat st{};
      st.Version = kVersion;
      st.ControlMask = 0;
      st.StateMask = 0;
      pSetProcInfo(hGameInfo, kProcessPowerThrottling, &st, sizeof(st));
      ecoQosDisabled = false;
    }
  }

  void ApplyOverlayPriority(bool wantLower) {
    const HANDLE self = GetCurrentProcess();
    if (wantLower && !overlayPriorityApplied) {
      const DWORD cur = GetPriorityClass(self);
      origOverlayPriority = cur ? cur : NORMAL_PRIORITY_CLASS;
      if (SetPriorityClass(self, BELOW_NORMAL_PRIORITY_CLASS))
        overlayPriorityApplied = true;
    } else if (!wantLower && overlayPriorityApplied) {
      SetPriorityClass(self, origOverlayPriority);
      overlayPriorityApplied = false;
    }
  }

  void RestoreGameTweaks() {
    ApplyGamePriority(false);
    ApplyEcoQos(false);
  }

  void Sync(DWORD targetPid, const Settings &s) {
    EnsureApis();
    const bool boostCpu = s.fpsBoostEnabled && s.fpsBoostGamePriority;
    if (boostCpu)
      EnsureGameHandle(targetPid);
    ApplyGamePriority(boostCpu);
    ApplyEcoQos(boostCpu);
    ApplyOverlayPriority(boostCpu);
  }

  void Restore() {
    RestoreGameTweaks();
    ApplyOverlayPriority(false);
    if (hGameInfo) {
      CloseHandle(hGameInfo);
      hGameInfo = nullptr;
    }
    boundPid = 0;
  }
};

FpsBoosterManager g_fpsBooster;
bool g_fastTextMode = false;

// ---------------------------------------------------------------------------
// Movement controller — Fast Drop & Ground Speed Boost (live-verified)
//
// Chain:
//   *(base + 0x3ACCB28) + 0x10 -> sys.modules["Globals"].player (GameObject)
//   GameObject.__dict__["____components__"] -> MoveUnit
//   MoveUnit.__dict__["_pose"]      -> PlayerPose (0=STAND, 1=CROUCH, 2=PRONE,
//                                      5=FALL, 6=PARACHUTE, 12=HIGH_GLIDE,
//                                      14=LOW_GLIDE, 15=PARA)
//   MoveUnit.__dict__["character"]  -> *(char + 0x10) = native Character*
//   Character + 0x70                -> fallSpeed float XOR *(u32*)(*(+0x78))
//   Character + 0x118               -> verticalVelocity plain float
//   Character + 0x13C..+0x144       -> walkDirection plain float[3] (x, y, z)
//   Character + 0x34                -> world Y altitude
//
// Leaves static tables, const, and gravity untouched. Auto-restores stock
// fallSpeed / walkDirection on key release, pose exit, toggle-off, panic, or
// shutdown.
// ---------------------------------------------------------------------------

class FastDropController {
public:
  bool bound = false;
  bool boostActive = false;
  bool noFallActive = false;
  std::atomic<bool> speedBoostActive{false};
  int currentPose = -1;
  float currentY = 0.0f;
  float currentVy = 0.0f;
  float currentFallSpeed = 0.0f;
  float activeTargetSpeed = 0.0f;
  std::atomic<float> currentBaseWalk{0.0f};
  std::atomic<float> currentBoostedWalk{0.0f};

  ~FastDropController() { Shutdown(); }

  bool ReadCharPos(float outPos[3]) const {
    if (!cppCharVa_ || !g_proc)
      return false;
    return ReadMem(cppCharVa_ + 0x30, outPos, sizeof(float) * 3) &&
           std::isfinite(outPos[0]) && std::isfinite(outPos[1]) &&
           std::isfinite(outPos[2]);
  }

  // Triggers native Character::syncTransform (sub_81FFA0) via cppChar +0x30
  // and dirty flag +0x248 = 1, while zeroing vertical velocity (+0x118).
  bool TeleportTo(float x, float y, float z) {
    if (!cppCharVa_ || !g_proc || !g_canWriteProc || !std::isfinite(x) ||
        !std::isfinite(y) || !std::isfinite(z))
      return false;
    float pos[3] = {x, y, z};
    const float zeroVy = 0.0f;
    const uint8_t dirty = 1;
    const bool okPos = WriteMem(cppCharVa_ + 0x30, pos, sizeof(pos));
    WriteMem(cppCharVa_ + 0x118, &zeroVy, sizeof(zeroVy));
    const bool okDirty = WriteMem(cppCharVa_ + 0x248, &dirty, sizeof(dirty));
    return okPos && okDirty;
  }

  void Tick(const Settings &s, ULONGLONG nowMs, bool forceNoFall = false) {
    if (!g_proc || !g_base)
      return;

    const bool dropOn = s.enabled && s.fastDropEnabled && g_canWriteProc;
    const bool speedOn = s.enabled && s.speedBoostEnabled && g_canWriteProc;
    const bool noFallOn =
        s.enabled && (s.noFallDamage || forceNoFall) && g_canWriteProc;
    const bool tkOn = s.enabled && s.telekillEnabled && g_canWriteProc;
    if (!dropOn && !speedOn && !noFallOn && !tkOn) {
      if (boostActive || noFallApplied_ ||
          speedArmed_.load(std::memory_order_relaxed) ||
          speedBoostActive.load(std::memory_order_relaxed)) {
        Restore();
      }
      if (g_menuOpen && (nl::g_gui.m_tab == 1 || nl::g_gui.m_tab == 2) &&
          nowMs - lastTickMs_ >= 250) {
        lastTickMs_ = nowMs;
        RefreshBinding(nowMs);
        ReadTelemetry();
      }
      return;
    }

    if (nowMs - lastTickMs_ < 16)
      return;
    lastTickMs_ = nowMs;

    if (!cppCharVa_ || nowMs - lastResolveMs_ >= 500) {
      RefreshBinding(nowMs);
    }
    if (!cppCharVa_ || !moveDictVa_) {
      DisarmSpeedWorker(false);
      boostActive = false;
      bound = false;
      return;
    }

    // Read MoveUnit._pose
    int pose = -1;
    uint64_t poseVa = 0;
    float poseF = -1.0f;
    if (ReadPyDictLookupLarge(moveDictVa_, "_pose", poseVa) &&
        ReadPyNumber(poseVa, poseF)) {
      pose = static_cast<int>(poseF);
    }
    currentPose = pose;

    const bool inAir = rosesp_logic::IsFastDropAirPose(pose);

    // ---- Fast Drop (parachute / glider / freefall) ----
    if (dropOn) {
      const bool keyHeld =
          (s.fastDropKey == 0) ? true : IsBindKeyDown(s.fastDropKey);
      const float targetSpeed = rosesp_logic::ComputeFastDropTargetSpeed(
          pose, s.fastDropSpeed, s.fastDropFreefall);
      activeTargetSpeed = targetSpeed;

      if (pose != lastPose_) {
        if (boostActive && !inAir) {
          RestoreForPose(pose);
        } else if (inAir && !boostActive) {
          float fs = 0.0f;
          if (ReadCharFallSpeed(cppCharVa_, fs) && fs >= 30.0f && fs <= 460.0f)
            savedFallSpeed_ = fs;
        }
      }

      if (inAir && keyHeld && targetSpeed > 0.0f) {
        if (!boostActive) {
          float curFs = 0.0f;
          if (ReadCharFallSpeed(cppCharVa_, curFs) && curFs >= 30.0f &&
              curFs <= 460.0f) {
            savedFallSpeed_ = curFs;
          } else {
            savedFallSpeed_ =
                rosesp_logic::DefaultRestoreFallSpeedForPose(pose, 0.0f);
          }
          boostActive = true;
        }
        if (s.fastDropWorker) {
          // The overlay frame rate is not the physics rate: at 30 fps a frame-drip
          // write lands on half the ticks and the descent stutters back toward
          // stock. The 1 ms worker writes the same two fields every tick instead.
          EnsureWorkerStarted();
          workerDropChar_.store(cppCharVa_, std::memory_order_relaxed);
          workerDropTarget_.store(targetSpeed, std::memory_order_relaxed);
          dropArmed_.store(true, std::memory_order_release);
        } else {
          WriteCharFallSpeed(cppCharVa_, targetSpeed);
          float curVy = 0.0f;
          if (Read(cppCharVa_ + 0x118, curVy) && curVy > -targetSpeed) {
            const float wantVy = -targetSpeed;
            WriteMem(cppCharVa_ + 0x118, &wantVy, sizeof(wantVy));
          }
        }
      } else if (boostActive) {
        RestoreForPose(pose);
      }
    } else if (boostActive) {
      RestoreForPose(pose);
    }

    if (!boostActive)
      dropArmed_.store(false, std::memory_order_release);

    lastPose_ = pose;

    // ---- Ground & Water Speed Boost (1ms worker: Stand/Squat/Crawl/Swim) ----
    const bool speedKeyHeld =
        (s.speedBoostKey == 0) ? true : IsBindKeyDown(s.speedBoostKey);
    const bool canSpeedMove = rosesp_logic::IsSpeedMovePose(pose);
    const bool wantSpeed =
        speedOn && canSpeedMove && speedKeyHeld && s.speedBoostMult > 1.005f;
    if (wantSpeed) {
      EnsureWorkerStarted();
      workerCharVa_.store(cppCharVa_, std::memory_order_relaxed);
      workerMult_.store(s.speedBoostMult, std::memory_order_relaxed);
      workerSafeCap_.store(s.speedBoostSafeCap, std::memory_order_relaxed);
      speedArmed_.store(true, std::memory_order_release);
    } else {
      DisarmSpeedWorker(true);
    }

    // ---- No Fall Damage (PlayerFPAppear.inEnhanceJumpMode + ignoreJumpHeight) ----
    if (noFallOn && fpAppearDictVa_ && VerifyPyBoolSingletons()) {
      const uint64_t pyTrueVa = g_base + kPyTrueRva;
      const bool ok1 = WritePyDictBoolKey(fpAppearDictVa_, "inEnhanceJumpMode",
                                          pyTrueVa, enhKeyVa_, enhSlotIdx_);
      const bool ok2 = WritePyDictBoolKey(fpAppearDictVa_, "ignoreJumpHeight",
                                          pyTrueVa, ignKeyVa_, ignSlotIdx_);
      noFallActive = ok1;
      if (ok1 || ok2)
        noFallApplied_ = true;
    } else if (noFallApplied_) {
      RestoreNoFallFlags();
    } else {
      noFallActive = false;
    }

    if (inAir || (g_menuOpen && (nl::g_gui.m_tab == 1 || nl::g_gui.m_tab == 2))) {
      ReadTelemetry();
    }
  }

  void Restore() {
    DisarmSpeedWorker(true);
    dropArmed_.store(false, std::memory_order_release);
    workerDropTarget_.store(0.0f, std::memory_order_relaxed);
    dropKeyPtr_ = 0;
    if (boostActive && cppCharVa_) {
      RestoreForPose(currentPose);
    }
    boostActive = false;
    RestoreNoFallFlags();
  }

  void Shutdown() {
    Restore();
    if (worker_.joinable()) {
      workerStop_.store(true, std::memory_order_release);
      worker_.join();
    }
    workerStop_.store(false, std::memory_order_relaxed);
  }

  void ResetMatch() {
    Restore();
    bound = false;
    cachedGoVa_ = 0;
    moveDictVa_ = 0;
    cppCharVa_ = 0;
    fpAppearDictVa_ = 0;
    enhKeyVa_ = 0;
    enhSlotIdx_ = 0;
    ignKeyVa_ = 0;
    ignSlotIdx_ = 0;
    noFallApplied_ = false;
    noFallActive = false;
    workerCharVa_.store(0, std::memory_order_relaxed);
    currentPose = -1;
    lastPose_ = -1;
    currentBaseWalk.store(0.0f, std::memory_order_relaxed);
    currentBoostedWalk.store(0.0f, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(walkMtx_);
    hasWrittenWalk_ = false;
    baseWalk_[0] = baseWalk_[1] = baseWalk_[2] = 0.0f;
    lastWrittenWalk_[0] = lastWrittenWalk_[1] = lastWrittenWalk_[2] = 0.0f;
  }

private:
  void EnsureWorkerStarted() {
    if (worker_.joinable())
      return;
    workerStop_.store(false, std::memory_order_relaxed);
    worker_ = std::thread([this]() { SpeedWorkerLoop(); });
  }

  void DisarmSpeedWorker(bool restoreMemory) {
    speedArmed_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(walkMtx_);
    if (restoreMemory && hasWrittenWalk_ && cppCharVa_ && g_proc) {
      float curWalk[3]{};
      if (ReadMem(cppCharVa_ + 0x13C, curWalk, sizeof(curWalk)) &&
          std::isfinite(curWalk[0]) && std::isfinite(curWalk[2]) &&
          std::fabs(curWalk[0] - lastWrittenWalk_[0]) < 1.5f &&
          std::fabs(curWalk[2] - lastWrittenWalk_[2]) < 1.5f) {
        float restoreVec[3] = {baseWalk_[0], curWalk[1], baseWalk_[2]};
        WriteMem(cppCharVa_ + 0x13C, restoreVec, sizeof(restoreVec));
      }
    }
    hasWrittenWalk_ = false;
    speedBoostActive.store(false, std::memory_order_relaxed);
    currentBoostedWalk.store(currentBaseWalk.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  }

  void SpeedWorkerLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    while (!workerStop_.load(std::memory_order_acquire)) {
      const bool speedOn = speedArmed_.load(std::memory_order_acquire);
      const bool dropOn = dropArmed_.load(std::memory_order_acquire);
      if (!speedOn && !dropOn) {
        Sleep(12);
        continue;
      }

      // Fast drop first: it owns 0x70 / 0x118 while it is armed.
      if (dropOn) {
        ApplyFastDrop(workerDropChar_.load(std::memory_order_relaxed),
                      workerDropTarget_.load(std::memory_order_relaxed));
      }

      const uint64_t cc = workerCharVa_.load(std::memory_order_relaxed);
      const float mult = workerMult_.load(std::memory_order_relaxed);
      const bool safeCap = workerSafeCap_.load(std::memory_order_relaxed);
      if (speedOn && cc && g_proc && g_canWriteProc) {
        std::lock_guard<std::mutex> lk(walkMtx_);
        if (speedArmed_.load(std::memory_order_relaxed)) {
          ApplySpeedStepLocked(cc, mult, safeCap);
        }
      }

      Sleep(1);
    }
  }

  // Fast drop at physics rate. 0x70 is the XOR-encoded fallSpeed; 0x118 is the
  // plain vertical velocity. Freefall needs both: the encoded field is what the
  // engine integrates, and hasn't caught up yet on the first ticks of a dive.
  void ApplyFastDrop(uint64_t cc, float target) {
    if (!cc || !g_proc || !g_canWriteProc || !std::isfinite(target) ||
        target <= 0.0f)
      return;
    const ULONGLONG now = GetTickCount64();
    if (!dropKeyPtr_ || dropKeyChar_ != cc || now - dropKeyMs_ > 500) {
      uint64_t keyPtr = 0;
      if (!ReadMem(cc + 0x78, &keyPtr, sizeof(keyPtr)) ||
          !PlausiblePointer(keyPtr))
        return;
      uint64_t key = 0;
      if (!ReadMem(keyPtr, &key, sizeof(key)))
        return;
      dropKeyPtr_ = keyPtr;
      dropKeyChar_ = cc;
      dropKey_ = static_cast<uint32_t>(key & 0xFFFFFFFFull);
      dropKeyMs_ = now;
    }
    const uint32_t enc = rosesp_logic::EncodeCharFallSpeed(target, dropKey_);
    WriteMem(cc + 0x70, &enc, sizeof(enc));
    float vy = 0.0f;
    if (ReadMem(cc + 0x118, &vy, sizeof(vy)) && std::isfinite(vy) &&
        vy > -target) {
      const float wantVy = -target;
      WriteMem(cc + 0x118, &wantVy, sizeof(wantVy));
    }
  }

  void ApplySpeedStepLocked(uint64_t cc, float mult, bool safeCap) {
    float walk[3]{};
    if (!ReadMem(cc + 0x13C, walk, sizeof(walk)) || !std::isfinite(walk[0]) ||
        !std::isfinite(walk[2])) {
      return;
    }

    const float horiz = std::sqrt(walk[0] * walk[0] + walk[2] * walk[2]);
    if (horiz < 1.0f) {
      hasWrittenWalk_ = false;
      speedBoostActive.store(false, std::memory_order_relaxed);
      currentBaseWalk.store(0.0f, std::memory_order_relaxed);
      currentBoostedWalk.store(0.0f, std::memory_order_relaxed);
      return;
    }

    const bool matchesOurs =
        hasWrittenWalk_ &&
        std::fabs(walk[0] - lastWrittenWalk_[0]) < 1.0f &&
        std::fabs(walk[2] - lastWrittenWalk_[2]) < 1.0f;

    if (!matchesOurs) {
      if (horiz <= 115.0f) {
        // Fresh stock walk vector written by MoveUnit.updateWalkDirection
        baseWalk_[0] = walk[0];
        baseWalk_[1] = walk[1];
        baseWalk_[2] = walk[2];
      } else if (hasWrittenWalk_) {
        // Engine slightly damped/rotated our scaled vector: preserve stock
        // magnitude along the new direction so high multipliers never runaway
        const float oldBaseH = std::sqrt(baseWalk_[0] * baseWalk_[0] +
                                         baseWalk_[2] * baseWalk_[2]);
        if (oldBaseH >= 1.0f && oldBaseH <= 115.0f) {
          const float dirScale = oldBaseH / horiz;
          baseWalk_[0] = walk[0] * dirScale;
          baseWalk_[1] = walk[1];
          baseWalk_[2] = walk[2] * dirScale;
        } else {
          return;
        }
      } else {
        return;
      }
    }

    const float baseH =
        std::sqrt(baseWalk_[0] * baseWalk_[0] + baseWalk_[2] * baseWalk_[2]);
    currentBaseWalk.store(baseH, std::memory_order_relaxed);

    float outX = baseWalk_[0];
    float outZ = baseWalk_[2];
    const float cap = safeCap ? rosesp_logic::kGroundSpeedHardCap
                              : rosesp_logic::kGroundSpeedMaxCap;
    if (rosesp_logic::ComputeScaledGroundWalk(baseWalk_[0], baseWalk_[2], mult,
                                              outX, outZ, cap)) {
      const bool needWrite =
          !matchesOurs ||
          std::fabs(outX - lastWrittenWalk_[0]) >= 0.25f ||
          std::fabs(outZ - lastWrittenWalk_[2]) >= 0.25f;
      if (needWrite) {
        float outVec[3] = {outX, walk[1], outZ};
        WriteMem(cc + 0x13C, outVec, sizeof(outVec));
        lastWrittenWalk_[0] = outX;
        lastWrittenWalk_[1] = walk[1];
        lastWrittenWalk_[2] = outZ;
      }
      hasWrittenWalk_ = true;
      speedBoostActive.store(true, std::memory_order_relaxed);
      currentBoostedWalk.store(std::sqrt(outX * outX + outZ * outZ),
                               std::memory_order_relaxed);
    } else {
      hasWrittenWalk_ = false;
      speedBoostActive.store(false, std::memory_order_relaxed);
      currentBoostedWalk.store(baseH, std::memory_order_relaxed);
    }
  }

  bool ReadCharFallSpeed(uint64_t cppChar, float &outSpeed) {
    uint32_t enc = 0;
    uint64_t keyPtr = 0;
    uint64_t key = 0;
    if (!Read(cppChar + 0x70, enc))
      return false;
    if (!Read(cppChar + 0x78, keyPtr) || !PlausiblePointer(keyPtr))
      return false;
    if (!Read(keyPtr, key))
      return false;
    return rosesp_logic::DecodeCharFallSpeed(
        enc, static_cast<uint32_t>(key & 0xFFFFFFFFull), outSpeed);
  }

  bool WriteCharFallSpeed(uint64_t cppChar, float speed) {
    uint64_t keyPtr = 0;
    uint64_t key = 0;
    if (!Read(cppChar + 0x78, keyPtr) || !PlausiblePointer(keyPtr))
      return false;
    if (!Read(keyPtr, key))
      return false;
    const uint32_t enc = rosesp_logic::EncodeCharFallSpeed(
        speed, static_cast<uint32_t>(key & 0xFFFFFFFFull));
    return WriteMem(cppChar + 0x70, &enc, sizeof(enc));
  }

  void RestoreForPose(int pose) {
    if (!cppCharVa_) {
      boostActive = false;
      return;
    }
    const float restoreFs =
        rosesp_logic::DefaultRestoreFallSpeedForPose(pose, savedFallSpeed_);
    WriteCharFallSpeed(cppCharVa_, restoreFs);
    float curVy = 0.0f;
    if (Read(cppCharVa_ + 0x118, curVy) && curVy < -75.0f) {
      const float safeVy = -60.0f;
      WriteMem(cppCharVa_ + 0x118, &safeVy, sizeof(safeVy));
    }
    boostActive = false;
  }

  void ReadTelemetry() {
    if (!cppCharVa_)
      return;
    Read(cppCharVa_ + 0x34, currentY);
    Read(cppCharVa_ + 0x118, currentVy);
    ReadCharFallSpeed(cppCharVa_, currentFallSpeed);
    if (!speedBoostActive.load(std::memory_order_relaxed)) {
      float walk[3]{};
      if (ReadMem(cppCharVa_ + 0x13C, walk, sizeof(walk)) &&
          std::isfinite(walk[0]) && std::isfinite(walk[2])) {
        const float h = std::sqrt(walk[0] * walk[0] + walk[2] * walk[2]);
        currentBaseWalk.store(h, std::memory_order_relaxed);
        currentBoostedWalk.store(h, std::memory_order_relaxed);
      }
    }
  }

  void RefreshBinding(ULONGLONG nowMs) {
    lastResolveMs_ = nowMs;
    if (!PlausiblePointer(globalsModVa_)) {
      uint64_t interp = 0, modsVa = 0;
      if (Read(g_base + kPyInterpHeadRva, interp) && PlausiblePointer(interp) &&
          Read(interp + kPyInterpModulesOff, modsVa) &&
          PlausiblePointer(modsVa)) {
        ReadPyDictLookupLarge(modsVa, "Globals", globalsModVa_);
      }
    }
    if (!PlausiblePointer(globalsModVa_)) {
      bound = false;
      return;
    }
    uint64_t gDict = 0, goVa = 0;
    if (!Read(globalsModVa_ + kPyModuleDictOff, gDict) ||
        !PlausiblePointer(gDict) ||
        !ReadPyDictLookupLarge(gDict, "player", goVa) ||
        !PlausiblePointer(goVa) || ReadPyObjectTypeName(goVa) != "GameObject") {
      if (cppCharVa_)
        ResetMatch();
      return;
    }
    if (goVa == cachedGoVa_ && PlausiblePointer(cppCharVa_) &&
        PlausiblePointer(moveDictVa_) && PlausiblePointer(fpAppearDictVa_)) {
      bound = true;
      return;
    }

    const uint64_t goDict = FindPyObjectDict(goVa);
    uint64_t compsVa = 0;
    if (!goDict || !ReadPyDictLookupLarge(goDict, "____components__", compsVa))
      return;
    uint64_t lh[4]{};
    if (!ReadMem(compsVa, lh, sizeof(lh)) || lh[1] != g_base + kPyListTypeRva ||
        lh[2] == 0 || lh[2] > 256 || !PlausiblePointer(lh[3]))
      return;
    const size_t n = static_cast<size_t>(lh[2]);
    std::vector<uint64_t> comps(n);
    if (!ReadMem(lh[3], comps.data(), n * sizeof(uint64_t)))
      return;
    uint64_t foundMd = 0, foundCc = 0, foundFp = 0;
    for (uint64_t c : comps) {
      const std::string tn = ReadPyObjectTypeName(c);
      if (tn == "MoveUnit") {
        const uint64_t md = FindPyObjectDict(c);
        uint64_t chVa = 0, cc = 0;
        if (md && ReadPyDictLookupLarge(md, "character", chVa) &&
            PlausiblePointer(chVa) && Read(chVa + 0x10, cc) &&
            PlausiblePointer(cc)) {
          foundMd = md;
          foundCc = cc;
        }
      } else if (tn == "PlayerFPAppear") {
        const uint64_t fd = FindPyObjectDict(c);
        if (PlausiblePointer(fd))
          foundFp = fd;
      }
    }
    if (foundFp && foundFp != fpAppearDictVa_) {
      fpAppearDictVa_ = foundFp;
      enhKeyVa_ = 0;
      enhSlotIdx_ = 0;
      ignKeyVa_ = 0;
      ignSlotIdx_ = 0;
    }
    if (foundCc && (goVa != cachedGoVa_ || foundCc != cppCharVa_ ||
                    foundMd != moveDictVa_)) {
      DisarmSpeedWorker(false);
      dropArmed_.store(false, std::memory_order_release);
      dropKeyPtr_ = 0;
      cachedGoVa_ = goVa;
      moveDictVa_ = foundMd;
      cppCharVa_ = foundCc;
      workerCharVa_.store(foundCc, std::memory_order_relaxed);
      bound = true;
      boostActive = false;
      lastPose_ = -1;
      ReadTelemetry();
    } else if (foundCc) {
      bound = true;
    }
  }

  bool VerifyPyBoolSingletons() {
    if (!g_proc || !g_base)
      return false;
    if (boolSingletonsBase_ == g_base)
      return boolSingletonsOk_;
    boolSingletonsBase_ = g_base;
    boolSingletonsOk_ = false;
    uint64_t fq[3]{}, tq[3]{};
    const bool falseOk =
        ReadMem(g_base + kPyFalseRva, fq, sizeof(fq)) &&
        fq[1] == g_base + kPyBoolTypeRva &&
        static_cast<int32_t>(fq[2] & 0xFFFFFFFFull) == 0;
    const bool trueOk =
        ReadMem(g_base + kPyTrueRva, tq, sizeof(tq)) &&
        tq[1] == g_base + kPyBoolTypeRva &&
        static_cast<int32_t>(tq[2] & 0xFFFFFFFFull) == 1;
    boolSingletonsOk_ = falseOk && trueOk;
    return boolSingletonsOk_;
  }

  bool WritePyDictBoolKey(uint64_t dictVa, const char *targetKey,
                          uint64_t targetBoolVa, uint64_t &cachedKeyVa,
                          uint32_t &cachedSlot) {
    if (!g_proc || !g_canWriteProc || !PlausiblePointer(dictVa))
      return false;
    uint64_t hdr[10]{};
    if (!ReadMem(dictVa, hdr, sizeof(hdr)) ||
        hdr[1] != g_base + kPyDictTypeRva)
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
    if (cnt == 0)
      return false;
    if (cachedKeyVa && cachedSlot < cnt) {
      PyDictEntry e{};
      const uint64_t entryVa =
          tblVa + static_cast<uint64_t>(cachedSlot) * sizeof(PyDictEntry);
      if (ReadMem(entryVa, &e, sizeof(e)) && e.me_key == cachedKeyVa) {
        if (e.me_value == targetBoolVa)
          return true;
        return WriteMem(entryVa + 0x10ull, &targetBoolVa,
                        sizeof(targetBoolVa));
      }
    }
    std::vector<PyDictEntry> tbl(cnt);
    uint8_t *dst = reinterpret_cast<uint8_t *>(tbl.data());
    const size_t totalBytes = tbl.size() * sizeof(PyDictEntry);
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
    const size_t n = readBytes / sizeof(PyDictEntry);
    for (size_t i = 0; i < n; ++i) {
      if (!PlausiblePointer(tbl[i].me_key))
        continue;
      if (ReadPyString(tbl[i].me_key) == targetKey) {
        cachedKeyVa = tbl[i].me_key;
        cachedSlot = static_cast<uint32_t>(i);
        if (tbl[i].me_value == targetBoolVa)
          return true;
        const uint64_t slotVa =
            tblVa + static_cast<uint64_t>(i) * sizeof(PyDictEntry) + 0x10ull;
        return WriteMem(slotVa, &targetBoolVa, sizeof(targetBoolVa));
      }
    }
    return false;
  }

  void RestoreNoFallFlags() {
    if (noFallApplied_ && fpAppearDictVa_ && VerifyPyBoolSingletons()) {
      const uint64_t pyFalseVa = g_base + kPyFalseRva;
      WritePyDictBoolKey(fpAppearDictVa_, "inEnhanceJumpMode", pyFalseVa,
                         enhKeyVa_, enhSlotIdx_);
      WritePyDictBoolKey(fpAppearDictVa_, "ignoreJumpHeight", pyFalseVa,
                         ignKeyVa_, ignSlotIdx_);
    }
    noFallApplied_ = false;
    noFallActive = false;
  }

  uint64_t globalsModVa_ = 0;
  uint64_t cachedGoVa_ = 0;
  uint64_t moveDictVa_ = 0;
  uint64_t cppCharVa_ = 0;
  uint64_t fpAppearDictVa_ = 0;
  uint64_t enhKeyVa_ = 0;
  uint32_t enhSlotIdx_ = 0;
  uint64_t ignKeyVa_ = 0;
  uint32_t ignSlotIdx_ = 0;
  uint64_t boolSingletonsBase_ = 0;
  bool boolSingletonsOk_ = false;
  bool noFallApplied_ = false;
  ULONGLONG lastResolveMs_ = 0;
  ULONGLONG lastTickMs_ = 0;
  float savedFallSpeed_ = 96.0f;
  int lastPose_ = -1;

  std::mutex walkMtx_;
  std::thread worker_;
  std::atomic<bool> workerStop_{false};
  std::atomic<bool> speedArmed_{false};
  // Fast drop arms independently of the ground boost so freefall and a walk
  // boost never share a state flag.
  std::atomic<bool> dropArmed_{false};
  std::atomic<uint64_t> workerDropChar_{0};
  std::atomic<float> workerDropTarget_{0.0f};
  uint64_t dropKeyPtr_ = 0;
  uint64_t dropKeyChar_ = 0;
  uint32_t dropKey_ = 0;
  ULONGLONG dropKeyMs_ = 0;
  std::atomic<uint64_t> workerCharVa_{0};
  std::atomic<float> workerMult_{1.50f};
  std::atomic<bool> workerSafeCap_{false};
  bool hasWrittenWalk_ = false;
  float baseWalk_[3]{};
  float lastWrittenWalk_[3]{};
};

FastDropController g_fastDrop;

// ---------------------------------------------------------------------------
// No Grass / Hide Bushes controller (live-verified on ros64.exe)
//
// Chain:
//   cppScene     = *(*(base + 0x3202B70) + 0x10)
//   cppLandscape = *(cppScene + 0xBE0)
//   cppMeadow    = *(cppLandscape + 0x1F0)
//   meadowData   = *(cppMeadow + 0x90)
//     XOR ranges: +0x98/+0xA0 (full), +0xB8/+0xC0 (detail),
//                 +0xA8/+0xB0 (fade), +0xC8/+0xD0 (range4)
//   helpers.graphic_settings.ANTI_CHEATING_MEADOW_VIEW_{FULL,DETAIL,FADE}_RANGE
//     PyFloatObject doubles at +0x10 (refreshed by engine every 0.2s)
//   vegMgr1 = *(cppScene + 0x928) -> bool +0x48, float range +0x4C
//   vegMgr2 = *(cppScene + 0x930) -> bool +0x48, float range +0x4C
//
// Zero .text patches. Cleanly restores all stock values on toggle-off, panic,
// or exit.
// ---------------------------------------------------------------------------
class NoGrassController {
public:
  void Tick(const Settings &s, ULONGLONG nowMs) {
    if (!g_proc || !g_base || !g_canWriteProc)
      return;

    const bool wantGrass = s.enabled && s.noGrass;
    const bool wantBushes = s.enabled && s.noBushes;

    if (!wantGrass && !wantBushes) {
      if (grassApplied_ || bushesApplied_)
        Restore();
      return;
    }

    if (nowMs - lastTickMs_ < 150)
      return;
    lastTickMs_ = nowMs;

    ResolvePyFloatsIfNeeded();
    RefreshSceneBinding();

    if (wantGrass) {
      ApplyMeadow(true);
      grassApplied_ = true;
    } else if (grassApplied_) {
      ApplyMeadow(false);
      grassApplied_ = false;
    }

    if (wantBushes) {
      ApplyVeg(true);
      bushesApplied_ = true;
    } else if (bushesApplied_) {
      ApplyVeg(false);
      bushesApplied_ = false;
    }
  }

  void Restore() {
    if (!g_proc || !g_canWriteProc) {
      grassApplied_ = false;
      bushesApplied_ = false;
      return;
    }
    if (grassApplied_) {
      ApplyMeadow(false);
      grassApplied_ = false;
    }
    if (bushesApplied_) {
      ApplyVeg(false);
      bushesApplied_ = false;
    }
  }

private:
  void ResolvePyFloatsIfNeeded() {
    if (havePyFloats_)
      return;
    uint64_t interp = 0, modsVa = 0, gsMod = 0, gsDict = 0;
    if (!Read(g_base + kPyInterpHeadRva, interp) || !PlausiblePointer(interp) ||
        !Read(interp + kPyInterpModulesOff, modsVa) ||
        !PlausiblePointer(modsVa))
      return;
    if (!ReadPyDictLookupLarge(modsVa, "helpers.graphic_settings", gsMod) ||
        !PlausiblePointer(gsMod) ||
        !Read(gsMod + kPyModuleDictOff, gsDict) || !PlausiblePointer(gsDict))
      return;
    uint64_t pF = 0, pD = 0, pFa = 0;
    ReadPyDictLookupLarge(gsDict, "ANTI_CHEATING_MEADOW_VIEW_FULL_RANGE", pF);
    ReadPyDictLookupLarge(gsDict, "ANTI_CHEATING_MEADOW_VIEW_DETAIL_RANGE", pD);
    ReadPyDictLookupLarge(gsDict, "ANTI_CHEATING_MEADOW_VIEW_FADE_RANGE", pFa);
    if (PlausiblePointer(pF) && PlausiblePointer(pD) && PlausiblePointer(pFa)) {
      pyFull_ = pF;
      pyDetail_ = pD;
      pyFade_ = pFa;
      double d1 = 0.0, d2 = 0.0, d3 = 0.0;
      if (Read(pyFull_ + 0x10, d1) && std::isfinite(d1) && d1 > 10.0)
        origPyFull_ = d1;
      if (Read(pyDetail_ + 0x10, d2) && std::isfinite(d2) && d2 > 10.0)
        origPyDetail_ = d2;
      if (Read(pyFade_ + 0x10, d3) && std::isfinite(d3) && d3 > 10.0)
        origPyFade_ = d3;
      havePyFloats_ = true;
    }
  }

  bool ReadXorFloat(uint64_t mData, uint32_t valOff, uint32_t keyOff,
                    float &out) {
    uint32_t enc = 0;
    uint64_t kp = 0, kv = 0;
    if (!Read(mData + valOff, enc) || !Read(mData + keyOff, kp) ||
        !PlausiblePointer(kp) || !Read(kp, kv))
      return false;
    return rosesp_logic::DecodeCharFallSpeed(
        enc, static_cast<uint32_t>(kv & 0xFFFFFFFFull), out);
  }

  void WriteXorFloat(uint64_t mData, uint32_t valOff, uint32_t keyOff,
                     float val) {
    uint64_t kp = 0, kv = 0;
    if (!Read(mData + keyOff, kp) || !PlausiblePointer(kp) || !Read(kp, kv))
      return;
    const uint32_t enc = rosesp_logic::EncodeCharFallSpeed(
        val, static_cast<uint32_t>(kv & 0xFFFFFFFFull));
    WriteMem(mData + valOff, &enc, sizeof(enc));
  }

  void RefreshSceneBinding() {
    uint64_t camReg = 0, cppScene = 0;
    if (!Read(g_base + 0x3202B70, camReg) || !PlausiblePointer(camReg) ||
        !Read(camReg + 0x10, cppScene) || !PlausiblePointer(cppScene)) {
      lastScene_ = 0;
      veg1_ = veg2_ = mData_ = 0;
      return;
    }
    if (cppScene == lastScene_ && (PlausiblePointer(veg1_) || PlausiblePointer(mData_)))
      return;

    lastScene_ = cppScene;
    veg1_ = veg2_ = mData_ = 0;
    Read(cppScene + 0x928, veg1_);
    Read(cppScene + 0x930, veg2_);
    uint64_t cppLand = 0, cppMeadow = 0;
    if (Read(cppScene + 0xBE0, cppLand) && PlausiblePointer(cppLand) &&
        Read(cppLand + 0x1F0, cppMeadow) && PlausiblePointer(cppMeadow)) {
      Read(cppMeadow + 0x90, mData_);
    }

    if (PlausiblePointer(veg1_)) {
      uint8_t e = 1;
      float r = 1000.0f;
      if (Read(veg1_ + 0x48, e) && e == 1)
        origVe1_ = e;
      if (Read(veg1_ + 0x4C, r) && std::isfinite(r) && r > 10.0f)
        origVr1_ = r;
    }
    if (PlausiblePointer(veg2_)) {
      uint8_t e = 1;
      float r = 500.0f;
      if (Read(veg2_ + 0x48, e) && e == 1)
        origVe2_ = e;
      if (Read(veg2_ + 0x4C, r) && std::isfinite(r) && r > 10.0f)
        origVr2_ = r;
    }
    if (PlausiblePointer(mData_)) {
      float f1 = 0.0f, f2 = 0.0f, f3 = 0.0f, f4 = 0.0f;
      if (ReadXorFloat(mData_, 0x98, 0xA0, f1) && f1 > 10.0f)
        origMf_ = f1;
      if (ReadXorFloat(mData_, 0xB8, 0xC0, f2) && f2 > 10.0f)
        origMd_ = f2;
      if (ReadXorFloat(mData_, 0xA8, 0xB0, f3) && f3 > 10.0f)
        origMfa_ = f3;
      if (ReadXorFloat(mData_, 0xC8, 0xD0, f4) && f4 > 10.0f)
        origM4_ = f4;
    }
  }

  void ApplyMeadow(bool hide) {
    if (havePyFloats_) {
      const double z = 0.0;
      WriteMem(pyFull_ + 0x10, hide ? &z : &origPyFull_, sizeof(double));
      WriteMem(pyDetail_ + 0x10, hide ? &z : &origPyDetail_, sizeof(double));
      WriteMem(pyFade_ + 0x10, hide ? &z : &origPyFade_, sizeof(double));
    }
    if (PlausiblePointer(mData_)) {
      WriteXorFloat(mData_, 0x98, 0xA0, hide ? 0.0f : origMf_);
      WriteXorFloat(mData_, 0xB8, 0xC0, hide ? 0.0f : origMd_);
      WriteXorFloat(mData_, 0xA8, 0xB0, hide ? 0.0f : origMfa_);
      WriteXorFloat(mData_, 0xC8, 0xD0, hide ? 0.0f : origM4_);
    }
  }

  void ApplyVeg(bool hide) {
    if (PlausiblePointer(veg1_)) {
      const uint8_t e = hide ? 0u : origVe1_;
      const float r = hide ? 0.0f : origVr1_;
      WriteMem(veg1_ + 0x48, &e, sizeof(e));
      WriteMem(veg1_ + 0x4C, &r, sizeof(r));
    }
    if (PlausiblePointer(veg2_)) {
      const uint8_t e = hide ? 0u : origVe2_;
      const float r = hide ? 0.0f : origVr2_;
      WriteMem(veg2_ + 0x48, &e, sizeof(e));
      WriteMem(veg2_ + 0x4C, &r, sizeof(r));
    }
  }

  ULONGLONG lastTickMs_ = 0;
  bool grassApplied_ = false;
  bool bushesApplied_ = false;
  bool havePyFloats_ = false;
  uint64_t pyFull_ = 0;
  uint64_t pyDetail_ = 0;
  uint64_t pyFade_ = 0;
  double origPyFull_ = 3500.59;
  double origPyDetail_ = 300.23;
  double origPyFade_ = 800.65;

  uint64_t lastScene_ = 0;
  uint64_t veg1_ = 0;
  uint64_t veg2_ = 0;
  uint64_t mData_ = 0;
  uint8_t origVe1_ = 1;
  uint8_t origVe2_ = 1;
  float origVr1_ = 1000.0f;
  float origVr2_ = 500.0f;
  float origMf_ = 3500.59f;
  float origMd_ = 300.23f;
  float origMfa_ = 800.65f;
  float origM4_ = 3500.59f;
};

NoGrassController g_noGrass;

// ---------------------------------------------------------------------------
// Silent Aim controller (live-verified weapon.MechanicalEvaluator.ZAxis)
//
// Every player weapon trajectory (BulletRayShot_FP.doFireShot,
// BulletRayShot_FP.rayShotToRangeShot, BulletFlyShotBase.doFireShot,
// BulletChargeFlyShot.doFireShot) invokes
// MechanicalEvaluator.getRayTrajectory(bulletCount, rail), which computes:
//   rot_vec = rot_quat * ZAxis
//
// `weapon.MechanicalEvaluator.ZAxis` is a module-private claudia.Vector3
// (ob_refcnt == 1, ob_type == base + 0x2D137B0, float[3] payload at pyObj - 0x10).
// Writing the camera-local unit vector toward the locked target into ZAxis - 0x10
// aligns every fired ray/projectile onto that bone while leaving the rendered
// camera and crosshair completely untouched. Restores (0, 0, 1) immediately on
// idle, target exit, menu open, key release, panic, match reset, or shutdown.
// ---------------------------------------------------------------------------
class SilentAimController {
public:
  bool bound = false;
  bool active = false;
  bool redirected = false;
  uint32_t targetId = 0;
  std::string targetName;
  const char *targetTag = "";
  float targetScreenX = 0.0f;
  float targetScreenY = 0.0f;
  float targetDistM = 0.0f;
  float targetErrPx = -1.0f;
  int candCount = 0;
  uint64_t writes = 0;
  uint64_t restores = 0;

  ~SilentAimController() { Restore(); }

  bool EnsureBound(ULONGLONG nowMs) {
    if (!g_proc || !g_base) {
      bound = false;
      zAxisVa_ = 0;
      return false;
    }
    if (PlausiblePointer(zAxisVa_) && (nowMs - lastVerifyMs_ < 1000)) {
      return bound;
    }
    lastVerifyMs_ = nowMs;
    if (PlausiblePointer(zAxisVa_) && VerifyZAxisObject(zAxisVa_)) {
      bound = true;
      return true;
    }
    zAxisVa_ = 0;
    bound = false;

    uint64_t interp = 0, modsVa = 0, mechMod = 0, mechDict = 0, zVa = 0;
    if (!Read(g_base + kPyInterpHeadRva, interp) || !PlausiblePointer(interp) ||
        !Read(interp + kPyInterpModulesOff, modsVa) ||
        !PlausiblePointer(modsVa)) {
      return false;
    }
    if (!ReadPyDictLookupLarge(modsVa, "weapon.MechanicalEvaluator", mechMod) ||
        !PlausiblePointer(mechMod) ||
        !Read(mechMod + kPyModuleDictOff, mechDict) ||
        !PlausiblePointer(mechDict)) {
      return false;
    }
    if (!ReadPyDictLookupLarge(mechDict, "ZAxis", zVa) ||
        !PlausiblePointer(zVa) || !VerifyZAxisObject(zVa)) {
      return false;
    }
    zAxisVa_ = zVa;
    bound = true;
    return true;
  }

  bool ApplyLocalDir(const float localDir[3]) {
    if (!g_canWriteProc || !PlausiblePointer(zAxisVa_))
      return false;
    if (!rosesp_logic::IsSilentAimLocalDirValid(localDir))
      return false;
    if (!redirected ||
        std::fabs(localDir[0] - lastWritten_[0]) > 1.0e-5f ||
        std::fabs(localDir[1] - lastWritten_[1]) > 1.0e-5f ||
        std::fabs(localDir[2] - lastWritten_[2]) > 1.0e-5f) {
      if (!WriteMem(zAxisVa_ - 0x10ull, localDir, sizeof(float) * 3))
        return false;
      lastWritten_[0] = localDir[0];
      lastWritten_[1] = localDir[1];
      lastWritten_[2] = localDir[2];
      ++writes;
    }
    redirected = true;
    return true;
  }

  void Restore() {
    if (redirected && g_proc && g_canWriteProc && PlausiblePointer(zAxisVa_) &&
        VerifyZAxisObject(zAxisVa_)) {
      constexpr float kDefaultZ[3] = {0.0f, 0.0f, 1.0f};
      if (WriteMem(zAxisVa_ - 0x10ull, kDefaultZ, sizeof(kDefaultZ)))
        ++restores;
    }
    redirected = false;
    lastWritten_[0] = 0.0f;
    lastWritten_[1] = 0.0f;
    lastWritten_[2] = 1.0f;
    ClearTarget();
  }

  void ResetMatch() {
    Restore();
    lastVerifyMs_ = 0;
  }

  void ClearTarget() {
    active = false;
    targetId = 0;
    targetName.clear();
    targetTag = "";
    targetScreenX = 0.0f;
    targetScreenY = 0.0f;
    targetDistM = 0.0f;
    targetErrPx = -1.0f;
  }

private:
  bool VerifyZAxisObject(uint64_t va) const {
    if (!PlausiblePointer(va) || va < 0x10010ull)
      return false;
    uint64_t hdr[2]{};
    if (!ReadMem(va, hdr, sizeof(hdr)))
      return false;
    if (hdr[1] != g_base + kClaudiaVector3TypeRva)
      return false;
    // Reference count sanity check (module-private singleton is 1, tolerate small
    // transient increments while getRayTrajectory executes).
    if (hdr[0] == 0 || hdr[0] > 4096)
      return false;
    float v[3]{};
    if (!ReadMem(va - 0x10ull, v, sizeof(v)))
      return false;
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
  }

  uint64_t zAxisVa_ = 0;
  ULONGLONG lastVerifyMs_ = 0;
  float lastWritten_[3] = {0.0f, 0.0f, 1.0f};
};

SilentAimController g_silentAim;

// ---------------------------------------------------------------------------
// Solis Obsidian + Electric Violet Menu Theme & Display Affinity
// ---------------------------------------------------------------------------

void ApplySolisMenuTheme(const Settings &s, bool useDComp) {
  auto &g = nl::g_gui;
  const float ar = (std::max)(0.05f, (std::min)(1.0f, s.menuAccent[0]));
  const float ag = (std::max)(0.05f, (std::min)(1.0f, s.menuAccent[1]));
  const float ab = (std::max)(0.05f, (std::min)(1.0f, s.menuAccent[2]));

  const float winAlpha =
      useDComp ? (std::max)(0.25f, (std::min)(1.00f, s.menuOpacity)) : 1.00f;
  const float cardAlpha = useDComp ? (winAlpha * 0.58f) : 1.00f;
  const float frameAlpha = useDComp ? (winAlpha * 0.72f) : 1.00f;
  const float frameActAlpha =
      useDComp ? (std::min)(1.00f, winAlpha * 0.85f + 0.12f) : 1.00f;
  const float btnAlpha = useDComp ? (winAlpha * 0.78f) : 1.00f;
  const float btnHovAlpha =
      useDComp ? (std::min)(1.00f, winAlpha * 0.88f + 0.10f) : 1.00f;
  const float btnActAlpha =
      useDComp ? (std::min)(1.00f, winAlpha * 0.92f + 0.08f) : 1.00f;

  g.accent_color = {ar, ag, ab, 1.00f};
  g.text = {0.965f, 0.973f, 1.000f, 1.00f};
  g.text_disabled = {0.560f, 0.592f, 0.695f, 1.00f};
  g.border = {0.720f, 0.760f, 0.980f, 0.090f};
  g.window_bg = {0.027f, 0.031f, 0.055f, winAlpha};
  g.group_box_bg = {0.045f, 0.053f, 0.090f, cardAlpha};
  g.frame_inactive = {0.034f, 0.040f, 0.071f, frameAlpha};
  g.frame_active = {0.040f + ar * 0.11f, 0.042f + ag * 0.11f,
                    0.075f + ab * 0.14f, frameActAlpha};
  g.button = {0.055f, 0.063f, 0.106f, btnAlpha};
  g.button_hovered = {0.075f + ar * 0.05f, 0.080f + ag * 0.05f,
                      0.125f + ab * 0.07f, btnHovAlpha};
  g.button_active = {0.095f + ar * 0.08f, 0.095f + ag * 0.08f,
                     0.155f + ab * 0.10f, btnActAlpha};

  ImGuiStyle &style = ImGui::GetStyle();
  style.WindowRounding = 9.0f;
  style.ChildRounding = 7.0f;
  style.FrameRounding = 5.0f;
  style.PopupRounding = 7.0f;
  ImVec4 *c = style.Colors;
  c[ImGuiCol_Text] = g.text.to_vec4(1.0f, false);
  c[ImGuiCol_TextDisabled] = g.text_disabled.to_vec4(1.0f, false);
  c[ImGuiCol_WindowBg] =
      ImVec4(g.window_bg.r, g.window_bg.g, g.window_bg.b, winAlpha);
  c[ImGuiCol_PopupBg] =
      ImVec4(0.055f, 0.063f, 0.105f,
             useDComp ? (std::min)(0.98f, winAlpha + 0.12f) : 0.98f);
  c[ImGuiCol_Border] = g.border.to_vec4(1.0f, false);
  c[ImGuiCol_FrameBg] = g.frame_inactive.to_vec4(1.0f, false);
  c[ImGuiCol_FrameBgHovered] = g.frame_active.to_vec4(0.65f, false);
  c[ImGuiCol_FrameBgActive] = g.frame_active.to_vec4(1.0f, false);
  c[ImGuiCol_ScrollbarGrab] = g.accent_color.to_vec4(0.50f, false);
  c[ImGuiCol_ScrollbarGrabHovered] = g.accent_color.to_vec4(0.80f, false);
  c[ImGuiCol_ScrollbarGrabActive] = g.accent_color.to_vec4(1.00f, false);
  c[ImGuiCol_CheckMark] = g.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_SliderGrab] = g.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_SliderGrabActive] = g.accent_color.to_vec4(1.0f, false);
  c[ImGuiCol_Button] = g.button.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonHovered] = g.button_hovered.to_vec4(1.0f, false);
  c[ImGuiCol_ButtonActive] = g.button_active.to_vec4(1.0f, false);
  c[ImGuiCol_Separator] = g.border.to_vec4(1.0f, false);
  c[ImGuiCol_TextSelectedBg] = g.accent_color.to_vec4(0.42f, false);
}

bool ApplyStreamproofAffinity(HWND hwnd, bool enabled) {
  if (!hwnd)
    return false;
  constexpr DWORD kWdaNone = 0x00000000u;
  constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
  if (SetWindowDisplayAffinity(hwnd,
                               enabled ? kWdaExcludeFromCapture : kWdaNone))
    return true;
  if (enabled) {
    // Fallback for older Windows 10 builds (< 2004): WDA_MONITOR hides pixels.
    constexpr DWORD kWdaMonitor = 0x00000001u;
    return SetWindowDisplayAffinity(hwnd, kWdaMonitor) != 0;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

inline ImU32 ToU32(const float c[4]) {
  const float a = (c[3] > 0.0f && c[3] <= 1.0f) ? c[3] : 1.0f;
  return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], a));
}

inline ImU32 ToU32Alpha(const float c[4], float alpha) {
  const float a = (std::max)(0.0f, (std::min)(1.0f, alpha));
  return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], a));
}

// Motion
//
// entity+0x28 is not a velocity - two entities held 101.0 there for fifteen
// seconds without moving, so it is a per-entity constant. Everything downstream
// of it was therefore fed a fixed number: the fifty-millisecond prediction
// never moved the box, and the lean vector was the same length whether the
// player was sprinting or standing.
//
// Velocity is measured instead, from the position history this tracker already
// keeps, and smoothed. That number is real, so the prediction cancels the lag
// between the read and the frame, and the lean points where the body is
// actually going.
//
// Cadence is time-driven, not distance-driven. Distance-driven looked correct
// on paper and blurred on screen: the old rate was 1.6 radians per world unit,
// and at a sprint of 80 units per second that is 128 rad/s - twenty gait cycles
// a second. Real cadence barely changes with speed; stride length does. A walk
// is about 1.35 Hz, a sprint about 1.7 Hz, and the eye reads that rate long
// before it reads the feet.
// ---------------------------------------------------------------------------
struct MotionState {
  float pos[3] = {0.0f, 0.0f, 0.0f};
  float vel[3] = {0.0f, 0.0f, 0.0f}; // world units per second, smoothed
  float fwd[3] = {0.0f, 0.0f, 1.0f}; // last direction of travel, unit
  float speed = 0.0f;
  float phase = 0.0f;
  float amp = 0.0f;
  double sec = 0.0;
  bool primed = false;
};

std::unordered_map<uint32_t, MotionState> g_motion;

struct VehRiderState {
  ULONGLONG firstSeen = 0;
  ULONGLONG lastSeen = 0;
  ULONGLONG lastActiveAt = 0;
  ULONGLONG anchorTime = 0;
  float anchorPos[3]{};
  float lastYaw = 0.0f;
  bool hadPawn = false;
  bool active = false;
  uint32_t lastRiderId = 0;
  std::string lastRiderName;
  bool lastRiderFriendly = false;
};

std::unordered_map<uint32_t, VehRiderState> g_vehRiders;

double NowSeconds() {
  static const double invFreq = [] {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return f.QuadPart > 0 ? (1.0 / static_cast<double>(f.QuadPart)) : 0.0;
  }();
  if (invFreq > 0.0) {
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * invFreq;
  }
  return static_cast<double>(GetTickCount64()) / 1000.0;
}

// One update per entity per frame. Returns the state the draw calls use, so the
// box, the lean and the gait are all reading the same motion in the same frame.
const MotionState &MotionUpdate(uint32_t id, const float pos[3]) {
  const double now = NowSeconds();
  auto &m = g_motion[id];

  if (!m.primed) {
    std::memcpy(m.pos, pos, sizeof(m.pos));
    m.sec = now;
    m.primed = true;
    return m;
  }

  const float dt = static_cast<float>(now - m.sec);

  // Sub-millisecond back-to-back calls keep the previous anchor intact so no
  // displacement is lost; long stalls re-anchor without spiking velocity.
  if (dt < 0.0005f)
    return m;
  if (dt > 0.5f) {
    std::memcpy(m.pos, pos, sizeof(m.pos));
    m.sec = now;
    return m;
  }

  const float dx = pos[0] - m.pos[0];
  const float dy = pos[1] - m.pos[1];
  const float dz = pos[2] - m.pos[2];
  const float moved = std::sqrt(dx * dx + dy * dy + dz * dz);

  // Respawn, streaming-in and the settle jump all land here: forty metres
  // between two frames is not a player running, and averaging it into the
  // velocity would throw the box across the map for a second afterwards.
  if (moved > 400.0f) {
    std::memcpy(m.pos, pos, sizeof(m.pos));
    m.sec = now;
    return m;
  }

  const float inv = 1.0f / dt;
  const float k = 0.35f; // ~3 frames to settle, still fast enough to lead
  m.vel[0] += (dx * inv - m.vel[0]) * k;
  m.vel[1] += (dy * inv - m.vel[1]) * k;
  m.vel[2] += (dz * inv - m.vel[2]) * k;
  m.speed = std::sqrt(m.vel[0] * m.vel[0] + m.vel[1] * m.vel[1] +
                      m.vel[2] * m.vel[2]);

  // The direction the body is travelling, taken from this frame's movement
  // rather than from the smoothed velocity. The smoothed vector trails by
  // about three frames, and three frames of trail on the shoulders is what
  // made the figure look like it was sliding sideways through a turn.
  //
  // Measured, not read: entity+0x44 is a yaw but its axis convention was never
  // verified, and a wrong convention turns the shoulders ninety degrees.
  // Velocity cannot be wrong about which way a body is going, because it is
  // where the body went.
  const float flatMoved = std::sqrt(dx * dx + dz * dz);
  if (flatMoved > 0.05f) {
    const float wantX = dx / flatMoved;
    const float wantZ = dz / flatMoved;
    m.fwd[0] += (wantX - m.fwd[0]) * 0.60f;
    m.fwd[2] += (wantZ - m.fwd[2]) * 0.60f;
    const float flat = std::sqrt(m.fwd[0] * m.fwd[0] + m.fwd[2] * m.fwd[2]);
    if (flat > 0.0001f) {
      m.fwd[0] /= flat;
      m.fwd[2] /= flat;
    } else {
      m.fwd[0] = 0.0f;
      m.fwd[2] = 1.0f;
    }
  }
  m.fwd[1] = 0.0f;

  std::memcpy(m.pos, pos, sizeof(m.pos));
  m.sec = now;

  // Cadence, driven by ground covered rather than by the clock.
  //
  // A time-driven phase runs at a fixed rate whatever the player is doing, so
  // the legs keep their own rhythm while the body accelerates, and the figure
  // reads as skating. Driving the phase by distance makes a stride a stride:
  // the feet advance exactly as far as the body did, at any speed.
  //
  // Stride length grows with speed the way a real one does - a walk takes
  // short steps quickly, a sprint takes long ones - then clamps so a
  // teleport-sized frame cannot spin the legs.
  const float stride = (std::max)(12.0f, (std::min)(34.0f, m.speed * 0.55f));
  const float strideMoved = (moved > 200.0f) ? 0.0f : moved;
  m.phase += (strideMoved / stride) * 6.2831853f;
  if (m.phase > 6.2831853f)
    m.phase -= 6.2831853f;

  // Fast attack so a player who starts running has a gait immediately; a
  // faster release so the legs stop dead when he does, which is the frame
  // that reads worst when it is wrong.
  const float want = (m.speed > 4.0f) ? 1.0f : 0.0f;
  m.amp += (want - m.amp) * ((want > m.amp) ? 0.40f : 0.50f);

  return m;
}

// Drop entries for entities that left the match, so the map does not grow for
// the length of a session.
void MotionPrune() {
  const double now = NowSeconds();
  for (auto it = g_motion.begin(); it != g_motion.end();) {
    if (now - it->second.sec > 5.0)
      it = g_motion.erase(it);
    else
      ++it;
  }
}

// ---------------------------------------------------------------------------
// Off-screen arrows
//
// Pinned to the edge of the screen, pointing at an entity the projection placed
// outside it. The direction is not guessed: it is the vector from screen centre
// to where the projection actually put him, so the arrow and the radar and the
// box all come from the same number.
// ---------------------------------------------------------------------------
void DrawOffscreenArrow(ImDrawList *dl, float width, float height, float sx,
                        float sy, ImU32 colour) {
  const float cx = width * 0.5f;
  const float cy = height * 0.5f;
  const float dx = sx - cx;
  const float dy = sy - cy;
  const float len = std::sqrt(dx * dx + dy * dy);
  if (len < 1.0f || width < 80.0f || height < 80.0f)
    return;

  const float ux = dx / len;
  const float uy = dy / len;

  // Walk out from the centre until one axis hits the margin, which pins the
  // arrow to the edge without letting it land in a corner it does not belong
  // in.
  const float margin = 34.0f;
  const float hx = cx - margin;
  const float hy = cy - margin;
  const float t = (std::min)(hx / ((std::fabs)(ux) + 1.0e-4f),
                             hy / ((std::fabs)(uy) + 1.0e-4f));
  const ImVec2 tip(cx + ux * t, cy + uy * t);

  const float size = 11.0f;
  const ImVec2 base(tip.x - ux * size, tip.y - uy * size);
  const ImVec2 left(base.x - uy * size * 0.55f, base.y + ux * size * 0.55f);
  const ImVec2 right(base.x + uy * size * 0.55f, base.y - ux * size * 0.55f);

  dl->AddTriangleFilled(tip, left, right, colour);
  dl->AddTriangle(tip, left, right, IM_COL32(16, 16, 16, 210), 1.0f);
}

// ---------------------------------------------------------------------------
// Radar
//
// Top-down, rotated so the camera's forward points up. The rotation comes from
// the camera basis, which is the one orientation in this whole program that has
// been verified against the engine - entity yaw never has, and a radar built on
// an unverified yaw would rotate the world by ninety degrees the first time it
// mattered.
//
// Every dot is the same position the boxes are drawn from, in the same frame,
// so the two views cannot disagree. A dot that is missing here is a box that is
// missing there, which makes the radar a second opinion rather than a second
// implementation.
// ---------------------------------------------------------------------------
void DrawRadar(ImDrawList *dl, Settings &s, const Camera &cam,
               const EntityList &entities, const float localPos[3],
               bool haveLocal, int width, int height) {
  if (!s.showRadar || s.radarSize < 40.0f || s.radarRange < 1.0f)
    return;

  const float radius = s.radarSize * 0.5f;
  const float maxX = (std::max)(0.0f, static_cast<float>(width) - s.radarSize);
  const float maxY = (std::max)(0.0f, static_cast<float>(height) - s.radarSize);
  s.radarPosX = (std::max)(0.0f, (std::min)(maxX, s.radarPosX));
  s.radarPosY = (std::max)(0.0f, (std::min)(maxY, s.radarPosY));

  ImVec2 mid(s.radarPosX + radius, s.radarPosY + radius);

  // Drag the radar directly on screen while the ImGui menu is open.
  static bool draggingRadar = false;
  static ImVec2 dragOff(0.0f, 0.0f);
  if (g_menuOpen) {
    const ImGuiIO &io = ImGui::GetIO();
    const float mdx = io.MousePos.x - mid.x;
    const float mdy = io.MousePos.y - mid.y;
    const bool overRadar = (mdx * mdx + mdy * mdy) <= radius * radius;
    const bool uiBusy = ImGui::IsAnyItemActive() ||
                        ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
    if (!draggingRadar && overRadar && !uiBusy &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      draggingRadar = true;
      dragOff =
          ImVec2(io.MousePos.x - s.radarPosX, io.MousePos.y - s.radarPosY);
    }
    if (draggingRadar) {
      if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        s.radarPosX =
            (std::max)(0.0f, (std::min)(maxX, io.MousePos.x - dragOff.x));
        s.radarPosY =
            (std::max)(0.0f, (std::min)(maxY, io.MousePos.y - dragOff.y));
        mid = ImVec2(s.radarPosX + radius, s.radarPosY + radius);
      } else {
        draggingRadar = false;
      }
    }
  } else {
    draggingRadar = false;
  }

  const ImU32 ring = ToU32(s.radarColor);
  const ImU32 dim = IM_COL32(120, 130, 125, 95);

  dl->AddCircleFilled(mid, radius, IM_COL32(8, 12, 10, 185), 64);
  dl->AddCircle(mid, radius, ring, 64, draggingRadar ? 2.4f : 1.6f);

  for (int i = 1; i <= 3; ++i)
    dl->AddCircle(mid, radius * (0.25f * static_cast<float>(i)), dim, 48, 1.0f);
  dl->AddLine(ImVec2(mid.x - radius, mid.y), ImVec2(mid.x + radius, mid.y), dim,
              1.0f);
  dl->AddLine(ImVec2(mid.x, mid.y - radius), ImVec2(mid.x, mid.y + radius), dim,
              1.0f);

  if (s.radarShowRingLabels && radius >= 65.0f) {
    char halfBuf[16], fullBuf[16];
    std::snprintf(halfBuf, sizeof(halfBuf), "%.0fm",
                  static_cast<double>(s.radarRange * 0.05f));
    std::snprintf(fullBuf, sizeof(fullBuf), "%.0fm",
                  static_cast<double>(s.radarRange * 0.10f));
    dl->AddText(ImVec2(mid.x + 3.0f, mid.y - radius * 0.5f - 7.0f),
                IM_COL32(180, 195, 188, 185), halfBuf);
    dl->AddText(ImVec2(mid.x + 3.0f, mid.y - radius + 3.0f),
                IM_COL32(180, 195, 188, 210), fullBuf);
  }

  float fx = cam.basis[6], fz = cam.basis[8];
  float rx = cam.basis[0], rz = cam.basis[2];
  const float fl = std::sqrt(fx * fx + fz * fz);
  const float rl = std::sqrt(rx * rx + rz * rz);
  if (fl < 1e-4f || rl < 1e-4f)
    return;
  fx /= fl;
  fz /= fl;
  rx /= rl;
  rz /= rl;

  dl->AddTriangleFilled(mid,
                        ImVec2(mid.x - radius * 0.30f, mid.y - radius * 0.92f),
                        ImVec2(mid.x + radius * 0.30f, mid.y - radius * 0.92f),
                        IM_COL32(40, 70, 55, 90));

  if (!haveLocal)
    return;

  const float range = s.radarRange;
  const float r2 = range * range;
  const ImU32 charCol = ToU32(s.boxColor);
  const ImU32 threatCol = ToU32(s.threatColor);
  const ImU32 friendCol = ToU32(s.friendColor);
  const ImU32 vehCol = ToU32(s.vehicleColor);
  const ImU32 vehOccCol = ToU32(s.vehicleOccupiedColor);

  for (const auto &e : entities.items) {
    if (e.id == s.localPlayerId)
      continue;
    if (e.staleGhost)
      continue;
    if (s.teamCheckEsp && !e.isVehicle && !e.isProp && e.friendly)
      continue;
    if (s.hideDead && !e.isVehicle && !e.isProp && e.deadInGame)
      continue;
    const float dx = e.pos[0] - localPos[0];
    const float dy = e.pos[1] - localPos[1];
    const float dz = e.pos[2] - localPos[2];
    if (dx * dx + dz * dz > r2)
      continue;
    if (s.maxDistance > 0 && e.distance > static_cast<float>(s.maxDistance))
      continue;

    const float fwd = dx * fx + dz * fz;
    const float rgt = dx * rx + dz * rz;
    const ImVec2 at(mid.x + (rgt / range) * radius,
                    mid.y - (fwd / range) * radius);

    if (e.isVehicle) {
      if (!s.drawVehicles)
        continue;
      const ImU32 vc = e.occupied ? vehOccCol : vehCol;
      dl->AddRectFilled(ImVec2(at.x - 2.5f, at.y - 2.5f),
                        ImVec2(at.x + 2.5f, at.y + 2.5f), vc);
      if (e.occupied)
        dl->AddCircle(at, 5.5f, vehOccCol, 12, 1.5f);
    } else if (e.isProp) {
      continue;
    } else {
      const ImU32 dotCol =
          e.deadInGame
              ? IM_COL32(150, 150, 155, 175)
              : (e.friendly ? friendCol
                            : ((s.threatAlert && e.aimingAtMe)
                                   ? threatCol
                                   : ((s.showSquads && s.squadColorBoxes &&
                                       e.squadNumber > 0)
                                          ? SquadColorU32(e.squadNumber)
                                          : charCol)));

      if (s.radarShowFacing && !e.deadInGame && !e.synthetic) {
        float dirX = 0.0f, dirY = 0.0f;
        if (rosesp_logic::RadarFacingDir(e.yaw, rx, rz, fx, fz, dirX, dirY)) {
          const float coneLen = 11.0f;
          const float coneHalf = 4.2f;
          const ImVec2 tipL(at.x + dirX * coneLen - dirY * coneHalf,
                            at.y + dirY * coneLen + dirX * coneHalf);
          const ImVec2 tipR(at.x + dirX * coneLen + dirY * coneHalf,
                            at.y + dirY * coneLen - dirX * coneHalf);
          const ImU32 coneCol =
              (dotCol & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 115);
          dl->AddTriangleFilled(at, tipL, tipR, coneCol);
        }
      }

      dl->AddCircleFilled(at, 3.2f, dotCol, 10);
      if (s.showSquads && !e.friendly && !e.deadInGame && e.squadNumber > 0) {
        dl->AddCircle(at, 5.1f, SquadColorU32(e.squadNumber, 230), 12, 1.35f);
      }

      if (s.radarShowHeight && std::fabs(dy) > 25.0f) {
        const float ax = at.x + 6.0f;
        const float ay = at.y;
        if (dy > 25.0f) {
          dl->AddTriangleFilled(ImVec2(ax, ay - 3.0f),
                                ImVec2(ax - 2.5f, ay + 2.0f),
                                ImVec2(ax + 2.5f, ay + 2.0f), dotCol);
        } else {
          dl->AddTriangleFilled(ImVec2(ax, ay + 3.0f),
                                ImVec2(ax - 2.5f, ay - 2.0f),
                                ImVec2(ax + 2.5f, ay - 2.0f), dotCol);
        }
      }
    }
  }

  if (s.drawLoot) {
    const ImU32 crateCol = ToU32(s.lootCrateColor);
    for (const auto &li : entities.loot) {
      if (li.category != rosesp_logic::LootCategory::AirdropCrate &&
          !li.isAirdrop)
        continue;
      if (!EvaluateLootItemForSettings(s, li).show)
        continue;
      const float dx = li.pos[0] - localPos[0];
      const float dz = li.pos[2] - localPos[2];
      if (dx * dx + dz * dz > r2)
        continue;
      const float fwd = dx * fx + dz * fz;
      const float rgt = dx * rx + dz * rz;
      const ImVec2 at(mid.x + (rgt / range) * radius,
                      mid.y - (fwd / range) * radius);
      const float d = 4.0f;
      dl->AddQuadFilled(ImVec2(at.x, at.y - d), ImVec2(at.x + d, at.y),
                        ImVec2(at.x, at.y + d), ImVec2(at.x - d, at.y),
                        crateCol);
      dl->AddQuad(ImVec2(at.x, at.y - d), ImVec2(at.x + d, at.y),
                  ImVec2(at.x, at.y + d), ImVec2(at.x - d, at.y),
                  IM_COL32(12, 14, 18, 220), 1.0f);
    }
  }

  dl->AddTriangleFilled(
      ImVec2(mid.x, mid.y - 5.0f), ImVec2(mid.x - 4.0f, mid.y + 4.0f),
      ImVec2(mid.x + 4.0f, mid.y + 4.0f), ToU32(s.localColor));
  if (g_menuOpen) {
    dl->AddText(ImVec2(s.radarPosX + 4.0f, s.radarPosY + s.radarSize - 14.0f),
                IM_COL32(210, 225, 215, 190), "drag");
  }
}

// ---------------------------------------------------------------------------
// Aimbot
//
// This moves the mouse. It does not touch the game's memory.
//
// The first version wrote the engine's yaw and pitch straight into the local
// entity, and the game hung: one spinning thread, window unresponsive, no crash
// report, three gigabytes still mapped. Writing live engine state from outside
// is a race against the tick that owns those fields, and it is also the most
// visible thing a usermode anti-cheat can look for. Mouse input is neither: the
// engine reads it the same way it reads a hand.
//
// Target selection is by distance to the crosshair, not distance to the player.
// Closest-in-space picks whatever is standing beside you; closest-to-crosshair
// picks what you are actually looking at, which is what "the target" means.
// ---------------------------------------------------------------------------
// Aimbot telemetry. Every one of these is a reason the aimbot can silently do
// nothing: the key is not held, no entity passed the filters, or nothing passed
// was close enough to the crosshair. Reading them off the log beats guessing.
int g_aimCand = 0;      // entities that survived the filters this frame
int g_aimHit = 0;       // 1 when a target was picked
float g_aimErr = -1.0f; // crosshair distance of that target, in pixels
int g_aimHeld = -1;     // -1 disabled, 0 key up, 1 key down
int g_aimSent = 0;      // injected mouse moves, cumulative for the run
int g_aimFails = 0;     // SendInput calls that were rejected
// Learned step scale, 1.0 = the configured gain is being trusted. A value below
// 1 means the loop has seen itself overshoot and has scaled down to stop it.
float g_aimGuard = 1.0f;
uint32_t g_lockedTargetId = 0; // active sticky target while key is held
uint32_t g_aimPreviewId = 0; // active or hovered target shared with RenderFrame
float g_aimPreviewX = 0.0f;
float g_aimPreviewY = 0.0f;
bool g_aimPreviewValid = false;
const char *g_aimPreviewTag = "";

// Visual height used by both the ESP box and AimPoint so standing, crouched,
// and prone postures stay aligned with the rendered character model rather than
// floating at the top of an oversized crouch physics capsule.
float EffectiveBodyHeight(const Entity &e, const Settings &s) {
  float h = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
  if (!e.isVehicle && !e.isProp) {
    if (e.pose == 3 || (h > 0.0f && h < 7.5f))
      return 6.0f;
    if (h >= 7.5f && h < 17.0f)
      return h * s.crouchScale;
  }
  return h;
}

// Where to put the crosshair for this entity: the aim fraction of his visual
// height, walked forward by the measured velocity for the flight time. Shared
// by the aimbot and the triggerbot so the two can never disagree about what
// counts as "on target".
// ---------------------------------------------------------------------------
// Live Enemy Damage Tracking (100% read-only via DamageTextJumpComp._usingList)
//
// In ROS Legacy, remote enemy entity.__dict__["hp"] stays at 100 until death.
// When the local player damages an enemy, the server calls enemy.damage(...)
// with exact hpDamage, which triggers DamageTextJumpComp.showDamageText with
// srcPos = enemy.center_w and the exact integer damage string. We poll
// _usingList read-only each frame, wait 1 frame for atomic settlement of
// srcPos/text, match srcPos to the nearest enemy, and subtract confirmed
// damage from that enemy's tracked health.
// ---------------------------------------------------------------------------
struct DamageSlotTracker {
  uint64_t pendingSrcPosVa = 0;
  uint64_t committedSrcPosVa = 0;
  int seenFrames = 0;
};

struct AppearHitSlotCache {
  uint64_t appearVa = 0;
  uint64_t dictVa = 0;
  uint64_t tblVa = 0;
  uint32_t tblCap = 0;
  uint32_t hitSlot = UINT32_MAX;
  uint64_t hitKeyVa = 0;
  ULONGLONG lastMissMs = 0;
};

struct DamageTrackerState {
  uint64_t sysModulesVa = 0;
  uint64_t uiMgrVa = 0;
  uint64_t uiBgVa = 0;
  uint64_t compVa = 0;
  uint64_t usingListVa = 0;
  ULONGLONG lastResolveMs = 0;
  ULONGLONG lastResolveFailLogMs = 0;
  ULONGLONG lastSkipLogMs = 0;
  uint32_t lastLocalId = 0;
  double lastStepSec = 0.0;
  std::unordered_map<uint64_t, DamageSlotTracker> slots;
  std::unordered_map<uint32_t, rosesp_logic::TrackedEnemyHealth> enemies;
  std::unordered_map<uint32_t, AppearHitSlotCache> appearHitCache;
};

DamageTrackerState g_dmgTrack;

void ResetDamageTracker() {
  g_dmgTrack.uiBgVa = 0;
  g_dmgTrack.compVa = 0;
  g_dmgTrack.usingListVa = 0;
  g_dmgTrack.slots.clear();
  g_dmgTrack.enemies.clear();
  g_dmgTrack.appearHitCache.clear();
}

bool ReadAppearHitAnimReadyTime(uint32_t eid, uint64_t appearVa,
                                ULONGLONG nowMs, double &outTime) {
  outTime = 0.0;
  if (!PlausiblePointer(appearVa))
    return false;
  auto &ac = g_dmgTrack.appearHitCache[eid];
  if (ac.appearVa == appearVa && PlausiblePointer(ac.tblVa) &&
      ac.hitSlot < ac.tblCap) {
    uint64_t valVa = 0;
    if (ReadPyEntryPtr(ac.tblVa, ac.hitSlot, ac.hitKeyVa, valVa) &&
        PlausiblePointer(valVa)) {
      uint64_t q[3]{};
      if (ReadMem(valVa, q, sizeof(q)) && q[1] == g_base + kPyFloatTypeRva) {
        double d = 0.0;
        std::memcpy(&d, &q[2], sizeof(d));
        if (std::isfinite(d)) {
          outTime = d;
          return true;
        }
      }
      return false;
    }
    ac.hitSlot = UINT32_MAX;
  }

  if (ac.appearVa == appearVa && ac.hitSlot == UINT32_MAX &&
      nowMs - ac.lastMissMs < 1000)
    return false;

  ac = AppearHitSlotCache{};
  ac.appearVa = appearVa;
  ac.lastMissMs = nowMs;

  const uint64_t dictVa = FindPyObjectDict(appearVa);
  if (!dictVa)
    return false;
  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return false;
  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
  if (used == 0 || mask > 4096 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return false;
  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 1024u);
  std::vector<PyDictEntry> tbl(cnt);
  if (!ReadMem(tblVa, tbl.data(), tbl.size() * sizeof(PyDictEntry)))
    return false;
  for (uint32_t i = 0; i < cnt; ++i) {
    if (!tbl[i].me_key || !tbl[i].me_value)
      continue;
    if (ReadPyString(tbl[i].me_key) == "hitAnimReadyTime") {
      ac.dictVa = dictVa;
      ac.tblVa = tblVa;
      ac.tblCap = cnt;
      ac.hitSlot = i;
      ac.hitKeyVa = tbl[i].me_key;
      uint64_t q[3]{};
      if (PlausiblePointer(tbl[i].me_value) &&
          ReadMem(tbl[i].me_value, q, sizeof(q)) &&
          q[1] == g_base + kPyFloatTypeRva) {
        double d = 0.0;
        std::memcpy(&d, &q[2], sizeof(d));
        if (std::isfinite(d)) {
          outTime = d;
          return true;
        }
      }
      return false;
    }
  }
  return false;
}

bool IsInGameUiType(const std::string &tn) {
  return tn == "UIBattlegroundsInGame" || tn == "UIMainInGame" ||
         tn.rfind(".UIBattlegroundsInGame") != std::string::npos ||
         tn.rfind(".UIMainInGame") != std::string::npos;
}

bool ResolveDamageTextJumpComp(ULONGLONG nowMs) {
  if (PlausiblePointer(g_dmgTrack.usingListVa)) {
    uint64_t lh[4]{};
    if (ReadMem(g_dmgTrack.usingListVa, lh, sizeof(lh)) &&
        lh[1] == g_base + kPyListTypeRva && lh[2] <= 256) {
      if (nowMs - g_dmgTrack.lastResolveMs < 2000)
        return true;
    } else {
      g_dmgTrack.usingListVa = 0;
      g_dmgTrack.compVa = 0;
      g_dmgTrack.uiBgVa = 0;
    }
  }

  if (g_dmgTrack.usingListVa == 0 && nowMs - g_dmgTrack.lastResolveMs < 500)
    return false;
  g_dmgTrack.lastResolveMs = nowMs;

  auto failLog = [&](const char *stage) {
    if (nowMs - g_dmgTrack.lastResolveFailLogMs >= 5000) {
      g_dmgTrack.lastResolveFailLogMs = nowMs;
      std::printf("[hp] resolve failed at stage=%s\n", stage);
    }
    return false;
  };

  if (!PlausiblePointer(g_dmgTrack.sysModulesVa)) {
    uint64_t interp = 0, mods = 0;
    if (!Read(g_base + kPyInterpHeadRva, interp) || !PlausiblePointer(interp))
      return failLog("interp");
    if (!Read(interp + kPyInterpModulesOff, mods) || !PlausiblePointer(mods))
      return failLog("sys.modules");
    g_dmgTrack.sysModulesVa = mods;
  }

  if (!PlausiblePointer(g_dmgTrack.uiMgrVa)) {
    uint64_t gMod = 0, gDict = 0, uiMgr = 0;
    if (!ReadPyDictLookupLarge(g_dmgTrack.sysModulesVa, "Globals", gMod) ||
        !PlausiblePointer(gMod))
      return failLog("Globals");
    if (!Read(gMod + kPyModuleDictOff, gDict) || !PlausiblePointer(gDict))
      return failLog("Globals.__dict__");
    if (!ReadPyDictLookupLarge(gDict, "uiMgr", uiMgr) ||
        !PlausiblePointer(uiMgr))
      return failLog("uiMgr");
    g_dmgTrack.uiMgrVa = uiMgr;
  }

  const uint64_t uiMgrDict = FindPyObjectDict(g_dmgTrack.uiMgrVa);
  if (!uiMgrDict)
    return failLog("uiMgr.__dict__");

  uint64_t uiBg = 0;
  if (ReadPyDictLookupPtr(uiMgrDict, "____focus_main_ui__", uiBg) &&
      !IsInGameUiType(ReadPyObjectTypeName(uiBg))) {
    uiBg = 0;
  }
  if (!uiBg) {
    uint64_t allUi = 0;
    if (ReadPyDictLookupPtr(uiMgrDict, "____all_ui__", allUi) &&
        PlausiblePointer(allUi)) {
      uint64_t cand = 0;
      if (ReadPyDictLookupLarge(allUi, "UIBattlegroundsInGame", cand) &&
          IsInGameUiType(ReadPyObjectTypeName(cand))) {
        uiBg = cand;
      } else if (ReadPyDictLookupLarge(allUi, "UIMainInGame", cand) &&
                 IsInGameUiType(ReadPyObjectTypeName(cand))) {
        uiBg = cand;
      }
    }
  }
  if (!PlausiblePointer(uiBg)) {
    if (g_dmgTrack.uiBgVa != 0)
      ResetDamageTracker();
    return failLog("UIBattlegroundsInGame");
  }

  if (uiBg == g_dmgTrack.uiBgVa && PlausiblePointer(g_dmgTrack.compVa) &&
      PlausiblePointer(g_dmgTrack.usingListVa)) {
    const uint64_t cd = FindPyObjectDict(g_dmgTrack.compVa);
    uint64_t curUl = 0;
    if (cd && ReadPyDictLookupPtr(cd, "_usingList", curUl) &&
        PlausiblePointer(curUl)) {
      if (curUl != g_dmgTrack.usingListVa) {
        g_dmgTrack.usingListVa = curUl;
        g_dmgTrack.slots.clear();
        std::printf("[hp] refreshed _usingList=0x%llX on comp=0x%llX\n",
                    static_cast<unsigned long long>(curUl),
                    static_cast<unsigned long long>(g_dmgTrack.compVa));
        std::fflush(stdout);
      }
      return true;
    }
    // Fall through to full component rescan if compVa no longer carries
    // _usingList
    g_dmgTrack.compVa = 0;
    g_dmgTrack.usingListVa = 0;
  }

  if (g_dmgTrack.uiBgVa != 0 && uiBg != g_dmgTrack.uiBgVa)
    ResetDamageTracker();
  g_dmgTrack.uiBgVa = uiBg;

  const uint64_t bgDict = FindPyObjectDict(uiBg);
  uint64_t go = 0;
  if (!bgDict || !ReadPyDictLookupPtr(bgDict, "gameObject", go) ||
      !PlausiblePointer(go))
    return failLog("bg.gameObject");

  const uint64_t goDict = FindPyObjectDict(go);
  uint64_t comps = 0;
  if (!goDict || !ReadPyDictLookupPtr(goDict, "____components__", comps) ||
      !PlausiblePointer(comps))
    return failLog("go.____components__");

  uint64_t lq[4]{};
  if (!ReadMem(comps, lq, sizeof(lq)) || lq[1] != g_base + kPyListTypeRva ||
      lq[2] == 0 || lq[2] > 512 || !PlausiblePointer(lq[3]))
    return failLog("____components__list");

  std::vector<uint64_t> compItems(static_cast<size_t>(lq[2]));
  if (!ReadMem(lq[3], compItems.data(), compItems.size() * sizeof(uint64_t)))
    return failLog("____components__items");

  for (uint64_t comp : compItems) {
    if (ReadPyObjectTypeName(comp).find("DamageTextJump") !=
        std::string::npos) {
      const uint64_t cd = FindPyObjectDict(comp);
      uint64_t ul = 0;
      if (cd && ReadPyDictLookupPtr(cd, "_usingList", ul) &&
          PlausiblePointer(ul)) {
        g_dmgTrack.compVa = comp;
        g_dmgTrack.usingListVa = ul;
        uint64_t fl = 0;
        ReadPyDictLookupPtr(cd, "_freeList", fl);
        uint64_t flh[4]{};
        size_t flCount = 0;
        uint64_t sampleItem = 0;
        if (PlausiblePointer(fl) && ReadMem(fl, flh, sizeof(flh)) &&
            flh[1] == g_base + kPyListTypeRva && flh[2] <= 256) {
          flCount = static_cast<size_t>(flh[2]);
          if (flCount > 0 && PlausiblePointer(flh[3]))
            Read(flh[3], sampleItem);
        }
        std::printf("[hp] resolved DamageTextJumpComp=0x%llX _usingList=0x%llX "
                    "_freeList=%zu\n",
                    static_cast<unsigned long long>(comp),
                    static_cast<unsigned long long>(ul), flCount);
        if (PlausiblePointer(sampleItem)) {
          const std::string itType = ReadPyObjectTypeName(sampleItem);
          const uint64_t idict = FindPyObjectDict(sampleItem);
          uint64_t dw = 0, hw = 0, ccw = 0, cppW = 0;
          if (idict) {
            ReadPyDictLookupPtr(idict, "_damage_text", dw);
            ReadPyDictLookupPtr(idict, "_head_text", hw);
          }
          const uint64_t w = PlausiblePointer(dw) ? dw : hw;
          const std::string wType = ReadPyObjectTypeName(w);
          const uint64_t wd = FindPyObjectDict(w);
          if (wd)
            ReadPyDictLookupPtr(wd, "____ccwidget__", ccw);
          const uint64_t cObj = PlausiblePointer(ccw) ? ccw : w;
          const std::string cType = ReadPyObjectTypeName(cObj);
          if (PlausiblePointer(cObj))
            Read(cObj + kCcWidgetCppPtrOff, cppW);
          std::printf("[hp] pool[0] type=%s dict=0x%llX dmgWrap=0x%llX(%s) "
                      "headWrap=0x%llX ccw=0x%llX(%s) cppW=0x%llX\n",
                      itType.c_str(), static_cast<unsigned long long>(idict),
                      static_cast<unsigned long long>(dw), wType.c_str(),
                      static_cast<unsigned long long>(hw),
                      static_cast<unsigned long long>(ccw), cType.c_str(),
                      static_cast<unsigned long long>(cppW));
        }
        std::fflush(stdout);
        return true;
      }
    }
  }
  return failLog("DamageTextJumpComp");
}

void UpdateEnemyHealthTracking(EntityList &entities, const Settings &settings) {
  const ULONGLONG nowMs = GetTickCount64();
  const double nowSec = NowSeconds();
  const float dtSec =
      (g_dmgTrack.lastStepSec > 0.0)
          ? (std::max)(0.0f,
                       (std::min)(0.1f, static_cast<float>(
                                            nowSec - g_dmgTrack.lastStepSec)))
          : (1.0f / 60.0f);
  g_dmgTrack.lastStepSec = nowSec;

  if (settings.localPlayerId != 0 && g_dmgTrack.lastLocalId != 0 &&
      settings.localPlayerId != g_dmgTrack.lastLocalId) {
    ResetDamageTracker();
  }
  if (settings.localPlayerId != 0)
    g_dmgTrack.lastLocalId = settings.localPlayerId;

  std::vector<rosesp_logic::DamageMatchCandidate> cands;
  cands.reserve(32);
  for (const auto &e : entities.items) {
    if (e.isVehicle || e.isProp || e.synthetic || e.id == 0)
      continue;
    if (!IsCharacter(e, settings.localPlayerId))
      continue;
    if (!e.hasHealth || e.maxHp <= 0.0f)
      continue;

    auto &st = g_dmgTrack.enemies[e.id];
    const bool firstSeen = (st.lastSeenMs == 0);
    st.lastSeenMs = nowMs;
    st.maxHp = e.maxHp;

    if (firstSeen) {
      st.trackedHp = e.deadInGame ? 0.0f : ((e.pose == 3) ? 1.0f : e.hp);
      st.trailHp = st.trackedHp;
      st.wasDead = e.deadInGame;
      st.wasWounded = (e.pose == 3);
      st.woundedFrames = st.wasWounded ? 3 : 0;
      st.standingFrames = st.wasWounded ? 0 : 3;
      st.wasHealing = e.isHealing;
      st.healStartMs = e.isHealing ? nowMs : 0;
      if (e.hasShieldRead) {
        st.prevShieldHp = e.shieldHp;
        st.prevMaxShieldHp = e.maxShieldHp;
        st.peakShieldHp = (std::max)(e.shieldHp, e.maxShieldHp);
        st.hasShieldPrev = true;
      }
    } else {
      if (st.wasDead && !e.deadInGame) {
        st.trackedHp = e.hp;
        st.trailHp = e.hp;
        st.lastHitDmg = 0;
        st.pendingPeerShieldDrop = 0.0f;
        st.pendingPeerHitAnimMs = 0;
        st.candShieldFrames = 0;
      }
      st.wasDead = e.deadInGame;

      // 3-frame debounce on pose == 3 (PlayerPose.WOUNDED) to avoid 1-frame
      // downed/revived flickers while tracking real squad knockdowns.
      const bool woundedNow = (!e.deadInGame && e.pose == 3);
      if (woundedNow) {
        ++st.woundedFrames;
        st.standingFrames = 0;
      } else if (!e.deadInGame) {
        ++st.standingFrames;
        st.woundedFrames = 0;
      } else {
        st.woundedFrames = 0;
        st.standingFrames = 0;
      }
      if (e.id != settings.localPlayerId && !e.friendly) {
        if (!st.wasWounded && st.woundedFrames >= 3) {
          st.wasWounded = true;
          if (st.trailHp < st.trackedHp)
            st.trailHp = st.trackedHp;
          st.trackedHp = 1.0f;
          st.pendingPeerShieldDrop = 0.0f;
          st.pendingPeerHitAnimMs = 0;
          std::printf("[hp] downed eid=%u (%s) -> hp 1/%.0f\n", e.id,
                      e.name.empty() ? "-" : e.name.c_str(),
                      static_cast<double>(st.maxHp));
          std::fflush(stdout);
        } else if (st.wasWounded && st.standingFrames >= 3 && !e.deadInGame) {
          st.wasWounded = false;
          st.trackedHp = (std::min)(st.maxHp, 30.0f);
          st.trailHp = st.trackedHp;
          std::printf("[hp] revived eid=%u (%s) -> hp %.0f/%.0f\n", e.id,
                      e.name.empty() ? "-" : e.name.c_str(),
                      static_cast<double>(st.trackedHp),
                      static_cast<double>(st.maxHp));
          std::fflush(stdout);
        } else if (e.deadInGame) {
          st.wasWounded = false;
        }
      } else {
        st.wasWounded = woundedNow;
      }

      if (e.id != settings.localPlayerId && !e.friendly && !e.deadInGame &&
          !st.wasWounded) {
        if (!st.wasHealing && e.isHealing) {
          st.healStartMs = nowMs;
        } else if (st.wasHealing && !e.isHealing && st.healStartMs != 0 &&
                   nowMs > st.healStartMs) {
          const uint64_t durMs = nowMs - st.healStartMs;
          if (rosesp_logic::ApplyEnemyHealCompletion(st, durMs)) {
            std::printf("[hp] heal eid=%u (%s) dur=%.1fs -> hp %.0f/%.0f\n",
                        e.id, e.name.empty() ? "-" : e.name.c_str(),
                        static_cast<double>(durMs) / 1000.0,
                        static_cast<double>(st.trackedHp),
                        static_cast<double>(st.maxHp));
            std::fflush(stdout);
          }
          st.healStartMs = 0;
        }
      } else if (!e.isHealing) {
        st.healStartMs = 0;
      }
      st.wasHealing = e.isHealing;

      // Track replicated armor durability drops (shieldHp) ONLY on confirmed
      // reads, requiring 2 consecutive frames at the lower value and rejecting
      // single-tick drops > 140 (or armor unequips to 0 > 120).
      if (e.hasShieldRead) {
        const float curPeak = (std::max)(e.shieldHp, e.maxShieldHp);
        if (curPeak > st.peakShieldHp)
          st.peakShieldHp = curPeak;

        if (!st.hasShieldPrev) {
          st.prevShieldHp = e.shieldHp;
          st.prevMaxShieldHp = e.maxShieldHp;
          st.hasShieldPrev = true;
          st.candShieldFrames = 0;
        } else {
          const bool sameMaxShield =
              std::fabs(e.maxShieldHp - st.prevMaxShieldHp) < 1.0f;
          if (e.shieldHp < st.prevShieldHp - 0.5f) {
            if (st.candShieldFrames > 0 &&
                std::fabs(e.shieldHp - st.candShieldHp) < 1.0f) {
              ++st.candShieldFrames;
            } else {
              st.candShieldHp = e.shieldHp;
              st.candShieldFrames = 1;
            }
            if (st.candShieldFrames >= 2) {
              const float drop = st.prevShieldHp - e.shieldHp;
              st.prevShieldHp = e.shieldHp;
              st.prevMaxShieldHp = e.maxShieldHp;
              st.candShieldFrames = 0;
              if (sameMaxShield &&
                  rosesp_logic::IsPlausibleArmorDamageDrop(e.shieldHp, drop)) {
                if (nowMs - st.recentShieldDropMs < 200)
                  st.recentShieldDrop += drop;
                else
                  st.recentShieldDrop = drop;
                st.recentShieldDropMs = nowMs;
                if (e.id != settings.localPlayerId && !e.friendly &&
                    !e.deadInGame && !st.wasWounded) {
                  if (nowMs - st.pendingPeerShieldMs < 280)
                    st.pendingPeerShieldDrop += drop;
                  else
                    st.pendingPeerShieldDrop = drop;
                  st.pendingPeerShieldMs = nowMs;
                }
              }
            }
          } else {
            st.candShieldFrames = 0;
            st.prevShieldHp = e.shieldHp;
            st.prevMaxShieldHp = e.maxShieldHp;
          }
        }
      }

      // Track PlayerTPAppear.hitAnimReadyTime for unarmored peer-combat hits.
      if (e.id != settings.localPlayerId && !e.friendly && !e.deadInGame &&
          !woundedNow && PlausiblePointer(e.appearObjVa)) {
        double readyT = 0.0;
        if (ReadAppearHitAnimReadyTime(e.id, e.appearObjVa, nowMs, readyT)) {
          if (st.hasHitAnimPrev && readyT > st.prevHitAnimReadyTime + 0.05) {
            if (st.pendingPeerHitAnimMs == 0 ||
                nowMs - st.pendingPeerHitAnimMs >= 320) {
              st.pendingPeerHitAnimMs = nowMs;
            }
          }
          st.prevHitAnimReadyTime = readyT;
          st.hasHitAnimPrev = true;
        }
      }

      if (e.deadInGame) {
        st.trackedHp = 0.0f;
        st.pendingPeerShieldDrop = 0.0f;
        st.pendingPeerHitAnimMs = 0;
      } else if (e.hp < e.maxHp - 0.5f) {
        if (e.hp < st.trackedHp && st.trailHp < st.trackedHp)
          st.trailHp = st.trackedHp;
        st.trackedHp = (std::max)(0.0f, e.hp);
      }
    }

    if (e.id != settings.localPlayerId && !e.friendly && !e.deadInGame) {
      rosesp_logic::DamageMatchCandidate c{};
      c.id = e.id;
      if (e.hasChestBone) {
        c.center[0] = e.chestPos[0];
        c.center[1] = e.chestPos[1];
        c.center[2] = e.chestPos[2];
      } else if (e.hasPelvisBone) {
        c.center[0] = e.pelvisPos[0];
        c.center[1] = e.pelvisPos[1];
        c.center[2] = e.pelvisPos[2];
      } else {
        const float h = (e.bodyHeight > 1.0f) ? e.bodyHeight : 20.0f;
        c.center[0] = e.pos[0];
        c.center[1] = e.pos[1] + h * 0.5f;
        c.center[2] = e.pos[2];
      }
      cands.push_back(c);
    }
  }

  if (!cands.empty() && ResolveDamageTextJumpComp(nowMs)) {
    uint64_t lh[4]{};
    if (ReadMem(g_dmgTrack.usingListVa, lh, sizeof(lh)) &&
        lh[1] == g_base + kPyListTypeRva && lh[2] <= 256) {
      const size_t n = static_cast<size_t>(lh[2]);
      if (n == 0) {
        g_dmgTrack.slots.clear();
      } else if (PlausiblePointer(lh[3])) {
        std::vector<uint64_t> activeItems(n);
        if (ReadMem(lh[3], activeItems.data(), n * sizeof(uint64_t))) {
          std::unordered_set<uint64_t> activeSet(activeItems.begin(),
                                                 activeItems.end());
          for (auto sit = g_dmgTrack.slots.begin();
               sit != g_dmgTrack.slots.end();) {
            if (activeSet.count(sit->first) == 0)
              sit = g_dmgTrack.slots.erase(sit);
            else
              ++sit;
          }
          auto logSkip = [&](const char *reason, uint64_t itemVa,
                             const char *detail) {
            if (nowMs - g_dmgTrack.lastSkipLogMs >= 1000) {
              g_dmgTrack.lastSkipLogMs = nowMs;
              std::printf("[hp] skip reason=%s item=0x%llX detail=%s (n=%zu)\n",
                          reason, static_cast<unsigned long long>(itemVa),
                          detail ? detail : "-", n);
              std::fflush(stdout);
            }
          };
          for (uint64_t itemVa : activeItems) {
            if (!PlausiblePointer(itemVa))
              continue;
            const uint64_t idict = FindPyObjectDict(itemVa);
            if (!idict) {
              logSkip("no_dict", itemVa, ReadPyObjectTypeName(itemVa).c_str());
              continue;
            }

            uint64_t srcPosVa = 0;
            if (!ReadPyDictLookupPtr(idict, "srcPos", srcPosVa) ||
                !PlausiblePointer(srcPosVa)) {
              logSkip("no_srcPos", itemVa,
                      ReadPyObjectTypeName(itemVa).c_str());
              continue;
            }
            const std::string spType = ReadPyObjectTypeName(srcPosVa);
            if (spType != "Vector3" &&
                spType.rfind(".Vector3") == std::string::npos) {
              if (spType != "NoneType")
                logSkip("srcPos_type", itemVa, spType.c_str());
              continue;
            }

            auto &slot = g_dmgTrack.slots[itemVa];
            if (srcPosVa == slot.committedSrcPosVa)
              continue;

            if (srcPosVa != slot.pendingSrcPosVa) {
              slot.pendingSrcPosVa = srcPosVa;
              slot.seenFrames = 1;
              continue;
            }
            ++slot.seenFrames;

            uint64_t signVa = 0;
            int sign = 0;
            if (ReadPyDictLookupPtr(idict, "sign", signVa)) {
              float sv = 0.0f;
              if (ReadPyNumber(signVa, sv))
                sign = static_cast<int>(std::lround(sv));
            }

            if (!rosesp_logic::IsPlayerDamageSign(sign)) {
              slot.committedSrcPosVa = srcPosVa;
              char sb[32];
              std::snprintf(sb, sizeof(sb), "sign=%d", sign);
              logSkip("sign_filtered", itemVa, sb);
              continue;
            }

            uint64_t dmgWrapVa = 0, headWrapVa = 0;
            ReadPyDictLookupPtr(idict, "_damage_text", dmgWrapVa);
            ReadPyDictLookupPtr(idict, "_head_text", headWrapVa);

            std::string dmgStr;
            int dmg = 0;
            const bool preferHead = (sign == 6 || sign == 7);
            if (preferHead && headWrapVa &&
                ReadCcWidgetDamageText(headWrapVa, dmgStr)) {
              dmg = rosesp_logic::ParseDamageNumber(dmgStr);
            }
            if (dmg <= 0 && dmgWrapVa &&
                ReadCcWidgetDamageText(dmgWrapVa, dmgStr)) {
              dmg = rosesp_logic::ParseDamageNumber(dmgStr);
            }
            if (dmg <= 0 && !preferHead && headWrapVa &&
                ReadCcWidgetDamageText(headWrapVa, dmgStr)) {
              dmg = rosesp_logic::ParseDamageNumber(dmgStr);
            }

            if (dmg <= 0) {
              if (slot.seenFrames >= 8) {
                slot.committedSrcPosVa = srcPosVa;
                std::printf("[hp] drop item=0x%llX sign=%d dmgWrap=0x%llX "
                            "headWrap=0x%llX str='%s'\n",
                            static_cast<unsigned long long>(itemVa), sign,
                            static_cast<unsigned long long>(dmgWrapVa),
                            static_cast<unsigned long long>(headWrapVa),
                            dmgStr.c_str());
                std::fflush(stdout);
              }
              continue;
            }

            float hitPos[3]{};
            if (!ReadMem(srcPosVa - kClaudiaVec3NegOff, hitPos,
                         sizeof(hitPos))) {
              slot.committedSrcPosVa = srcPosVa;
              logSkip("read_srcPos_fail", itemVa, spType.c_str());
              continue;
            }

            slot.committedSrcPosVa = srcPosVa;

            float matchDist = -1.0f;
            const uint32_t hitEid = rosesp_logic::MatchDamagePosToEntity(
                hitPos, cands.data(), cands.size(), 75.0f, &matchDist);
            if (hitEid == 0) {
              float bestDist = -1.0f;
              const uint32_t nearestEid = rosesp_logic::MatchDamagePosToEntity(
                  hitPos, cands.data(), cands.size(), 10000.0f, &bestDist);
              std::printf("[hp] unmatched hit dmg=%d sign=%d "
                          "pos=(%.1f,%.1f,%.1f) cands=%zu nearest=%u(%.1fu)\n",
                          dmg, sign, static_cast<double>(hitPos[0]),
                          static_cast<double>(hitPos[1]),
                          static_cast<double>(hitPos[2]), cands.size(),
                          nearestEid, static_cast<double>(bestDist));
              std::fflush(stdout);
            } else {
              auto &st = g_dmgTrack.enemies[hitEid];
              float shieldDrop = 0.0f;
              if (st.recentShieldDrop > 0.0f &&
                  nowMs >= st.recentShieldDropMs &&
                  (nowMs - st.recentShieldDropMs) <= 260) {
                shieldDrop = st.recentShieldDrop;
                st.recentShieldDrop = 0.0f;
              }
              // Cancel pending peer-combat estimates since this hit was ours.
              st.pendingPeerShieldDrop = 0.0f;
              st.pendingPeerHitAnimMs = 0;
              rosesp_logic::ApplyEnemyDamageHit(st, static_cast<float>(dmg),
                                                0.0f, st.wasDead, nowMs);

              const char *ename = "-";
              for (const auto &e : entities.items) {
                if (e.id == hitEid && !e.name.empty()) {
                  ename = e.name.c_str();
                  break;
                }
              }
              std::printf("[hp] hit eid=%u (%s) dmg=%d shDrop=%.0f sign=%d "
                          "dist=%.1fu -> hp %.0f/%.0f\n",
                          hitEid, ename, dmg, static_cast<double>(shieldDrop),
                          sign, static_cast<double>(matchDist),
                          static_cast<double>(st.trackedHp),
                          static_cast<double>(st.maxHp));
              std::fflush(stdout);
            }
          }
        }
      }
    }
  }

  // Commit enemy-vs-enemy damage signals once the 280 ms local-hit settle
  // window elapses without a matching DamageTextJump event from our shots.
  for (const auto &e : entities.items) {
    if (e.isVehicle || e.isProp || e.synthetic || e.id == 0)
      continue;
    if (e.id == settings.localPlayerId || e.friendly || e.deadInGame ||
        e.pose == 3)
      continue;
    auto it = g_dmgTrack.enemies.find(e.id);
    if (it == g_dmgTrack.enemies.end())
      continue;
    auto &st = it->second;
    const bool recentLocalHit = (st.lastHitMs != 0 && nowMs >= st.lastHitMs &&
                                 (nowMs - st.lastHitMs) <= 380);
    if (st.pendingPeerShieldDrop > 0.5f && nowMs >= st.pendingPeerShieldMs &&
        (nowMs - st.pendingPeerShieldMs) >= 280) {
      const float shDrop = st.pendingPeerShieldDrop;
      st.pendingPeerShieldDrop = 0.0f;
      st.pendingPeerHitAnimMs = 0;
      if (!recentLocalHit) {
        const float refMaxSh = (std::max)(e.maxShieldHp, st.peakShieldHp);
        const float estDmg =
            rosesp_logic::EstimateHpDamageFromArmorDrop(shDrop, refMaxSh);
        if (estDmg >= 1.0f) {
          rosesp_logic::ApplyEnemyDamageHit(st, estDmg, 0.0f, e.deadInGame,
                                            nowMs);
          std::printf(
              "[hp] peer-armor eid=%u (%s) shDrop=%.0f refSh=%.0f -> "
              "estDmg=%.0f -> hp %.0f/%.0f\n",
              e.id, e.name.empty() ? "-" : e.name.c_str(),
              static_cast<double>(shDrop), static_cast<double>(refMaxSh),
              static_cast<double>(estDmg), static_cast<double>(st.trackedHp),
              static_cast<double>(st.maxHp));
          std::fflush(stdout);
        }
      }
    } else if (st.pendingPeerHitAnimMs != 0 &&
               nowMs >= st.pendingPeerHitAnimMs &&
               (nowMs - st.pendingPeerHitAnimMs) >= 280) {
      st.pendingPeerHitAnimMs = 0;
      if (!recentLocalHit && st.pendingPeerShieldDrop <= 0.5f &&
          e.shieldHp <= 0.5f) {
        constexpr float kUnarmoredPeerHitDmg = 22.0f;
        rosesp_logic::ApplyEnemyDamageHit(st, kUnarmoredPeerHitDmg, 0.0f,
                                          e.deadInGame, nowMs);
        std::printf("[hp] peer-hit eid=%u (%s) unarmored -> estDmg=%.0f -> "
                    "hp %.0f/%.0f\n",
                    e.id, e.name.empty() ? "-" : e.name.c_str(),
                    static_cast<double>(kUnarmoredPeerHitDmg),
                    static_cast<double>(st.trackedHp),
                    static_cast<double>(st.maxHp));
        std::fflush(stdout);
      }
    }
  }

  for (auto &e : entities.items) {
    if (e.isVehicle || e.isProp || e.id == 0)
      continue;
    const uint32_t trackId =
        (e.synthetic && e.riderEntityId != 0) ? e.riderEntityId : e.id;
    auto it = g_dmgTrack.enemies.find(trackId);
    if (it == g_dmgTrack.enemies.end())
      continue;
    auto &st = it->second;
    if (!e.synthetic)
      rosesp_logic::StepHealthTrail(st, dtSec, nowMs);
    if (!e.hasHealth && st.maxHp > 0.0f) {
      e.maxHp = st.maxHp;
      e.hp = st.trackedHp;
      e.hasHealth = true;
    }
    if (e.hasHealth && e.maxHp > 0.0f && trackId != settings.localPlayerId &&
        !e.friendly && e.hp >= e.maxHp - 0.5f) {
      e.hp = e.deadInGame ? 0.0f : st.trackedHp;
    }
    e.hpTrail = st.trailHp;
    e.lastHitDmg = st.lastHitDmg;
    e.lastHitMs = st.lastHitMs;
  }

  for (auto it = g_dmgTrack.enemies.begin(); it != g_dmgTrack.enemies.end();) {
    if (nowMs > it->second.lastSeenMs &&
        (nowMs - it->second.lastSeenMs) > 45000) {
      g_dmgTrack.appearHitCache.erase(it->first);
      it = g_dmgTrack.enemies.erase(it);
    } else {
      ++it;
    }
  }
}

void UpdateThreatStates(EntityList &entities, const Settings &settings,
                        const Camera &cam) {
  float localTarget[3]{};
  bool haveLocal = false;
  if (settings.localPlayerId) {
    for (const auto &e : entities.items) {
      if (e.id == settings.localPlayerId) {
        const float lh = EffectiveBodyHeight(e, settings);
        localTarget[0] = e.pos[0];
        localTarget[1] = e.pos[1] + lh * 0.80f;
        localTarget[2] = e.pos[2];
        haveLocal = true;
        break;
      }
    }
  }
  if (!haveLocal && cam.valid) {
    std::memcpy(localTarget, cam.eye, sizeof(localTarget));
    haveLocal = true;
  }

  const bool haveVisList = !g_visibleModels.empty();
  for (auto &e : entities.items) {
    e.aimingAtMe = false;
    e.aimAngleDeg = 180.0f;
    if (!haveLocal || e.id == settings.localPlayerId || e.isVehicle ||
        e.isProp || e.synthetic || e.deadInGame || e.friendly)
      continue;
    if (!IsCharacter(e, settings.localPlayerId))
      continue;
    if (settings.threatMaxDist > 0.0f && e.distance > settings.threatMaxDist)
      continue;
    // Require engine-verified unoccluded visibility (world.model.in_sight) so
    // enemies behind buildings, hills, or floors never trigger false
    // highlights.
    if (haveVisList && !e.inSight)
      continue;
    float enemyEye[3] = {e.pos[0],
                         e.pos[1] + EffectiveBodyHeight(e, settings) * 0.85f,
                         e.pos[2]};
    if (e.hasHeadBone)
      std::memcpy(enemyEye, e.headPos, sizeof(enemyEye));
    const float ang = rosesp_logic::ComputeThreatAngleFromPoints(
        enemyEye, e.yaw, e.pitch, localTarget);
    e.aimAngleDeg = ang;
    e.aimingAtMe = (ang <= settings.threatAngleDeg);
  }
}

void GetEntityHeadPoint(const Entity &e, float headBias, float out[3]) {
  const bool hasSpine2 = (e.boneMask & (1u << rosesp_logic::SKEL_SPINE2)) != 0;
  const bool hasNeck = (e.boneMask & (1u << rosesp_logic::SKEL_NECK)) != 0;
  const bool hasRef = hasSpine2 || hasNeck;
  const float *refPt = hasSpine2 ? e.bones[rosesp_logic::SKEL_SPINE2]
                                 : e.bones[rosesp_logic::SKEL_NECK];
  rosesp_logic::ComputeHeadAimCenter(e.bones[rosesp_logic::SKEL_HEAD], refPt,
                                     hasRef, headBias, out);
}

// Resolve a live animated bone world position for the requested hitbox slot:
//   slotMode: 0=Head, 1=Neck, 2=Upper Chest, 3=Stomach, 4=Pelvis, 5=Nearest
//   Bone
bool ResolveLiveBoneSlot(const Entity &e, int slotMode, float headBias,
                         const Camera *cam, int width, int height, float out[3],
                         const char **outTag = nullptr) {
  if (e.synthetic || !e.hasSkeleton)
    return false;

  auto pickHead = [&]() -> bool {
    if (!e.hasHeadBone)
      return false;
    GetEntityHeadPoint(e, headBias, out);
    if (outTag)
      *outTag = "HEAD";
    return true;
  };
  auto pickNeck = [&]() -> bool {
    if (!e.hasNeckBone)
      return false;
    std::memcpy(out, e.neckPos, 3 * sizeof(float));
    if (outTag)
      *outTag = "NECK";
    return true;
  };
  auto pickChest = [&]() -> bool {
    if (!e.hasChestBone)
      return false;
    std::memcpy(out, e.chestPos, 3 * sizeof(float));
    if (outTag)
      *outTag = "CHEST";
    return true;
  };
  auto pickStomach = [&]() -> bool {
    if (!e.hasStomachBone)
      return false;
    std::memcpy(out, e.stomachPos, 3 * sizeof(float));
    if (outTag)
      *outTag = "STOMACH";
    return true;
  };
  auto pickPelvis = [&]() -> bool {
    if (!e.hasPelvisBone)
      return false;
    std::memcpy(out, e.pelvisPos, 3 * sizeof(float));
    if (outTag)
      *outTag = "PELVIS";
    return true;
  };

  if (slotMode == 5 && cam && cam->valid && width > 0 && height > 0) {
    struct Cand {
      bool ok;
      float p[3];
      const char *tag;
    };
    Cand cands[5]{};
    cands[0].ok = e.hasHeadBone;
    if (cands[0].ok)
      GetEntityHeadPoint(e, headBias, cands[0].p);
    cands[0].tag = "HEAD";

    cands[1].ok = e.hasNeckBone;
    if (cands[1].ok)
      std::memcpy(cands[1].p, e.neckPos, sizeof(cands[1].p));
    cands[1].tag = "NECK";

    cands[2].ok = e.hasChestBone;
    if (cands[2].ok)
      std::memcpy(cands[2].p, e.chestPos, sizeof(cands[2].p));
    cands[2].tag = "CHEST";

    cands[3].ok = e.hasStomachBone;
    if (cands[3].ok)
      std::memcpy(cands[3].p, e.stomachPos, sizeof(cands[3].p));
    cands[3].tag = "STOMACH";

    cands[4].ok = e.hasPelvisBone;
    if (cands[4].ok)
      std::memcpy(cands[4].p, e.pelvisPos, sizeof(cands[4].p));
    cands[4].tag = "PELVIS";

    const float cx = width * 0.5f;
    const float cy = height * 0.5f;
    float bestD2 = 1.0e30f;
    int bestIdx = -1;
    for (int i = 0; i < 5; ++i) {
      if (!cands[i].ok)
        continue;
      const ScreenPoint sp = WorldToScreen(*cam, cands[i].p);
      if (sp.behind)
        continue;
      const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
      const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
      const float d2 = (sx - cx) * (sx - cx) + (sy - cy) * (sy - cy);
      if (d2 < bestD2) {
        bestD2 = d2;
        bestIdx = i;
      }
    }
    if (bestIdx >= 0) {
      std::memcpy(out, cands[bestIdx].p, 3 * sizeof(float));
      if (outTag)
        *outTag = cands[bestIdx].tag;
      return true;
    }
    return pickHead() || pickChest() || pickNeck() || pickStomach() ||
           pickPelvis();
  }

  switch (slotMode) {
  case 0:
    return pickHead() || pickNeck() || pickChest();
  case 1:
    return pickNeck() || pickHead() || pickChest();
  case 2:
    return pickChest() || pickStomach() || pickNeck();
  case 3:
    return pickStomach() || pickChest() || pickPelvis();
  case 4:
    return pickPelvis() || pickStomach() || pickChest();
  default:
    return pickHead() || pickChest() || pickNeck();
  }
}

void AimPointForBone(const Entity &e, const Settings &s, int boneSlot,
                     float out[3], const Camera *cam = nullptr, int width = 0,
                     int height = 0, const char **outTag = nullptr) {
  float base[3]{};
  bool usedBone = false;
  if (boneSlot != 6) {
    usedBone = ResolveLiveBoneSlot(e, boneSlot, s.aimHeadBias, cam, width,
                                   height, base, outTag);
  }
  if (!usedBone) {
    if (outTag)
      *outTag = "BOX";
    const float h = EffectiveBodyHeight(e, s);
    float frac = s.aimHead;
    if (e.riding || e.synthetic) {
      frac = s.riderHead;
    } else if (boneSlot == 1) {
      frac = 0.78f;
    } else if (boneSlot == 2) {
      frac = 0.66f;
    } else if (boneSlot == 3) {
      frac = 0.56f;
    } else if (boneSlot == 4) {
      frac = 0.48f;
    } else if (e.bodyHeight > 0.5f && e.bodyHeight < 10.0f) {
      frac = (std::min)(s.aimHead, 0.70f);
    }
    base[0] = e.pos[0];
    base[1] = e.pos[1] + s.boxOffset + h * frac;
    base[2] = e.pos[2];
  }

  float vel[3] = {0.0f, 0.0f, 0.0f};
  auto it = g_motion.find(e.id);
  if (it != g_motion.end()) {
    vel[0] = it->second.vel[0];
    vel[1] = it->second.vel[1];
    vel[2] = it->second.vel[2];
  }
  if ((e.riding || e.synthetic) && e.vehicleEntId != 0 &&
      (vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]) < 1.0f) {
    auto vit = g_motion.find(e.vehicleEntId);
    if (vit != g_motion.end()) {
      vel[0] = vit->second.vel[0];
      vel[1] = vit->second.vel[1];
      vel[2] = vit->second.vel[2];
    }
  }
  rosesp_logic::ApplyBallisticLeadAndDrop(base, vel, e.distance, s.aimProjSpeed,
                                          s.aimLead, s.aimGravity, out);
}

void AimPoint(const Entity &e, const Settings &s, float out[3],
              const Camera *cam = nullptr, int width = 0, int height = 0,
              const char **outTag = nullptr) {
  AimPointForBone(e, s, s.aimBone, out, cam, width, height, outTag);
}

bool IsAimCandidate(const Entity &e, const Settings &settings) {
  if (e.id == settings.localPlayerId)
    return false;
  if (e.isVehicle || e.isProp || e.deadInGame || e.staleGhost)
    return false;
  if (!IsCharacter(e, settings.localPlayerId))
    return false;
  // A marked handle is never a target. The aim paths shipped with no
  // friendly gate at all, which meant silent aim would redirect a shot
  // into a team-mate's chest the moment he crossed the crosshair.
  if (settings.friendSkipAim && e.friendly)
    return false;
  if (settings.aimMaxDistance > 0 && e.distance > settings.aimMaxDistance)
    return false;
  return true;
}

const Entity *PickAimTarget(const Camera &cam, const EntityList &entities,
                            const Settings &settings, int width, int height,
                            float fovPx, uint32_t &lockedId, int *candOut,
                            float &outX, float &outY, float &outD2,
                            const char **outTag = nullptr) {
  const float cx = width * 0.5f;
  const float cy = height * 0.5f;
  const float maxD2 = fovPx * fovPx;
  const float keepD2 = (fovPx * 1.75f) * (fovPx * 1.75f);

  const Entity *lockedMatch = nullptr;
  float lockedX = 0.0f, lockedY = 0.0f, lockedD2 = 0.0f;
  const char *lockedTag = "";

  const Entity *best = nullptr;
  float bestPri = 1.0e30f;
  float bestD2 = maxD2;
  float bestX = 0.0f, bestY = 0.0f;
  const char *bestTag = "";

  if (candOut)
    *candOut = 0;

  for (const auto &e : entities.items) {
    if (!IsAimCandidate(e, settings))
      continue;
    if (candOut)
      ++(*candOut);

    float targetPt[3] = {0.0f, 0.0f, 0.0f};
    const char *tag = "";
    AimPoint(e, settings, targetPt, &cam, width, height, &tag);

    const ScreenPoint sp = WorldToScreen(cam, targetPt);
    if (sp.behind)
      continue;

    const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
    const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
    const float dx = sx - cx;
    const float dy = sy - cy;
    const float d2 = dx * dx + dy * dy;

    if (settings.stickyAim && lockedId && e.id == lockedId && d2 < keepD2) {
      lockedMatch = &e;
      lockedX = sx;
      lockedY = sy;
      lockedD2 = d2;
      lockedTag = tag;
    }
    if (d2 < maxD2) {
      const float pri = rosesp_logic::TargetPriorityScore(
          settings.aimPriority, d2, e.hasHealth, e.hp, e.distance,
          e.aimingAtMe);
      if (pri < bestPri) {
        bestPri = pri;
        bestD2 = d2;
        best = &e;
        bestX = sx;
        bestY = sy;
        bestTag = tag;
      }
    }
  }

  if (lockedMatch) {
    outX = lockedX;
    outY = lockedY;
    outD2 = lockedD2;
    if (outTag)
      *outTag = lockedTag;
    return lockedMatch;
  }
  if (best) {
    lockedId = settings.stickyAim ? best->id : 0;
    outX = bestX;
    outY = bestY;
    outD2 = bestD2;
    if (outTag)
      *outTag = bestTag;
    return best;
  }
  if (!settings.stickyAim)
    lockedId = 0;
  if (outTag)
    *outTag = "";
  return nullptr;
}

// Ceiling on a single frame's injected movement, in mouse counts. A 600 px FOV
// at one count per pixel is crossed in three frames at this limit; anything
// larger is a flick the player did not ask for.
constexpr float kAimStepLimit = 260.0f;

// The game applies injected mouse deltas once per rendered frame. Re-sending a
// correction before that frame has happened measures the same stale camera and
// stacks the movement, so the gate allows one step per distinct camera sample
// and one retry after this much dead time. 55 ms is >3 frames at 60 fps and
// >2 frames at 45 fps, so healthy 60-70 fps scoped frames never false-stall.
constexpr ULONGLONG kAimStallMs = 55;

int g_aimSkipped = 0;      // frames the control-rate gate held back
int g_aimRecenter = 0;     // cursor re-centres forced by a swallowed command
HWND g_gameHwnd = nullptr; // the target window, for cursor re-centring
// The gate lives at file scope so the once-per-second telemetry line can report
// how many steps were admitted against how many frames were held back.
rosesp_logic::AimSampleGate g_aimGate;

// A relative SendInput move is clamped by the desktop cursor position: once the
// hidden cursor reaches a screen edge, every further count in that direction is
// discarded and the aim goes quiet until a target crosses the other way. This
// only runs when the camera provably did not react to the previous command, so
// a game that reads the cursor position never sees it.
void RecenterGameCursor() {
  if (!g_gameHwnd)
    return;
  RECT rc{};
  if (!GetClientRect(g_gameHwnd, &rc))
    return;
  POINT c{(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
  if (!ClientToScreen(g_gameHwnd, &c))
    return;
  SetCursorPos(c.x, c.y);
  ++g_aimRecenter;
}

void UpdateAimbot(const Camera &cam, const EntityList &entities,
                  Settings &settings, int width, int height) {
  static rosesp_logic::AimLoopState g_aimLoop;
  static uint32_t prevTargetId = 0;
  static double lastAimSec = 0.0;
  static ULONGLONG lockedLostSinceMs = 0;
  // What the last accepted step was looking at, so a retry can tell "the view
  // did not move at all" from "the view moved, and it was not because of us".
  static float lastCmdMag = 0.0f;
  static bool haveCmdMag = false;
  static ULONGLONG lastRecenterMs = 0;
  static float prevZoomFovY = 0.0f;
  static int consecutiveStalls = 0;

  const double nowSec = NowSeconds();
  const ULONGLONG nowMs = GetTickCount64();

  g_aimCand = 0;
  g_aimHit = 0;
  g_aimErr = -1.0f;
  g_aimHeld = -1;
  g_aimPreviewId = 0;
  g_aimPreviewValid = false;
  g_aimPreviewTag = "";

  if (!settings.aimbot || !cam.valid || !settings.localPlayerId || g_menuOpen) {
    g_lockedTargetId = 0;
    lockedLostSinceMs = 0;
    prevTargetId = 0;
    g_aimGate.Reset();
    haveCmdMag = false;
    lastAimSec = 0.0;
    prevZoomFovY = 0.0f;
    consecutiveStalls = 0;
    rosesp_logic::AimLoopIdle(g_aimLoop);
    return;
  }

  const bool keyDown = settings.aimKey == 0 || IsBindKeyDown(settings.aimKey);
  g_aimHeld = keyDown ? 1 : 0;
  if (!g_aimHeld) {
    g_lockedTargetId = 0;
    lockedLostSinceMs = 0;
    prevTargetId = 0;
    g_aimGate.Reset();
    haveCmdMag = false;
    lastAimSec = 0.0;
    prevZoomFovY = 0.0f;
    consecutiveStalls = 0;
    rosesp_logic::AimLoopIdle(g_aimLoop);
    if (settings.enabled) {
      uint32_t hoverId = 0;
      float hx = 0.0f, hy = 0.0f, hScore = 0.0f;
      const char *htag = "";
      const float effFov = rosesp_logic::EffectiveFovRadiusPx(settings.aimFov);
      if (const Entity *hover = PickAimTarget(cam, entities, settings, width,
                                              height, effFov, hoverId,
                                              nullptr, hx, hy, hScore, &htag)) {
        g_aimPreviewId = hover->id;
        g_aimPreviewX = hx;
        g_aimPreviewY = hy;
        g_aimPreviewValid = true;
        g_aimPreviewTag = htag;
      }
    }
    return;
  }

  const float cx = width * 0.5f;
  const float cy = height * 0.5f;
  float bestScore = 0.0f;
  float bestX = 0.0f;
  float bestY = 0.0f;
  const char *bestTag = "";
  const float effFov = rosesp_logic::EffectiveFovRadiusPx(settings.aimFov);
  const Entity *best = PickAimTarget(
      cam, entities, settings, width, height, effFov, g_lockedTargetId,
      &g_aimCand, bestX, bestY, bestScore, &bestTag);

  if (!best) {
    // Grace window: hold the sticky target ID for 180 ms before clearing so a
    // single transient occlusion/mount frame does not drop lock.
    if (settings.stickyAim && g_lockedTargetId != 0) {
      if (lockedLostSinceMs == 0)
        lockedLostSinceMs = nowMs;
      else if (nowMs - lockedLostSinceMs > 180) {
        g_lockedTargetId = 0;
        lockedLostSinceMs = 0;
      }
    } else {
      g_lockedTargetId = 0;
      lockedLostSinceMs = 0;
    }
    prevTargetId = 0;
    haveCmdMag = false;
    rosesp_logic::AimLoopIdle(g_aimLoop);
    return;
  }
  lockedLostSinceMs = 0;

  g_aimPreviewId = best->id;
  g_aimPreviewX = bestX;
  g_aimPreviewY = bestY;
  g_aimPreviewValid = true;
  g_aimPreviewTag = bestTag;

  if (best->id != prevTargetId) {
    prevTargetId = best->id;
    // New engagement: drop the old remainder and error history, but keep the
    // learned guard - it describes the game's sensitivity, not this target.
    // The gate is not reset: it tracks the camera, and the target's screen
    // position came from the current sample either way.
    rosesp_logic::AimLoopIdle(g_aimLoop);
    haveCmdMag = false;
  }

  g_aimHit = 1;
  g_aimErr = std::sqrt(bestScore);

  const float errX = bestX - cx;
  const float errY = bestY - cy;

  // Detect hipfire <-> ADS/scope transitions: pixel scale jumps 2x-8x when
  // scoping, so clear stale hipfire error history and restore guard cleanly.
  const float curFovY =
      (cam.proj[5] > 0.05f)
          ? (2.0f * std::atan(1.0f / cam.proj[5]) * rosesp_logic::kRadToDeg)
          : 60.0f;
  if (prevZoomFovY > 1.0f && std::fabs(curFovY - prevZoomFovY) > 6.0f) {
    rosesp_logic::AimLoopIdle(g_aimLoop);
    g_aimLoop.guardX = 1.0f;
    g_aimLoop.guardY = 1.0f;
    g_aimGate.Reset();
    haveCmdMag = false;
    lastAimSec = 0.0;
    consecutiveStalls = 0;
  }
  prevZoomFovY = curFovY;

  const float zoomScale =
      rosesp_logic::ComputeScopeZoomScale(cam.proj[5], settings.aimZoomComp);

  // One control step per camera sample. Without this the 240 Hz loop feeds four
  // corrections into one game frame and the loop attacks its own echo.
  float viewSig[12]{};
  std::memcpy(viewSig, cam.eye, sizeof(cam.eye));
  std::memcpy(viewSig + 3, cam.basis, sizeof(cam.basis));
  const float dz =
      (std::max)(rosesp_logic::kMinAimDeadzonePx, settings.aimDeadzone);
  const bool wantStep = (std::fabs)(errX) > dz || (std::fabs)(errY) > dz;
  if (!g_aimGate.Accept(viewSig, 12, nowMs, kAimStallMs, wantStep)) {
    ++g_aimSkipped;
    return;
  }

  // Only re-center the hidden cursor after multiple consecutive stalls
  // (>= 165 ms truly clamped cursor) so a single 60-70 fps frame dip while
  // scoped never calls SetCursorPos and kicks the optic off target.
  const float cmdMag = std::sqrt(errX * errX + errY * errY);
  if (g_aimGate.lastWasStall) {
    ++consecutiveStalls;
  } else {
    consecutiveStalls = 0;
  }
  const int recenterThresh = (curFovY < 45.0f) ? 4 : 3;
  if (consecutiveStalls >= recenterThresh && haveCmdMag &&
      cmdMag >= lastCmdMag * 0.90f && nowMs - lastRecenterMs >= 500) {
    lastRecenterMs = nowMs;
    consecutiveStalls = 0;
    RecenterGameCursor();
  }

  const float dt =
      (lastAimSec > 0.0)
          ? (std::max)(0.002f, (std::min)(0.05f, static_cast<float>(
                                                     nowSec - lastAimSec)))
          : (1.0f / 60.0f);
  lastAimSec = nowSec;

  // The step is a closed loop, not a fixed multiplier. It refuses to ask for
  // more movement than the gap that is left, and scales itself down whenever
  // it sees its own overshoot - which is what used to throw the crosshair past
  // the target and out of the FOV a second into a fight.
  int moveX = 0, moveY = 0;
  rosesp_logic::AimLoopStep(g_aimLoop, errX, errY, settings.aimGain,
                            settings.aimSmooth, zoomScale, dt,
                            settings.aimDeadzone, kAimStepLimit, moveX, moveY);
  g_aimGuard = (std::min)(g_aimLoop.guardX, g_aimLoop.guardY);
  lastCmdMag = cmdMag;
  haveCmdMag = true;

  if (moveX == 0 && moveY == 0)
    return;

  INPUT in{};
  in.type = INPUT_MOUSE;
  in.mi.dx = moveX;
  in.mi.dy = moveY;
  in.mi.dwFlags = MOUSEEVENTF_MOVE;
  if (SendInput(1, &in, sizeof(INPUT)) == 1)
    ++g_aimSent;
  else
    ++g_aimFails;
}

void UpdateSilentAim(const Camera &cam, const EntityList &entities,
                     const Settings &s, int width, int height,
                     ULONGLONG nowMs) {
  g_silentAim.candCount = 0;

  if (!s.enabled || !s.silentAim || !g_canWriteProc || !cam.valid ||
      !s.localPlayerId || g_menuOpen) {
    g_silentAim.Restore();
    if (g_menuOpen && nl::g_gui.m_tab == 9)
      g_silentAim.EnsureBound(nowMs);
    return;
  }

  if (!g_silentAim.EnsureBound(nowMs)) {
    g_silentAim.Restore();
    return;
  }

  const bool keyActive =
      (s.silentAimKey == 0) || IsBindKeyDown(s.silentAimKey);
  if (!keyActive) {
    g_silentAim.Restore();
    return;
  }

  const float cx = static_cast<float>(width) * 0.5f;
  const float cy = static_cast<float>(height) * 0.5f;
  const float effSilentFov = rosesp_logic::EffectiveFovRadiusPx(s.silentAimFov);
  const float maxD2 = effSilentFov * effSilentFov;

  const Entity *best = nullptr;
  float bestPri = 1.0e30f;
  float bestD2 = maxD2;
  float bestX = 0.0f, bestY = 0.0f;
  float bestPt[3]{};
  const char *bestTag = "";

  for (const auto &e : entities.items) {
    if (e.id == s.localPlayerId)
      continue;
    if (e.isVehicle || e.isProp || e.deadInGame || e.staleGhost)
      continue;
    if (!IsCharacter(e, s.localPlayerId))
      continue;
    if (s.friendSkipAim && e.friendly)
      continue;
    if (s.silentAimMaxDistance > 0 && e.distance > s.silentAimMaxDistance)
      continue;
    if (s.silentAimVisOnly && !e.inSight)
      continue;

    ++g_silentAim.candCount;

    float pt[3]{};
    const char *tag = "";
    AimPointForBone(e, s, s.silentAimBone, pt, &cam, width, height, &tag);

    const ScreenPoint sp = WorldToScreen(cam, pt);
    if (sp.behind)
      continue;

    const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
    const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
    const float dx = sx - cx;
    const float dy = sy - cy;
    const float d2 = dx * dx + dy * dy;
    if (d2 > maxD2)
      continue;

    const float pri = rosesp_logic::TargetPriorityScore(
        s.silentAimPriority, d2, e.hasHealth, e.hp, e.distance, e.aimingAtMe);
    if (pri < bestPri) {
      bestPri = pri;
      bestD2 = d2;
      best = &e;
      bestX = sx;
      bestY = sy;
      bestPt[0] = pt[0];
      bestPt[1] = pt[1];
      bestPt[2] = pt[2];
      bestTag = tag;
    }
  }

  if (!best) {
    g_silentAim.Restore();
    return;
  }

  float localDir[3]{};
  if (!rosesp_logic::ComputeSilentAimLocalDir(cam.eye, cam.basis, bestPt,
                                              localDir)) {
    g_silentAim.Restore();
    return;
  }

  if (!g_silentAim.ApplyLocalDir(localDir)) {
    g_silentAim.Restore();
    return;
  }

  g_silentAim.active = true;
  g_silentAim.targetId = best->id;
  g_silentAim.targetName =
      best->name.empty() ? ("#" + std::to_string(best->id)) : best->name;
  g_silentAim.targetTag = bestTag;
  g_silentAim.targetScreenX = bestX;
  g_silentAim.targetScreenY = bestY;
  g_silentAim.targetDistM = best->distance * 0.1f;
  g_silentAim.targetErrPx = std::sqrt((std::max)(0.0f, bestD2));
}


// ---------------------------------------------------------------------------
// Telekill controller v2 (live-verified Character::syncTransform +0x30/+0x248
// teleport with Behind/Above/Orbit modes, velocity lead, camera-sample-gated
// 360-degree snap, cursor recenter, auto-chain, and post-TP no-fall grace)
// ---------------------------------------------------------------------------
struct TelekillController {
  bool active = false;
  bool wasActive = false;
  bool aimDriven = false;
  bool hasTeleported = false;
  bool killLatched = false;
  bool firing = false;
  bool hasSavedOrigin = false;
  float savedOrigin[3]{};
  uint32_t lockedId = 0;
  std::string targetName;
  float targetDistM = 0.0f;
  float orbitAngle = 0.0f;
  ULONGLONG lastTpMs = 0;
  ULONGLONG lastTickMs = 0;
  ULONGLONG noFallGraceUntilMs = 0;
  ULONGLONG lastRecenterMs = 0;
  int consecutiveStalls = 0;
  rosesp_logic::AimSampleGate aimGate;

  void ReleaseFire() {
    if (!firing)
      return;
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &in, sizeof(INPUT));
    firing = false;
  }

  void HoldFire() {
    if (firing)
      return;
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    if (SendInput(1, &in, sizeof(INPUT)) == 1)
      firing = true;
  }

  void Reset(bool allowReturn = false, ULONGLONG nowMs = 0) {
    ReleaseFire();
    const bool didTp = hasTeleported;
    if (allowReturn && wasActive && didTp && hasSavedOrigin &&
        g_fastDrop.bound) {
      g_fastDrop.TeleportTo(savedOrigin[0], savedOrigin[1] + 3.0f,
                            savedOrigin[2]);
    }
    if (didTp && nowMs != 0) {
      noFallGraceUntilMs = nowMs + 1800;
    }
    active = false;
    wasActive = false;
    aimDriven = false;
    hasTeleported = false;
    killLatched = false;
    hasSavedOrigin = false;
    lockedId = 0;
    targetName.clear();
    targetDistM = 0.0f;
    consecutiveStalls = 0;
    aimGate.Reset();
  }
};

TelekillController g_telekill;

bool IsTargetGameForeground() {
  if (!g_proc)
    return false;
  HWND fg = GetForegroundWindow();
  if (!fg)
    return false;
  DWORD fgPid = 0;
  GetWindowThreadProcessId(fg, &fgPid);
  return fgPid != 0 && fgPid == GetProcessId(g_proc);
}

void UpdateTelekill(const Camera &cam, const EntityList &entities,
                    const Settings &s, int width, int height, ULONGLONG nowMs) {
  const bool keyHeld = (s.telekillKey != 0) && IsBindKeyDown(s.telekillKey);
  const uint32_t highlightedId =
      (s.aimbot && g_aimPreviewValid && g_aimPreviewId != 0) ? g_aimPreviewId
                                                             : 0;
  const bool aimKeyActive = s.telekillUseAimbot && s.aimbot && (g_aimHeld == 1);
  const uint32_t activeAimId =
      (aimKeyActive && g_aimHit != 0 && g_aimPreviewId != 0) ? g_aimPreviewId
                                                             : 0;
  // When "Use Aimbot to Teleport" is enabled, Telekill strictly targets the
  // highlighted/active aimbot player (both via the Aim key and the Telekill
  // hold key) and never falls back to the closest un-highlighted enemy.
  const bool aimTriggered =
      s.telekillUseAimbot &&
      ((keyHeld && (highlightedId != 0 ||
                    (g_telekill.aimDriven && g_telekill.lockedId != 0))) ||
       (aimKeyActive &&
        (activeAimId != 0 ||
         (g_telekill.aimDriven && g_telekill.lockedId != 0 &&
          (s.aimKey != 0 || (nowMs - g_telekill.lastTpMs <= 1500))))));
  const bool standaloneTriggered = !s.telekillUseAimbot && keyHeld;
  const bool poseOk = rosesp_logic::IsSpeedMovePose(g_fastDrop.currentPose);
  const bool canRun = s.enabled && s.telekillEnabled && g_canWriteProc &&
                      cam.valid && !g_menuOpen && g_fastDrop.bound && poseOk &&
                      (standaloneTriggered || aimTriggered);

  if (!canRun) {
    if (g_telekill.wasActive || g_telekill.firing)
      g_telekill.Reset(s.telekillReturn && s.enabled && !g_menuOpen, nowMs);
    return;
  }

  // If auto-chain is off and the first target was eliminated, stay idle until
  // the user releases and re-presses the key.
  if (g_telekill.killLatched && !s.telekillAutoChain && keyHeld) {
    g_telekill.active = false;
    g_telekill.ReleaseFire();
    return;
  }

  float myPos[3]{};
  if (!g_fastDrop.ReadCharPos(myPos)) {
    g_telekill.ReleaseFire();
    return;
  }

  if (!g_telekill.wasActive) {
    std::memcpy(g_telekill.savedOrigin, myPos, sizeof(myPos));
    g_telekill.hasSavedOrigin = true;
    g_telekill.wasActive = true;
    g_telekill.killLatched = false;
    g_telekill.orbitAngle = 0.0f;
    g_telekill.lastTickMs = nowMs;
    g_telekill.aimGate.Reset();
  }

  const float dtSec =
      (g_telekill.lastTickMs > 0 && nowMs >= g_telekill.lastTickMs)
          ? (std::min)(0.05f,
                       static_cast<float>(nowMs - g_telekill.lastTickMs) *
                           0.001f)
          : 0.016f;
  g_telekill.lastTickMs = nowMs;

  const bool useAimTarget = s.telekillUseAimbot;
  g_telekill.aimDriven = useAimTarget;

  auto isValidTkTarget = [&](const Entity &e, bool checkRange = true) -> bool {
    if (e.id == s.localPlayerId)
      return false;
    if (e.isVehicle || e.isProp || e.deadInGame || e.staleGhost)
      return false;
    if (e.riding || e.synthetic)
      return false;
    if (!IsCharacter(e, s.localPlayerId))
      return false;
    if (s.friendSkipAim && e.friendly)
      return false;
    if (e.hasHealth && e.hp <= 0.0f)
      return false;
    if (checkRange && s.telekillMaxRange > 1.0f) {
      const float dx = e.pos[0] - myPos[0];
      const float dy = e.pos[1] - myPos[1];
      const float dz = e.pos[2] - myPos[2];
      const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (!std::isfinite(d) || d > s.telekillMaxRange)
        return false;
    }
    return true;
  };

  const uint32_t prevLocked = g_telekill.lockedId;
  const Entity *target = nullptr;
  if (useAimTarget) {
    // 1. If the aimbot actively locked a target (aim key held), always follow it.
    if (activeAimId != 0) {
      for (const auto &e : entities.items) {
        if (e.id == activeAimId && isValidTkTarget(e, false)) {
          target = &e;
          g_telekill.lockedId = e.id;
          break;
        }
      }
    }
    // 2. Otherwise keep the current highlighted lock alive across 180-deg turns.
    if (!target && g_telekill.lockedId != 0) {
      for (const auto &e : entities.items) {
        if (e.id == g_telekill.lockedId && isValidTkTarget(e, false)) {
          target = &e;
          break;
        }
      }
      if (!target && !s.telekillAutoChain && g_telekill.hasTeleported &&
          keyHeld) {
        g_telekill.lockedId = 0;
        g_telekill.killLatched = true;
        g_telekill.active = false;
        g_telekill.targetName.clear();
        g_telekill.targetDistM = 0.0f;
        g_telekill.ReleaseFire();
        if (s.telekillReturn && g_telekill.hasSavedOrigin && g_fastDrop.bound) {
          g_fastDrop.TeleportTo(g_telekill.savedOrigin[0],
                                g_telekill.savedOrigin[1] + 3.0f,
                                g_telekill.savedOrigin[2]);
          g_telekill.noFallGraceUntilMs = nowMs + 1800;
        }
        return;
      }
    }
    // 3. Initial press (or after kill with auto-chain): lock onto the currently
    //    highlighted aimbot target (g_aimPreviewId).
    if (!target && highlightedId != 0) {
      for (const auto &e : entities.items) {
        if (e.id == highlightedId && isValidTkTarget(e, false)) {
          target = &e;
          g_telekill.lockedId = e.id;
          break;
        }
      }
    }
    if (!target) {
      g_telekill.lockedId = 0;
    }
  } else {
    if (g_telekill.lockedId != 0) {
      for (const auto &e : entities.items) {
        if (e.id == g_telekill.lockedId && isValidTkTarget(e)) {
          target = &e;
          break;
        }
      }
      if (!target && !s.telekillAutoChain && g_telekill.hasTeleported) {
        // Locked target died/vanished and auto-chain is disabled.
        g_telekill.lockedId = 0;
        g_telekill.killLatched = true;
        g_telekill.active = false;
        g_telekill.targetName.clear();
        g_telekill.targetDistM = 0.0f;
        g_telekill.ReleaseFire();
        if (s.telekillReturn && g_telekill.hasSavedOrigin && g_fastDrop.bound) {
          g_fastDrop.TeleportTo(g_telekill.savedOrigin[0],
                                g_telekill.savedOrigin[1] + 3.0f,
                                g_telekill.savedOrigin[2]);
          g_telekill.noFallGraceUntilMs = nowMs + 1800;
        }
        return;
      }
    }
    if (!target) {
      const float cx = static_cast<float>(width) * 0.5f;
      const float cy = static_cast<float>(height) * 0.5f;
      float bestScore = 1.0e30f;
      for (const auto &e : entities.items) {
        if (!isValidTkTarget(e))
          continue;
        const float dx = e.pos[0] - myPos[0];
        const float dy = e.pos[1] - myPos[1];
        const float dz = e.pos[2] - myPos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist))
          continue;
        float score = dist;
        if (s.telekillPriority == 1) {
          // Crosshair priority: prefer on-screen enemies closest to center.
          float pt[3]{};
          AimPoint(e, s, pt);
          const ScreenPoint sp = WorldToScreen(cam, pt);
          if (!sp.behind) {
            const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
            const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
            score = std::sqrt((sx - cx) * (sx - cx) + (sy - cy) * (sy - cy));
          } else {
            score = 10000.0f + dist;
          }
        } else if (s.telekillPriority == 2) {
          // Lowest HP priority (ties broken by closer distance).
          const float effHp = (e.hasHealth && e.hp > 0.0f) ? e.hp : 100.0f;
          score = effHp * 100.0f + dist * 0.1f;
        }
        if (score < bestScore) {
          bestScore = score;
          target = &e;
        }
      }
      g_telekill.lockedId = target ? target->id : 0;
    }
  }

  if (!target) {
    g_telekill.active = false;
    g_telekill.targetName.clear();
    g_telekill.targetDistM = 0.0f;
    g_telekill.ReleaseFire();
    return;
  }

  if (target->id != prevLocked) {
    g_telekill.aimGate.Reset();
    g_telekill.consecutiveStalls = 0;
    // Start orbit directly behind the new target.
    g_telekill.orbitAngle = std::atan2(-std::cos(target->yaw),
                                       -std::sin(target->yaw));
  } else if (s.telekillMode == rosesp_logic::kTelekillModeOrbit) {
    g_telekill.orbitAngle += dtSec * 2.8f;
    if (g_telekill.orbitAngle > 6.2831853f)
      g_telekill.orbitAngle -= 6.2831853f;
  }

  g_telekill.active = true;
  g_telekill.targetName =
      target->name.empty() ? ("#" + std::to_string(target->id)) : target->name;
  {
    const float dx = target->pos[0] - myPos[0];
    const float dy = target->pos[1] - myPos[1];
    const float dz = target->pos[2] - myPos[2];
    g_telekill.targetDistM = std::sqrt(dx * dx + dy * dy + dz * dz) * 0.1f;
  }

  // Pull smoothed enemy horizontal velocity (falling back to entity+0x28 vel).
  float targetVel[3] = {target->vel[0], target->vel[1], target->vel[2]};
  if (auto mit = g_motion.find(target->id);
      mit != g_motion.end() && mit->second.primed) {
    targetVel[0] = mit->second.vel[0];
    targetVel[1] = mit->second.vel[1];
    targetVel[2] = mit->second.vel[2];
  }

  const float leadSec = s.telekillPredict ? 0.055f : 0.0f;
  float tpPos[3]{};
  if (rosesp_logic::ComputeTelekillPos(
          target->pos, targetVel, target->yaw, s.telekillMode,
          s.telekillBehindDist, s.telekillHeight, g_telekill.orbitAngle,
          leadSec, tpPos)) {
    const float dx = tpPos[0] - myPos[0];
    const float dy = tpPos[1] - myPos[1];
    const float dz = tpPos[2] - myPos[2];
    const float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (gap > 4.0f && nowMs - g_telekill.lastTpMs >= 14) {
      if (g_fastDrop.TeleportTo(tpPos[0], tpPos[1], tpPos[2])) {
        g_telekill.lastTpMs = nowMs;
        g_telekill.hasTeleported = true;
        g_telekill.noFallGraceUntilMs = nowMs + 1800;
      }
    }
  }

  if (!s.telekillAutoShoot || !IsTargetGameForeground()) {
    g_telekill.ReleaseFire();
    return;
  }

  float aimPt[3]{};
  AimPoint(*target, s, aimPt, &cam, width, height);

  float yawErr = 0.0f, pitchErr = 0.0f, dotFwd = 0.0f;
  if (!rosesp_logic::Compute360AimAngles(cam.eye, cam.basis, aimPt, yawErr,
                                         pitchErr, dotFwd)) {
    g_telekill.ReleaseFire();
    return;
  }

  // If aimbot already tracked this exact target on-screen this frame, avoid
  // sending a second competing mouse delta; still turn 360 if behind camera.
  const bool aimbotHandlingAim =
      useAimTarget && (activeAimId != 0) && (activeAimId == target->id);

  bool onScreen = false;
  float ex = 0.0f, ey = 0.0f;
  bool onTarget = false;
  if (dotFwd > 0.35f) {
    const ScreenPoint sp = WorldToScreen(cam, aimPt);
    if (!sp.behind) {
      onScreen = true;
      const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
      const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
      ex = sx - static_cast<float>(width) * 0.5f;
      ey = sy - static_cast<float>(height) * 0.5f;
      const float screenErr = std::sqrt(ex * ex + ey * ey);
      const float dTarget = g_telekill.targetDistM * 10.0f;
      const float maxFireDist =
          (s.telekillMode == rosesp_logic::kTelekillModeAbove)
              ? (48.0f + s.telekillHeight + 45.0f)
              : (s.telekillBehindDist + s.telekillHeight + 45.0f);
      onTarget = (dTarget <= maxFireDist) && (screenErr <= 70.0f);
    }
  }

  if (!aimbotHandlingAim) {
    int moveX = 0, moveY = 0;
    rosesp_logic::ComputeTelekillAimStep(yawErr, pitchErr, dotFwd, onScreen, ex,
                                         ey, s.aimGain, moveX, moveY);
    const bool wantMove = (moveX != 0 || moveY != 0);
    float viewSig[12]{};
    std::memcpy(viewSig, cam.eye, sizeof(cam.eye));
    std::memcpy(viewSig + 3, cam.basis, sizeof(cam.basis));
    if (g_telekill.aimGate.Accept(viewSig, 12, nowMs, kAimStallMs, wantMove)) {
      if (g_telekill.aimGate.lastWasStall) {
        ++g_telekill.consecutiveStalls;
        if (g_telekill.consecutiveStalls >= 2 &&
            nowMs - g_telekill.lastRecenterMs >= 800) {
          RecenterGameCursor();
          g_telekill.lastRecenterMs = nowMs;
          g_telekill.consecutiveStalls = 0;
        }
      } else {
        g_telekill.consecutiveStalls = 0;
      }
      if (wantMove) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = moveX;
        in.mi.dy = moveY;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &in, sizeof(INPUT));
      }
    }
  }

  if (onTarget) {
    g_telekill.HoldFire();
  } else {
    g_telekill.ReleaseFire();
  }
}

float WrapPi(float a) {
  while (a > 3.14159265f)
    a -= 6.28318531f;
  while (a < -3.14159265f)
    a += 6.28318531f;
  return a;
}

// ---------------------------------------------------------------------------
// Riders - resolved in the data path, not the draw path.
//
// Two different failures, one pass.
//
// 1. A player sitting in a vehicle has his facing owned by the vehicle and, on
//    some archetypes, his model name swapped for the seated variant. He reaches
//    the classifier with no yaw of his own and no travel, so the mounted test
//    rejects him and his box vanishes the instant he gets in. Collision keeps
//    every character further away than a vehicle body, so co-location with a
//    vehicle is a rider whatever his record says.
//
// 2. A remote driver is often replicated as the vehicle alone - a LandCar with
//    a position and never a monWing to go with it. There is no record to
//    classify and nothing to draw, so the car keeps its own box and the enemy
//    inside it is invisible.
//
// Both are settled here, before anything reads the list. That placement is the
// fix, not a tidy-up: the aimbot, the triggerbot and the silent aim iterate the
// same list the boxes come from, so a rider that exists only inside the render
// function is a rider the aim cannot see. It used to be built there.
//
// Motion is fed first, for every entity, before any filter touches it. The
// "has this vehicle moved" test below reads g_motion, and g_motion was being
// updated from inside the draw loop - so hiding vehicles stopped updating it,
// the movement test went stale, and every rider disappeared three seconds after
// the switch was flipped.
// ---------------------------------------------------------------------------
void ResolveRiders(EntityList &entities, uint32_t localId) {
  const ULONGLONG nowMs = GetTickCount64();

  static std::vector<size_t> vehicleIdx;
  vehicleIdx.clear();
  for (size_t i = 0; i < entities.items.size(); ++i) {
    const Entity &ev = entities.items[i];
    // Ignore out-of-world / fallen-through-map vehicles so they never spawn
    // glitchy phantom synthetic riders.
    if (ev.isVehicle && std::fabs(ev.pos[1]) < 20000.0f)
      vehicleIdx.push_back(i);
  }

  if (vehicleIdx.empty()) {
    for (auto &e : entities.items) {
      if (!e.synthetic)
        MotionUpdate(e.id, e.pos);
      e.riding = false;
    }
    return;
  }

  uint32_t localVehId = 0;
  bool localPawnNearCam = false;
  if (localId) {
    for (const auto &e : entities.items) {
      if (e.id == localId) {
        localVehId = e.vehicleEntId;
        localPawnNearCam = (e.distance < 120.0f);
        break;
      }
    }
  }

  // Pass 1: track every vehicle's live motion & driver state before touching
  // any pawn so we know which vehicles actually have an occupant and where
  // they currently sit.
  static std::vector<uint8_t> vehLiveActive;
  vehLiveActive.assign(vehicleIdx.size(), 0);
  for (size_t idx = 0; idx < vehicleIdx.size(); ++idx) {
    const Entity &v = entities.items[vehicleIdx[idx]];
    MotionUpdate(v.id, v.pos);

    auto &st = g_vehRiders[v.id];
    const bool wasActive = st.active;
    if (st.firstSeen == 0) {
      st.firstSeen = nowMs;
      st.anchorTime = nowMs;
      std::memcpy(st.anchorPos, v.pos, sizeof(st.anchorPos));
      st.lastYaw = v.yaw;
    }
    st.lastSeen = nowMs;

    auto mo = g_motion.find(v.id);
    const bool fastMove = (mo != g_motion.end() && mo->second.speed > 4.0f);

    bool slowMove = false;
    if (nowMs - st.anchorTime >= 1000) {
      const float ax = v.pos[0] - st.anchorPos[0];
      const float ay = v.pos[1] - st.anchorPos[1];
      const float az = v.pos[2] - st.anchorPos[2];
      const float disp = std::sqrt(ax * ax + ay * ay + az * az);
      if (nowMs - st.firstSeen >= 400 && disp > 8.0f && disp < 400.0f)
        slowMove = true;
      std::memcpy(st.anchorPos, v.pos, sizeof(st.anchorPos));
      st.anchorTime = nowMs;
    }

    const float dYaw = std::fabs(WrapPi(v.yaw - st.lastYaw));
    st.lastYaw = v.yaw;
    const bool yawMove = (nowMs - st.firstSeen >= 500 && dYaw > 0.04f);

    const bool liveOccupied =
        fastMove || slowMove || yawMove || v.hasDriver || v.driverId != 0;
    if (liveOccupied) {
      st.lastActiveAt = nowMs;
      st.active = true;
      if (!wasActive)
        st.hadPawn = false;
    }

    if (v.driverId != 0 && v.driverId != st.lastRiderId) {
      st.lastRiderId = v.driverId;
      st.lastRiderName = LookupPlayerName(v.driverId);
      st.lastRiderFriendly = IsAutoTeammate(v.driverId) ||
                             IsManualFriend(v.driverId) ||
                             IsFriendName(st.lastRiderName);
    }

    vehLiveActive[idx] = static_cast<uint8_t>(liveOccupied ? 1 : 0);
  }

  const auto nearActiveVehicle = [&](const float p[3]) -> bool {
    constexpr float h2 = kRiderRadius * kRiderRadius;
    for (size_t idx = 0; idx < vehicleIdx.size(); ++idx) {
      if (!vehLiveActive[idx])
        continue;
      const Entity &v = entities.items[vehicleIdx[idx]];
      const float dx = p[0] - v.pos[0];
      const float dy = p[1] - v.pos[1];
      const float dz = p[2] - v.pos[2];
      if (dx * dx + dz * dz < h2 && (std::fabs)(dy) < kRiderUp)
        return true;
    }
    return false;
  };

  // Pass 2: sync any character pawn (including local player) linked to an
  // active vehicle whose replicated position froze at the boarding point, then
  // update pawn motion and riding status.
  for (auto &e : entities.items) {
    if (e.synthetic || e.isVehicle || e.isProp)
      continue;
    bool driverMatch = false;
    for (size_t idx = 0; idx < vehicleIdx.size(); ++idx) {
      const Entity &v = entities.items[vehicleIdx[idx]];
      const bool byEnt = (e.vehicleEntId != 0 && e.vehicleEntId == v.id);
      const bool byDrv =
          (v.driverId == e.id && (v.hasDriver || v.driverId != 0));
      if (!byEnt && !byDrv)
        continue;
      driverMatch = true;
      const float dx = e.pos[0] - v.pos[0];
      const float dy = e.pos[1] - v.pos[1];
      const float dz = e.pos[2] - v.pos[2];
      if (dx * dx + dz * dz > 144.0f || (std::fabs)(dy) > 40.0f) {
        std::memcpy(e.pos, v.pos, sizeof(e.pos));
        e.distance = v.distance;
        // Drop stale skeleton from boarding point so box locks onto vehicle.
        e.hasSkeleton = false;
        e.boneMask = 0;
      }
      if (!e.outOfAoi && v.distance <= 9000.0f)
        e.staleGhost = false;
      break;
    }
    MotionUpdate(e.id, e.pos);
    e.riding = false;
    const bool isMon = e.model.rfind("mon", 0) == 0;
    const bool hasCharHeight =
        e.bodyHeight > 0.5f &&
        rosesp_logic::IsCharacterCapsuleHeight(e.bodyHeight);
    if (!isMon && !HasPlayerDictEvidence(e) && !hasCharHeight)
      continue;
    const bool nearLiveVeh = nearActiveVehicle(e.pos);
    e.riding = (e.vehicleEntId != 0) || driverMatch || nearLiveVeh;
    if (e.riding && !e.outOfAoi && e.distance <= 9000.0f &&
        (driverMatch || nearLiveVeh)) {
      e.staleGhost = false;
    }
  }

  // Pass 3: emit synthetic riders only when a vehicle is actively occupied and
  // no live character entity is seated inside it; tear down rider state
  // promptly once parked/empty or once the rider reappears on foot elsewhere.
  static std::vector<Entity> extra;
  extra.clear();
  for (size_t idx = 0; idx < vehicleIdx.size(); ++idx) {
    const Entity &v = entities.items[vehicleIdx[idx]];
    auto &st = g_vehRiders[v.id];

    const bool liveOccupied = (vehLiveActive[idx] != 0);
    bool covered = false;
    for (const auto &o : entities.items) {
      if (o.isVehicle || o.isProp || o.synthetic)
        continue;
      if (!IsCharacter(o, localId))
        continue;
      const float dx = o.pos[0] - v.pos[0];
      const float dy = o.pos[1] - v.pos[1];
      const float dz = o.pos[2] - v.pos[2];
      const bool matchVeh =
          (o.vehicleEntId == v.id) ||
          (v.driverId == o.id && o.id != 0 && (v.hasDriver || v.driverId != 0));
      const bool nearVeh = (dx * dx + dz * dz < kRiderRadius * kRiderRadius &&
                            (std::fabs)(dy) < kRiderUp);
      if (matchVeh || nearVeh) {
        covered = true;
        if (o.id != localId && (matchVeh || liveOccupied)) {
          st.lastRiderId = o.id;
          if (!o.name.empty())
            st.lastRiderName = o.name;
          st.lastRiderFriendly = o.friendly;
        }
        break;
      }
    }
    entities.items[vehicleIdx[idx]].occupied =
        liveOccupied || covered || v.hasDriver || v.driverId != 0;

    // Never spawn a synthetic box on the vehicle the local player (or a
    // teammate driving the local player's vehicle) is riding.
    auto tr = g_tracks.find(v.id);
    const bool trackedMounted = (tr != g_tracks.end() && tr->second.mounted);
    const bool suppressLocal = rosesp_logic::ShouldSuppressLocalVehicleRider(
        v.id, v.driverId, v.ownerId, v.distance, liveOccupied, localId,
        localVehId, trackedMounted, localPawnNearCam);
    if (suppressLocal ||
        (v.driverId != 0 && v.distance < 130.0f &&
         (IsAutoTeammate(v.driverId) || IsManualFriend(v.driverId)))) {
      st.active = false;
      st.lastRiderId = 0;
      st.lastRiderName.clear();
      st.lastRiderFriendly = false;
      continue;
    }

    if (covered) {
      st.hadPawn = true;
      continue;
    }

    // If our latched rider is visibly on foot away from this vehicle, clear the
    // stale latch so the abandoned vehicle does not hold a duplicate box.
    if (st.lastRiderId != 0 && st.lastRiderId != v.driverId) {
      for (const auto &o : entities.items) {
        if (o.isVehicle || o.isProp || o.synthetic)
          continue;
        if (o.id != st.lastRiderId)
          continue;
        if (o.vehicleEntId != v.id && !o.riding) {
          st.lastRiderId = 0;
          st.lastRiderName.clear();
          st.lastRiderFriendly = false;
          if (!liveOccupied)
            st.active = false;
        }
        break;
      }
    }

    if (!liveOccupied) {
      const ULONGLONG stopHold = 600ull;
      if (nowMs - st.lastActiveAt > stopHold) {
        st.active = false;
        st.lastRiderId = 0;
        st.lastRiderName.clear();
        st.lastRiderFriendly = false;
      }
    }

    if (!st.active || nowMs - st.lastActiveAt > kRiderHoldMs)
      continue;

    uint32_t rid = v.driverId ? v.driverId : st.lastRiderId;
    if (!rid && liveOccupied)
      rid = v.ownerId;
    if (rid != 0 && rid == localId)
      continue;

    Entity rider = v;
    rider.isVehicle = false;
    rider.isProp = false;
    rider.synthetic = true;
    rider.riding = true;
    rider.staleGhost = (v.distance > 9000.0f);
    rider.bodyHeight = 20.0f;
    rider.model = "rider";
    rider.riderEntityId = rid;
    std::string rname = rid ? LookupPlayerName(rid) : std::string();
    if (rname.empty() && st.lastRiderId == rid && !st.lastRiderName.empty())
      rname = st.lastRiderName;
    if (rname.empty() && !v.name.empty())
      rname = v.name;
    rider.name = rname;
    if (rid)
      rider.friendly = IsFriendName(rider.name) || IsManualFriend(rid) ||
                       IsAutoTeammate(rid) ||
                       (st.lastRiderId == rid && st.lastRiderFriendly);
    else if (!rider.name.empty())
      rider.friendly = IsFriendName(rider.name);
    extra.push_back(rider);
  }

  for (auto &r : extra)
    entities.items.push_back(r);

  for (auto it = g_vehRiders.begin(); it != g_vehRiders.end();) {
    if (nowMs - it->second.lastSeen > 30000)
      it = g_vehRiders.erase(it);
    else
      ++it;
  }

  g_characterCount = 0;
  for (const auto &e : entities.items)
    if (LooksLikeCharacter(e))
      ++g_characterCount;
}

// ---------------------------------------------------------------------------
// Live Python __dict__ Diff & Dump (F7 two-press enemy + local diff)
//
// Press F7 once while aiming at an enemy to snapshot both that enemy's
// entity+0x1B0 __dict__ and the local player's __dict__. Damage the enemy
// (without killing them) and press F7 again to write every changed key,
// combat-relevant keys, full key dumps, and sample vehicle/prop dicts to
// bin\rosesp_dictdiff.txt.
// ---------------------------------------------------------------------------

struct PySnapItem {
  uint64_t valVa = 0;
  std::string desc;
};

struct PyDictSnapshot {
  bool valid = false;
  uint32_t entityId = 0;
  uint64_t objVa = 0;
  uint64_t dictVa = 0;
  uint32_t used = 0;
  uint32_t fill = 0;
  std::map<std::string, PySnapItem> entries;
};

struct DictDiffState {
  bool armed = false;
  uint32_t targetId = 0;
  std::string targetName;
  float targetDist = 0.0f;
  PyDictSnapshot enemyBefore;
  PyDictSnapshot localBefore;
  char toast[192] = "";
  ULONGLONG toastUntil = 0;
};

DictDiffState g_dictDiff;

std::string DictDiffPath() {
  const std::string dir = ExeDirUtf8();
  return dir.empty() ? std::string("solis_dictdiff.txt")
                     : (dir + "solis_dictdiff.txt");
}

void SetDictToast(const char *msg, ULONGLONG durationMs = 4500) {
  std::snprintf(g_dictDiff.toast, sizeof(g_dictDiff.toast), "%s", msg);
  g_dictDiff.toastUntil = GetTickCount64() + durationMs;
  std::printf("[dictdiff] %s\n", msg);
}

std::string SanitizeInlineStr(const std::string &s, size_t maxLen = 48) {
  std::string out;
  out.reserve((std::min)(s.size(), maxLen));
  for (size_t i = 0; i < s.size() && out.size() < maxLen; ++i) {
    const unsigned char ch = static_cast<unsigned char>(s[i]);
    if (ch >= 0x20 && ch < 0x7F && ch != '\r' && ch != '\n')
      out.push_back(static_cast<char>(ch));
    else
      out.push_back('.');
  }
  return out;
}

std::string DescribePyValue(uint64_t valVa, int depth = 0) {
  char buf[160];
  if (!valVa)
    return "null";
  if (!PlausiblePointer(valVa)) {
    std::snprintf(buf, sizeof(buf), "raw(0x%llX)",
                  static_cast<unsigned long long>(valVa));
    return buf;
  }

  uint64_t q[4]{};
  if (!ReadMem(valVa, q, sizeof(q))) {
    std::snprintf(buf, sizeof(buf), "unreadable@0x%llX",
                  static_cast<unsigned long long>(valVa));
    return buf;
  }

  const uint64_t tp = q[1];
  if (tp == g_base + kPyIntTypeRva) {
    std::snprintf(buf, sizeof(buf), "int:%d",
                  static_cast<int32_t>(q[2] & 0xFFFFFFFFull));
    return buf;
  }
  if (tp == g_base + kPyBoolTypeRva) {
    std::snprintf(buf, sizeof(buf), "bool:%d", (q[2] & 0xFFFFFFFFull) ? 1 : 0);
    return buf;
  }
  if (tp == g_base + kPyFloatTypeRva) {
    double d = 0.0;
    std::memcpy(&d, &q[2], sizeof(d));
    if (std::isfinite(d))
      std::snprintf(buf, sizeof(buf), "float:%.4f", d);
    else
      std::snprintf(buf, sizeof(buf), "float:nan");
    return buf;
  }
  if (tp == g_base + kPyStrTypeRva) {
    const std::string s = ReadPyString(valVa);
    return "str:\"" + SanitizeInlineStr(s, 48) + "\"";
  }
  if (tp == g_base + kPyListTypeRva) {
    const uint64_t sz = q[2];
    const uint64_t itemsPtr = q[3];
    std::snprintf(buf, sizeof(buf), "list[n=%llu]",
                  static_cast<unsigned long long>(sz));
    std::string out(buf);
    if (depth == 0 && sz > 0 && sz <= 12 && PlausiblePointer(itemsPtr)) {
      const size_t take = static_cast<size_t>((std::min)(sz, 6ull));
      std::vector<uint64_t> items(take);
      if (ReadMem(itemsPtr, items.data(), take * sizeof(uint64_t))) {
        out += "[";
        for (size_t i = 0; i < take; ++i) {
          if (i)
            out += ", ";
          out += DescribePyValue(items[i], 1);
        }
        if (sz > take)
          out += ", ...";
        out += "]";
      }
    }
    return out;
  }
  if (tp == g_base + kPyDictTypeRva) {
    uint64_t hdr[10]{};
    if (!ReadMem(valVa, hdr, sizeof(hdr)))
      return "dict[unreadable]";
    const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
    const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
    const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
    const uint64_t tblVa = hdr[5];
    const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
    std::snprintf(buf, sizeof(buf), "dict[u=%u]", used);
    std::string out(buf);
    if (depth == 0 && used > 0 && used <= 16 && mask <= 255 &&
        fill <= mask + 1 && PlausiblePointer(tblVa)) {
      const bool isCompact =
          PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
      const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 64u);
      std::vector<PyDictEntry> tbl(cnt);
      if (ReadMem(tblVa, tbl.data(), tbl.size() * sizeof(PyDictEntry))) {
        out += "{";
        int shown = 0;
        for (const auto &e : tbl) {
          if (!e.me_key || !e.me_value)
            continue;
          std::string ks = ReadPyString(e.me_key);
          if (ks.empty())
            ks = DescribePyValue(e.me_key, 1);
          if (shown++)
            out += ", ";
          out += ks + "=" + DescribePyValue(e.me_value, 1);
          if (shown >= 12) {
            out += ", ...";
            break;
          }
        }
        out += "}";
      }
    }
    return out;
  }

  if (tp >= g_base && tp < g_imageHi) {
    std::snprintf(buf, sizeof(buf), "obj@0x%llX(type=rva+0x%llX)",
                  static_cast<unsigned long long>(valVa),
                  static_cast<unsigned long long>(tp - g_base));
  } else {
    std::snprintf(buf, sizeof(buf), "obj@0x%llX(type=0x%llX)",
                  static_cast<unsigned long long>(valVa),
                  static_cast<unsigned long long>(tp));
  }
  return buf;
}

PyDictSnapshot CapturePyDictSnapshot(uint32_t eid, uint64_t objVa) {
  PyDictSnapshot snap;
  snap.entityId = eid;
  snap.objVa = objVa;
  if (!objVa)
    return snap;

  uint64_t dictVa = 0;
  if (!Read(objVa + kEntityPyDict, dictVa) || !PlausiblePointer(dictVa))
    return snap;

  uint64_t hdr[10]{};
  if (!ReadMem(dictVa, hdr, sizeof(hdr)) || hdr[1] != g_base + kPyDictTypeRva)
    return snap;

  const uint32_t fill = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
  const uint32_t used = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
  const uint32_t mask = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
  const uint64_t tblVa = hdr[5];
  const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
  if (mask > 4095 || fill > mask + 1 || !PlausiblePointer(tblVa))
    return snap;

  const bool isCompact =
      PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
  const uint32_t scanCount = (std::min)(isCompact ? fill : (mask + 1), 4096u);
  if (scanCount == 0)
    return snap;

  std::vector<PyDictEntry> tbl(scanCount);
  const size_t totalBytes = tbl.size() * sizeof(PyDictEntry);
  uint8_t *dst = reinterpret_cast<uint8_t *>(tbl.data());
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

  snap.valid = true;
  snap.dictVa = dictVa;
  snap.used = used;
  snap.fill = fill;
  const size_t validEntries = readBytes / sizeof(PyDictEntry);
  for (size_t i = 0; i < validEntries; ++i) {
    const auto &e = tbl[i];
    if (!e.me_key || !e.me_value)
      continue;
    const std::string kn = ReadPyString(e.me_key);
    if (kn.empty())
      continue;
    snap.entries[kn] = PySnapItem{e.me_value, DescribePyValue(e.me_value, 0)};
  }
  return snap;
}

int WriteDictDiffSection(FILE *f, const char *title,
                         const PyDictSnapshot &before,
                         const PyDictSnapshot &after) {
  std::fprintf(f, "\n=== %s ===\n", title);
  if (!before.valid || !after.valid) {
    std::fprintf(f, "(snapshot invalid: before=%d after=%d)\n",
                 before.valid ? 1 : 0, after.valid ? 1 : 0);
    return 0;
  }
  int changes = 0;
  for (const auto &kv : after.entries) {
    auto bit = before.entries.find(kv.first);
    if (bit == before.entries.end()) {
      std::fprintf(f, "  [+] %-32s  %s\n", kv.first.c_str(),
                   kv.second.desc.c_str());
      ++changes;
    } else if (bit->second.valVa != kv.second.valVa ||
               bit->second.desc != kv.second.desc) {
      std::fprintf(f, "  [~] %-32s  %s  -->  %s\n", kv.first.c_str(),
                   bit->second.desc.c_str(), kv.second.desc.c_str());
      ++changes;
    }
  }
  for (const auto &kv : before.entries) {
    if (after.entries.find(kv.first) == after.entries.end()) {
      std::fprintf(f, "  [-] %-32s  %s\n", kv.first.c_str(),
                   kv.second.desc.c_str());
      ++changes;
    }
  }
  if (!changes)
    std::fprintf(f, "  (0 keys changed)\n");
  return changes;
}

void WriteRelevantKeysSection(FILE *f, const char *title,
                              const PyDictSnapshot &before,
                              const PyDictSnapshot &after) {
  std::fprintf(f, "\n=== %s ===\n", title);
  const PyDictSnapshot &src = after.valid ? after : before;
  if (!src.valid) {
    std::fprintf(f, "(invalid)\n");
    return;
  }
  int shown = 0;
  for (const auto &kv : src.entries) {
    if (!rosesp_logic::IsCombatRelevantKey(kv.first))
      continue;
    ++shown;
    if (before.valid && after.valid) {
      auto bit = before.entries.find(kv.first);
      const char *bstr =
          (bit != before.entries.end()) ? bit->second.desc.c_str() : "<none>";
      if (std::strcmp(bstr, kv.second.desc.c_str()) != 0)
        std::fprintf(f, "  * %-32s  %s  -->  %s\n", kv.first.c_str(), bstr,
                     kv.second.desc.c_str());
      else
        std::fprintf(f, "    %-32s  %s\n", kv.first.c_str(),
                     kv.second.desc.c_str());
    } else {
      std::fprintf(f, "    %-32s  %s\n", kv.first.c_str(),
                   kv.second.desc.c_str());
    }
  }
  if (!shown)
    std::fprintf(f, "  (none)\n");
}

void WriteAllKeysSection(FILE *f, const char *title,
                         const PyDictSnapshot &snap) {
  std::fprintf(f, "\n=== %s (used=%u fill=%u keys=%zu dict=0x%llX) ===\n",
               title, snap.used, snap.fill, snap.entries.size(),
               static_cast<unsigned long long>(snap.dictVa));
  if (!snap.valid) {
    std::fprintf(f, "(invalid)\n");
    return;
  }
  for (const auto &kv : snap.entries) {
    std::fprintf(f, "  %-34s  %s\n", kv.first.c_str(), kv.second.desc.c_str());
  }
}

void WriteSampleNonPlayerDicts(FILE *f, const EntityList &entities,
                               uint32_t localId) {
  std::fprintf(f, "\n=== SAMPLE VEHICLE & PROP/LOOT DICTS ===\n");
  bool dumpedVeh = false;
  int dumpedProps = 0;
  for (const auto &e : entities.items) {
    if (e.id == localId || e.synthetic || !e.address)
      continue;
    if (e.isVehicle && !dumpedVeh) {
      PyDictSnapshot vs = CapturePyDictSnapshot(e.id, e.address);
      if (vs.valid && !vs.entries.empty()) {
        std::fprintf(f, "\n-- Vehicle id=%u model=%s dist=%.0fm used=%u --\n",
                     e.id, e.model.c_str(),
                     static_cast<double>(e.distance * 0.1f), vs.used);
        for (const auto &kv : vs.entries)
          std::fprintf(f, "  %-34s  %s\n", kv.first.c_str(),
                       kv.second.desc.c_str());
        dumpedVeh = true;
      }
    } else if (!e.isVehicle && !IsCharacter(e, localId) && dumpedProps < 3) {
      PyDictSnapshot ps = CapturePyDictSnapshot(e.id, e.address);
      if (ps.valid && ps.used >= 5 && !ps.entries.empty()) {
        std::fprintf(f, "\n-- Prop/Loot id=%u model=%s dist=%.0fm used=%u --\n",
                     e.id, e.model.c_str(),
                     static_cast<double>(e.distance * 0.1f), ps.used);
        for (const auto &kv : ps.entries)
          std::fprintf(f, "  %-34s  %s\n", kv.first.c_str(),
                       kv.second.desc.c_str());
        ++dumpedProps;
      }
    }
    if (dumpedVeh && dumpedProps >= 3)
      break;
  }
  for (const auto &li : entities.loot) {
    if (dumpedProps >= 3)
      break;
    if (!li.address)
      continue;
    PyDictSnapshot ps = CapturePyDictSnapshot(li.id, li.address);
    if (ps.valid && !ps.entries.empty()) {
      std::fprintf(f,
                   "\n-- Loot id=%u model=%s propId=%d label=%s dist=%.0fm "
                   "used=%u --\n",
                   li.id, li.model.c_str(), li.propId, li.label.c_str(),
                   static_cast<double>(li.distance * 0.1f), ps.used);
      for (const auto &kv : ps.entries)
        std::fprintf(f, "  %-34s  %s\n", kv.first.c_str(),
                     kv.second.desc.c_str());
      ++dumpedProps;
    }
  }
}

const Entity *PickEnemyForDictDiff(const Camera &cam,
                                   const EntityList &entities,
                                   const Settings &settings, int width,
                                   int height) {
  const float cx = width * 0.5f;
  const float cy = height * 0.5f;
  const Entity *bestScreen = nullptr;
  float bestD2 = 450.0f * 450.0f;
  const Entity *bestDist = nullptr;
  float minDist = 1.0e18f;

  for (const auto &e : entities.items) {
    if (e.id == settings.localPlayerId || e.isVehicle || e.isProp ||
        e.synthetic || e.friendly || e.deadInGame || !e.address)
      continue;
    if (!IsCharacter(e, settings.localPlayerId))
      continue;
    if (e.distance < minDist) {
      minDist = e.distance;
      bestDist = &e;
    }
    if (cam.valid) {
      float pt[3]{};
      AimPoint(e, settings, pt);
      const ScreenPoint sp = WorldToScreen(cam, pt);
      if (!sp.behind) {
        const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
        const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
        const float d2 = (sx - cx) * (sx - cx) + (sy - cy) * (sy - cy);
        if (d2 < bestD2) {
          bestD2 = d2;
          bestScreen = &e;
        }
      }
    }
  }
  return bestScreen ? bestScreen : bestDist;
}

void HandleDictDiffTrigger(const Camera &cam, const EntityList &entities,
                           const Settings &settings, int width, int height,
                           bool dumpNowOnly = false) {
  const Entity *localEnt = nullptr;
  if (settings.localPlayerId) {
    for (const auto &e : entities.items) {
      if (e.id == settings.localPlayerId) {
        localEnt = &e;
        break;
      }
    }
  }

  if (dumpNowOnly) {
    const Entity *enemy =
        PickEnemyForDictDiff(cam, entities, settings, width, height);
    PyDictSnapshot ls =
        localEnt ? CapturePyDictSnapshot(localEnt->id, localEnt->address)
                 : PyDictSnapshot{};
    PyDictSnapshot es = enemy ? CapturePyDictSnapshot(enemy->id, enemy->address)
                              : PyDictSnapshot{};
    FILE *f = nullptr;
    if (fopen_s(&f, DictDiffPath().c_str(), "w") == 0 && f) {
      std::fprintf(f, "# solis one-shot dict dump\n");
      std::fprintf(f, "# local=%u (keys=%zu)  enemy=%u (%s, keys=%zu)\n",
                   localEnt ? localEnt->id : 0, ls.entries.size(),
                   enemy ? enemy->id : 0,
                   (enemy && !enemy->name.empty()) ? enemy->name.c_str() : "-",
                   es.entries.size());
      WriteRelevantKeysSection(f, "ENEMY COMBAT/HEALTH/EQUIP KEYS", es,
                               PyDictSnapshot{});
      WriteRelevantKeysSection(f, "LOCAL COMBAT/HEALTH/EQUIP KEYS", ls,
                               PyDictSnapshot{});
      WriteAllKeysSection(f, "ALL ENEMY KEYS", es);
      WriteAllKeysSection(f, "ALL LOCAL KEYS", ls);
      WriteSampleNonPlayerDicts(f, entities, settings.localPlayerId);
      std::fclose(f);
      char msg[160];
      std::snprintf(
          msg, sizeof(msg),
          "DUMP SAVED: local=%zu enemy=%zu keys -> solis_dictdiff.txt",
          ls.entries.size(), es.entries.size());
      SetDictToast(msg, 5000);
    } else {
      SetDictToast("FAILED to open solis_dictdiff.txt for writing", 4000);
    }
    return;
  }

  if (!g_dictDiff.armed) {
    const Entity *enemy =
        PickEnemyForDictDiff(cam, entities, settings, width, height);
    if (!enemy) {
      SetDictToast("F7: no living enemy found to arm on", 3500);
      return;
    }
    g_dictDiff.enemyBefore = CapturePyDictSnapshot(enemy->id, enemy->address);
    g_dictDiff.localBefore =
        localEnt ? CapturePyDictSnapshot(localEnt->id, localEnt->address)
                 : PyDictSnapshot{};
    if (!g_dictDiff.enemyBefore.valid) {
      SetDictToast("F7: enemy __dict__ unreadable", 3500);
      return;
    }
    g_dictDiff.armed = true;
    g_dictDiff.targetId = enemy->id;
    g_dictDiff.targetName = enemy->name;
    g_dictDiff.targetDist = enemy->distance;
    char msg[180];
    if (!enemy->name.empty())
      std::snprintf(msg, sizeof(msg),
                    "F7 ARMED on %s (id %u, %.0fm, %zu keys) - damage them, "
                    "press F7 again",
                    enemy->name.c_str(), enemy->id,
                    static_cast<double>(enemy->distance * 0.1f),
                    g_dictDiff.enemyBefore.entries.size());
    else
      std::snprintf(
          msg, sizeof(msg),
          "F7 ARMED on id %u (%.0fm, %zu keys) - damage them, press F7 again",
          enemy->id, static_cast<double>(enemy->distance * 0.1f),
          g_dictDiff.enemyBefore.entries.size());
    SetDictToast(msg, 6000);
    return;
  }

  const Entity *enemyNow = nullptr;
  for (const auto &e : entities.items) {
    if (e.id == g_dictDiff.targetId && !e.synthetic && !e.isVehicle &&
        !e.isProp) {
      enemyNow = &e;
      break;
    }
  }
  PyDictSnapshot enemyAfter =
      enemyNow ? CapturePyDictSnapshot(enemyNow->id, enemyNow->address)
               : PyDictSnapshot{};
  PyDictSnapshot localAfter =
      localEnt ? CapturePyDictSnapshot(localEnt->id, localEnt->address)
               : PyDictSnapshot{};

  FILE *f = nullptr;
  if (fopen_s(&f, DictDiffPath().c_str(), "w") == 0 && f) {
    std::fprintf(f, "# solis F7 enemy+local __dict__ damage diff\n");
    std::fprintf(f,
                 "# target_id=%u name=%s dist_before=%.1fm present_after=%d "
                 "dead_after=%d\n",
                 g_dictDiff.targetId,
                 g_dictDiff.targetName.empty() ? "-"
                                               : g_dictDiff.targetName.c_str(),
                 static_cast<double>(g_dictDiff.targetDist * 0.1f),
                 enemyNow ? 1 : 0, (enemyNow && enemyNow->deadInGame) ? 1 : 0);
    const int eChg = WriteDictDiffSection(f, "ENEMY CHANGED KEYS",
                                          g_dictDiff.enemyBefore, enemyAfter);
    const int lChg = WriteDictDiffSection(f, "LOCAL CHANGED KEYS",
                                          g_dictDiff.localBefore, localAfter);
    WriteRelevantKeysSection(f, "ENEMY COMBAT/HEALTH/EQUIP KEYS",
                             g_dictDiff.enemyBefore, enemyAfter);
    WriteRelevantKeysSection(f, "LOCAL COMBAT/HEALTH/EQUIP KEYS",
                             g_dictDiff.localBefore, localAfter);
    WriteAllKeysSection(f, "ALL ENEMY KEYS (AFTER)",
                        enemyAfter.valid ? enemyAfter : g_dictDiff.enemyBefore);
    WriteAllKeysSection(f, "ALL LOCAL KEYS (AFTER)",
                        localAfter.valid ? localAfter : g_dictDiff.localBefore);
    WriteSampleNonPlayerDicts(f, entities, settings.localPlayerId);
    std::fclose(f);

    char msg[180];
    std::snprintf(
        msg, sizeof(msg),
        "F7 DIFF SAVED: %d enemy / %d local changes -> solis_dictdiff.txt",
        eChg, lChg);
    SetDictToast(msg, 6000);
  } else {
    SetDictToast("F7: failed to write solis_dictdiff.txt", 4000);
  }
  g_dictDiff.armed = false;
  g_dictDiff.targetId = 0;
}

void DrawEspBox(ImDrawList *dl, int x0, int y0, int x1, int y1, ImU32 colour,
                bool corner, float fillAlpha) {
  const float fx0 = static_cast<float>(x0);
  const float fy0 = static_cast<float>(y0);
  const float fx1 = static_cast<float>(x1);
  const float fy1 = static_cast<float>(y1);
  const ImU32 solidCol = (colour & ~IM_COL32_A_MASK) | IM_COL32_A_MASK;
  const ImU32 outlineCol = IM_COL32(16, 16, 16, 220);

  if (fillAlpha > 0.005f) {
    const ImU32 a = static_cast<ImU32>((std::min)(0.60f, fillAlpha) * 255.0f)
                    << IM_COL32_A_SHIFT;
    const ImU32 fillCol = (colour & ~IM_COL32_A_MASK) | a;
    dl->AddRectFilled(ImVec2(fx0, fy0), ImVec2(fx1, fy1), fillCol);
  }

  if (!corner) {
    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy1), outlineCol, 0.0f, 0, 3.0f);
    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy1), solidCol, 0.0f, 0, 1.5f);
    return;
  }

  const float w = fx1 - fx0;
  const float h = fy1 - fy0;
  const float lx = (std::max)(4.0f, w * 0.28f);
  const float ly = (std::max)(4.0f, h * 0.22f);
  const float t = 1.6f;

  auto strokeCorner = [&](float ax, float ay, float bx, float by) {
    dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), outlineCol, t + 1.4f);
    dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), solidCol, t);
  };
  strokeCorner(fx0, fy0, fx0 + lx, fy0);
  strokeCorner(fx0, fy0, fx0, fy0 + ly);
  strokeCorner(fx1, fy0, fx1 - lx, fy0);
  strokeCorner(fx1, fy0, fx1, fy0 + ly);
  strokeCorner(fx0, fy1, fx0 + lx, fy1);
  strokeCorner(fx0, fy1, fx0, fy1 - ly);
  strokeCorner(fx1, fy1, fx1 - lx, fy1);
  strokeCorner(fx1, fy1, fx1, fy1 - ly);
}

ImU32 HealthColor(float ratio) {
  const float r = (std::max)(0.0f, (std::min)(1.0f, ratio));
  int red = 0, green = 0;
  if (r >= 0.5f) {
    const float k = (1.0f - r) * 2.0f;
    red = static_cast<int>(40.0f + k * 215.0f);
    green = 235;
  } else {
    const float k = r * 2.0f;
    red = 240;
    green = static_cast<int>(50.0f + k * 185.0f);
  }
  return IM_COL32(red, green, 55, 255);
}

void DrawVerticalBar(ImDrawList *dl, float bx0, float bx1, int y0, int y1,
                     float ratio, ImU32 fillCol, float trailRatio = -1.0f) {
  const float clamped = (std::max)(0.0f, (std::min)(1.0f, ratio));
  const float by0 = static_cast<float>(y0);
  const float by1 = static_cast<float>(y1);
  const float barH = by1 - by0;
  if (barH < 2.0f)
    return;

  dl->AddRectFilled(ImVec2(bx0 - 1.0f, by0 - 1.0f),
                    ImVec2(bx1 + 1.0f, by1 + 1.0f), IM_COL32(14, 16, 18, 220));
  if (trailRatio > clamped + 0.005f) {
    const float tc = (std::max)(clamped, (std::min)(1.0f, trailRatio));
    const float trailH = barH * tc;
    if (trailH >= 1.0f) {
      dl->AddRectFilled(ImVec2(bx0, by1 - trailH), ImVec2(bx1, by1),
                        IM_COL32(255, 225, 190, 230));
    }
  }
  const float fillH = barH * clamped;
  if (fillH >= 1.0f) {
    dl->AddRectFilled(ImVec2(bx0, by1 - fillH), ImVec2(bx1, by1), fillCol);
  }
}

void DrawShadowText(ImDrawList *dl, ImVec2 pos, ImU32 col, const char *text) {
  const ImU32 out = IM_COL32(8, 10, 12, 235);
  if (g_fastTextMode) {
    dl->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), out, text);
    dl->AddText(pos, col, text);
    return;
  }
  dl->AddText(ImVec2(pos.x - 1.0f, pos.y), out, text);
  dl->AddText(ImVec2(pos.x + 1.0f, pos.y), out, text);
  dl->AddText(ImVec2(pos.x, pos.y - 1.0f), out, text);
  dl->AddText(ImVec2(pos.x, pos.y + 1.0f), out, text);
  dl->AddText(pos, col, text);
}

void DrawHeadIndicator(ImDrawList *dl, float hx, float hy, float boxHeightPx,
                       ImU32 col) {
  const float radius = (std::max)(1.8f, (std::min)(5.0f, boxHeightPx * 0.055f));
  dl->AddCircle(ImVec2(hx, hy), radius + 0.8f, IM_COL32(16, 16, 16, 210), 16,
                1.4f);
  dl->AddCircle(ImVec2(hx, hy), radius, col, 16, 1.2f);
}

struct SkelScreenBounds {
  bool valid = false;
  float minX = 0.0f;
  float minY = 0.0f;
  float maxX = 0.0f;
  float maxY = 0.0f;
  float headRadius = 4.0f;
};

SkelScreenBounds DrawSkeleton(ImDrawList *dl, const Camera &cam,
                              const Entity &e, int width, int height, ImU32 col,
                              float thickness, bool drawJoints,
                              bool actuallyDraw) {
  SkelScreenBounds bounds{};
  if (!e.hasSkeleton)
    return bounds;
  ImVec2 pts[rosesp_logic::SKEL_SLOT_COUNT]{};
  bool ok[rosesp_logic::SKEL_SLOT_COUNT]{};
  float minX = 1.0e9f, minY = 1.0e9f, maxX = -1.0e9f, maxY = -1.0e9f;
  int validPts = 0;

  for (int i = 0; i < rosesp_logic::SKEL_SLOT_COUNT; ++i) {
    if ((e.boneMask & (1u << i)) == 0)
      continue;
    const ScreenPoint sp = WorldToScreen(cam, e.bones[i]);
    if (sp.behind)
      continue;
    const float px = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
    const float py = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
    if (!std::isfinite(px) || !std::isfinite(py))
      continue;
    pts[i] = ImVec2(px, py);
    ok[i] = true;
    minX = (std::min)(minX, px);
    minY = (std::min)(minY, py);
    maxX = (std::max)(maxX, px);
    maxY = (std::max)(maxY, py);
    ++validPts;
  }

  ImVec2 headCtr{};
  bool hasHeadCtr = false;
  float headR = 3.5f;
  if (e.hasHeadBone) {
    float hpW[3]{};
    GetEntityHeadPoint(e, 0.50f, hpW);
    const ScreenPoint hsp = WorldToScreen(cam, hpW);
    if (!hsp.behind) {
      headCtr.x = (hsp.x * 0.5f + 0.5f) * static_cast<float>(width);
      headCtr.y = (0.5f - hsp.y * 0.5f) * static_cast<float>(height);
      if (std::isfinite(headCtr.x) && std::isfinite(headCtr.y)) {
        hasHeadCtr = true;
        if (ok[rosesp_logic::SKEL_NECK]) {
          const float hdx = headCtr.x - pts[rosesp_logic::SKEL_NECK].x;
          const float hdy = headCtr.y - pts[rosesp_logic::SKEL_NECK].y;
          headR = (std::max)(2.4f, (std::min)(16.0f,
                                              std::sqrt(hdx * hdx + hdy * hdy) *
                                                  0.95f));
        } else if (validPts >= 2) {
          headR = (std::max)(2.4f, (std::min)(14.0f, (maxY - minY) * 0.08f));
        }
        minX = (std::min)(minX, headCtr.x - headR);
        maxX = (std::max)(maxX, headCtr.x + headR);
        minY = (std::min)(minY, headCtr.y - headR);
        maxY = (std::max)(maxY, headCtr.y + headR);
      }
    }
  }

  if (validPts >= 4 && (maxX - minX) < static_cast<float>(width) * 3.0f &&
      (maxY - minY) < static_cast<float>(height) * 4.0f) {
    bounds.valid = true;
    bounds.minX = minX;
    bounds.minY = minY;
    bounds.maxX = maxX;
    bounds.maxY = maxY;
    bounds.headRadius = headR;
  }

  if (!actuallyDraw)
    return bounds;

  const ImU32 shadow = IM_COL32(10, 12, 14, 200);
  auto drawSeg = [&](int a, int b) {
    if (!ok[a] || !ok[b])
      return;
    const float dx = pts[a].x - pts[b].x;
    const float dy = pts[a].y - pts[b].y;
    if (dx * dx + dy * dy > 400000.0f)
      return;
    dl->AddLine(pts[a], pts[b], shadow, thickness + 1.4f);
    dl->AddLine(pts[a], pts[b], col, thickness);
  };

  for (const auto &edge : rosesp_logic::kSkelEdges) {
    drawSeg(edge.a, edge.b);
  }
  if (!ok[rosesp_logic::SKEL_L_CLAVICLE])
    drawSeg(rosesp_logic::SKEL_NECK, rosesp_logic::SKEL_L_UPPERARM);
  if (!ok[rosesp_logic::SKEL_R_CLAVICLE])
    drawSeg(rosesp_logic::SKEL_NECK, rosesp_logic::SKEL_R_UPPERARM);

  // Proportional anatomical head circle on the live head bone.
  if (hasHeadCtr) {
    dl->AddCircle(headCtr, headR + 0.7f, shadow, 20, thickness + 1.2f);
    dl->AddCircle(headCtr, headR, col, 20, thickness);
  }

  if (drawJoints) {
    const float jr = (std::max)(1.6f, thickness * 1.15f);
    for (int i = 0; i < rosesp_logic::SKEL_SLOT_COUNT; ++i) {
      if (ok[i])
        dl->AddCircleFilled(pts[i], jr, col);
    }
  }
  return bounds;
}

void KeybindControl(const char *idSuffix, const char *prefix, int bindTarget,
                    int &vk, const char *unsetLabel, bool allowClear,
                    const char *tooltip = nullptr) {
  ImGuiWindow *window = ImGui::GetCurrentWindow();
  if (window->SkipItems)
    return;

  const float w = ImGui::GetContentRegionAvail().x;
  const float rowH = 22.0f;
  const float clrW = allowClear ? 22.0f : 0.0f;
  const float gap = allowClear ? 4.0f : 0.0f;
  const float btnW = ImClamp(w * 0.46f, 76.0f, 108.0f);
  const ImVec2 pos = window->DC.CursorPos;
  const ImVec2 lblSz = ImGui::CalcTextSize(prefix);
  const bool armed = (g_bindArmed && g_bindTarget == bindTarget);

  window->DrawList->AddText(ImVec2(pos.x, pos.y + (rowH - lblSz.y) * 0.5f),
                            armed ? nl::g_gui.accent_color.to_im_color()
                                  : nl::g_gui.text_disabled.to_im_color(),
                            prefix);

  const float btnX = pos.x + w - clrW - gap - btnW;
  ImGui::SetCursorScreenPos(ImVec2(btnX, pos.y));
  if (armed) {
    char armedBtn[48];
    std::snprintf(armedBtn, sizeof(armedBtn), "...##%s", idSuffix);
    if (nl::Button(armedBtn, ImVec2(btnW, rowH)))
      g_bindArmed = false;
    if (tooltip)
      ImGui::SetItemTooltip("%s (Esc cancels)", tooltip);
    else
      ImGui::SetItemTooltip("Press any key... (Esc cancels)");
  } else {
    char btnLabel[64];
    const char *keyText = vk ? KeyName(vk) : unsetLabel;
    std::snprintf(btnLabel, sizeof(btnLabel), "%s##%s", keyText, idSuffix);
    if (nl::Button(btnLabel, ImVec2(btnW, rowH)))
      ArmKeyBind(bindTarget);
    if (tooltip)
      ImGui::SetItemTooltip("%s (0x%02X)", tooltip, vk);
    else
      ImGui::SetItemTooltip("Bound: 0x%02X", vk);
  }

  if (allowClear) {
    ImGui::SetCursorScreenPos(ImVec2(pos.x + w - clrW, pos.y));
    char clrLabel[32];
    std::snprintf(clrLabel, sizeof(clrLabel), ICON_FA_TIMES "##clr_%s",
                  idSuffix);
    if (nl::Button(clrLabel, ImVec2(clrW, rowH)))
      vk = 0;
    ImGui::SetItemTooltip("Clear bind");
  }

  ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + rowH));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

// Interactive live ESP preview rendered inside the Players tab. Every toggle
// and color swatch updates the character card instantaneously.
void DrawEspPreviewCard(const Settings &settings, float w, float h) {
  static bool simThreat = false;

  nl::BeginGroupBox(ICON_FA_EYE " Live ESP Preview", ImVec2(w, h));
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float footerH = 26.0f;
  const float viewH = (std::max)(180.0f, avail.y - footerH - 8.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + avail.x, p0.y + viewH);
  ImGui::Dummy(ImVec2(avail.x, viewH));

  ImDrawList *dl = ImGui::GetWindowDrawList();
  auto &gui = nl::g_gui;

  // Recessed obsidian stage with subtle dot matrix + top accent glow.
  const int stageA = static_cast<int>(245.0f * gui.window_bg.a);
  dl->AddRectFilled(p0, p1, IM_COL32(8, 10, 18, stageA), 7.0f);
  dl->AddRectFilledMultiColor(ImVec2(p0.x + 1.0f, p0.y + 1.0f),
                              ImVec2(p1.x - 1.0f, p0.y + viewH * 0.42f),
                              gui.accent_color.to_im_color(0.11f),
                              gui.accent_color.to_im_color(0.11f),
                              IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
  const float step = 20.0f;
  for (float gy = p0.y + 18.0f; gy < p1.y - 8.0f; gy += step) {
    for (float gx = p0.x + 16.0f; gx < p1.x - 8.0f; gx += step)
      dl->AddRectFilled(ImVec2(gx, gy), ImVec2(gx + 1.2f, gy + 1.2f),
                        IM_COL32(180, 175, 230, 22));
  }
  dl->AddRect(p0, p1, gui.border.to_im_color(1.4f), 7.0f);

  // Subtle top-left LIVE pill.
  {
    const char *tag = simThreat ? "THREAT" : "LIVE";
    const ImVec2 tsz = ImGui::CalcTextSize(tag);
    const ImVec2 bMin(p0.x + 9.0f, p0.y + 9.0f);
    const ImVec2 bMax(bMin.x + tsz.x + 22.0f, bMin.y + 18.0f);
    const ImU32 dotCol =
        simThreat ? ToU32(settings.threatColor) : IM_COL32(52, 211, 153, 255);
    dl->AddRectFilled(bMin, bMax, IM_COL32(14, 17, 30, 220), 9.0f);
    dl->AddRect(bMin, bMax, gui.border.to_im_color(1.5f), 9.0f);
    dl->AddCircleFilled(ImVec2(bMin.x + 8.0f, (bMin.y + bMax.y) * 0.5f), 2.8f,
                        dotCol, 12);
    dl->AddText(ImVec2(bMin.x + 15.0f, (bMin.y + bMax.y - tsz.y) * 0.5f),
                IM_COL32(226, 232, 240, 230), tag);
  }

  // Compute proportional character bounding box with gentle idle sway.
  const float t = static_cast<float>(ImGui::GetTime());
  const float sway = std::sin(t * 1.9f) * 1.8f;
  const float cx = (p0.x + p1.x) * 0.5f + sway;
  const float boxH = ImClamp(viewH * 0.58f, 120.0f, 196.0f);
  const float boxW = boxH * 0.44f;
  const float topY = (p0.y + p1.y - boxH) * 0.5f + 4.0f;
  const float botY = topY + boxH;
  const float x0 = cx - boxW * 0.5f;
  const float x1 = cx + boxW * 0.5f;

  // Ground shadow ellipse.
  dl->AddCircleFilled(ImVec2(cx, botY + 3.0f), boxW * 0.42f,
                      IM_COL32(0, 0, 0, 70), 24);

  // Anatomical joint coordinates inside [x0..x1, topY..botY].
  const ImVec2 head(cx, topY + boxH * 0.11f);
  const float headR = boxH * 0.068f;
  const ImVec2 neck(cx, topY + boxH * 0.19f);
  const ImVec2 chest(cx, topY + boxH * 0.30f);
  const ImVec2 pelvis(cx, topY + boxH * 0.50f);
  const ImVec2 shL(cx - boxW * 0.31f, topY + boxH * 0.23f);
  const ImVec2 shR(cx + boxW * 0.31f, topY + boxH * 0.23f);
  const ImVec2 elL(cx - boxW * 0.39f, topY + boxH * 0.38f);
  const ImVec2 elR(cx + boxW * 0.38f, topY + boxH * 0.37f);
  const ImVec2 haL(cx - boxW * 0.33f, topY + boxH * 0.52f);
  const ImVec2 haR(cx + boxW * 0.30f, topY + boxH * 0.49f);
  const ImVec2 hipL(cx - boxW * 0.18f, topY + boxH * 0.52f);
  const ImVec2 hipR(cx + boxW * 0.18f, topY + boxH * 0.52f);
  const ImVec2 knL(cx - boxW * 0.21f, topY + boxH * 0.74f);
  const ImVec2 knR(cx + boxW * 0.20f, topY + boxH * 0.74f);
  const ImVec2 ftL(cx - boxW * 0.24f, botY - 3.0f);
  const ImVec2 ftR(cx + boxW * 0.23f, botY - 3.0f);

  // Subtle dark silhouette body so the preview always reads as a player even
  // when skeleton & box are both toggled off.
  const ImU32 silCol = IM_COL32(34, 40, 64, 150);
  dl->AddCircleFilled(head, headR, silCol, 20);
  dl->AddQuadFilled(ImVec2(shL.x, shL.y - 2.0f), ImVec2(shR.x, shR.y - 2.0f),
                    ImVec2(hipR.x, hipR.y + 2.0f),
                    ImVec2(hipL.x, hipL.y + 2.0f), silCol);
  dl->AddLine(shL, elL, silCol, 5.0f);
  dl->AddLine(elL, haL, silCol, 4.0f);
  dl->AddLine(shR, elR, silCol, 5.0f);
  dl->AddLine(elR, haR, silCol, 4.0f);
  dl->AddLine(hipL, knL, silCol, 6.0f);
  dl->AddLine(knL, ftL, silCol, 5.0f);
  dl->AddLine(hipR, knR, silCol, 6.0f);
  dl->AddLine(knR, ftR, silCol, 5.0f);

  const bool threatActive = simThreat && settings.threatAlert;
  const ImU32 activeBoxCol =
      threatActive ? ToU32(settings.threatColor)
                   : ((settings.showSquads && settings.squadColorBoxes)
                          ? SquadColorU32(1)
                          : ToU32(settings.boxColor));
  const ImU32 outlineShadow = IM_COL32(0, 0, 0, 200);

  // Box / Corner box
  if (settings.drawBox) {
    if (settings.cornerBox) {
      const float cLen = (std::max)(8.0f, boxW * 0.24f);
      auto corner = [&](ImVec2 c, float dx, float dy) {
        dl->AddLine(c, ImVec2(c.x + dx, c.y), outlineShadow, 3.0f);
        dl->AddLine(c, ImVec2(c.x, c.y + dy), outlineShadow, 3.0f);
        dl->AddLine(c, ImVec2(c.x + dx, c.y), activeBoxCol, 1.5f);
        dl->AddLine(c, ImVec2(c.x, c.y + dy), activeBoxCol, 1.5f);
      };
      corner(ImVec2(x0, topY), cLen, cLen);
      corner(ImVec2(x1, topY), -cLen, cLen);
      corner(ImVec2(x0, botY), cLen, -cLen);
      corner(ImVec2(x1, botY), -cLen, -cLen);
    } else {
      dl->AddRect(ImVec2(x0 - 1.0f, topY - 1.0f),
                  ImVec2(x1 + 1.0f, botY + 1.0f), outlineShadow, 0.0f, 0, 1.0f);
      dl->AddRect(ImVec2(x0, topY), ImVec2(x1, botY), activeBoxCol, 0.0f, 0,
                  1.5f);
    }
  }

  // Animated skeleton
  if (settings.drawSkeleton) {
    const ImU32 skCol = threatActive ? ToU32(settings.threatColor)
                                     : ToU32(settings.skeletonColor);
    const float th = ImClamp(settings.skeletonThickness, 0.8f, 3.5f);
    const ImVec2 segs[][2] = {
        {neck, chest},  {chest, pelvis}, {neck, shL}, {shL, elL},
        {elL, haL},     {neck, shR},     {shR, elR},  {elR, haR},
        {pelvis, hipL}, {hipL, knL},     {knL, ftL},  {pelvis, hipR},
        {hipR, knR},    {knR, ftR},
    };
    for (const auto &seg : segs) {
      dl->AddLine(seg[0], seg[1], outlineShadow, th + 1.2f);
      dl->AddLine(seg[0], seg[1], skCol, th);
    }
    dl->AddCircle(head, headR + 0.6f, outlineShadow, 20, th + 1.1f);
    dl->AddCircle(head, headR, skCol, 20, th);
    if (settings.drawSkeletonJoints) {
      const ImVec2 joints[] = {head, neck, chest, pelvis, shL, shR, elL, elR,
                               haL,  haR,  hipL,  hipR,   knL, knR, ftL, ftR};
      const float jr = (std::max)(1.6f, th * 1.15f);
      for (const ImVec2 &pt : joints)
        dl->AddCircleFilled(pt, jr, skCol, 10);
    }
  }

  // Extra head dot
  if (settings.drawHeadDot) {
    dl->AddCircle(head, headR * 0.55f + 1.0f, outlineShadow, 16, 2.0f);
    dl->AddCircle(head, headR * 0.55f, activeBoxCol, 16, 1.4f);
  }

  // 3D view ray
  if (settings.drawViewRays) {
    const ImVec2 rayEnd(head.x + boxW * 0.62f, head.y + 10.0f);
    dl->AddLine(head, rayEnd, outlineShadow, 2.6f);
    dl->AddLine(head, rayEnd,
                threatActive ? ToU32(settings.threatColor)
                             : IM_COL32(255, 220, 95, 225),
                1.4f);
    dl->AddCircleFilled(rayEnd, 2.4f,
                        threatActive ? ToU32(settings.threatColor)
                                     : IM_COL32(255, 220, 95, 235),
                        10);
  }

  // Health bar (82% sample) + health numeric text
  if (settings.drawHpBar) {
    const float barW = 4.0f;
    const float bx0 = x0 - 7.0f;
    const float hpFrac = 0.82f;
    const float fillY = botY - boxH * hpFrac;
    dl->AddRectFilled(ImVec2(bx0 - 1.0f, topY - 1.0f),
                      ImVec2(bx0 + barW + 1.0f, botY + 1.0f),
                      IM_COL32(0, 0, 0, 210), 1.0f);
    dl->AddRectFilledMultiColor(
        ImVec2(bx0, fillY), ImVec2(bx0 + barW, botY),
        IM_COL32(52, 211, 153, 255), IM_COL32(52, 211, 153, 255),
        IM_COL32(163, 230, 53, 255), IM_COL32(163, 230, 53, 255));
    if (settings.drawHpText) {
      const char *hpStr = "82";
      const ImVec2 hsz = ImGui::CalcTextSize(hpStr);
      DrawShadowText(dl, ImVec2(bx0 - hsz.x - 4.0f, fillY - hsz.y * 0.45f),
                     IM_COL32(226, 252, 239, 240), hpStr);
    }
  } else if (settings.drawHpText) {
    const char *hpStr = "82 HP";
    DrawShadowText(dl, ImVec2(x1 + 5.0f, topY), IM_COL32(226, 252, 239, 240),
                   hpStr);
  }

  // Player name badge + squad tag + held weapon tag above head
  if (settings.drawLabel || settings.drawWeapon || settings.showSquads) {
    const char *sq = "[S1]";
    const char *nm = threatActive ? "Enemy [LOOKING]" : "Player_01";
    const char *wpn = "[M4A1 Rifle]";
    const ImVec2 ssz =
        settings.showSquads ? ImGui::CalcTextSize(sq) : ImVec2(0, 0);
    const ImVec2 nsz =
        settings.drawLabel ? ImGui::CalcTextSize(nm) : ImVec2(0, 0);
    const ImVec2 wsz =
        settings.drawWeapon ? ImGui::CalcTextSize(wpn) : ImVec2(0, 0);
    const float gap1 =
        (settings.showSquads && (settings.drawLabel || settings.drawWeapon))
            ? 5.0f
            : 0.0f;
    const float gap2 =
        (settings.drawLabel && settings.drawWeapon) ? 5.0f : 0.0f;
    const float totalW = ssz.x + gap1 + nsz.x + gap2 + wsz.x;
    const float rowH = (std::max)(ssz.y, (std::max)(nsz.y, wsz.y));
    float x = cx - totalW * 0.5f;
    const float y = topY - rowH - 6.0f;
    if (settings.showSquads) {
      DrawShadowText(dl, ImVec2(x, y), SquadColorU32(1), sq);
      x += ssz.x + gap1;
    }
    if (settings.drawLabel) {
      DrawShadowText(dl, ImVec2(x, y),
                     threatActive ? ToU32(settings.threatColor)
                                  : ToU32(settings.textColor),
                     nm);
      x += nsz.x + gap2;
    }
    if (settings.drawWeapon) {
      DrawShadowText(dl, ImVec2(x, y), ToU32(settings.weaponColor), wpn);
    }
  }

  // Distance tag below feet
  if (settings.drawDistance) {
    const char *dist = "48m";
    const ImVec2 dsz = ImGui::CalcTextSize(dist);
    DrawShadowText(dl, ImVec2(cx - dsz.x * 0.5f, botY + 5.0f),
                   IM_COL32(210, 218, 232, 235), dist);
  }

  ImGui::Spacing();
  nl::Checkbox("Simulate threat", &simThreat);
  nl::EndGroupBox();
}

struct UiLootCatalogEntry {
  std::string displayName;
  rosesp_logic::LootCategory category = rosesp_logic::LootCategory::Unknown;
  int tier = 1;
  int propId = 0;
  bool fromLive = false;
  int nearbyCount = 0;
  float nearestDist = 0.0f;
};

const std::vector<UiLootCatalogEntry> &GetFullLootCatalog() {
  static std::vector<UiLootCatalogEntry> cached;
  static size_t cachedPropTableSize = SIZE_MAX;

  if (cachedPropTableSize == g_propTable.size() && !cached.empty())
    return cached;

  cached.clear();
  cachedPropTableSize = g_propTable.size();

  const auto &builtin = rosesp_logic::GetBuiltInLootCatalog();
  cached.reserve(builtin.size() + 128);
  std::unordered_set<std::string> seenNorm;
  seenNorm.reserve(builtin.size() * 2 + 256);

  for (const auto &b : builtin) {
    UiLootCatalogEntry e;
    e.displayName = b.displayName;
    e.category = b.category;
    e.tier = b.tier;
    e.propId = b.propId;
    seenNorm.insert(rosesp_logic::NormalizeLootKey(e.displayName));
    cached.push_back(std::move(e));
  }

  if (!g_propTable.empty()) {
    std::vector<UiLootCatalogEntry> liveExtras;
    liveExtras.reserve(128);
    for (const auto &kv : g_propTable) {
      const int pid = kv.first;
      const PropTableEntry &pe = kv.second;
      const auto meta = rosesp_logic::ClassifyLootItem(
          pid, pe.propType, pe.name, pe.modelHint, pe.propTypeName, pe.quality);
      if (meta.category == rosesp_logic::LootCategory::Unknown)
        continue;
      if (!rosesp_logic::IsUsableLootDisplayName(meta.label))
        continue;
      const std::string norm = rosesp_logic::NormalizeLootKey(meta.label);
      if (norm.empty() || seenNorm.count(norm) != 0)
        continue;
      bool coveredByBuiltIn = false;
      for (const auto &b : builtin) {
        if (rosesp_logic::LootItemMatchesBuiltInEntry(pid, meta.category, norm,
                                                      b)) {
          coveredByBuiltIn = true;
          break;
        }
      }
      if (coveredByBuiltIn)
        continue;
      seenNorm.insert(norm);
      UiLootCatalogEntry e;
      e.displayName = meta.label;
      e.category = meta.category;
      e.tier = meta.tier;
      e.propId = pid;
      e.fromLive = true;
      liveExtras.push_back(std::move(e));
    }
    std::sort(liveExtras.begin(), liveExtras.end(),
              [](const UiLootCatalogEntry &a, const UiLootCatalogEntry &b) {
                if (a.category != b.category)
                  return static_cast<int>(a.category) <
                         static_cast<int>(b.category);
                if (a.tier != b.tier)
                  return a.tier > b.tier;
                return a.displayName < b.displayName;
              });
    for (auto &e : liveExtras)
      cached.push_back(std::move(e));
  }

  return cached;
}

std::vector<UiLootCatalogEntry>
BuildNearbyLootCatalog(const EntityList &entities) {
  std::vector<UiLootCatalogEntry> out;
  std::unordered_map<std::string, size_t> indexByNorm;
  out.reserve(64);
  for (const auto &li : entities.loot) {
    if (li.label.empty())
      continue;
    const std::string norm = rosesp_logic::NormalizeLootKey(li.label);
    if (norm.empty())
      continue;
    auto it = indexByNorm.find(norm);
    if (it == indexByNorm.end()) {
      indexByNorm[norm] = out.size();
      UiLootCatalogEntry e;
      e.displayName = li.label;
      e.category = li.category;
      e.tier = li.tier;
      e.propId = li.propId;
      e.fromLive = true;
      e.nearbyCount = 1;
      e.nearestDist = li.distance;
      out.push_back(std::move(e));
    } else {
      UiLootCatalogEntry &e = out[it->second];
      ++e.nearbyCount;
      if (li.distance < e.nearestDist)
        e.nearestDist = li.distance;
    }
  }
  std::sort(out.begin(), out.end(),
            [](const UiLootCatalogEntry &a, const UiLootCatalogEntry &b) {
              return a.nearestDist < b.nearestDist;
            });
  return out;
}

void DrawLootOverlay(ImDrawList *dl, const Settings &settings,
                     const Camera &cam, const EntityList &entities, int width,
                     int height) {
  if (!settings.enabled || !settings.drawLoot || !cam.valid ||
      entities.loot.empty())
    return;

  using Cat = rosesp_logic::LootCategory;
  struct Candidate {
    const LootItem *item;
    float sx;
    float sy;
    int prio;
    ImU32 color;
    bool isUpgrade;
    bool isPinned;
  };
  std::vector<Candidate> vis;
  vis.reserve((std::min)(entities.loot.size(), static_cast<size_t>(256)));

  const float effLootDist =
      (settings.lootMaxDistance <= 0.0f) ? 1.0e6f : settings.lootMaxDistance;
  const float airdropMaxDist = (std::max)(effLootDist, 6500.0f);
  const rosesp_logic::SmartLootConfig smartCfg = MakeSmartLootConfig(settings);

  for (const auto &li : entities.loot) {
    const Cat cat = li.category;
    const bool isCrate = (cat == Cat::AirdropCrate || li.isAirdrop);
    const float maxDist = isCrate ? airdropMaxDist : effLootDist;
    if (li.distance > maxDist)
      continue;

    const auto decision = EvaluateLootItemForSettings(settings, li);
    if (!decision.show)
      continue;

    rosesp_logic::SmartLootDecision smart;
    if (!decision.matchedCustomItem && smartCfg.enabled) {
      smart = rosesp_logic::EvaluateSmartLoot(
          smartCfg, g_localInv, li.propId, cat, li.tier, li.label, li.model);
      if (!smart.show)
        continue;
    }

    ImU32 col = IM_COL32(210, 215, 225, 215);
    int catPrio = 0;
    switch (cat) {
    case Cat::AirdropCrate:
      col = ToU32(settings.lootCrateColor);
      catPrio = 60;
      break;
    case Cat::Weapon:
      col = ToU32(settings.lootWeaponColor);
      catPrio = 50;
      break;
    case Cat::Armor:
      col = ToU32(settings.lootArmorColor);
      catPrio = 40;
      break;
    case Cat::Throwable:
      col = ToU32(settings.lootThrowableColor);
      catPrio = 38;
      break;
    case Cat::ScopeAttach:
      col = ToU32(settings.lootScopeColor);
      catPrio = 35;
      break;
    case Cat::Medical:
      col = ToU32(settings.lootMedColor);
      catPrio = 30;
      break;
    case Cat::Ammo:
      col = ToU32(settings.lootAmmoColor);
      catPrio = 15;
      break;
    case Cat::Unknown:
    default:
      col = IM_COL32(185, 192, 206, 190);
      catPrio = 5;
      break;
    }
    if (!isCrate &&
        (li.tier >= 3 || rosesp_logic::IsLv3Loot(li.propId, li.label)))
      col = ToU32(settings.lootLv3Color);

    const float wp[3] = {li.pos[0], li.pos[1] + 2.2f, li.pos[2]};
    const ScreenPoint sp = WorldToScreen(cam, wp);
    if (sp.behind)
      continue;
    const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
    const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
    if (sx < -40.0f || sx > static_cast<float>(width) + 40.0f || sy < -30.0f ||
        sy > static_cast<float>(height) + 30.0f)
      continue;

    const int prio = li.tier * 100 + catPrio + smart.priorityBoost * 4 +
                     (decision.matchedCustomItem ? 500 : 0) +
                     (smart.isPinned ? 600 : 0);
    vis.push_back({&li, sx, sy, prio, col, smart.isUpgrade, smart.isPinned});
  }

  if (vis.empty())
    return;

  std::sort(vis.begin(), vis.end(), [](const Candidate &a, const Candidate &b) {
    if (a.prio != b.prio)
      return a.prio > b.prio;
    return a.item->distance < b.item->distance;
  });

  if (g_espFont)
    ImGui::PushFont(g_espFont);

  struct PlacedTag {
    float x;
    float y;
    float w;
    float h;
  };
  std::vector<PlacedTag> placed;
  placed.reserve((std::min)(vis.size(), static_cast<size_t>(96)));

  const size_t maxDraw = (std::min)(vis.size(), static_cast<size_t>(96));
  for (size_t i = 0; i < maxDraw; ++i) {
    const Candidate &c = vis[i];
    const LootItem &li = *c.item;
    const bool isCrate = (li.category == Cat::AirdropCrate || li.isAirdrop);
    const bool highTier = isCrate || li.tier >= 3 || c.isPinned;

    char buf[96];
    const char *prefix =
        c.isPinned ? "* "
                   : ((settings.lootSmartEnabled && c.isUpgrade) ? "+ " : "");
    const char *baseName = li.label.empty() ? "Loot" : li.label.c_str();
    if (settings.lootShowCount && li.count > 1 && settings.lootShowDistance) {
      std::snprintf(buf, sizeof(buf), "%s%s x%d %.0fm", prefix, baseName,
                    li.count, static_cast<double>(li.distance * 0.1f));
    } else if (settings.lootShowCount && li.count > 1) {
      std::snprintf(buf, sizeof(buf), "%s%s x%d", prefix, baseName, li.count);
    } else if (settings.lootShowDistance) {
      std::snprintf(buf, sizeof(buf), "%s%s %.0fm", prefix, baseName,
                    static_cast<double>(li.distance * 0.1f));
    } else {
      std::snprintf(buf, sizeof(buf), "%s%s", prefix, baseName);
    }

    const ImVec2 tsz = ImGui::CalcTextSize(buf);
    const float pillW = tsz.x + 10.0f;
    const float pillH = tsz.y + 4.0f;
    float lx = c.sx - pillW * 0.5f;
    float ly = c.sy - pillH - 5.0f;

    // De-clutter overlapping ground drops by stacking cleanly upward.
    int nudges = 0;
    bool overlap = true;
    while (overlap && nudges < 4) {
      overlap = false;
      for (const auto &p : placed) {
        const bool ox = (lx < p.x + p.w + 3.0f) && (lx + pillW + 3.0f > p.x);
        const bool oy = (ly < p.y + p.h + 2.0f) && (ly + pillH + 2.0f > p.y);
        if (ox && oy) {
          ly = p.y - pillH - 2.0f;
          overlap = true;
          ++nudges;
          break;
        }
      }
    }
    if (overlap)
      continue;

    lx = (std::max)(2.0f,
                    (std::min)(static_cast<float>(width) - pillW - 2.0f, lx));
    ly = (std::max)(2.0f, ly);
    placed.push_back({lx, ly, pillW, pillH});

    // Anchor marker at actual ground/crate point.
    if (highTier) {
      const float r = isCrate ? 4.2f : 3.2f;
      dl->AddQuadFilled(ImVec2(c.sx, c.sy - r), ImVec2(c.sx + r, c.sy),
                        ImVec2(c.sx, c.sy + r), ImVec2(c.sx - r, c.sy),
                        c.color);
      dl->AddQuad(ImVec2(c.sx, c.sy - r), ImVec2(c.sx + r, c.sy),
                  ImVec2(c.sx, c.sy + r), ImVec2(c.sx - r, c.sy),
                  IM_COL32(10, 12, 16, 220), 1.0f);
    } else {
      dl->AddCircleFilled(ImVec2(c.sx, c.sy), 2.4f, IM_COL32(10, 12, 16, 200),
                          8);
      dl->AddCircleFilled(ImVec2(c.sx, c.sy), 1.7f, c.color, 8);
    }

    // Compact Obsidian pill + crisp text.
    const ImVec2 pMin(lx, ly);
    const ImVec2 pMax(lx + pillW, ly + pillH);
    dl->AddRectFilled(
        pMin, pMax,
        highTier ? IM_COL32(12, 14, 24, 205) : IM_COL32(10, 12, 18, 175), 3.5f);
    if (highTier) {
      const ImU32 borderCol =
          (c.color & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 185);
      dl->AddRect(pMin, pMax, borderCol, 3.5f, 0, 1.1f);
    }
    DrawShadowText(dl, ImVec2(lx + 5.0f, ly + 2.0f), c.color, buf);
  }

  if (g_espFont)
    ImGui::PopFont();
}

// ---------------------------------------------------------------------------
// Scene capture (F8)
//
// Two things in ROS were never proven on screen: that a box lands on an enemy
// and not beside one, and that the rider head offset holds inside a vehicle.
// Both are visual, and neither can be settled from a log line - a box is
// computed from a projection and then drawn from the result, so a screenshot
// alone cannot say which half was wrong.
//
// One keypress writes both halves at the same instant: a BMP of the composited
// desktop (game plus overlay, what the eye actually sees) and a text file with
// the camera, the projection source, every entity's world position and the
// integer rect that was drawn for it. The rects are recorded inside the draw
// loop, not recomputed afterwards, so the numbers cannot drift from the pixels.
// ---------------------------------------------------------------------------

struct RectCapture {
  uint32_t id = 0;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  float distance = 0.0f;
  float bodyHeight = 0.0f;
  bool character = false, vehicle = false, prop = false;
  bool friendly = false, local = false, dead = false;
  std::string model, name;
};

std::vector<RectCapture> g_frameRects;

constexpr int kCaptureKey = VK_F8;
constexpr size_t kCaptureMaxRects = 512;
// A 1440p BMP is about 6 MB: holding the key must not fill the disk.
constexpr ULONGLONG kCaptureCooldownMs = 750;
ULONGLONG g_lastCaptureMs = 0;

// BitBlt of the desktop region the overlay occupies. DirectComposition output
// is composited before this reads it, so the image holds game and overlay
// together - a PrintWindow of the game window would hold neither.
bool WriteDesktopBmp(const std::string &path, HWND overlay, int width,
                     int height) {
  if (width <= 0 || height <= 0)
    return false;
  RECT wr{};
  if (!GetWindowRect(overlay, &wr))
    return false;

  HDC screen = GetDC(nullptr);
  if (!screen)
    return false;
  HDC mem = CreateCompatibleDC(screen);
  HBITMAP bmp = mem ? CreateCompatibleBitmap(screen, width, height) : nullptr;
  bool ok = false;

  if (mem && bmp) {
    HGDIOBJ old = SelectObject(mem, bmp);
    if (old && old != HGDI_ERROR) {
      if (BitBlt(mem, 0, 0, width, height, screen, wr.left, wr.top, SRCCOPY)) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = height; // bottom-up, which is what BMP stores
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 24;
        bi.bmiHeader.biCompression = BI_RGB;

        const int stride = ((width * 3 + 3) / 4) * 4;
        std::vector<uint8_t> pixels(static_cast<size_t>(stride) *
                                    static_cast<size_t>(height));
        if (GetDIBits(mem, bmp, 0, static_cast<UINT>(height), pixels.data(), &bi,
                      DIB_RGB_COLORS)) {
          BITMAPFILEHEADER fh{};
          fh.bfType = 0x4D42;
          fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
          fh.bfSize = fh.bfOffBits + static_cast<DWORD>(pixels.size());

          FILE *bf = nullptr;
          if (fopen_s(&bf, path.c_str(), "wb") == 0 && bf) {
            ok = std::fwrite(&fh, sizeof(fh), 1, bf) == 1 &&
                 std::fwrite(&bi.bmiHeader, sizeof(bi.bmiHeader), 1, bf) == 1 &&
                 std::fwrite(pixels.data(), pixels.size(), 1, bf) == 1;
            std::fclose(bf);
          }
        }
      }
      SelectObject(mem, old);
    }
    DeleteObject(bmp);
  }
  if (mem)
    DeleteDC(mem);
  ReleaseDC(nullptr, screen);
  return ok;
}

void CaptureScene(HWND overlay, const Camera &cam, const Settings &settings,
                  int width, int height) {
  SYSTEMTIME st{};
  GetLocalTime(&st);
  char stamp[32];
  std::snprintf(stamp, sizeof(stamp), "%04u%02u%02u_%02u%02u%02u", st.wYear,
                st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

  const std::string dir = ExeDirUtf8();
  const std::string base =
      (dir.empty() ? std::string() : dir + "\\") + "solis_capture_" + stamp;

  const bool bmpOk = WriteDesktopBmp(base + ".bmp", overlay, width, height);

  FILE *f = nullptr;
  if (fopen_s(&f, (base + ".txt").c_str(), "w") != 0 || !f)
    return;

  std::fprintf(f, "rosesp scene capture %04u-%02u-%02u %02u:%02u:%02u\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  std::fprintf(f, "image      %s.bmp (%s)\n", stamp,
               bmpOk ? "written" : "FAILED");
  std::fprintf(f, "overlay    %dx%d  (box coords are image pixels)\n", width,
               height);
  std::fprintf(f, "projection %s\n", cam.projFromEngine ? "engine" : "built");
  std::fprintf(f, "eye        %10.3f %10.3f %10.3f\n",
               static_cast<double>(cam.eye[0]),
               static_cast<double>(cam.eye[1]),
               static_cast<double>(cam.eye[2]));
  std::fprintf(f, "right      %8.4f %8.4f %8.4f\n",
               static_cast<double>(cam.basis[0]),
               static_cast<double>(cam.basis[1]),
               static_cast<double>(cam.basis[2]));
  std::fprintf(f, "up         %8.4f %8.4f %8.4f\n",
               static_cast<double>(cam.basis[3]),
               static_cast<double>(cam.basis[4]),
               static_cast<double>(cam.basis[5]));
  std::fprintf(f, "forward    %8.4f %8.4f %8.4f\n",
               static_cast<double>(cam.basis[6]),
               static_cast<double>(cam.basis[7]),
               static_cast<double>(cam.basis[8]));
  std::fprintf(f, "box_height %.3f  rider_head %.3f  crouch_scale %.3f\n",
               static_cast<double>(settings.boxHeight),
               static_cast<double>(settings.riderHead),
               static_cast<double>(settings.crouchScale));
  std::fprintf(f, "local      %u\n", settings.localPlayerId);

  if (settings.aimbot) {
    std::fprintf(
        f,
        "aim        key 0x%02X held %d cand %d hit %d err %.1fpx sent %d "
        "fails %d guard %.3f gate ok %llu stall %llu skip %d recenter %d\n",
        settings.aimKey, g_aimHeld, g_aimCand, g_aimHit,
        static_cast<double>(g_aimErr), g_aimSent, g_aimFails,
        static_cast<double>(g_aimGuard),
        static_cast<unsigned long long>(g_aimGate.accepts),
        static_cast<unsigned long long>(g_aimGate.stalls), g_aimSkipped,
        g_aimRecenter);
  }

  std::fprintf(f, "rects      %zu\n", g_frameRects.size());
  std::fprintf(f, "id        x0    y0    x1    y1    w    h     dist   hb  "
                "c v p mate self dead  model / name\n");
  for (const auto &r : g_frameRects) {
    std::fprintf(f,
                 "%-9u %5d %5d %5d %5d %4d %4d %7.1fm %5.2f  %d %d %d %d %d "
                 "%d  %s / %s\n",
                 r.id, r.x0, r.y0, r.x1, r.y1, r.x1 - r.x0, r.y1 - r.y0,
                 static_cast<double>(r.distance * 0.1f),
                 static_cast<double>(r.bodyHeight), r.character ? 1 : 0,
                 r.vehicle ? 1 : 0, r.prop ? 1 : 0, r.friendly ? 1 : 0,
                 r.local ? 1 : 0, r.dead ? 1 : 0,
                 r.model.empty() ? "-" : r.model.c_str(),
                 r.name.empty() ? "-" : r.name.c_str());
  }
  std::fclose(f);

  std::printf("[capture] %s.bmp %s  rects %zu\n", stamp,
              bmpOk ? "ok" : "FAILED", g_frameRects.size());
}

bool SliderIntMaxUnlimited(const char *label, int &storedVal, int minVal,
                           int maxVal, const char *fmt = "%d u") {
  int sliderVal =
      rosesp_logic::IntRangeSettingToSlider(storedVal, minVal, maxVal);
  const bool unlimited = (sliderVal >= maxVal);
  if (nl::SliderInt(label, &sliderVal, minVal, maxVal,
                    unlimited ? "Unlimited" : fmt)) {
    storedVal =
        rosesp_logic::SliderToIntRangeSetting(sliderVal, minVal, maxVal);
    return true;
  }
  return false;
}

bool SliderFloatMaxUnlimited(const char *label, float &storedVal, float minVal,
                             float maxVal, const char *fmt = "%.0f u") {
  float sliderVal =
      rosesp_logic::FloatRangeSettingToSlider(storedVal, minVal, maxVal);
  const bool unlimited = (sliderVal >= maxVal - 0.5f);
  if (nl::SliderFloat(label, &sliderVal, minVal, maxVal,
                      unlimited ? "Unlimited" : fmt)) {
    storedVal =
        rosesp_logic::SliderToFloatRangeSetting(sliderVal, minVal, maxVal);
    return true;
  }
  return false;
}

bool SliderFovMaxUnlimited(const char *label, float &fovVal, float minVal,
                           float maxVal) {
  float sliderVal =
      rosesp_logic::IsFovUnlimited(fovVal, maxVal)
          ? maxVal
          : (std::max)(minVal, (std::min)(maxVal, fovVal));
  const bool unlimited = rosesp_logic::IsFovUnlimited(sliderVal, maxVal);
  if (nl::SliderFloat(label, &sliderVal, minVal, maxVal,
                      unlimited ? "Unlimited" : "%.0f px")) {
    fovVal = (sliderVal >= maxVal - 0.5f) ? maxVal : sliderVal;
    return true;
  }
  return false;
}

void RenderFrame(Overlay &ov, Settings &settings, const Camera &cam,
                 const EntityList &entities, int width, int height) {
  if (!ov.imgui)
    return;
  if (!CreateTarget(ov, width, height))
    return;

  ImGui_ImplDX11_NewFrame();
  ImGui_ImplWin32_NewFrame();
  ImGui::NewFrame();

  ImDrawList *dl = ImGui::GetBackgroundDrawList();
  const ImU32 boxCol = ToU32(settings.boxColor);
  const ImU32 friendCol = ToU32(settings.friendColor);
  const ImU32 textCol = ToU32(settings.textColor);
  const ImU32 localCol = ToU32(settings.localColor);

  const int centreX = width / 2;
  const int centreY = height / 2;
  g_lastOnScreen = 0;

  // Once a second is enough to keep the motion map from growing with every
  // player that leaves the match.
  {
    static ULONGLONG lastPrune = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - lastPrune > 1000) {
      lastPrune = now;
      MotionPrune();
      PyDictCachePrune();
      PrunePyStateCache();
    }
  }

  if (settings.enabled && settings.showFov &&
      !rosesp_logic::IsFovUnlimited(settings.aimFov)) {
    const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
    dl->AddCircle(mid, settings.aimFov + 1.0f, IM_COL32(16, 16, 16, 110), 128,
                  1.0f);
    dl->AddCircle(mid, settings.aimFov, ToU32(settings.fovColor), 128, 1.6f);
    dl->AddCircleFilled(mid, 1.8f, ToU32(settings.fovColor));
  }

  if (settings.enabled && settings.silentAim && settings.showSilentFov &&
      !rosesp_logic::IsFovUnlimited(settings.silentAimFov)) {
    const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
    const ImU32 sCol = ToU32(settings.silentFovColor);
    dl->AddCircle(mid, settings.silentAimFov + 1.0f, IM_COL32(16, 16, 16, 120),
                  128, 1.0f);
    dl->AddCircle(mid, settings.silentAimFov, sCol, 128,
                  g_silentAim.active ? 2.0f : 1.5f);
  }
  if (settings.enabled && settings.silentAim && settings.silentAimSnapline &&
      g_silentAim.active) {
    const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
    const ImVec2 tgt(g_silentAim.targetScreenX, g_silentAim.targetScreenY);
    const ImU32 sCol = ToU32(settings.silentFovColor);
    dl->AddLine(mid, tgt, IM_COL32(12, 12, 18, 150), 2.4f);
    dl->AddLine(mid, tgt, sCol, 1.2f);
    dl->AddCircle(tgt, 5.5f, IM_COL32(12, 12, 18, 180), 24, 2.2f);
    dl->AddCircle(tgt, 5.5f, sCol, 24, 1.4f);
    dl->AddCircleFilled(tgt, 2.0f, sCol);
  }

  float localAt[3] = {0.0f, 0.0f, 0.0f};
  bool haveLocalAt = false;
  if (settings.localPlayerId) {
    for (const auto &e : entities.items) {
      if (e.id == settings.localPlayerId) {
        std::memcpy(localAt, e.pos, sizeof(localAt));
        haveLocalAt = true;
        break;
      }
    }
  }

  uint32_t selfNearest = 0;
  if (cam.valid) {
    float best = 20.0f * 20.0f;
    for (const auto &e : entities.items) {
      const float dx = e.pos[0] - cam.eye[0];
      const float dy = e.pos[1] - cam.eye[1];
      const float dz = e.pos[2] - cam.eye[2];
      const float d2 = dx * dx + dy * dy + dz * dz;
      if (d2 < best) {
        best = d2;
        selfNearest = e.id;
      }
    }
  }

  int characters = 0;
  int friendCount = 0;

  const uint32_t activeTargetId = g_aimPreviewValid ? g_aimPreviewId : 0;

  // One frame, one set of rects: the capture reads exactly what was drawn.
  g_frameRects.clear();

  if (settings.enabled && settings.drawLoot)
    DrawLootOverlay(dl, settings, cam, entities, width, height);

  for (const auto &e : entities.items) {
    const bool character = IsCharacter(e, settings.localPlayerId);
    const bool vehicle = e.isVehicle && settings.drawVehicles;
    if (character)
      ++characters;
    if (character && e.friendly)
      ++friendCount;

    if (settings.showAll) {
      if (!character && !vehicle) {
        if (g_characterCount > 0)
          continue;
        const bool hasCharSignal =
            e.model.rfind("mon", 0) == 0 || HasPlayerDictEvidence(e) ||
            (e.bodyHeight > 0.5f &&
             rosesp_logic::IsCharacterCapsuleHeight(e.bodyHeight));
        if (e.isVehicle || e.isProp || !hasCharSignal)
          continue;
      }
    } else if (e.id != settings.localPlayerId && !vehicle) {
      continue;
    }
    if (!settings.drawVehicles && e.isVehicle)
      continue;
    if (e.staleGhost)
      continue;
    if (settings.maxDistance > 0 &&
        e.distance > static_cast<float>(settings.maxDistance))
      continue;

    const bool isLocal =
        settings.localPlayerId && e.id == settings.localPlayerId;
    if (isLocal && !settings.drawSelf)
      continue;
    if (!isLocal && character && e.friendly && settings.teamCheckEsp)
      continue;
    if (settings.hideDead && character && !vehicle && !isLocal && e.deadInGame)
      continue;
    if (!settings.drawSelf && !character && selfNearest && e.id == selfNearest)
      continue;
    if (!settings.drawSelf && !character && haveLocalAt) {
      const float px = e.pos[0] - localAt[0];
      const float py = e.pos[1] - localAt[1];
      const float pz = e.pos[2] - localAt[2];
      if (px * px + py * py + pz * pz < kMountRadius * kMountRadius)
        continue;
    }

    if (!settings.enabled)
      continue;

    const float rawH =
        (e.bodyHeight > 0.0f) ? e.bodyHeight : settings.boxHeight;
    const bool isProne =
        character && !vehicle && (e.pose == 3 || (rawH > 0.0f && rawH < 7.5f));
    const bool isCrouched =
        character && !vehicle && !isProne && rawH >= 7.5f && rawH < 17.0f;
    const float bodyH = EffectiveBodyHeight(e, settings);

    const float pp[3] = {e.pos[0], e.pos[1], e.pos[2]};
    const float baseY = pp[1] + bodyH * kOriginFraction;
    const float base[3] = {pp[0], baseY, pp[2]};
    const float head[3] = {pp[0], baseY + bodyH, pp[2]};

    const ImU32 vehCol = e.occupied ? ToU32(settings.vehicleOccupiedColor)
                                    : ToU32(settings.vehicleColor);
    const ImU32 targetCol = ToU32(settings.targetColor);
    const ImU32 threatCol = ToU32(settings.threatColor);
    const ImU32 deadCol = IM_COL32(150, 150, 155, 195);
    const bool isTarget = character && !vehicle && !isLocal && !e.friendly &&
                          !e.deadInGame && activeTargetId != 0 &&
                          e.id == activeTargetId;
    const bool isThreat = settings.threatAlert && character && !vehicle &&
                          !isLocal && !e.friendly && !e.deadInGame &&
                          e.aimingAtMe;
    const bool hasSquad = settings.showSquads && character && !vehicle &&
                          !isLocal && !e.friendly && !e.deadInGame &&
                          e.squadNumber > 0;
    const ImU32 squadCol = hasSquad ? SquadColorU32(e.squadNumber) : boxCol;
    const ImU32 colour =
        e.deadInGame
            ? deadCol
            : (isLocal
                   ? localCol
                   : (e.friendly
                          ? friendCol
                          : (isThreat
                                 ? threatCol
                                 : (isTarget
                                        ? targetCol
                                        : (vehicle ? vehCol
                                                   : ((hasSquad &&
                                                       settings.squadColorBoxes)
                                                          ? squadCol
                                                          : boxCol))))));

    // Draw live animated skeleton independent of feet/top box clipping and
    // capture tight projected skeleton bounds for accurate leaning/running
    // boxes.
    SkelScreenBounds skelBounds{};
    if (character && !vehicle && !e.deadInGame && e.hasSkeleton) {
      const ImU32 skelCol = (isThreat || isTarget || e.friendly || isLocal ||
                             (hasSquad && settings.squadColorBoxes))
                                ? colour
                                : ToU32(settings.skeletonColor);
      skelBounds = DrawSkeleton(
          dl, cam, e, width, height, skelCol, settings.skeletonThickness,
          settings.drawSkeletonJoints, settings.drawSkeleton);
    }

    ScreenPoint feet = WorldToScreen(cam, base);
    ScreenPoint top = WorldToScreen(cam, head);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float sx = 0.0f, sy = 0.0f, ty = 0.0f, boxHeightPx = 0.0f;
    bool haveBox = false;

    if (skelBounds.valid) {
      const float sw = (std::max)(4.0f, skelBounds.maxX - skelBounds.minX);
      const float sh = (std::max)(6.0f, skelBounds.maxY - skelBounds.minY);
      const float padX = (std::max)(3.0f, sw * 0.14f);
      const float padTop = (std::max)(3.0f, skelBounds.headRadius * 0.45f);
      const float padBot = (std::max)(2.0f, sh * 0.04f);
      x0 = static_cast<int>(skelBounds.minX - padX);
      x1 = static_cast<int>(skelBounds.maxX + padX);
      y0 = static_cast<int>(skelBounds.minY - padTop);
      y1 = (std::max)(y0 + 6, static_cast<int>(skelBounds.maxY + padBot));
      sx = (static_cast<float>(x0) + static_cast<float>(x1)) * 0.5f;
      sy = static_cast<float>(y1);
      ty = static_cast<float>(y0);
      boxHeightPx = static_cast<float>(y1 - y0);
      haveBox = true;
    } else if (!top.behind && (!feet.behind || character)) {
      if (feet.behind) {
        // Feet clipped behind the near plane on a close/peeking player: anchor
        // box using midpoint -> head so the player still gets a clean box.
        const float mid[3] = {pp[0], baseY + bodyH * 0.5f, pp[2]};
        const ScreenPoint spMid = WorldToScreen(cam, mid);
        if (!spMid.behind) {
          sx = (top.x * 0.5f + 0.5f) * static_cast<float>(width);
          ty = (0.5f - top.y * 0.5f) * static_cast<float>(height);
          const float midY =
              (0.5f - spMid.y * 0.5f) * static_cast<float>(height);
          const float halfH = (std::max)(8.0f, midY - ty);
          sy = ty + halfH * 2.0f;
          boxHeightPx = (std::min)(static_cast<float>(height) * 1.5f,
                                   (std::max)(12.0f, halfH * 2.0f));
          const float halfWidth =
              (std::max)(4.0f, isProne ? (std::max)(boxHeightPx * 0.85f, 8.0f)
                                       : (boxHeightPx *
                                          (isCrouched ? 0.34f : 0.24f)));
          x0 = static_cast<int>(sx - halfWidth);
          x1 = static_cast<int>(sx + halfWidth);
          y0 = static_cast<int>(ty);
          y1 = (std::max)(y0 + 6, static_cast<int>(sy));
          haveBox = true;
        }
      } else {
        sx = (feet.x * 0.5f + 0.5f) * static_cast<float>(width);
        sy = (0.5f - feet.y * 0.5f) * static_cast<float>(height);
        ty = (0.5f - top.y * 0.5f) * static_cast<float>(height);
        const float rawBoxH = sy - ty;
        if (rawBoxH >= 0.25f && rawBoxH <= static_cast<float>(height) * 8.0f) {
          boxHeightPx = (std::max)(6.0f, rawBoxH);
          const float halfWidth =
              (std::max)(3.0f, isProne ? (std::max)(boxHeightPx * 0.85f, 8.0f)
                                       : (boxHeightPx *
                                          (isCrouched ? 0.34f : 0.24f)));
          x0 = static_cast<int>(sx - halfWidth);
          x1 = static_cast<int>(sx + halfWidth);
          y0 = static_cast<int>(sy - boxHeightPx);
          y1 = (std::max)(y0 + 4, static_cast<int>(sy));
          haveBox = true;
        }
      }
    }

    if (!haveBox) {
      if (!top.behind && settings.drawHeadDot && character && !vehicle &&
          !e.deadInGame) {
        float hx = (top.x * 0.5f + 0.5f) * static_cast<float>(width);
        float hy = (0.5f - top.y * 0.5f) * static_cast<float>(height);
        if (e.hasHeadBone) {
          float hpW[3]{};
          GetEntityHeadPoint(e, settings.aimHeadBias, hpW);
          const ScreenPoint hsp = WorldToScreen(cam, hpW);
          if (!hsp.behind) {
            hx = (hsp.x * 0.5f + 0.5f) * static_cast<float>(width);
            hy = (0.5f - hsp.y * 0.5f) * static_cast<float>(height);
          }
        }
        DrawHeadIndicator(dl, hx, hy, 40.0f, colour);
        ++g_lastOnScreen;
      }
      continue;
    }

    if (x1 < 0 || x0 > width || y1 < 0 || y0 > height) {
      if (settings.showOffscreen && character && !isLocal && !e.deadInGame)
        DrawOffscreenArrow(
            dl, static_cast<float>(width), static_cast<float>(height),
            (static_cast<float>(x0) + static_cast<float>(x1)) * 0.5f,
            (static_cast<float>(y0) + static_cast<float>(y1)) * 0.5f,
            ToU32(settings.offscreenColor));
      continue;
    }

    ++g_lastOnScreen;

    if (g_frameRects.size() < kCaptureMaxRects) {
      RectCapture rc{};
      rc.id = e.id;
      rc.x0 = x0;
      rc.y0 = y0;
      rc.x1 = x1;
      rc.y1 = y1;
      rc.distance = e.distance;
      rc.bodyHeight = bodyH;
      rc.character = character;
      rc.vehicle = e.isVehicle;
      rc.prop = e.isProp;
      rc.friendly = e.friendly;
      rc.local = isLocal;
      rc.dead = e.deadInGame;
      rc.model = e.model;
      rc.name = e.name;
      g_frameRects.push_back(std::move(rc));
    }

    if (settings.drawBox)
      DrawEspBox(dl, x0, y0, x1, y1, colour, settings.cornerBox,
                 settings.boxFillAlpha);

    if (settings.drawViewRays && character && !vehicle && !isLocal &&
        !e.deadInGame && !e.synthetic) {
      float fwd[3]{};
      rosesp_logic::ForwardFromYawPitch(e.yaw, e.pitch, fwd);
      float eyeW[3] = {pp[0], baseY + bodyH * 0.85f, pp[2]};
      if (e.hasHeadBone)
        GetEntityHeadPoint(e, settings.aimHeadBias, eyeW);
      const float tipW[3] = {eyeW[0] + fwd[0] * settings.viewRayLength,
                             eyeW[1] + fwd[1] * settings.viewRayLength,
                             eyeW[2] + fwd[2] * settings.viewRayLength};
      const ScreenPoint sp0 = WorldToScreen(cam, eyeW);
      const ScreenPoint sp1 = WorldToScreen(cam, tipW);
      if (!sp0.behind && !sp1.behind) {
        const ImVec2 p0((sp0.x * 0.5f + 0.5f) * static_cast<float>(width),
                        (0.5f - sp0.y * 0.5f) * static_cast<float>(height));
        const ImVec2 p1((sp1.x * 0.5f + 0.5f) * static_cast<float>(width),
                        (0.5f - sp1.y * 0.5f) * static_cast<float>(height));
        const ImU32 rayCol = isThreat ? threatCol : colour;
        dl->AddLine(p0, p1, IM_COL32(16, 16, 16, 180), 2.8f);
        dl->AddLine(p0, p1, rayCol, 1.4f);
        dl->AddCircleFilled(p1, 2.2f, rayCol);
      }
    }

    if (settings.drawHeadDot && character && !vehicle && !e.deadInGame) {
      float hx = sx;
      float hy =
          ty + (sy - ty) * (1.0f - (e.riding ? settings.riderHead
                                             : (isProne ? 0.65f : 0.86f)));
      if (e.hasHeadBone) {
        float hpW[3]{};
        GetEntityHeadPoint(e, settings.aimHeadBias, hpW);
        const ScreenPoint hsp = WorldToScreen(cam, hpW);
        if (!hsp.behind) {
          hx = (hsp.x * 0.5f + 0.5f) * static_cast<float>(width);
          hy = (0.5f - hsp.y * 0.5f) * static_cast<float>(height);
        }
      }
      DrawHeadIndicator(dl, hx, hy, boxHeightPx, colour);
    }

    if (vehicle && settings.drawVehicleHp && e.hasHealth && e.maxHp > 0.0f) {
      const float vRatio = (std::max)(0.0f, (std::min)(1.0f, e.hp / e.maxHp));
      const float bw = (std::max)(26.0f, static_cast<float>(x1 - x0));
      const float bx0 =
          (static_cast<float>(x0) + static_cast<float>(x1)) * 0.5f - bw * 0.5f;
      const float by0 = static_cast<float>(y1) + 3.0f;
      dl->AddRectFilled(ImVec2(bx0 - 1.0f, by0 - 1.0f),
                        ImVec2(bx0 + bw + 1.0f, by0 + 5.0f),
                        IM_COL32(16, 16, 16, 200));
      if (bw * vRatio >= 1.0f) {
        dl->AddRectFilled(ImVec2(bx0, by0),
                          ImVec2(bx0 + bw * vRatio, by0 + 4.0f),
                          HealthColor(vRatio));
      }
      char vhpBuf[24];
      std::snprintf(vhpBuf, sizeof(vhpBuf), "%.0f/%.0f",
                    static_cast<double>((std::max)(0.0f, e.hp)),
                    static_cast<double>(e.maxHp));
      DrawShadowText(dl, ImVec2(bx0, by0 + 5.0f), HealthColor(vRatio), vhpBuf);
    }

    if (character && !vehicle && e.hasHealth && e.maxHp > 0.0f) {
      const float hpRatio =
          e.deadInGame ? 0.0f
                       : (std::max)(0.0f, (std::min)(1.0f, e.hp / e.maxHp));
      const int barTop = y0;
      const int barBot = (std::max)(y1, y0 + 4);
      const float barW =
          (std::min)(3.5f, (std::max)(2.0f, boxHeightPx * 0.05f));
      const float barX = static_cast<float>(x0) - 3.0f;
      if (settings.drawHpBar) {
        const float trailRatio =
            (e.hpTrail >= 0.0f && e.maxHp > 0.0f)
                ? (std::max)(hpRatio, (std::min)(1.0f, e.hpTrail / e.maxHp))
                : hpRatio;
        DrawVerticalBar(dl, barX - barW, barX, barTop, barBot, hpRatio,
                        HealthColor(hpRatio), trailRatio);
      }
      if (settings.drawHpText) {
        const int hpDisp =
            e.deadInGame
                ? 0
                : static_cast<int>(std::lround((std::max)(0.0f, e.hp)));
        char hpBuf[24];
        std::snprintf(hpBuf, sizeof(hpBuf), "%d HP", hpDisp);
        const float tx = static_cast<float>(x1) + 5.0f;
        const float tyText = static_cast<float>(y0);
        DrawShadowText(dl, ImVec2(tx, tyText),
                       e.deadInGame ? deadCol : HealthColor(hpRatio), hpBuf);
      }
    }

    const float boxMidX =
        (static_cast<float>(x0) + static_cast<float>(x1)) * 0.5f;

    if (settings.showSnaplines && character && !vehicle && !isLocal &&
        !e.deadInGame) {
      float tx0 = 0.0f, ty0 = 0.0f, tx1 = 0.0f, ty1 = 0.0f;
      rosesp_logic::ComputeTracerEndpoints(
          settings.snaplineOrigin, static_cast<float>(width),
          static_cast<float>(height), boxMidX, static_cast<float>(y0),
          static_cast<float>(y1), tx0, ty0, tx1, ty1);
      const ImU32 trCol = isThreat ? threatCol : ToU32(settings.snaplineColor);
      const float trW = isThreat ? 1.8f : 1.15f;
      dl->AddLine(ImVec2(tx0, ty0), ImVec2(tx1, ty1), IM_COL32(10, 12, 14, 145),
                  trW + 1.2f);
      dl->AddLine(ImVec2(tx0, ty0), ImVec2(tx1, ty1), trCol, trW);
    }

    // Organized high-contrast ESP layout:
    //   Top pill (above head): Player/Vehicle Name (+ [AIM] when looking at
    //   you) Bottom tag (below feet): Clean Distance (e.g. 24m)
    if (g_espFont)
      ImGui::PushFont(g_espFont);

    const bool showSquadTag = hasSquad;
    const bool showWeaponTag = settings.drawWeapon && character && !vehicle &&
                               !e.deadInGame && !e.heldWeaponName.empty();
    if (settings.drawLabel || showWeaponTag || showSquadTag) {
      char sqBuf[20] = "";
      char topBuf[96] = "";
      char wpnBuf[64] = "";
      if (showSquadTag) {
        std::snprintf(sqBuf, sizeof(sqBuf), "[S%d]", e.squadNumber);
      }
      if (settings.drawLabel) {
        const char *aimTag = isThreat ? " [AIM]" : "";
        const char *mateTag = e.friendly ? " [TEAM]" : "";
        const char *deadTag = (character && e.deadInGame) ? " [DEAD]" : "";
        const char *tag = !e.name.empty()                 ? e.name.c_str()
                          : (vehicle && !e.model.empty()) ? e.model.c_str()
                                                          : nullptr;
        if (tag)
          std::snprintf(topBuf, sizeof(topBuf), "%s%s%s%s", tag, mateTag,
                        deadTag, aimTag);
        else
          std::snprintf(topBuf, sizeof(topBuf), "ID %u%s%s%s", e.id, mateTag,
                        deadTag, aimTag);
      }
      if (showWeaponTag) {
        std::snprintf(wpnBuf, sizeof(wpnBuf), "[%s]", e.heldWeaponName.c_str());
      }

      const ImVec2 ssz =
          showSquadTag ? ImGui::CalcTextSize(sqBuf) : ImVec2(0.0f, 0.0f);
      const ImVec2 tsz =
          settings.drawLabel ? ImGui::CalcTextSize(topBuf) : ImVec2(0.0f, 0.0f);
      const ImVec2 wsz =
          showWeaponTag ? ImGui::CalcTextSize(wpnBuf) : ImVec2(0.0f, 0.0f);
      const float gap1 =
          (showSquadTag && (settings.drawLabel || showWeaponTag)) ? 5.0f : 0.0f;
      const float gap2 = (settings.drawLabel && showWeaponTag) ? 5.0f : 0.0f;
      const float totalW = ssz.x + gap1 + tsz.x + gap2 + wsz.x;
      const float rowH = (std::max)(ssz.y, (std::max)(tsz.y, wsz.y));
      float lx =
          (std::max)(2.0f, (std::min)(static_cast<float>(width) - totalW - 2.0f,
                                      boxMidX - totalW * 0.5f));
      const float ly = (std::max)(2.0f, static_cast<float>(y0) - rowH - 3.0f);

      if (showSquadTag) {
        DrawShadowText(dl, ImVec2(lx, ly), squadCol, sqBuf);
        lx += ssz.x + gap1;
      }
      if (settings.drawLabel) {
        const ImU32 labelCol =
            e.deadInGame
                ? deadCol
                : (isLocal ? localCol
                           : (e.friendly
                                  ? friendCol
                                  : (isThreat ? threatCol
                                              : (vehicle ? vehCol : textCol))));
        DrawShadowText(dl, ImVec2(lx, ly), labelCol, topBuf);
        lx += tsz.x + gap2;
      }
      if (showWeaponTag) {
        ImU32 wpnCol = ToU32(settings.weaponColor);
        switch (e.heldWeaponKind) {
        case rosesp_logic::HeldWeaponKind::Melee:
          wpnCol = IM_COL32(130, 225, 255, 245);
          break;
        case rosesp_logic::HeldWeaponKind::Throwable:
          wpnCol = IM_COL32(255, 145, 95, 245);
          break;
        case rosesp_logic::HeldWeaponKind::Unarmed:
          wpnCol = IM_COL32(175, 182, 198, 210);
          break;
        case rosesp_logic::HeldWeaponKind::Gun:
        case rosesp_logic::HeldWeaponKind::Unknown:
        default:
          break;
        }
        DrawShadowText(dl, ImVec2(lx, ly), wpnCol, wpnBuf);
      }
    }

    if (settings.drawDistance) {
      char botBuf[64];
      const char *riderTag = (character && !vehicle && e.riding) ? " VEH" : "";
      char vehExtra[32] = "";
      if (vehicle) {
        auto vm = g_motion.find(e.id);
        const float kmh = (vm != g_motion.end() && vm->second.speed > 10.0f)
                              ? (vm->second.speed * 0.36f)
                              : 0.0f;
        if (e.occupied && kmh >= 5.0f)
          std::snprintf(vehExtra, sizeof(vehExtra), " OCC %.0fkm/h",
                        static_cast<double>(kmh));
        else if (e.occupied)
          std::snprintf(vehExtra, sizeof(vehExtra), " OCC");
      }
      std::snprintf(botBuf, sizeof(botBuf), "%.0fm%s%s",
                    static_cast<double>(e.distance * 0.1f), riderTag, vehExtra);
      const ImVec2 bsz = ImGui::CalcTextSize(botBuf);
      const float bx =
          (std::max)(2.0f, (std::min)(static_cast<float>(width) - bsz.x - 2.0f,
                                      boxMidX - bsz.x * 0.5f));
      const float by = static_cast<float>(y1) +
                       (vehicle && settings.drawVehicleHp ? 16.0f : 2.0f);
      DrawShadowText(dl, ImVec2(bx, by),
                     isThreat ? threatCol : IM_COL32(220, 230, 238, 245),
                     botBuf);
    }

    if (g_espFont)
      ImGui::PopFont();
  }

  DrawRadar(dl, settings, cam, entities, localAt, haveLocalAt, width, height);

  // Custom center crosshair
  if (settings.enabled && settings.drawCrosshair) {
    const float cx = static_cast<float>(centreX);
    const float cy = static_cast<float>(centreY);
    const float sz = settings.crosshairSize;
    const float gap = settings.crosshairGap;
    const ImU32 xCol = ToU32(settings.crosshairColor);
    const ImU32 xOut = IM_COL32(16, 16, 16, 200);
    auto seg = [&](float ax, float ay, float bx, float by) {
      dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), xOut, 3.0f);
      dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), xCol, 1.4f);
    };
    seg(cx - gap - sz, cy, cx - gap, cy);
    seg(cx + gap, cy, cx + gap + sz, cy);
    seg(cx, cy - gap - sz, cx, cy - gap);
    seg(cx, cy + gap, cx, cy + gap + sz);
    dl->AddCircleFilled(ImVec2(cx, cy), 1.4f, xCol);
  }

  // Active target info card
  if (settings.enabled && settings.showTargetCard) {
    const uint32_t cardId = activeTargetId;
    const Entity *cardEnt = nullptr;
    if (cardId) {
      for (const auto &e : entities.items) {
        if (e.id == cardId && !e.isVehicle && !e.isProp && !e.deadInGame) {
          cardEnt = &e;
          break;
        }
      }
    }
    if (cardEnt) {
      const float cardW = 220.0f;
      const float cardH = 66.0f;
      const float cx0 = static_cast<float>(centreX) - cardW * 0.5f;
      const float cy0 = static_cast<float>(height) - cardH - 36.0f;
      const ImU32 accent = (settings.threatAlert && cardEnt->aimingAtMe)
                               ? ToU32(settings.threatColor)
                               : ToU32(settings.targetColor);
      dl->AddRectFilled(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH),
                        IM_COL32(10, 14, 18, 210), 6.0f);
      dl->AddRect(ImVec2(cx0, cy0), ImVec2(cx0 + cardW, cy0 + cardH), accent,
                  6.0f, 0, 1.4f);

      char line1[96];
      if (!cardEnt->name.empty())
        std::snprintf(line1, sizeof(line1), "%s  %.0fm%s",
                      cardEnt->name.c_str(),
                      static_cast<double>(cardEnt->distance * 0.1f),
                      cardEnt->aimingAtMe ? "  [AIM]" : "");
      else
        std::snprintf(line1, sizeof(line1), "ID %u  %.0fm%s", cardEnt->id,
                      static_cast<double>(cardEnt->distance * 0.1f),
                      cardEnt->aimingAtMe ? "  [AIM]" : "");
      DrawShadowText(dl, ImVec2(cx0 + 10.0f, cy0 + 7.0f), textCol, line1);

      const float barX = cx0 + 10.0f;
      const float barY = cy0 + 27.0f;
      const float barW = cardW - 20.0f;
      const float ratio =
          (cardEnt->hasHealth && cardEnt->maxHp > 0.0f)
              ? (std::max)(0.0f, (std::min)(1.0f, cardEnt->hp / cardEnt->maxHp))
              : 1.0f;
      dl->AddRectFilled(ImVec2(barX, barY), ImVec2(barX + barW, barY + 8.0f),
                        IM_COL32(28, 34, 42, 220), 3.0f);
      dl->AddRectFilled(ImVec2(barX, barY),
                        ImVec2(barX + barW * ratio, barY + 8.0f),
                        cardEnt->hasHealth ? HealthColor(ratio) : accent, 3.0f);

      const char *stance =
          (cardEnt->pose == 3 ||
           (cardEnt->bodyHeight > 0.0f && cardEnt->bodyHeight < 7.5f))
              ? "prone"
              : ((cardEnt->bodyHeight >= 7.5f && cardEnt->bodyHeight < 17.0f)
                     ? "crouch"
                     : (cardEnt->riding ? "veh" : "stand"));
      float spdMs = 0.0f;
      auto mi = g_motion.find(cardEnt->id);
      if (mi != g_motion.end())
        spdMs = mi->second.speed * 0.1f;

      char line2[96];
      if (cardEnt->hasHealth) {
        std::snprintf(line2, sizeof(line2), "%.0f/%.0f HP  %s  %.1fm/s",
                      static_cast<double>(cardEnt->hp),
                      static_cast<double>(cardEnt->maxHp), stance,
                      static_cast<double>(spdMs));
      } else {
        std::snprintf(line2, sizeof(line2), "HP n/a  %s  %.1fm/s", stance,
                      static_cast<double>(spdMs));
      }
      DrawShadowText(dl, ImVec2(cx0 + 10.0f, cy0 + 42.0f),
                     IM_COL32(205, 215, 225, 240), line2);
    }
  }

  // Sync Solis menu theme + streamproof display affinity whenever toggled.
  ApplySolisMenuTheme(settings, ov.useDComp);
  static bool s_affinityInit = false;
  static bool s_lastStreamproof = false;
  if (!s_affinityInit || s_lastStreamproof != settings.streamproof) {
    s_affinityInit = true;
    s_lastStreamproof = settings.streamproof;
    ApplyStreamproofAffinity(ov.hwnd, settings.streamproof);
  }

  if (settings.showWatermark && (settings.enabled || g_menuOpen)) {
    auto &gui = nl::g_gui;
    char wmMeta[128];
    std::snprintf(wmMeta, sizeof(wmMeta), " %.0f FPS  |  %d players",
                  static_cast<double>(ImGui::GetIO().Framerate), characters);
    const char *brand = "SOLIS";
    const ImVec2 bSz = ImGui::CalcTextSize(brand);
    const ImVec2 mSz = ImGui::CalcTextSize(wmMeta);
    const bool sp = settings.streamproof;
    const char *spTag = "HIDDEN";
    const ImVec2 spSz = sp ? ImGui::CalcTextSize(spTag) : ImVec2(0.0f, 0.0f);
    const float iconSz = (gui.logo_tex != 0) ? 16.0f : 0.0f;
    const float padX = 11.0f;
    const float h = 28.0f;
    const float spPad = sp ? (spSz.x + 18.0f) : 0.0f;
    const float w = padX * 2.0f + (iconSz > 0.0f ? iconSz + 7.0f : 0.0f) +
                    bSz.x + 8.0f + mSz.x + spPad;
    const ImVec2 wMin(static_cast<float>(width) - w - 14.0f, 14.0f);
    const ImVec2 wMax(wMin.x + w, wMin.y + h);

    dl->AddRectFilled(wMin, wMax, IM_COL32(8, 10, 18, 228), 7.0f);
    dl->AddRectFilledMultiColor(ImVec2(wMin.x + 10.0f, wMin.y),
                                ImVec2((wMin.x + wMax.x) * 0.5f, wMin.y + 1.5f),
                                gui.accent_color.to_im_color(0.0f, false),
                                gui.accent_color.to_im_color(0.95f, false),
                                gui.accent_color.to_im_color(0.95f, false),
                                gui.accent_color.to_im_color(0.0f, false));
    dl->AddRectFilledMultiColor(ImVec2((wMin.x + wMax.x) * 0.5f, wMin.y),
                                ImVec2(wMax.x - 10.0f, wMin.y + 1.5f),
                                gui.accent_color.to_im_color(0.95f, false),
                                gui.accent_color.to_im_color(0.0f, false),
                                gui.accent_color.to_im_color(0.0f, false),
                                gui.accent_color.to_im_color(0.95f, false));
    dl->AddRect(wMin, wMax, gui.border.to_im_color(1.5f, false), 7.0f);

    float cx = wMin.x + padX;
    const float cy = (wMin.y + wMax.y) * 0.5f;
    if (gui.logo_tex != 0) {
      dl->AddImage(gui.logo_tex, ImVec2(cx, cy - iconSz * 0.5f),
                   ImVec2(cx + iconSz, cy + iconSz * 0.5f));
      cx += iconSz + 7.0f;
    }
    dl->AddText(ImVec2(cx, cy - bSz.y * 0.5f), IM_COL32(255, 255, 255, 250),
                brand);
    cx += bSz.x + 6.0f;
    dl->AddLine(ImVec2(cx, wMin.y + 7.0f), ImVec2(cx, wMax.y - 7.0f),
                gui.border.to_im_color(1.8f, false));
    cx += 4.0f;
    dl->AddText(ImVec2(cx, cy - mSz.y * 0.5f), IM_COL32(182, 192, 212, 235),
                wmMeta);
    if (sp) {
      cx += mSz.x + 8.0f;
      const ImVec2 pMin(cx, cy - 8.5f);
      const ImVec2 pMax(cx + spSz.x + 10.0f, cy + 8.5f);
      dl->AddRectFilled(pMin, pMax, IM_COL32(16, 185, 129, 34), 8.0f);
      dl->AddRect(pMin, pMax, IM_COL32(52, 211, 153, 110), 8.0f);
      dl->AddText(ImVec2(pMin.x + 5.0f, cy - spSz.y * 0.5f),
                  IM_COL32(167, 243, 208, 245), spTag);
    }
  }

  if (settings.showKeybinds && (settings.enabled || g_menuOpen)) {
    auto &gui = nl::g_gui;
    struct BindRow {
      const char *name;
      std::string state;
      bool lit;
    };
    std::vector<BindRow> rows;
    if (settings.aimbot) {
      rows.push_back({"Aim Assist",
                      g_aimHeld
                          ? "[ACTIVE]"
                          : (settings.aimKey == 0 ? "[ALWAYS]" : "[HOLD]"),
                      g_aimHeld || settings.aimKey == 0});
    }
    if (settings.silentAim) {
      rows.push_back({"Silent Aim",
                      g_silentAim.active
                          ? "[LOCKED]"
                          : (settings.silentAimKey == 0 ? "[READY]" : "[HOLD]"),
                      g_silentAim.active});
    }
    if (settings.fastDropEnabled) {
      rows.push_back({"Fast Drop",
                      g_fastDrop.boostActive
                          ? "[ACTIVE]"
                          : (settings.fastDropKey == 0 ? "[READY]" : "[HOLD]"),
                      g_fastDrop.boostActive});
    }
    if (settings.speedBoostEnabled) {
      const bool sbAct =
          g_fastDrop.speedBoostActive.load(std::memory_order_relaxed);
      rows.push_back({"Speed Boost",
                      sbAct
                          ? "[ACTIVE]"
                          : (settings.speedBoostKey == 0 ? "[READY]" : "[HOLD]"),
                      sbAct});
    }
    if (settings.noFallDamage) {
      rows.push_back({"No Fall Damage",
                      g_fastDrop.noFallActive ? "[ACTIVE]" : "[READY]",
                      g_fastDrop.noFallActive});
    }
    if (settings.telekillEnabled) {
      rows.push_back({"Telekill",
                      g_telekill.active
                          ? "[ACTIVE]"
                          : (settings.telekillUseAimbot ? "[AIM]" : "[HOLD]"),
                      g_telekill.active});
    }
    rows.push_back(
        {"Overlay", settings.enabled ? "[ON]" : "[PAUSED]", settings.enabled});
    if (settings.drawLoot) {
      std::string lootState = "[ALL]";
      if (!settings.lootSelectedItems.empty()) {
        lootState = "[" + std::to_string(settings.lootSelectedItems.size()) +
                    " PICKED]";
      } else if (settings.lootHighTierOnly) {
        lootState = "[HIGH-TIER]";
      } else if (settings.lootSmartEnabled) {
        lootState = "[SMART]";
      }
      rows.push_back({"Loot", lootState, settings.enabled});
    }
    if (settings.noGrass || settings.noBushes)
      rows.push_back({"No Grass", "[ON]", settings.enabled});
    if (settings.streamproof)
      rows.push_back({"Streamproof", "[HIDDEN]", true});
    {
      const int mk = settings.menuKey ? settings.menuKey : VK_INSERT;
      rows.push_back(
          {"Menu", std::string("[") + KeyName(mk) + "]", g_menuOpen});
    }

    const float kbW = 196.0f;
    const float headH = 24.0f;
    const float rowH = 19.0f;
    const float kbH = headH + static_cast<float>(rows.size()) * rowH + 10.0f;
    const float kbX = 16.0f;
    const float kbY = settings.showRadar
                          ? (settings.radarPosY + settings.radarSize + 14.0f)
                          : 16.0f;
    const ImVec2 kMin(kbX, kbY);
    const ImVec2 kMax(kbX + kbW, kbY + kbH);

    dl->AddRectFilled(kMin, kMax, IM_COL32(8, 10, 18, 224), 7.0f);
    dl->AddRectFilled(ImVec2(kMin.x + 12.0f, kMin.y),
                      ImVec2(kMax.x - 12.0f, kMin.y + 1.5f),
                      gui.accent_color.to_im_color(0.85f, false), 1.0f);
    dl->AddRect(kMin, kMax, gui.border.to_im_color(1.4f, false), 7.0f);
    dl->AddLine(ImVec2(kMin.x, kMin.y + headH), ImVec2(kMax.x, kMin.y + headH),
                gui.border.to_im_color(1.2f, false));
    dl->AddText(ImVec2(kMin.x + 10.0f, kMin.y + 5.0f),
                IM_COL32(236, 240, 250, 240), "KEYBINDS");

    float ry = kMin.y + headH + 5.0f;
    for (const auto &r : rows) {
      dl->AddText(ImVec2(kMin.x + 10.0f, ry),
                  r.lit ? IM_COL32(240, 244, 255, 240)
                        : IM_COL32(150, 160, 182, 220),
                  r.name);
      const ImVec2 ssz = ImGui::CalcTextSize(r.state.c_str());
      dl->AddText(ImVec2(kMax.x - ssz.x - 10.0f, ry),
                  r.lit ? gui.accent_color.to_im_color(1.0f, false)
                        : IM_COL32(130, 140, 162, 200),
                  r.state.c_str());
      ry += rowH;
    }
  }

  if (settings.showHud) {
    char hud[192];
    const int mk = settings.menuKey ? settings.menuKey : VK_INSERT;
    std::snprintf(
        hud, sizeof(hud), "solis overlay   %d chars / %zu ents   fov %.0f   %s",
        characters, entities.items.size(),
        2.0f * std::atan(1.0f / cam.proj[5]) * 57.29578f, KeyName(mk));
    DrawShadowText(dl, ImVec2(10.0f, static_cast<float>(height) - 24.0f),
                   textCol, hud);
  }

  if (g_dictDiff.toast[0] && GetTickCount64() < g_dictDiff.toastUntil) {
    const ImVec2 tsz = ImGui::CalcTextSize(g_dictDiff.toast);
    const float tx = 14.0f;
    const float ty = static_cast<float>(height) - 56.0f;
    const ImU32 border = g_dictDiff.armed ? IM_COL32(255, 190, 60, 235)
                                          : IM_COL32(70, 225, 145, 235);
    dl->AddRectFilled(ImVec2(tx - 6.0f, ty - 4.0f),
                      ImVec2(tx + tsz.x + 8.0f, ty + tsz.y + 4.0f),
                      IM_COL32(10, 14, 18, 220), 4.0f);
    dl->AddRect(ImVec2(tx - 6.0f, ty - 4.0f),
                ImVec2(tx + tsz.x + 8.0f, ty + tsz.y + 4.0f), border, 4.0f, 0,
                1.3f);
    DrawShadowText(dl, ImVec2(tx, ty), border, g_dictDiff.toast);
  }

  if (!cam.valid && !g_menuOpen && g_menuAnim <= 0.01f && settings.showHud)
    dl->AddText(ImVec2(static_cast<float>(centreX) - 60.0f,
                       static_cast<float>(centreY)),
                IM_COL32(255, 80, 80, 255), "camera unresolved");

  // -----------------------------------------------------------------------
  // Menu (smooth cubic ease-out fade + vertical glide on open and close)
  // -----------------------------------------------------------------------
  {
    const float dt =
        (std::max)(0.001f, (std::min)(0.05f, ImGui::GetIO().DeltaTime));
    const float target = g_menuOpen ? 1.0f : 0.0f;
    const float speed = g_menuOpen ? 15.0f : 18.0f;
    const float t = 1.0f - std::exp(-dt * speed);
    g_menuAnim += (target - g_menuAnim) * t;
    if (g_menuOpen && g_menuAnim > 0.995f)
      g_menuAnim = 1.0f;
    else if (!g_menuOpen && g_menuAnim < 0.008f)
      g_menuAnim = 0.0f;
  }

  if (g_menuOpen || g_menuAnim > 0.01f) {
    const char *localHandle = "ros64.exe";
    for (const auto &e : entities.items) {
      if (settings.localPlayerId && e.id == settings.localPlayerId &&
          !e.name.empty()) {
        localHandle = e.name.c_str();
        break;
      }
    }

    // Rail identity: the Discord tag the key was claimed with, and the licence
    // counting down under it. Both are rebuilt each frame — the countdown is a
    // real clock, not a label refreshed on login — so the strings have to live
    // past the call below.
    const AuthMeta meta = ReadAuthMeta();
    const std::string railName = meta.holder.empty() ? localHandle : meta.holder;
    const std::string railMeta =
        meta.expiry > 0 ? nl::FormatRemaining(meta.expiry, meta.skew) : "";

    static ULONGLONG saveToastUntilMs = 0;
    static ImVec2 menuBasePos(0.0f, 0.0f);
    static bool menuBaseInit = false;

    const ImVec2 winSize(780.0f, 540.0f);
    if (!menuBaseInit) {
      menuBasePos = ImVec2((static_cast<float>(width) - winSize.x) * 0.5f,
                           (static_cast<float>(height) - winSize.y) * 0.5f);
      menuBasePos.x = (std::max)(16.0f, menuBasePos.x);
      menuBasePos.y = (std::max)(16.0f, menuBasePos.y);
      menuBaseInit = true;
    }

    // Smooth cubic ease-out curve for crisp, natural open/close motion.
    const float inv = 1.0f - (std::max)(0.0f, (std::min)(1.0f, g_menuAnim));
    const float eased = 1.0f - inv * inv * inv;
    const float slideY = (1.0f - eased) * 14.0f;

    if (g_menuAnim < 0.995f || !g_menuOpen) {
      ImGui::SetNextWindowPos(ImVec2(menuBasePos.x, menuBasePos.y + slideY),
                              ImGuiCond_Always);
    } else {
      ImGui::SetNextWindowPos(menuBasePos, ImGuiCond_Once);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, eased);
    const ImGuiWindowFlags animFlags =
        g_menuOpen ? 0 : (ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav);
    bool shellOpen = g_menuOpen;
    nl::BeginShell("Solis", &shellOpen, winSize, "SOLIS", railName.c_str(),
                   settings.enabled, &settings.enabled,
                   "Master overlay switch.", animFlags, false,
                   railMeta.empty() ? nullptr : railMeta.c_str());
    if (g_menuOpen && g_menuAnim >= 0.995f)
      menuBasePos = ImGui::GetWindowPos();

    // Subtle luminous accent topbar wash & top shimmer hairline matching Solis
    // Loader v1.3.0
    {
      ImDrawList *sdraw = ImGui::GetWindowDrawList();
      const ImVec2 spos = ImGui::GetWindowPos();
      const ImVec2 ssz = ImGui::GetWindowSize();
      sdraw->AddRectFilledMultiColor(
          spos + ImVec2(171.0f, 0.0f), spos + ImVec2(ssz.x, 60.0f),
          nl::g_gui.accent_color.to_im_color(0.08f, true),
          nl::g_gui.accent_color.to_im_color(0.03f, true), IM_COL32(0, 0, 0, 0),
          IM_COL32(0, 0, 0, 0));
      const float midX = spos.x + ssz.x * 0.5f;
      sdraw->AddRectFilledMultiColor(
          ImVec2(spos.x + 28.0f, spos.y + 1.0f), ImVec2(midX, spos.y + 2.5f),
          nl::g_gui.accent_color.to_im_color(0.0f, true),
          nl::g_gui.accent_color.to_im_color(0.75f, true),
          nl::g_gui.accent_color.to_im_color(0.75f, true),
          nl::g_gui.accent_color.to_im_color(0.0f, true));
      sdraw->AddRectFilledMultiColor(
          ImVec2(midX, spos.y + 1.0f),
          ImVec2(spos.x + ssz.x - 28.0f, spos.y + 2.5f),
          nl::g_gui.accent_color.to_im_color(0.75f, true),
          nl::g_gui.accent_color.to_im_color(0.0f, true),
          nl::g_gui.accent_color.to_im_color(0.0f, true),
          nl::g_gui.accent_color.to_im_color(0.75f, true));
    }

    const ImVec2 curWinSize = ImGui::GetWindowSize();
    auto &gui = nl::g_gui;
    if (gui.m_tab < 0 || gui.m_tab > 9)
      gui.m_tab = 0;

    // Sidebar navigation — clean 10-tab layout
    ImGui::SetCursorPos(ImVec2(10.0f, 70.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 3.0f));
    const float navFooterH = nl::ShellUserCardHeight(!railMeta.empty()) + 2.0f;
    ImGui::BeginChild("##nl_tabs", ImVec2(150.0f, curWinSize.y - 70.0f - navFooterH),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    auto navTab = [&](const char *icon, const char *label, int idx) {
      if (nl::Tab(icon, label, gui.m_tab == idx) && gui.m_tab != idx) {
        gui.m_tab = idx;
        gui.m_anim = 0.0f;
      }
    };

    nl::GroupTitle("Combat");
    navTab(ICON_FA_CROSSHAIRS, "Aim", 0);
    navTab(ICON_FA_BULLSEYE, "Silent Aim", 9);
    navTab(ICON_FA_WIND, "Movement", 1);
    navTab(ICON_FA_SKULL, "Telekill", 2);

    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    nl::GroupTitle("Visuals");
    navTab(ICON_FA_USER, "Players", 3);
    navTab(ICON_FA_COMPASS, "Indicators", 4);
    navTab(ICON_FA_BOX_OPEN, "Loot", 5);

    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    nl::GroupTitle("System");
    navTab(ICON_FA_BOLT, "FPS Boost", 6);
    navTab(ICON_FA_USER_SHIELD, "Streamproof", 7);
    navTab(ICON_FA_SAVE, "Config", 8);

    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Top bar: quick Save button + clean section header
    ImGui::SetCursorPos(ImVec2(186.0f, 17.0f));
    const bool justSaved = (GetTickCount64() < saveToastUntilMs);
    if (nl::Button(justSaved ? (ICON_FA_CHECK " Saved")
                             : (ICON_FA_SAVE " Save"),
                   ImVec2(96.0f, 26.0f))) {
      SaveConfig(settings);
      saveToastUntilMs = GetTickCount64() + 1400;
    }

    {
      static const char *const kSectionHeader[10] = {
          ICON_FA_CROSSHAIRS "  Aim",
          ICON_FA_WIND "  Movement",
          ICON_FA_SKULL "  Telekill",
          ICON_FA_USER "  Players",
          ICON_FA_COMPASS "  Indicators",
          ICON_FA_BOX_OPEN "  Loot",
          ICON_FA_BOLT "  FPS Boost",
          ICON_FA_USER_SHIELD "  Streamproof",
          ICON_FA_SAVE "  Config",
          ICON_FA_BULLSEYE "  Silent Aim",
      };
      ImGui::GetWindowDrawList()->AddText(
          ImGui::GetWindowPos() + ImVec2(296.0f, 23.0f),
          gui.text_disabled.to_im_color(), kSectionHeader[gui.m_tab]);
    }

    // Animated content region
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                        ImGui::GetStyle().Alpha * gui.m_anim);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 10.0f));
    ImGui::SetCursorPos(ImVec2(186.0f, 80.0f - (5.0f * gui.m_anim)));
    ImGui::BeginChild("##nl_content",
                      ImVec2(curWinSize.x - 202.0f, curWinSize.y - 94.0f),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    const float availW = ImGui::GetContentRegionAvail().x;
    const float availH = ImGui::GetContentRegionAvail().y;
    const float splitGap = ImGui::GetStyle().ItemSpacing.y;
    const float colW = (availW - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    switch (gui.m_tab) {
    case 0: {
      // Combat -> Aim
      const float topH = availH * 0.58f;
      const float botH = availH - topH - splitGap;
      ImGui::BeginChild("##aim_left", ImVec2(colW, availH),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
      nl::BeginGroupBox(ICON_FA_CROSSHAIRS " Targeting", ImVec2(colW, topH));
      {
        nl::Checkbox("Enable", &settings.aimbot);
        KeybindControl("aim", "Hold key", 0, settings.aimKey, "always", true,
                       nullptr);
        nl::Checkbox("Sticky lock", &settings.stickyAim);
        nl::Checkbox("Scope scaling", &settings.aimZoomComp);
        nl::Separator();
        const char *prioItems[] = {"Crosshair", "Lowest HP", "Closest",
                                   "Threat"};
        nl::Combo("Priority", &settings.aimPriority, prioItems, 4);
      }
      nl::EndGroupBox();

      nl::BeginGroupBox(ICON_FA_BULLSEYE " Hitbox & FOV", ImVec2(colW, botH));
      {
        const char *aimBoneItems[] = {"Head",        "Neck",
                                      "Upper Chest", "Stomach",
                                      "Pelvis",      "Nearest"};
        int boneUiIdx = (std::max)(0, (std::min)(5, settings.aimBone));
        if (nl::Combo("Hitbox", &boneUiIdx, aimBoneItems, 6))
          settings.aimBone = boneUiIdx;
        nl::CheckboxWithColor("Show FOV", &settings.showFov, settings.fovColor,
                              "##fovcol");
        nl::ColorEdit4("Target color", settings.targetColor);
      }
      nl::EndGroupBox();
      ImGui::EndChild();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_SLIDERS_H " Tuning", ImVec2(colW, availH));
      {
        SliderFovMaxUnlimited("FOV", settings.aimFov, 10.0f,
                              rosesp_logic::kMaxBoundedFovPx);
        nl::SliderFloat("Smooth", &settings.aimSmooth, 0.05f, 1.0f, "%.2f");
        nl::SliderFloat("Speed", &settings.aimGain, 0.10f, 3.0f, "%.2f");
        nl::SliderFloat("Deadzone", &settings.aimDeadzone, 0.0f, 10.0f,
                        "%.1f px");
        SliderIntMaxUnlimited("Max range", settings.aimMaxDistance, 100, 10000,
                              "%d u");

        nl::Separator();
        ImGui::TextDisabled("Presets");
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn2W = (innerW - 6.0f) * 0.5f;
        if (nl::Button("Legit", ImVec2(btn2W, 25.0f))) {
          settings.aimFov = 120.0f;
          settings.aimSmooth = 0.45f;
          settings.aimGain = 1.15f;
          settings.aimDeadzone = 1.5f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Snap", ImVec2(btn2W, 25.0f))) {
          settings.aimFov = 180.0f;
          settings.aimSmooth = 0.78f;
          settings.aimGain = 1.65f;
          settings.aimDeadzone = 1.0f;
        }
        if (nl::Button("Rage", ImVec2(btn2W, 25.0f))) {
          settings.aimFov = 320.0f;
          settings.aimSmooth = 0.92f;
          settings.aimGain = 2.20f;
          settings.aimDeadzone = 0.4f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Blatant", ImVec2(btn2W, 25.0f))) {
          settings.aimFov = 600.0f;
          settings.aimSmooth = 1.00f;
          settings.aimGain = 3.00f;
          settings.aimDeadzone = 0.0f;
        }
      }
      nl::EndGroupBox();
      break;
    }

    case 1: {
      // Combat -> Movement (Fast Drop + Speed Boost)
      const ImVec4 okCol(0.20f, 0.88f, 0.60f, 1.0f);
      const ImVec4 warnCol(1.00f, 0.72f, 0.24f, 1.0f);
      const ImVec4 readyCol(0.42f, 0.78f, 1.00f, 1.0f);
      const ImVec4 dimCol = gui.text_disabled.to_vec4();

      nl::BeginGroupBox(ICON_FA_PARACHUTE_BOX " Fast Drop",
                        ImVec2(colW, availH));
      {
        nl::Checkbox("Enable Fast Drop", &settings.fastDropEnabled);
        KeybindControl("fastdrop", "Hold key", 9, settings.fastDropKey,
                       "always", true, nullptr);
        nl::SliderFloat("Drop speed##fd", &settings.fastDropSpeed, 150.0f,
                        680.0f, "%.0f u/s");
        nl::Checkbox("Boost freefall", &settings.fastDropFreefall);
        nl::Checkbox("Physics-rate drop", &settings.fastDropWorker);

        nl::Separator();
        ImGui::TextDisabled("Presets");
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn3W = (innerW - 12.0f) / 3.0f;
        if (nl::Button("350", ImVec2(btn3W, 24.0f)))
          settings.fastDropSpeed = 350.0f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("550", ImVec2(btn3W, 24.0f)))
          settings.fastDropSpeed = 550.0f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("680", ImVec2(btn3W, 24.0f)))
          settings.fastDropSpeed = 680.0f;

        nl::Separator();
        const char *fdState = "Off";
        ImVec4 fdCol = dimCol;
        if (!g_canWriteProc) {
          fdState = "Read-only";
          fdCol = warnCol;
        } else if (settings.fastDropEnabled) {
          if (g_fastDrop.boostActive) {
            fdState = "Active";
            fdCol = okCol;
          } else if (g_fastDrop.bound) {
            fdState = "Ready";
            fdCol = readyCol;
          } else {
            fdState = "Waiting";
          }
        }
        ImGui::TextColored(fdCol, "Status: %s", fdState);
        ImGui::TextDisabled(
            "Pose: %s  |  Vy: %.0f",
            g_fastDrop.bound ? rosesp_logic::DropPoseName(g_fastDrop.currentPose)
                             : "-",
            static_cast<double>(g_fastDrop.currentVy));
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_BOLT " Speed Boost", ImVec2(colW, availH));
      {
        nl::Checkbox("Enable Speed Boost", &settings.speedBoostEnabled);
        KeybindControl("speedboost", "Hold key", 10, settings.speedBoostKey,
                       "always", true, nullptr);
        nl::SliderFloat("Speed##sb", &settings.speedBoostMult, 1.00f, 6.00f,
                        "%.2fx");
        nl::Checkbox("Safe cap (138 u/s)", &settings.speedBoostSafeCap);
        nl::Checkbox("No fall damage", &settings.noFallDamage);
        ImGui::TextDisabled("Applies on ground & water (Stand/Squat/Crawl/Swim)");

        nl::Separator();
        ImGui::TextDisabled("Presets");
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn3W = (innerW - 12.0f) / 3.0f;
        if (nl::Button("1.5x", ImVec2(btn3W, 24.0f)))
          settings.speedBoostMult = 1.50f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("3.0x", ImVec2(btn3W, 24.0f)))
          settings.speedBoostMult = 3.00f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("5.0x", ImVec2(btn3W, 24.0f)))
          settings.speedBoostMult = 5.00f;

        nl::Separator();
        const char *sbState = "Off";
        ImVec4 sbCol = dimCol;
        if (!g_canWriteProc) {
          sbState = "Read-only";
          sbCol = warnCol;
        } else if (settings.speedBoostEnabled) {
          if (g_fastDrop.speedBoostActive.load(std::memory_order_relaxed)) {
            sbState = "Active";
            sbCol = okCol;
          } else if (g_fastDrop.bound) {
            sbState = "Ready";
            sbCol = readyCol;
          } else {
            sbState = "Waiting";
          }
        }
        const char *nfState = "Off";
        if (!g_canWriteProc)
          nfState = "Read-only";
        else if (settings.noFallDamage)
          nfState = g_fastDrop.noFallActive ? "Active" : "Waiting";
        ImGui::TextColored(sbCol, "Speed: %s  |  No Fall: %s", sbState,
                           nfState);
        ImGui::TextDisabled(
            "Move: %.0f -> %.0f u/s",
            static_cast<double>(
                g_fastDrop.currentBaseWalk.load(std::memory_order_relaxed)),
            static_cast<double>(
                g_fastDrop.currentBoostedWalk.load(std::memory_order_relaxed)));
      }
      nl::EndGroupBox();
      break;
    }

    case 2: {
      // Combat -> Telekill
      const ImVec4 okCol(0.20f, 0.88f, 0.60f, 1.0f);
      const ImVec4 warnCol(1.00f, 0.72f, 0.24f, 1.0f);
      const ImVec4 readyCol(0.42f, 0.78f, 1.00f, 1.0f);
      const ImVec4 dimCol = gui.text_disabled.to_vec4();

      nl::BeginGroupBox(ICON_FA_SKULL " Telekill", ImVec2(colW, availH));
      {
        nl::Checkbox("Enable Telekill", &settings.telekillEnabled);
        if (nl::Checkbox("Use Aimbot to Teleport",
                         &settings.telekillUseAimbot)) {
          if (settings.telekillUseAimbot)
            settings.telekillEnabled = true;
        }
        KeybindControl("telekill", "Hold key", 11, settings.telekillKey,
                       "none", false, nullptr);
        nl::Checkbox("Auto aim & shoot", &settings.telekillAutoShoot);
        nl::Checkbox("Return on release", &settings.telekillReturn);
        nl::Checkbox("Auto-chain next target", &settings.telekillAutoChain);
        nl::Checkbox("Velocity prediction", &settings.telekillPredict);

        nl::Separator();
        const char *tkState = "Off";
        ImVec4 tkCol = dimCol;
        if (!g_canWriteProc) {
          tkState = "Read-only";
          tkCol = warnCol;
        } else if (settings.telekillEnabled) {
          if (g_telekill.active) {
            tkState = g_telekill.aimDriven ? "Active (Aimbot)" : "Active";
            tkCol = okCol;
          } else if (g_fastDrop.bound) {
            tkState = settings.telekillUseAimbot ? "Ready (Aimbot)" : "Ready";
            tkCol = readyCol;
          } else {
            tkState = "Waiting";
          }
        }
        if (g_telekill.active && !g_telekill.targetName.empty()) {
          ImGui::TextColored(tkCol, "Target: %s (%.0fm)",
                             g_telekill.targetName.c_str(),
                             static_cast<double>(g_telekill.targetDistM));
        } else {
          ImGui::TextColored(tkCol, "Status: %s", tkState);
        }
        if (settings.telekillUseAimbot && !settings.aimbot) {
          ImGui::PushStyleColor(ImGuiCol_Text, warnCol);
          ImGui::TextWrapped("Enable Aimbot in Combat -> Aim to teleport to "
                             "its active target.");
          ImGui::PopStyleColor();
        } else {
          ImGui::PushStyleColor(ImGuiCol_Text, dimCol);
          ImGui::TextWrapped(
              settings.telekillUseAimbot
                  ? "Teleports strictly to the highlighted aimbot target "
                    "(via Aim key or Hold key)."
                  : "Hold key to teleport to the prioritized enemy with "
                    "frame-gated 360 snap and post-TP fall guard.");
          ImGui::PopStyleColor();
        }
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_SLIDERS_H " Tuning", ImVec2(colW, availH));
      {
        const char *tkModes[] = {"Behind", "Above", "Orbit"};
        int modeIdx = (std::max)(0, (std::min)(2, settings.telekillMode));
        if (nl::Combo("Position##tk", &modeIdx, tkModes, 3))
          settings.telekillMode = modeIdx;

        const char *tkPrios[] = {"Closest", "Crosshair", "Lowest HP"};
        int prioIdx = (std::max)(0, (std::min)(2, settings.telekillPriority));
        if (nl::Combo("Priority##tk", &prioIdx, tkPrios, 3))
          settings.telekillPriority = prioIdx;

        nl::SliderFloat("Offset dist##tk", &settings.telekillBehindDist, 12.0f,
                        45.0f, "%.0f u");
        nl::SliderFloat("Height##tk", &settings.telekillHeight, 0.0f, 24.0f,
                        "%.0f u");
        SliderFloatMaxUnlimited("Max range##tk", settings.telekillMaxRange,
                                100.0f, 6000.0f, "%.0f u");

        nl::Separator();
        ImGui::TextDisabled("Presets");
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn2W = (innerW - 6.0f) * 0.5f;
        if (nl::Button("Close Back##tkp", ImVec2(btn2W, 24.0f))) {
          settings.telekillMode = rosesp_logic::kTelekillModeBehind;
          settings.telekillBehindDist = 16.0f;
          settings.telekillHeight = 2.0f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Balanced##tkp", ImVec2(btn2W, 24.0f))) {
          settings.telekillMode = rosesp_logic::kTelekillModeBehind;
          settings.telekillBehindDist = 22.0f;
          settings.telekillHeight = 4.0f;
        }
        if (nl::Button("Orbit Strafe##tkp", ImVec2(btn2W, 24.0f))) {
          settings.telekillMode = rosesp_logic::kTelekillModeOrbit;
          settings.telekillBehindDist = 24.0f;
          settings.telekillHeight = 4.0f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Sky Drop##tkp", ImVec2(btn2W, 24.0f))) {
          settings.telekillMode = rosesp_logic::kTelekillModeAbove;
          settings.telekillBehindDist = 18.0f;
          settings.telekillHeight = 6.0f;
        }
      }
      nl::EndGroupBox();
      break;
    }

    case 3: {
      // Visuals -> Players
      const float leftW = (availW - ImGui::GetStyle().ItemSpacing.x) * 0.58f;
      const float prevW = availW - ImGui::GetStyle().ItemSpacing.x - leftW;
      const float topH = availH * 0.62f;
      const float botH = availH - topH - splitGap;

      ImGui::BeginChild("##pl_left", ImVec2(leftW, availH),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
      nl::BeginGroupBox(ICON_FA_USER " Player Visuals", ImVec2(leftW, topH));
      {
        nl::CheckboxWithColor("Boxes", &settings.drawBox, settings.boxColor,
                              "##boxcol");
        if (settings.drawBox)
          nl::Checkbox("Corner boxes", &settings.cornerBox);
        nl::CheckboxWithColor("Skeleton", &settings.drawSkeleton,
                              settings.skeletonColor, "##skelcol");
        if (settings.drawSkeleton) {
          nl::SliderFloat("Skeleton width", &settings.skeletonThickness, 0.8f,
                          3.5f, "%.1f px");
          nl::Checkbox("Joint dots", &settings.drawSkeletonJoints);
        }
        nl::CheckboxWithColor("Names", &settings.drawLabel, settings.textColor,
                              "##txtcol");
        nl::CheckboxWithColor("Weapon", &settings.drawWeapon,
                              settings.weaponColor, "##wpncol");
        nl::Checkbox("Distance", &settings.drawDistance);
        nl::Checkbox("Health bar", &settings.drawHpBar);
        nl::Checkbox("Health text", &settings.drawHpText);
        nl::Checkbox("Head dot", &settings.drawHeadDot);
        nl::Separator();
        SliderIntMaxUnlimited("Max range", settings.maxDistance, 100, 10000,
                              "%d u");
      }
      nl::EndGroupBox();

      nl::BeginGroupBox(ICON_FA_EYE " Filters & Alerts", ImVec2(leftW, botH));
      {
        bool ignoreTeam = settings.teamCheckEsp;
        if (nl::Checkbox("Ignore teammates", &ignoreTeam)) {
          settings.teamCheckEsp = ignoreTeam;
          settings.friendSkipAim = ignoreTeam;
        }
        nl::Checkbox("Hide dead", &settings.hideDead);
        nl::Checkbox("Squad tags", &settings.showSquads);
        if (settings.showSquads)
          nl::Checkbox("Squad colors", &settings.squadColorBoxes);
        nl::Separator();
        nl::CheckboxWithColor("Aim alert", &settings.threatAlert,
                              settings.threatColor, "##threatcol");
        nl::Checkbox("View rays", &settings.drawViewRays);
      }
      nl::EndGroupBox();
      ImGui::EndChild();

      ImGui::SameLine();
      DrawEspPreviewCard(settings, prevW, availH);
      break;
    }

    case 4: {
      // Visuals -> Indicators (merged Indicators + World)
      const float leftTopH = availH * 0.62f;
      const float leftBotH = availH - leftTopH - splitGap;
      const float rightTopH = availH * 0.42f;
      const float rightBotH = availH - rightTopH - splitGap;

      ImGui::BeginChild("##ind_left", ImVec2(colW, availH),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
      nl::BeginGroupBox(ICON_FA_COMPASS " Minimap", ImVec2(colW, leftTopH));
      {
        nl::CheckboxWithColor("Enable minimap", &settings.showRadar,
                              settings.radarColor, "##radarcol");
        if (settings.showRadar) {
          nl::SliderFloat("Range##rad", &settings.radarRange, 100.0f, 3000.0f,
                          "%.0f u");
          nl::SliderFloat("Size##rad", &settings.radarSize, 90.0f, 400.0f,
                          "%.0f px");
          nl::Checkbox("Facing cones", &settings.radarShowFacing);
          nl::Checkbox("Height arrows", &settings.radarShowHeight);
          nl::Checkbox("Ring labels", &settings.radarShowRingLabels);
        }
      }
      nl::EndGroupBox();

      nl::BeginGroupBox(ICON_FA_CROSSHAIRS " Crosshair",
                        ImVec2(colW, leftBotH));
      {
        nl::CheckboxWithColor("Custom crosshair", &settings.drawCrosshair,
                              settings.crosshairColor, "##xhaircol");
        if (settings.drawCrosshair) {
          nl::SliderFloat("Size##xh", &settings.crosshairSize, 2.0f, 24.0f,
                          "%.0f px");
          nl::SliderFloat("Gap##xh", &settings.crosshairGap, 0.0f, 12.0f,
                          "%.0f px");
        }
      }
      nl::EndGroupBox();
      ImGui::EndChild();

      ImGui::SameLine();

      ImGui::BeginChild("##ind_right", ImVec2(colW, availH),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
      nl::BeginGroupBox(ICON_FA_LOCATION_ARROW " Tracers & Arrows",
                        ImVec2(colW, rightTopH));
      {
        nl::CheckboxWithColor("Tracers", &settings.showSnaplines,
                              settings.snaplineColor, "##linecol");
        if (settings.showSnaplines) {
          const char *tracerOrigins[] = {"Top", "Middle", "Bottom"};
          nl::Combo("Origin", &settings.snaplineOrigin, tracerOrigins, 3);
        }
        nl::Separator();
        nl::CheckboxWithColor("Off-screen arrows", &settings.showOffscreen,
                              settings.offscreenColor, "##arrowcol");
      }
      nl::EndGroupBox();

      nl::BeginGroupBox(ICON_FA_GLOBE " World & Vehicles",
                        ImVec2(colW, rightBotH));
      {
        nl::CheckboxWithColor("Show vehicles", &settings.drawVehicles,
                              settings.vehicleColor, "##vehcol");
        if (settings.drawVehicles) {
          nl::ColorEdit4("Occupied color", settings.vehicleOccupiedColor);
          nl::Checkbox("Health bar##veh", &settings.drawVehicleHp);
        }
        nl::Separator();
        nl::Checkbox("No grass", &settings.noGrass);
        nl::Checkbox("Hide bushes", &settings.noBushes);
      }
      nl::EndGroupBox();
      ImGui::EndChild();
      break;
    }

    case 5: {
      // Visuals -> Loot (merged Loot + Item Picker)
      const float leftW = (availW - ImGui::GetStyle().ItemSpacing.x) * 0.44f;
      const float rightW = availW - ImGui::GetStyle().ItemSpacing.x - leftW;

      static char lootSearchBuf[64] = "";
      static char customAddBuf[48] = "";
      static int pickerCatFilter = 0; // 0=All, 1..7=Cat, 8=Nearby

      auto styledHintInput = [&](const char *id, const char *hint, char *buf,
                                 size_t bufSz, float widthPx,
                                 ImGuiInputTextFlags extraFlags = 0) -> bool {
        ImGui::SetNextItemWidth(widthPx);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 4.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, gui.frame_inactive.to_vec4());
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                              gui.frame_active.to_vec4(0.55f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive,
                              gui.frame_active.to_vec4(0.85f));
        ImGui::PushStyleColor(ImGuiCol_Border, gui.border.to_vec4(1.4f));
        const bool res =
            ImGui::InputTextWithHint(id, hint, buf, bufSz, extraFlags);
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(3);
        return res;
      };

      auto lootCatColorVec = [&](rosesp_logic::LootCategory cat,
                                 int tier) -> ImVec4 {
        if (cat == rosesp_logic::LootCategory::AirdropCrate)
          return ImVec4(settings.lootCrateColor[0], settings.lootCrateColor[1],
                        settings.lootCrateColor[2], 1.0f);
        if (tier >= 3)
          return ImVec4(settings.lootLv3Color[0], settings.lootLv3Color[1],
                        settings.lootLv3Color[2], 1.0f);
        switch (cat) {
        case rosesp_logic::LootCategory::Weapon:
          return ImVec4(settings.lootWeaponColor[0],
                        settings.lootWeaponColor[1],
                        settings.lootWeaponColor[2], 1.0f);
        case rosesp_logic::LootCategory::Armor:
          return ImVec4(settings.lootArmorColor[0], settings.lootArmorColor[1],
                        settings.lootArmorColor[2], 1.0f);
        case rosesp_logic::LootCategory::Medical:
          return ImVec4(settings.lootMedColor[0], settings.lootMedColor[1],
                        settings.lootMedColor[2], 1.0f);
        case rosesp_logic::LootCategory::ScopeAttach:
          return ImVec4(settings.lootScopeColor[0], settings.lootScopeColor[1],
                        settings.lootScopeColor[2], 1.0f);
        case rosesp_logic::LootCategory::Ammo:
          return ImVec4(settings.lootAmmoColor[0], settings.lootAmmoColor[1],
                        settings.lootAmmoColor[2], 1.0f);
        case rosesp_logic::LootCategory::Throwable:
          return ImVec4(settings.lootThrowableColor[0],
                        settings.lootThrowableColor[1],
                        settings.lootThrowableColor[2], 1.0f);
        default:
          return gui.text_disabled.to_vec4();
        }
      };

      nl::BeginGroupBox(ICON_FA_BOX_OPEN " Loot & Categories",
                        ImVec2(leftW, availH));
      {
        nl::Checkbox("Enable Loot", &settings.drawLoot);
        SliderFloatMaxUnlimited("Range##loot", settings.lootMaxDistance, 150.0f,
                                3500.0f, "%.0f u");
        nl::Checkbox("Distance##loot", &settings.lootShowDistance);
        nl::Checkbox("Stack count", &settings.lootShowCount);
        nl::Checkbox("High-tier only", &settings.lootHighTierOnly);
        nl::Checkbox("Smart filter", &settings.lootSmartEnabled);

        nl::Separator();
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn2W = (innerW - 6.0f) * 0.5f;
        if (nl::Button("All", ImVec2(btn2W, 20.0f))) {
          settings.lootShowWeapons = true;
          settings.lootShowArmor = true;
          settings.lootShowMedical = true;
          settings.lootShowScopes = true;
          settings.lootShowAmmo = true;
          settings.lootShowThrowables = true;
          settings.lootShowCrates = true;
          settings.lootShowUnknown = true;
          settings.lootSelectedItems.clear();
          settings.lootFilterMode = 0;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("None", ImVec2(btn2W, 20.0f))) {
          settings.lootShowWeapons = false;
          settings.lootShowArmor = false;
          settings.lootShowMedical = false;
          settings.lootShowScopes = false;
          settings.lootShowAmmo = false;
          settings.lootShowThrowables = false;
          settings.lootShowCrates = false;
          settings.lootShowUnknown = false;
        }

        nl::CheckboxWithColor("Weapons", &settings.lootShowWeapons,
                              settings.lootWeaponColor, "##lwpncol");
        nl::CheckboxWithColor("Armor", &settings.lootShowArmor,
                              settings.lootArmorColor, "##larmcol");
        nl::CheckboxWithColor("Medical", &settings.lootShowMedical,
                              settings.lootMedColor, "##lmedcol");
        nl::CheckboxWithColor("Scopes", &settings.lootShowScopes,
                              settings.lootScopeColor, "##lscocol");
        nl::CheckboxWithColor("Ammo", &settings.lootShowAmmo,
                              settings.lootAmmoColor, "##lammcol");
        nl::CheckboxWithColor("Grenades", &settings.lootShowThrowables,
                              settings.lootThrowableColor, "##lthrcol");
        nl::CheckboxWithColor("Crates", &settings.lootShowCrates,
                              settings.lootCrateColor, "##lcrtcol");
        nl::Checkbox("Other", &settings.lootShowUnknown);
        nl::ColorEdit4("High-tier color", settings.lootLv3Color);
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_LIST " Item Filter", ImVec2(rightW, availH));
      {
        const float innerW = ImGui::GetContentRegionAvail().x;
        const size_t selCount = settings.lootSelectedItems.size();
        if (selCount == 0) {
          ImGui::TextDisabled("All enabled categories active");
        } else {
          ImGui::TextColored(gui.accent_color.to_vec4(),
                             "Only %zu selected item%s", selCount,
                             selCount == 1 ? "" : "s");
          ImGui::SameLine(innerW - 52.0f);
          if (nl::Button("Clear", ImVec2(52.0f, 19.0f))) {
            settings.lootSelectedItems.clear();
            settings.lootFilterMode = 0;
          }
        }

        const float clearSearchW = lootSearchBuf[0] ? 26.0f : 0.0f;
        styledHintInput(
            "##loot_search", "Search items...", lootSearchBuf,
            sizeof(lootSearchBuf),
            innerW - (clearSearchW > 0.0f ? clearSearchW + 5.0f : 0.0f));
        if (clearSearchW > 0.0f) {
          ImGui::SameLine(0.0f, 5.0f);
          if (nl::Button(ICON_FA_TIMES "##clrsearch",
                         ImVec2(clearSearchW, 23.0f)))
            lootSearchBuf[0] = '\0';
        }

        const float catBtnW = (innerW - 10.0f) / 3.0f;
        static const char *const kCatLabels[9] = {
            "All",  "Weapons",  "Armor",  "Medical", "Scopes",
            "Ammo", "Grenades", "Crates", "Nearby"};
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(5.0f, 4.0f));
        for (int ci = 0; ci < 9; ++ci) {
          if (ci % 3 != 0)
            ImGui::SameLine(0.0f, 5.0f);
          if (nl::Button(kCatLabels[ci], ImVec2(catBtnW, 19.0f),
                         pickerCatFilter == ci))
            pickerCatFilter = ci;
        }
        ImGui::PopStyleVar();

        const std::string qNorm = rosesp_logic::NormalizeLootKey(lootSearchBuf);
        std::vector<UiLootCatalogEntry> nearbyCatalog;
        const std::vector<UiLootCatalogEntry> *srcList = nullptr;
        if (pickerCatFilter == 8) {
          nearbyCatalog = BuildNearbyLootCatalog(entities);
          srcList = &nearbyCatalog;
        } else {
          srcList = &GetFullLootCatalog();
        }

        auto filterMatchesCat = [](int filterIdx,
                                   rosesp_logic::LootCategory cat) -> bool {
          switch (filterIdx) {
          case 1:
            return cat == rosesp_logic::LootCategory::Weapon;
          case 2:
            return cat == rosesp_logic::LootCategory::Armor;
          case 3:
            return cat == rosesp_logic::LootCategory::Medical;
          case 4:
            return cat == rosesp_logic::LootCategory::ScopeAttach;
          case 5:
            return cat == rosesp_logic::LootCategory::Ammo;
          case 6:
            return cat == rosesp_logic::LootCategory::Throwable;
          case 7:
            return cat == rosesp_logic::LootCategory::AirdropCrate;
          default:
            return true;
          }
        };

        std::vector<const UiLootCatalogEntry *> filtered;
        filtered.reserve(srcList->size());
        for (const auto &entry : *srcList) {
          if (pickerCatFilter >= 1 && pickerCatFilter <= 7 &&
              !filterMatchesCat(pickerCatFilter, entry.category))
            continue;
          if (!qNorm.empty()) {
            const std::string nameNorm =
                rosesp_logic::NormalizeLootKey(entry.displayName);
            const std::string catNorm = rosesp_logic::NormalizeLootKey(
                rosesp_logic::LootCategoryShortName(entry.category));
            if (nameNorm.find(qNorm) == std::string::npos &&
                catNorm.find(qNorm) == std::string::npos)
              continue;
          }
          filtered.push_back(&entry);
        }

        const float listH =
            (std::max)(80.0f, ImGui::GetContentRegionAvail().y - 34.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg,
                              gui.frame_inactive.to_vec4(0.65f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::BeginChild("##loot_catalog_scroll", ImVec2(innerW, listH),
                          ImGuiChildFlags_Border |
                              ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 5.0f));

        if (filtered.empty()) {
          ImGui::TextDisabled(pickerCatFilter == 8 ? "No nearby loot."
                                                   : "No matching items.");
        } else {
          for (size_t idx = 0; idx < filtered.size(); ++idx) {
            const UiLootCatalogEntry &e = *filtered[idx];
            bool checked = rosesp_logic::IsLootItemSelected(
                settings.lootSelectedItems, e.displayName);

            ImGui::PushID(static_cast<int>(idx));
            const float rowW = ImGui::GetContentRegionAvail().x;
            const ImVec2 rowPos = ImGui::GetCursorScreenPos();

            char tagBuf[32];
            if (pickerCatFilter == 8) {
              if (e.nearbyCount > 1)
                std::snprintf(tagBuf, sizeof(tagBuf), "x%d %.0fm",
                              e.nearbyCount,
                              static_cast<double>(e.nearestDist * 0.1f));
              else
                std::snprintf(tagBuf, sizeof(tagBuf), "%.0fm",
                              static_cast<double>(e.nearestDist * 0.1f));
            } else {
              std::snprintf(tagBuf, sizeof(tagBuf), "%s",
                            rosesp_logic::LootCategoryShortName(e.category));
            }

            const ImVec2 tagSz = ImGui::CalcTextSize(tagBuf);
            const ImVec4 tagCol = lootCatColorVec(e.category, e.tier);

            if (nl::Checkbox(e.displayName.c_str(), &checked)) {
              rosesp_logic::SetLootItemSelected(settings.lootSelectedItems,
                                                e.displayName, checked);
              if (checked) {
                settings.drawLoot = true;
                settings.lootFilterMode = 2;
              } else if (settings.lootSelectedItems.empty()) {
                settings.lootFilterMode = 0;
              }
            }

            const ImVec2 nameSz = ImGui::CalcTextSize(e.displayName.c_str());
            const float toggleW = 34.0f;
            const float chipX = rowPos.x + rowW - toggleW - tagSz.x - 8.0f;
            if (chipX > rowPos.x + nameSz.x + 8.0f) {
              ImGui::GetWindowDrawList()->AddText(
                  ImVec2(chipX, rowPos.y + 1.0f),
                  ImGui::ColorConvertFloat4ToU32(tagCol), tagBuf);
            }
            ImGui::PopID();
          }
        }

        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        const float addBtnW = 46.0f;
        const float presetBtnW = 92.0f;
        const bool enterAdd = styledHintInput(
            "##loot_custom_add", "Add custom item...", customAddBuf,
            sizeof(customAddBuf), innerW - addBtnW - presetBtnW - 10.0f,
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine(0.0f, 5.0f);
        const bool clickAdd = nl::Button("Add", ImVec2(addBtnW, 23.0f),
                                         customAddBuf[0] != '\0');
        if ((enterAdd || clickAdd) && customAddBuf[0] != '\0') {
          if (rosesp_logic::SetLootItemSelected(settings.lootSelectedItems,
                                                customAddBuf, true)) {
            settings.drawLoot = true;
            settings.lootFilterMode = 2;
          }
          customAddBuf[0] = '\0';
        }
        ImGui::SameLine(0.0f, 5.0f);
        if (nl::Button("Sniper & Lv.3", ImVec2(presetBtnW, 23.0f)))
          ApplySniperLv3LootPreset(settings);
      }
      nl::EndGroupBox();
      break;
    }

    case 6: {
      // System -> FPS Boost (essential, stable performance settings only)
      nl::BeginGroupBox(ICON_FA_BOLT " Performance", ImVec2(colW, availH));
      {
        nl::Checkbox("Enable FPS Boost", &settings.fpsBoostEnabled);

        static const int kCaps[] = {0, 60, 90, 120, 144, 240};
        static const char *const kCapLabels[] = {
            "Auto (90)", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "240 FPS"};
        int curIdx = 0;
        for (int i = 0; i < 6; ++i) {
          if (kCaps[i] == settings.fpsOverlayCap) {
            curIdx = i;
            break;
          }
        }
        if (nl::BeginCombo("Overlay FPS cap", kCapLabels[curIdx])) {
          for (int i = 0; i < 6; ++i) {
            const bool sel = (i == curIdx);
            if (nl::Selectable(kCapLabels[i], sel))
              settings.fpsOverlayCap = kCaps[i];
            if (sel)
              ImGui::SetItemDefaultFocus();
          }
          nl::EndCombo();
        }

        nl::Checkbox("Low-overhead mode", &settings.fpsLowOverheadOverlay);
        nl::Checkbox("Prioritize game CPU", &settings.fpsBoostGamePriority);
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_TACHOMETER_ALT " Status", ImVec2(colW, availH));
      {
        const ImVec4 okCol(0.20f, 0.88f, 0.60f, 1.0f);
        const ImVec4 dimCol = gui.text_disabled.to_vec4();
        const int effCap = rosesp_logic::ComputeEffectiveOverlayFpsCap(
            settings.fpsBoostEnabled, settings.fpsOverlayCap, g_menuOpen,
            entities.items.size() <= 1);

        ImGui::TextColored(settings.fpsBoostEnabled ? okCol : dimCol,
                           "State: %s",
                           settings.fpsBoostEnabled ? "Active" : "Off");
        ImGui::Text("Overlay: %.0f FPS (cap %d)",
                    static_cast<double>(ImGui::GetIO().Framerate), effCap);
        ImGui::TextColored(g_fpsBooster.gamePriorityApplied ? okCol : dimCol,
                           "Game CPU: %s",
                           g_fpsBooster.gamePriorityApplied ? "Above Normal"
                                                            : "Default");

        nl::Separator();
        const float innerW = ImGui::GetContentRegionAvail().x;
        if (nl::Button("Restore defaults", ImVec2(innerW, 25.0f))) {
          settings.fpsBoostEnabled = false;
          settings.fpsOverlayCap = 90;
          settings.fpsLowOverheadOverlay = true;
          settings.fpsBoostGamePriority = true;
        }
      }
      nl::EndGroupBox();
      break;
    }

    case 7: {
      // System -> Streamproof
      nl::BeginGroupBox(ICON_FA_USER_SHIELD " Privacy & Keys",
                        ImVec2(colW, availH));
      {
        nl::Checkbox("Hide from capture", &settings.streamproof);
        ImGui::TextColored(
            settings.streamproof ? ImVec4(0.20f, 0.88f, 0.60f, 1.0f)
                                 : gui.text_disabled.to_vec4(),
            "Status: %s", settings.streamproof ? "Hidden" : "Visible");

        nl::Separator();
        KeybindControl("menukey", "Menu key", 7, settings.menuKey, "insert",
                       false, nullptr);
        KeybindControl("panickey", "Panic key", 8, settings.panicKey,
                       "disabled", true, nullptr);
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_SLIDERS_H " Appearance", ImVec2(colW, availH));
      {
        float opacityPct = settings.menuOpacity * 100.0f;
        if (nl::SliderFloat("Opacity", &opacityPct, 25.0f, 100.0f, "%.0f%%")) {
          settings.menuOpacity =
              (std::max)(0.25f, (std::min)(1.00f, opacityPct * 0.01f));
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
          SaveConfig(settings);

        nl::ColorEdit4("Accent", settings.menuAccent, false);

        nl::Separator();
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn2W = (innerW - 6.0f) * 0.5f;
        if (nl::Button("Violet", ImVec2(btn2W, 24.0f))) {
          settings.menuAccent[0] = 0.565f;
          settings.menuAccent[1] = 0.376f;
          settings.menuAccent[2] = 0.976f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Cyan", ImVec2(btn2W, 24.0f))) {
          settings.menuAccent[0] = 0.140f;
          settings.menuAccent[1] = 0.780f;
          settings.menuAccent[2] = 0.980f;
        }
        if (nl::Button("Crimson", ImVec2(btn2W, 24.0f))) {
          settings.menuAccent[0] = 0.960f;
          settings.menuAccent[1] = 0.250f;
          settings.menuAccent[2] = 0.380f;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Emerald", ImVec2(btn2W, 24.0f))) {
          settings.menuAccent[0] = 0.180f;
          settings.menuAccent[1] = 0.850f;
          settings.menuAccent[2] = 0.560f;
        }
      }
      nl::EndGroupBox();
      break;
    }

    case 8: {
      // System -> Config
      const float leftW = (availW - ImGui::GetStyle().ItemSpacing.x) * 0.53f;
      const float rightW = availW - ImGui::GetStyle().ItemSpacing.x - leftW;

      nl::BeginGroupBox(ICON_FA_SAVE " Presets", ImVec2(leftW, availH));
      {
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn3W = (innerW - 12.0f) / 3.0f;
        if (nl::Button("Save", ImVec2(btn3W, 25.0f)))
          SaveConfig(settings);
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Reload", ImVec2(btn3W, 25.0f)))
          LoadConfig(settings);
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Defaults", ImVec2(btn3W, 25.0f)))
          settings = Settings{};

        nl::Separator();

        static std::vector<std::string> presets = ListConfigPresets();
        static int selectedPreset = 0;
        static char presetBuf[36] = "legit";
        static char presetStatus[64] = "";

        if (selectedPreset >= static_cast<int>(presets.size()))
          selectedPreset = 0;
        const char *curLabel =
            presets.empty() ? "default" : presets[selectedPreset].c_str();
        if (nl::BeginCombo("Preset", curLabel)) {
          for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
            const bool sel = (i == selectedPreset);
            if (nl::Selectable(presets[i].c_str(), sel)) {
              selectedPreset = i;
              std::snprintf(presetBuf, sizeof(presetBuf), "%s",
                            presets[i].c_str());
            }
            if (sel)
              ImGui::SetItemDefaultFocus();
          }
          nl::EndCombo();
        }

        nl::InputText("Name", presetBuf, sizeof(presetBuf));

        if (nl::Button("Save##p", ImVec2(btn3W, 24.0f))) {
          const std::string clean = rosesp_logic::SanitizePresetName(presetBuf);
          if (!clean.empty()) {
            SaveConfig(settings, ConfigPathForPreset(clean));
            presets = ListConfigPresets();
            std::snprintf(presetStatus, sizeof(presetStatus), "saved '%s'",
                          clean.c_str());
          }
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Load##p", ImVec2(btn3W, 24.0f))) {
          const std::string clean = rosesp_logic::SanitizePresetName(presetBuf);
          if (!clean.empty() &&
              LoadConfig(settings, ConfigPathForPreset(clean))) {
            std::snprintf(presetStatus, sizeof(presetStatus), "loaded '%s'",
                          clean.c_str());
          } else {
            std::snprintf(presetStatus, sizeof(presetStatus), "not found");
          }
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Delete", ImVec2(btn3W, 24.0f))) {
          const std::string clean = rosesp_logic::SanitizePresetName(presetBuf);
          if (!clean.empty() && clean != "default") {
            std::remove(ConfigPathForPreset(clean).c_str());
            presets = ListConfigPresets();
            selectedPreset = 0;
            std::snprintf(presetStatus, sizeof(presetStatus), "deleted '%s'",
                          clean.c_str());
          }
        }

        if (nl::Button(ICON_FA_SYNC " Refresh", ImVec2(innerW, 23.0f)))
          presets = ListConfigPresets();

        if (presetStatus[0])
          ImGui::TextColored(gui.accent_color.to_vec4(), "%s", presetStatus);
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      const float topH = availH * 0.50f;
      const float botH = availH - topH - splitGap;
      ImGui::BeginChild("##cfg_right", ImVec2(rightW, availH),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
      nl::BeginGroupBox(ICON_FA_DESKTOP " HUD", ImVec2(rightW, topH));
      {
        nl::Checkbox("Watermark", &settings.showWatermark);
        nl::Checkbox("Keybinds", &settings.showKeybinds);
        nl::Checkbox("Target card", &settings.showTargetCard);
        nl::Checkbox("FPS bar", &settings.showHud);
      }
      nl::EndGroupBox();

      nl::BeginGroupBox(ICON_FA_INFO_CIRCLE " Status", ImVec2(rightW, botH));
      {
        ImGui::Text("%.0f fps  |  %zu ents  |  %d vis",
                    static_cast<double>(ImGui::GetIO().Framerate),
                    entities.items.size(), g_lastOnScreen);
        ImGui::TextColored(
            settings.streamproof ? ImVec4(0.20f, 0.88f, 0.60f, 1.0f)
                                 : gui.text_disabled.to_vec4(),
            "Streamproof: %s", settings.streamproof ? "On" : "Off");
        ImGui::TextColored(
            settings.fpsBoostEnabled ? ImVec4(0.20f, 0.88f, 0.60f, 1.0f)
                                     : gui.text_disabled.to_vec4(),
            "FPS Boost: %s", settings.fpsBoostEnabled ? "On" : "Off");

        nl::Separator();
        ImGui::TextDisabled(
            "Menu: %s  |  Panic: %s",
            KeyName(settings.menuKey ? settings.menuKey : VK_INSERT),
            settings.panicKey ? KeyName(settings.panicKey) : "off");
      }
      nl::EndGroupBox();
      ImGui::EndChild();
      break;
    }

    case 9: {
      // Combat -> Silent Aim
      const ImVec4 okCol(0.20f, 0.88f, 0.60f, 1.0f);
      const ImVec4 warnCol(1.00f, 0.72f, 0.24f, 1.0f);
      const ImVec4 readyCol(0.65f, 0.48f, 1.00f, 1.0f);
      const ImVec4 dimCol = gui.text_disabled.to_vec4();

      nl::BeginGroupBox(ICON_FA_BULLSEYE " Silent Aim", ImVec2(colW, availH));
      {
        nl::Checkbox("Enable Silent Aim", &settings.silentAim);
        KeybindControl("silentaim", "Hold key", 12, settings.silentAimKey,
                       "always", true, nullptr);
        nl::Checkbox("Visible only", &settings.silentAimVisOnly);
        nl::CheckboxWithColor("Show Silent FOV", &settings.showSilentFov,
                              settings.silentFovColor, "##silentfovcol");
        nl::Checkbox("Target indicator", &settings.silentAimSnapline);

        nl::Separator();
        const char *saState = "Off";
        ImVec4 saCol = dimCol;
        if (!g_canWriteProc) {
          saState = "Read-only";
          saCol = warnCol;
        } else if (settings.silentAim) {
          if (g_silentAim.active) {
            saState = "Locked";
            saCol = okCol;
          } else if (g_silentAim.bound) {
            saState = "Ready";
            saCol = readyCol;
          } else {
            saState = "Waiting";
          }
        }
        if (g_silentAim.active && !g_silentAim.targetName.empty()) {
          ImGui::TextColored(saCol, "Target: %s [%s]",
                             g_silentAim.targetName.c_str(),
                             g_silentAim.targetTag[0] ? g_silentAim.targetTag
                                                      : "BODY");
          ImGui::TextDisabled("%.0fm  |  %.0f px off crosshair",
                              static_cast<double>(g_silentAim.targetDistM),
                              static_cast<double>(g_silentAim.targetErrPx));
        } else {
          ImGui::TextColored(saCol, "Status: %s", saState);
          ImGui::TextDisabled("Redirects shots onto enemies inside the Silent "
                              "FOV without moving your crosshair.");
        }
      }
      nl::EndGroupBox();

      ImGui::SameLine();

      nl::BeginGroupBox(ICON_FA_SLIDERS_H " Tuning", ImVec2(colW, availH));
      {
        const char *saBoneItems[] = {"Head",        "Neck",
                                     "Upper Chest", "Stomach",
                                     "Pelvis",      "Nearest"};
        int saBoneIdx = (std::max)(0, (std::min)(5, settings.silentAimBone));
        if (nl::Combo("Hitbox##sa", &saBoneIdx, saBoneItems, 6))
          settings.silentAimBone = saBoneIdx;

        const char *saPrioItems[] = {"Crosshair", "Lowest HP", "Closest",
                                     "Threat"};
        int saPrioIdx =
            (std::max)(0, (std::min)(3, settings.silentAimPriority));
        if (nl::Combo("Priority##sa", &saPrioIdx, saPrioItems, 4))
          settings.silentAimPriority = saPrioIdx;

        SliderFovMaxUnlimited("Silent FOV##sa", settings.silentAimFov, 10.0f,
                              rosesp_logic::kMaxBoundedFovPx);
        SliderIntMaxUnlimited("Max range##sa", settings.silentAimMaxDistance,
                              100, 10000, "%d u");

        nl::Separator();
        ImGui::TextDisabled("FOV Presets");
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float btn2W = (innerW - 6.0f) * 0.5f;
        if (nl::Button("Legit (60px)", ImVec2(btn2W, 25.0f)))
          settings.silentAimFov = 60.0f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Snap (120px)", ImVec2(btn2W, 25.0f)))
          settings.silentAimFov = 120.0f;
        if (nl::Button("Wide (240px)", ImVec2(btn2W, 25.0f)))
          settings.silentAimFov = 240.0f;
        ImGui::SameLine(0.0f, 6.0f);
        if (nl::Button("Unlimited", ImVec2(btn2W, 25.0f)))
          settings.silentAimFov = rosesp_logic::kMaxBoundedFovPx;
      }
      nl::EndGroupBox();
      break;
    }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    nl::EndShell();
    ImGui::PopStyleVar(); // smooth menu alpha
    nl::DrawY2KCursor();
  }

  ImGui::Render();

  const float clear[4] = {0.0f, 0.0f, 0.0f, ov.useDComp ? 0.0f : 1.0f};
  ov.ctx->OMSetRenderTargets(1, &ov.rtv, nullptr);
  ov.ctx->ClearRenderTargetView(ov.rtv, clear);
  ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
  const HRESULT phr = ov.swap->Present(0, 0);
  if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
    RecreateOverlayDevice(ov);
  }
}

// ---------------------------------------------------------------------------
// Entry
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Log sink
//
// Solis.exe starts the payload with CREATE_NO_WINDOW, so there is no console
// attached and every printf - the heartbeat, the classifier, the
// once-per-second aim telemetry - was written into a handle that does not
// exist. "Read the log line" was advice that could not be followed. When stdout
// is not a console, mirror it into client.log beside the executable; run from a
// terminal and the console is left untouched.
// ---------------------------------------------------------------------------
void AttachLogSink() {
  const HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  if (h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
    return;

  wchar_t exe[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (n == 0 || n >= MAX_PATH)
    return;
  std::wstring path(exe, n);
  const size_t slash = path.find_last_of(L"\\/");
  path.resize(slash == std::wstring::npos ? 0 : slash + 1);
  path += L"client.log";

  FILE *f = nullptr;
  if (_wfreopen_s(&f, path.c_str(), L"w", stdout) != 0 || !f) {
    // A read-only install folder is not worth failing the run over.
    return;
  }
}

void EnablePerMonitorDpiAwareness() {
  using FnDpiCtx = BOOL(WINAPI *)(HANDLE);
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  if (u32) {
    auto fn = reinterpret_cast<FnDpiCtx>(
        GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
    if (fn && fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))))
      return; // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
  }
  SetProcessDPIAware();
}

// Re-read fresh 12-byte world positions right alongside the final camera
// sample so boxes and skeletons never lag/float behind fast turns or vehicles.
void SyncFreshEntityPositions(EntityList &entities, const Camera &cam) {
  const ULONGLONG nowSkel = GetTickCount64();
  std::unordered_map<uint32_t, size_t> vehIdxById;
  vehIdxById.reserve(32);
  for (size_t i = 0; i < entities.items.size(); ++i) {
    auto &e = entities.items[i];
    if (e.synthetic || e.isProp || !PlausiblePointer(e.address))
      continue;
    float fresh[3]{};
    if (ReadMem(e.address + kEntityPosition, fresh, sizeof(fresh)) &&
        rosesp_logic::IsEntityWorldPosValid(fresh)) {
      const float dx = fresh[0] - e.pos[0];
      const float dy = fresh[1] - e.pos[1];
      const float dz = fresh[2] - e.pos[2];
      const float d2 = dx * dx + dy * dy + dz * dz;
      std::memcpy(e.pos, fresh, sizeof(e.pos));
      if (e.hasSkeleton && d2 > 1.0e-6f && d2 < 40.0f * 40.0f) {
        for (int s = 0; s < rosesp_logic::SKEL_SLOT_COUNT; ++s) {
          if ((e.boneMask & (1u << s)) != 0) {
            e.bones[s][0] += dx;
            e.bones[s][1] += dy;
            e.bones[s][2] += dz;
          }
        }
        auto shiftPt = [&](bool has, float p[3]) {
          if (has) {
            p[0] += dx;
            p[1] += dy;
            p[2] += dz;
          }
        };
        shiftPt(e.hasHeadBone, e.headPos);
        shiftPt(e.hasNeckBone, e.neckPos);
        shiftPt(e.hasChestBone, e.chestPos);
        shiftPt(e.hasStomachBone, e.stomachPos);
        shiftPt(e.hasPelvisBone, e.pelvisPos);
      } else if (d2 >= 40.0f * 40.0f) {
        e.hasSkeleton = false;
        e.boneMask = 0;
      }
      const float cx = e.pos[0] - cam.eye[0];
      const float cy = e.pos[1] - cam.eye[1];
      const float cz = e.pos[2] - cam.eye[2];
      e.distance = std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    // Retire a pose the read budget did not reach. Translating a stale skeleton
    // with the body keeps it glued while the pose is fresh, but once the arms and
    // head are a third of a second old the shape is wrong even if the feet are in
    // the right place — and a wrong skeleton reads as a stuck one.
    if (e.hasSkeleton && e.skelMs != 0 && nowSkel > e.skelMs &&
        nowSkel - e.skelMs > rosesp_logic::kSkelPoseMaxAgeMs) {
      e.hasSkeleton = false;
      e.boneMask = 0;
      e.hasHeadBone = e.hasNeckBone = e.hasChestBone = false;
      e.hasStomachBone = e.hasPelvisBone = false;
    }
    if (e.isVehicle)
      vehIdxById[e.id] = i;
  }
  // Keep synthetic riders and vehicle-bound pawns glued to the vehicle's
  // freshly synced position.
  for (auto &e : entities.items) {
    if (e.synthetic) {
      auto vit = vehIdxById.find(e.id);
      if (vit != vehIdxById.end()) {
        const auto &v = entities.items[vit->second];
        std::memcpy(e.pos, v.pos, sizeof(e.pos));
        e.distance = v.distance;
      }
    } else if (!e.isVehicle && !e.isProp && e.vehicleEntId != 0) {
      auto vit = vehIdxById.find(e.vehicleEntId);
      if (vit != vehIdxById.end()) {
        const auto &v = entities.items[vit->second];
        const float dx = e.pos[0] - v.pos[0];
        const float dy = e.pos[1] - v.pos[1];
        const float dz = e.pos[2] - v.pos[2];
        if (dx * dx + dz * dz > 144.0f || std::fabs(dy) > 40.0f) {
          std::memcpy(e.pos, v.pos, sizeof(e.pos));
          e.distance = v.distance;
          e.hasSkeleton = false;
          e.boneMask = 0;
        }
      }
    }
  }
}

int Run(const wchar_t *processName) {
  EnablePerMonitorDpiAwareness();
  AttachLogSink();
  // Unbuffered, so that a crash leaves a trail of everything that succeeded
  // instead of an empty log. A block-buffered stdout loses every line when
  // the process dies on an access violation.
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  if (!EnableDebugPrivilege()) {
    std::printf("SeDebugPrivilege could not be enabled - run elevated\n");
    return 1;
  }

  const DWORD pid = FindProcessId(processName);
  if (!pid) {
    std::printf("%ls is not running\n", processName);
    return 1;
  }

  Settings settings;
  LoadConfig(settings);
  // Consistent startup defaults: always launch with visuals & Aim FOV active.
  settings.enabled = true;
  settings.showFov = true;
  if (!settings.drawBox && !settings.drawSkeleton && !settings.drawLabel) {
    settings.drawBox = true;
    settings.drawSkeleton = true;
    settings.drawLabel = true;
    settings.drawDistance = true;
    settings.drawHpBar = true;
  }
  g_fpsBooster.Sync(pid, settings);
  struct FpsBoosterShutdownGuard {
    ~FpsBoosterShutdownGuard() { g_fpsBooster.Restore(); }
  } fpsBoosterGuard;
  struct FastDropShutdownGuard {
    ~FastDropShutdownGuard() { g_fastDrop.Shutdown(); }
  } fastDropGuard;
  struct NoGrassShutdownGuard {
    ~NoGrassShutdownGuard() { g_noGrass.Restore(); }
  } noGrassGuard;
  struct SilentAimShutdownGuard {
    ~SilentAimShutdownGuard() { g_silentAim.Restore(); }
  } silentAimGuard;

  DWORD access = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                 PROCESS_QUERY_INFORMATION;
  g_proc = OpenProcess(access, FALSE, pid);
  if (g_proc) {
    g_canWriteProc = true;
  } else {
    access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION;
    g_proc = OpenProcess(access, FALSE, pid);
    g_canWriteProc = false;
  }
  if (!g_proc) {
    std::printf("OpenProcess failed (%lu)\n", GetLastError());
    return 1;
  }
  std::printf("handle access 0x%lX  %s\n", static_cast<unsigned long>(access),
              g_canWriteProc ? "read+write" : "read-only");

  uint64_t imageSize = 0;
  g_base = ModuleBase(pid, processName, &imageSize);
  if (!g_base) {
    std::printf("cannot locate the module base\n");
    return 1;
  }
  g_imageLo = g_base;
  g_imageHi = g_base + imageSize;

  // The name sweep is not started here. It used to be, and on a launcher that
  // sits idle for two minutes both passes finished before a match existed, so
  // every lookup missed. It is triggered by the match loading instead - see
  // the local player pick in the main loop.

  std::printf("pid %lu  base 0x%llX  size 0x%llX\n", pid,
              static_cast<unsigned long long>(g_base),
              static_cast<unsigned long long>(imageSize));

  Camera cam;
  // ros64.exe spends its first seconds on a loading splash where the camera
  // chain does not exist yet. Exiting here is the "no menu" report: the payload
  // died while the game was still loading and nothing ever came back, so the
  // user saw a loader that said it launched and a game with no overlay.
  //
  // Wait for the chain, then start regardless. The main loop already renders an
  // empty frame and retries every 16 ms while a map loads, so a late camera is
  // harmless — a dead process is not.
  {
    const ULONGLONG waitStart = GetTickCount64();
    ULONGLONG lastNote = 0;
    while (!ResolveCamera(cam)) {
      if (WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
        std::printf("%ls exited while waiting for the game\n", processName);
        return 1;
      }
      const ULONGLONG elapsed = GetTickCount64() - waitStart;
      if (elapsed >= 10000)
        break;
      if (elapsed - lastNote >= 2000) {
        lastNote = elapsed;
        std::printf("waiting for the camera chain (%llus)\n",
                    static_cast<unsigned long long>(elapsed / 1000));
      }
      Sleep(400);
    }
  }
  if (!cam.valid)
    std::printf("camera chain not up yet - starting anyway, the loop retries\n");
  else
    std::printf("eye (%.2f %.2f %.2f)  forward (%.3f %.3f %.3f)\n", cam.eye[0],
                cam.eye[1], cam.eye[2], cam.basis[6], cam.basis[7],
                cam.basis[8]);

  Overlay ov;
  if (!CreateOverlay(ov, GetModuleHandleW(nullptr))) {
    std::printf("cannot create the overlay window\n");
    return 1;
  }

  WindowSearch ws;
  ws.pid = pid;
  // A minimised game has a 0x0 client rect, so window discovery fails and the
  // whole run dies on a technicality. Waiting costs nothing and turns "try
  // again" into "it just works".
  for (int attempt = 0; attempt < 180 && !ws.best; ++attempt) {
    ws.area = 0;
    ws.best = nullptr;
    EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&ws));
    if (!ws.best) {
      if (attempt == 0)
        std::printf("waiting for the game window to be restored...\n");
      Sleep(500);
    }
  }
  if (!ws.best) {
    std::printf("game window not found\n");
    return 1;
  }
  g_gameHwnd = ws.best;
  ShowWindow(ov.hwnd, SW_SHOWNOACTIVATE);

  EntityList entities;
  Camera live = cam;
  int width = 0, height = 0;
  int lastOriginX = 0, lastOriginY = 0;
  ULONGLONG lastTopmostAt = 0;
  const ULONGLONG deadlineMs =
      g_runSeconds
          ? GetTickCount64() + static_cast<ULONGLONG>(g_runSeconds) * 1000ull
          : 0ull;

  for (;;) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT)
        goto done;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    auto applyMenuWindowStyle = [&](bool open) {
      LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
      if (open) {
        ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
      } else {
        ex |= static_cast<LONG_PTR>(WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                    WS_EX_NOACTIVATE);
      }
      SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
      SetWindowPos(ov.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | (open ? 0u : SWP_NOACTIVATE) |
                       SWP_FRAMECHANGED);
      if (open) {
        SetForegroundWindow(ov.hwnd);
      } else if (ws.best) {
        SetForegroundWindow(ws.best);
      }
    };

    // Configurable menu key (defaults to Insert). Suppressed while a keybind
    // capture is armed so binding Insert does not close the menu mid-bind.
    static bool menuKeyHeld = false;
    static bool lastAppliedMenuOpen = false;
    const int menuVk = settings.menuKey ? settings.menuKey : VK_INSERT;
    const bool menuKeyDown =
        !g_bindArmed && ((GetAsyncKeyState(menuVk) & 0x8000) != 0);
    if (menuKeyDown && !menuKeyHeld) {
      g_menuOpen = !g_menuOpen;
      std::printf("menu %s\n", g_menuOpen ? "open" : "closed");
      std::fflush(stdout);
    }
    menuKeyHeld = menuKeyDown;

    // Panic / instant hide key: closes menu, disables overlay + aimbot, and
    // returns focus to the game window immediately.
    static bool panicKeyHeld = false;
    const bool panicKeyDown =
        !g_bindArmed && settings.panicKey != 0 &&
        ((GetAsyncKeyState(settings.panicKey) & 0x8000) != 0);
    if (panicKeyDown && !panicKeyHeld) {
      settings.enabled = false;
      settings.aimbot = false;
      settings.silentAim = false;
      g_silentAim.Restore();
      g_telekill.Reset(false);
      g_fastDrop.Restore();
      g_noGrass.Restore();
      g_menuOpen = false;
      std::printf("panic hide triggered\n");
      std::fflush(stdout);
    }
    panicKeyHeld = panicKeyDown;

    if (g_menuOpen != lastAppliedMenuOpen) {
      lastAppliedMenuOpen = g_menuOpen;
      applyMenuWindowStyle(g_menuOpen);
    }

    // While typing in any ImGui InputText (Search, Custom item, Preset name),
    // ensure the overlay window holds Win32 keyboard focus so WM_CHAR arrives.
    if (g_menuOpen && ov.imgui && ImGui::GetIO().WantTextInput &&
        GetForegroundWindow() != ov.hwnd) {
      SetForegroundWindow(ov.hwnd);
    }

    // The overlay is launched from a scheduled task, and a task instance
    // that never exits blocks every later run of the same task. Following
    // the game out the door keeps the launcher reusable.
    if (WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
      std::printf("target exited\n");
      break;
    }
    if (deadlineMs && GetTickCount64() > deadlineMs) {
      std::printf("run time limit reached\n");
      break;
    }

    RECT client{};
    GetClientRect(ws.best, &client);
    POINT origin{0, 0};
    ClientToScreen(ws.best, &origin);
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;

    const ULONGLONG now2 = GetTickCount64();

    if (cw != width || ch != height || origin.x != lastOriginX ||
        origin.y != lastOriginY) {
      width = cw;
      height = ch;
      lastOriginX = origin.x;
      lastOriginY = origin.y;
      lastTopmostAt = now2;
      SetWindowPos(ov.hwnd, HWND_TOPMOST, origin.x, origin.y, width, height,
                   SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else if (now2 - lastTopmostAt >= 500) {
      lastTopmostAt = now2;
      SetWindowPos(ov.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    // The master switch lives in the menu now. The window stays up even
    // when the ESP is off, because otherwise the menu would vanish with it
    // and there would be no way to turn it back on without the hotkey.
    // A topmost overlay paints over every window on the desktop, not just
    // the game. Gate it on the game actually having focus, otherwise boxes
    // float over the browser and the desktop between matches.
    static bool overlayVisible = true;
    const bool overlayFocused =
        g_menuOpen && (GetForegroundWindow() == ov.hwnd);
    const bool focused =
        g_forceOverlay || IsGameForeground(ws.best) || overlayFocused;
    if (!focused) {
      g_silentAim.Restore();
      if (overlayVisible) {
        ShowWindow(ov.hwnd, SW_HIDE);
        overlayVisible = false;
      }
      Sleep(50);
      continue;
    }
    if (!overlayVisible) {
      ShowWindow(ov.hwnd, SW_SHOWNOACTIVATE);
      overlayVisible = true;
    }

    // Poll keybind capture early so character/mouse keybinds work both in the
    // lobby (before camera/entity resolution) and mid-match.
    {
      const int bound = PollAimKeyBind();
      if (bound) {
        if (g_bindTarget == 12) {
          settings.silentAimKey = bound;
          std::printf("silent aim key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 11) {
          settings.telekillKey = bound;
          std::printf("telekill key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 10) {
          settings.speedBoostKey = bound;
          std::printf("speed boost key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 9) {
          settings.fastDropKey = bound;
          std::printf("fast drop key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 8) {
          settings.panicKey = bound;
          std::printf("panic key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 7) {
          settings.menuKey = bound;
          std::printf("menu key bound to %s (0x%02X)\n", KeyName(bound), bound);
        } else if (g_bindTarget == 6) {
          settings.aimBoneKey = bound;
          std::printf("aim bone cycle key bound to %s (0x%02X)\n",
                      KeyName(bound), bound);
        } else if (g_bindTarget == 5) {
          settings.radarZoomKey = bound;
          std::printf("radar zoom key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else if (g_bindTarget == 3) {
          settings.friendKey = bound;
          std::printf("friend key bound to %s (0x%02X)\n", KeyName(bound),
                      bound);
        } else {
          settings.aimKey = bound;
          std::printf("aim key bound to %s (0x%02X)\n", KeyName(bound), bound);
        }
        SaveConfig(settings);
      }
    }

    g_fpsBooster.Sync(pid, settings);
    g_fastTextMode =
        settings.fpsBoostEnabled && settings.fpsLowOverheadOverlay;

    static ULONGLONG camOrEntFailSinceMs = 0;
    static bool pendingLoadingReset = false;

    if (!ResolveCamera(live)) {
      g_silentAim.Restore();
      g_telekill.Reset(false);
      g_fastDrop.ResetMatch();
      live.valid = false;
      if (camOrEntFailSinceMs == 0)
        camOrEntFailSinceMs = now2;
      else if (now2 - camOrEntFailSinceMs >= 1500)
        pendingLoadingReset = true;
      if (now2 - g_lastDiag >= 1000) {
        g_lastDiag = now2;
        std::printf("diag: camera chain does not resolve\n");
      }
      // Always present a clean empty frame so DirectComposition never leaves
      // stale boxes stuck on screen during lobby/loading/death transitions.
      EntityList emptyEnts;
      RenderFrame(ov, settings, live, emptyEnts, width, height);
      Sleep(16);
      continue;
    }
    // Prefer the engine's own matrix. Rebuilding it only when the camera
    // object is unreachable keeps the overlay usable in a menu without ever
    // overriding a live, scoped projection with a guess.
    live.projFromEngine = ReadEngineProjection(live, live.proj);
    if (!live.projFromEngine)
      BuildProjection(live, width, height);

    const bool wantSkeletons = (settings.enabled && settings.drawSkeleton) ||
                               settings.aimbot ||
                               (settings.enabled && settings.silentAim);
    const bool wantVisModels =
        (settings.enabled && settings.threatAlert) ||
        (settings.aimbot && settings.aimPriority == 3) ||
        (settings.enabled && settings.silentAim &&
         (settings.silentAimVisOnly || settings.silentAimPriority == 3));
    float maxSkelDist = 10000.0f;
    if ((!settings.enabled || !settings.drawSkeleton ||
         settings.maxDistance > 0) &&
        (!settings.aimbot || settings.aimMaxDistance > 0) &&
        (!settings.enabled || !settings.silentAim ||
         settings.silentAimMaxDistance > 0)) {
      float cap = 0.0f;
      if (settings.enabled && settings.drawSkeleton && settings.maxDistance > 0)
        cap = (std::max)(cap, static_cast<float>(settings.maxDistance));
      if (settings.aimbot && settings.aimMaxDistance > 0)
        cap = (std::max)(cap, static_cast<float>(settings.aimMaxDistance));
      if (settings.enabled && settings.silentAim &&
          settings.silentAimMaxDistance > 0)
        cap =
            (std::max)(cap, static_cast<float>(settings.silentAimMaxDistance));
      if (cap > 0.0f)
        maxSkelDist = (std::min)(10000.0f, cap);
    }
    // FPS Boost now pays for itself in reads per frame, not in a shorter draw
    // distance. The distance cap is what left skeletons standing behind their
    // owners; the budget below costs the same without lying to the eye.
    const int skelBudget = rosesp_logic::ComputeSkelReadBudget(
        settings.fpsBoostEnabled, settings.fpsLowOverheadOverlay,
        (settings.aimbot && g_aimHeld > 0) ||
            (settings.enabled && settings.silentAim && g_silentAim.active),
        wantSkeletons ? static_cast<int>(entities.items.size()) : 0);

    const bool wantLoot = settings.enabled && settings.drawLoot;
    const bool wantWeapon = settings.enabled && settings.drawWeapon;
    if (!CollectEntities(entities, live, wantSkeletons, wantVisModels,
                         maxSkelDist, wantLoot, settings.lootMaxDistance,
                         wantWeapon, skelBudget)) {
      if (camOrEntFailSinceMs == 0)
        camOrEntFailSinceMs = now2;
      else if (now2 - camOrEntFailSinceMs >= 1500)
        pendingLoadingReset = true;
      if (now2 - g_lastDiag >= 1000) {
        g_lastDiag = now2;
        std::printf("diag: entity collection failed\n");
      }
      // Clear stale boxes from the swapchain whenever entity collection fails.
      live.valid = false;
      EntityList emptyEnts;
      RenderFrame(ov, settings, live, emptyEnts, width, height);
      Sleep(16);
      continue;
    }
    camOrEntFailSinceMs = 0;

    // Feed the classifier before anything reads it. It was defined but never
    // called once, which left g_tracks permanently empty, which made
    // IsCharacter always false, which fell through to the "no classifier
    // yet, draw everything" branch on every frame - a box on every crate in
    // the world, for the whole session.
    UpdateClassifier(entities, settings.localPlayerId);

    // Riders are resolved into the same list every consumer reads - boxes,
    // radar, aimbot, triggerbot, silent aim. Built here rather than inside
    // the render function, because a rider that exists only for drawing is
    // a rider the aim cannot target.
    ResolveRiders(entities, settings.localPlayerId);

    // Match transition reset: ROS Reborn reuses localPlayerId (1073741825)
    // across matches, so also key on localObjVa, clientApp, and loading gaps
    // so stale prop/loot/teammate caches from a previous match never hide
    // real players in the next match.
    {
      static uint32_t sweptFor = 0;
      static uint64_t sweptLocalObjVa = 0;
      static uint64_t sweptClientApp = 0;
      static ULONGLONG secondAt = 0;

      uint64_t curLocalObjVa = 0;
      if (settings.localPlayerId) {
        for (const auto &e : entities.items) {
          if (e.id == settings.localPlayerId && !e.synthetic) {
            curLocalObjVa = e.address;
            break;
          }
        }
      }

      if (rosesp_logic::ShouldResetMatchCaches(
              settings.localPlayerId, curLocalObjVa, entities.clientApp,
              sweptFor, sweptLocalObjVa, sweptClientApp, pendingLoadingReset)) {
        sweptFor = settings.localPlayerId;
        sweptLocalObjVa = curLocalObjVa;
        sweptClientApp = entities.clientApp;
        pendingLoadingReset = false;
        secondAt = now2 + 40000;
        if (!g_manualFriends.empty()) {
          std::printf("new match - %zu friend marks cleared\n",
                      g_manualFriends.size());
          g_manualFriends.clear();
        }
        g_autoTeamIds.clear();
        ResetSquadState();
        g_matchNicks.clear();
        g_pyDictCache.clear();
        g_skelCache.clear();
        g_tracks.clear();
        g_propIdCache.clear();
        ResetLootCaches();
        ResetLocalInventoryState();
        g_vehRiders.clear();
        g_fastDrop.ResetMatch();
        g_silentAim.ResetMatch();
        StartNameScan();
      } else if (secondAt && now2 > secondAt) {
        secondAt = 0;
        StartNameScan();
      }
    }

    bool localPresent = false;
    if (settings.localPlayerId) {
      for (const auto &e : entities.items) {
        if (e.id == settings.localPlayerId) {
          localPresent = true;
          break;
        }
      }
    }
    static ULONGLONG localMissingSince = 0;
    if (localPresent) {
      localMissingSince = 0;
    } else if (settings.localPlayerId && !entities.items.empty()) {
      if (localMissingSince == 0)
        localMissingSince = now2;
    }
    const bool allowRepick =
        !settings.localPlayerId || entities.items.empty() ||
        (localMissingSince != 0 && now2 - localMissingSince > 1000);
    if (entities.items.size() > 1 && !localPresent && allowRepick) {
      float best = 1e9f;
      uint32_t bestId = 0;
      for (const auto &e : entities.items) {
        if (e.distance >= best || e.distance > 120.0f)
          continue;
        if (e.synthetic)
          continue;
        if (!IsCharacter(e, 0))
          continue;
        auto it = g_tracks.find(e.id);
        if (it != g_tracks.end() && it->second.mounted)
          continue;
        best = e.distance;
        bestId = e.id;
      }
      settings.localPlayerId = bestId;
      localMissingSince = 0;
    }

    // Automatic team detection from the local entity's Python __dict__:
    // fixedBattleTeamMateIds + battleTeamEntIDs + clientTeammates (+ matching
    // nonzero battleGroundTeamID). Updates every entity immediately before aim
    // and rendering run.
    if (settings.localPlayerId) {
      std::unordered_set<uint32_t> detected;
      bool readTeamList = false;
      auto cit = g_pyDictCache.find(settings.localPlayerId);
      if (cit != g_pyDictCache.end() && PlausiblePointer(cit->second.tblVa)) {
        const auto &lc = cit->second;
        uint64_t valPtr = 0;
        if (lc.fixedTeamSlot < lc.tblCap &&
            ReadPyEntryPtr(lc.tblVa, lc.fixedTeamSlot, lc.fixedTeamKeyVa,
                           valPtr)) {
          ReadPyIntListIds(valPtr, detected);
          readTeamList = true;
        }
        if (lc.teamListSlot < lc.tblCap &&
            ReadPyEntryPtr(lc.tblVa, lc.teamListSlot, lc.teamListKeyVa,
                           valPtr)) {
          ReadPyIntListIds(valPtr, detected);
          readTeamList = true;
        }
        if (lc.clientTeamSlot < lc.tblCap &&
            ReadPyEntryPtr(lc.tblVa, lc.clientTeamSlot, lc.clientTeamKeyVa,
                           valPtr)) {
          ReadPyDictIntKeys(valPtr, detected);
          readTeamList = true;
        }
      }
      uint32_t localBgTeamId = 0;
      for (const auto &e : entities.items) {
        if (e.id == settings.localPlayerId) {
          localBgTeamId = e.bgTeamId;
          break;
        }
      }
      detected.erase(settings.localPlayerId);
      if (readTeamList)
        g_autoTeamIds.swap(detected);
      for (auto &e : entities.items) {
        if (e.id == settings.localPlayerId) {
          e.friendly = false;
          continue;
        }
        const uint32_t checkId =
            (e.synthetic && e.riderEntityId) ? e.riderEntityId : e.id;
        // Only trust exact battleGroundTeamID (> 100) for hiding teammates -
        // never fallback/discovered squad keys which can share small constants
        // across enemies and falsely hide real players!
        const bool sameBgTeam =
            (localBgTeamId > 100 && e.bgTeamId > 100 &&
             e.bgTeamId == localBgTeamId);
        e.friendly = IsFriendName(e.name) || IsManualFriend(checkId) ||
                     IsAutoTeammate(checkId) || sameBgTeam;
      }
    }

    // Persistent match-wide enemy squad tracking (Duo to Fireteam only;
    // automatically disabled in Solo matches):
    {
      if (settings.showSquads && settings.localPlayerId)
        DetectMatchTeamMode(settings.localPlayerId, now2);

      bool localHasTeamId = false;
      if (settings.localPlayerId) {
        for (const auto &e : entities.items) {
          if (e.id == settings.localPlayerId) {
            localHasTeamId = (e.teamId != 0 || e.teamToken != 0);
            break;
          }
        }
      }

      if (settings.showSquads &&
          (g_matchTeamSizeHint >= 2 || !g_autoTeamIds.empty() ||
           localHasTeamId)) {
        DiscoverRemoteSquadKey(entities, settings.localPlayerId, now2);
      }

      std::vector<rosesp_logic::SquadTrackInput> sqIn;
      sqIn.reserve(entities.items.size());
      std::unordered_set<uint32_t> seenMemberIds;
      seenMemberIds.reserve(entities.items.size() * 2);
      std::unordered_map<uint64_t, int> enemyTokenCounts;
      int nonzeroTeams = 0;
      bool anyMultiEnemyTeamSignal = false;

      for (auto &e : entities.items) {
        e.squadNumber = 0;
        e.squadSize = 0;
        if (e.isVehicle || e.isProp || e.friendly || e.staleGhost)
          continue;
        const uint32_t memberId =
            (e.synthetic && e.riderEntityId != 0) ? e.riderEntityId : e.id;
        if (memberId == 0)
          continue;
        if (e.synthetic && e.riderEntityId == 0)
          continue;
        if (settings.localPlayerId && memberId == settings.localPlayerId)
          continue;
        if (!IsCharacter(e, settings.localPlayerId))
          continue;
        if (!seenMemberIds.insert(memberId).second)
          continue;

        rosesp_logic::SquadTrackInput mi;
        mi.entityId = memberId;
        mi.teamToken = (e.teamToken != 0) ? e.teamToken
                                          : static_cast<uint64_t>(e.teamId);
        mi.vehicleEntId = e.vehicleEntId;
        if (e.synthetic && mi.vehicleEntId == 0)
          mi.vehicleEntId = e.id;
        if (mi.teamToken != 0) {
          ++nonzeroTeams;
          if (++enemyTokenCounts[mi.teamToken] >= 2)
            anyMultiEnemyTeamSignal = true;
        }

        std::memcpy(mi.pos, e.pos, sizeof(mi.pos));
        auto mo = g_motion.find(e.id);
        if (mo != g_motion.end()) {
          std::memcpy(mi.vel, mo->second.vel, sizeof(mi.vel));
          mi.speed = mo->second.speed;
        }
        mi.yaw = e.yaw;
        mi.pitch = e.pitch;
        mi.bodyHeight = (e.bodyHeight > 1.0f) ? e.bodyHeight : 20.0f;
        mi.deadInGame = e.deadInGame;
        mi.isHealing = e.isHealing;
        mi.hasGunOut =
            (e.heldWeaponKind == rosesp_logic::HeldWeaponKind::Gun) &&
            !e.isPutgun;
        mi.pose = e.pose;
        mi.lastHitMs = e.lastHitMs;

        if (!e.synthetic) {
          auto &rc = g_remoteMatesCache[memberId];
          rc.lastSeen = now2;
          if (rc.lastReadMs == 0 || now2 - rc.lastReadMs >= 600) {
            rc.lastReadMs = now2;
            rc.mateIds.clear();
            auto pc = g_pyDictCache.find(memberId);
            if (pc != g_pyDictCache.end() &&
                PlausiblePointer(pc->second.tblVa)) {
              const auto &c = pc->second;
              std::unordered_set<uint32_t> mates;
              uint64_t valPtr = 0;
              if (c.fixedTeamSlot < c.tblCap &&
                  ReadPyEntryPtr(c.tblVa, c.fixedTeamSlot, c.fixedTeamKeyVa,
                                 valPtr))
                ReadPyIntListIds(valPtr, mates);
              if (c.teamListSlot < c.tblCap &&
                  ReadPyEntryPtr(c.tblVa, c.teamListSlot, c.teamListKeyVa,
                                 valPtr))
                ReadPyIntListIds(valPtr, mates);
              if (c.clientTeamSlot < c.tblCap &&
                  ReadPyEntryPtr(c.tblVa, c.clientTeamSlot, c.clientTeamKeyVa,
                                 valPtr))
                ReadPyDictIntKeys(valPtr, mates);
              mates.erase(memberId);
              rc.mateIds.assign(mates.begin(), mates.end());
            }
          }
          mi.mateIds = rc.mateIds;
          if (!mi.mateIds.empty())
            anyMultiEnemyTeamSignal = true;
        }
        sqIn.push_back(std::move(mi));
      }

      g_squadMatchMode = rosesp_logic::ResolveSquadMatchMode(
          g_matchTeamSizeHint, g_autoTeamIds.size(), localHasTeamId,
          anyMultiEnemyTeamSignal);

      if (!sqIn.empty() &&
          g_squadMatchMode == rosesp_logic::SquadMatchMode::TeamMatch) {
        const auto assigned =
            g_squadTracker.Update(sqIn, now2, g_squadMatchMode);
        int groupedCount = 0;
        for (auto &e : entities.items) {
          if (e.isVehicle || e.isProp || e.friendly)
            continue;
          const uint32_t memberId =
              (e.synthetic && e.riderEntityId != 0) ? e.riderEntityId : e.id;
          auto it = assigned.find(memberId);
          if (it == assigned.end() || it->second.squadNumber <= 0)
            continue;
          e.squadNumber = it->second.squadNumber;
          e.squadSize = it->second.squadSize;
          ++groupedCount;
        }
        if (groupedCount > 0 && !g_squadDiagLogged) {
          g_squadDiagLogged = true;
          std::printf("[squad] grouped %d enemies across %zu squads "
                      "(auth=%zu inferred=%zu teamToken=%d mode=TeamMatch)\n",
                      groupedCount, g_squadTracker.ActiveSquadCount(),
                      g_squadTracker.AuthoritativeEdgeCount(),
                      g_squadTracker.InferredEdgeCount(), nonzeroTeams);
          std::fflush(stdout);
        }
      }
    }

    if (settings.enabled || (settings.aimbot && settings.aimPriority == 1) ||
        (settings.silentAim && settings.silentAimPriority == 1))
      UpdateEnemyHealthTracking(entities, settings);
    if (wantVisModels)
      UpdateThreatStates(entities, settings, live);

    // Re-sample camera AND sync fresh 12-byte entity positions tightly right
    // before aiming and rendering so view, projection, boxes, and skeletons
    // stay locked to the exact same game frame during fast turns and vehicles.
    if (ResolveCamera(live)) {
      live.projFromEngine = ReadEngineProjection(live, live.proj);
      if (!live.projFromEngine)
        BuildProjection(live, width, height);
      SyncFreshEntityPositions(entities, live);
    }

    const bool standaloneTkHeld =
        settings.enabled && settings.telekillEnabled &&
        !settings.telekillUseAimbot && settings.telekillKey != 0 &&
        IsBindKeyDown(settings.telekillKey);
    const bool tkNoFall =
        g_telekill.active || (now2 < g_telekill.noFallGraceUntilMs);
    g_fastDrop.Tick(settings, now2, tkNoFall);
    if (!standaloneTkHeld)
      UpdateAimbot(live, entities, settings, width, height);
    UpdateSilentAim(live, entities, settings, width, height, now2);
    UpdateTelekill(live, entities, settings, width, height, now2);
    g_noGrass.Tick(settings, now2);

    RenderFrame(ov, settings, live, entities, width, height);

    // F8 scene capture. The frame is presented by now, so the desktop holds
    // exactly the rects recorded inside that frame - image and numbers are the
    // same instant, which is the whole point of the file pair.
    if ((GetAsyncKeyState(kCaptureKey) & 0x8000) != 0) {
      const ULONGLONG capNow = GetTickCount64();
      if (capNow - g_lastCaptureMs >= kCaptureCooldownMs) {
        g_lastCaptureMs = capNow;
        CaptureScene(ov.hwnd, live, settings, width, height);
      }
    }

    // Run throttled deep Python dict scans AFTER presenting the frame so they
    // add zero latency between camera/entity sampling and overlay presentation.
    if ((settings.enabled && settings.drawLoot && settings.lootSmartEnabled) ||
        g_menuOpen) {
      UpdateLocalPlayerInventory(entities, settings.localPlayerId, now2);
    }

    // A heartbeat the launcher can read back. Without it a working run and
    // a run that resolved the camera but drew nothing look identical from
    // the outside, which is exactly the bug that hides for hours.
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastReport >= 1000) {
      g_lastReport = now;
      const float fovY =
          live.proj[5] > 1e-6f
              ? 2.0f * std::atan(1.0f / live.proj[5]) * 57.29577951f
              : 0.0f;
      std::printf("frame %dx%d  entities %zu  onscreen %d  local %u  proj %s  "
                  "fovY %.2f\n",
                  width, height, entities.items.size(), g_lastOnScreen,
                  settings.localPlayerId,
                  live.projFromEngine ? "engine" : "built",
                  static_cast<double>(fovY));

      if (settings.aimbot) {
        std::printf("aim key 0x%02X (%s) held %d  cand %d  hit %d  err %.1fpx  "
                    "sent %d  fails %d  guard %.2f  "
                    "gate ok %llu stall %llu skip %d  recenter %d\n",
                    settings.aimKey, KeyName(settings.aimKey), g_aimHeld,
                    g_aimCand, g_aimHit, static_cast<double>(g_aimErr),
                    g_aimSent, g_aimFails, static_cast<double>(g_aimGuard),
                    g_aimGate.accepts, g_aimGate.stalls, g_aimSkipped,
                    g_aimRecenter);
      }
      if (settings.silentAim) {
        std::printf("silent bound %d  active %d  cand %d  fov %.0fpx  "
                    "err %.1fpx  writes %llu  restores %llu\n",
                    g_silentAim.bound ? 1 : 0, g_silentAim.active ? 1 : 0,
                    g_silentAim.candCount,
                    static_cast<double>(settings.silentAimFov),
                    static_cast<double>(g_silentAim.targetErrPx),
                    static_cast<unsigned long long>(g_silentAim.writes),
                    static_cast<unsigned long long>(g_silentAim.restores));
      }

      {
        static ULONGLONG lastDump = 0;
        if (now - lastDump >= 500) {
          lastDump = now;
          if (!entities.items.empty()) {
            if (FILE *f = std::fopen(DumpPath().c_str(), "w")) {
              std::fprintf(f, "n=%zu local=%u\n", entities.items.size(),
                           settings.localPlayerId);
              for (const auto &e : entities.items) {
                auto it = g_tracks.find(e.id);
                const bool moved = it != g_tracks.end() && it->second.moved;
                const bool mounted = it != g_tracks.end() && it->second.mounted;
                std::fprintf(
                    f,
                    "%u  pos %10.2f %10.2f %10.2f  yaw %+.4f  h %5.2f  "
                    "d %7.1f  char %d  moved %d  mounted %d  "
                    "veh %d  prop %d  mate %d  model %s  name %s\n",
                    e.id, static_cast<double>(e.pos[0]),
                    static_cast<double>(e.pos[1]),
                    static_cast<double>(e.pos[2]), static_cast<double>(e.yaw),
                    static_cast<double>(e.bodyHeight),
                    static_cast<double>(e.distance),
                    LooksLikeCharacter(e) ? 1 : 0, moved ? 1 : 0,
                    mounted ? 1 : 0, e.isVehicle ? 1 : 0, e.isProp ? 1 : 0,
                    e.friendly ? 1 : 0, e.model.empty() ? "-" : e.model.c_str(),
                    e.name.empty() ? "-" : e.name.c_str());
              }
              std::fclose(f);
            }
          }
        }
      }

      {
        int yawNz = 0, movedN = 0, mountedN = 0, vehN = 0, propN = 0;
        int rideN = 0, synthN = 0, friendN = 0, skelN = 0, visN = 0;
        float nearestChar = -1.0f;
        for (const auto &e : entities.items) {
          if (e.hasSkeleton)
            ++skelN;
          if (e.inSight)
            ++visN;
          if (std::fabs(e.yaw) > 1e-4f)
            ++yawNz;
          if (e.isVehicle)
            ++vehN;
          if (e.isProp)
            ++propN;
          if (e.riding)
            ++rideN;
          if (e.synthetic)
            ++synthN;
          if (e.friendly)
            ++friendN;
          auto it = g_tracks.find(e.id);
          if (it != g_tracks.end()) {
            if (it->second.moved)
              ++movedN;
            if (it->second.mounted)
              ++mountedN;
          }
          if (e.id != settings.localPlayerId &&
              IsCharacter(e, settings.localPlayerId)) {
            if (nearestChar < 0.0f || e.distance < nearestChar)
              nearestChar = e.distance;
          }
        }
        std::printf(
            "class chars %d  skel %d  vis %d (pool %zu)  yawNonZero %d  moved "
            "%d  mounted %d  "
            "veh %d  prop %d  riding %d  synthetic %d  tracked %zu  "
            "names %zu  friends %d  "
            "nearestChar %.1fu (%.0fm)  range %d\n",
            g_characterCount, skelN, visN, g_visibleModels.size(), yawNz,
            movedN, mountedN, vehN, propN, rideN, synthN, g_tracks.size(),
            NameCount(), friendN, static_cast<double>(nearestChar),
            static_cast<double>(nearestChar * 0.1f), settings.aimMaxDistance);

        {
          // `near` is a Windows macro. It has bitten this file before.
          const Entity *closest = nullptr;
          for (const auto &e : entities.items) {
            if (e.id == settings.localPlayerId)
              continue;
            if (!IsCharacter(e, settings.localPlayerId))
              continue;
            if (!closest || e.distance < closest->distance)
              closest = &e;
          }
          if (closest) {
            auto it = g_motion.find(closest->id);
            if (it != g_motion.end()) {
              std::printf("motion id %u  dist %.0fu  speed %.1f  "
                          "amp %.2f  phase %.2f  yaw %+.2f\n",
                          closest->id, static_cast<double>(closest->distance),
                          static_cast<double>(it->second.speed),
                          static_cast<double>(it->second.amp),
                          static_cast<double>(it->second.phase),
                          static_cast<double>(closest->yaw));
            }
          }
        }
      }

      if (g_debugEntities) {
        for (const auto &e : entities.items) {
          auto it = g_tracks.find(e.id);
          const bool chr = IsCharacter(e, settings.localPlayerId);
          std::printf(
              "  ent %u  tag 0x%X  type %u  f5C 0x%X  f60 0x%X  "
              "%.0fm  yaw %+.4f  pitch %+.4f  spd %.1f  travel %.1f  "
              "%s%s%s\n",
              e.id, e.tag, e.type, e.flagA, e.flagB, e.distance * 0.1f, e.yaw,
              e.pitch, e.speed, it != g_tracks.end() ? it->second.travel : 0.0f,
              chr ? "CHAR" : "    ",
              (it != g_tracks.end() && it->second.moved) ? " MOVED" : "",
              (it != g_tracks.end() && it->second.mounted) ? " MOUNTED" : "");
        }
      }
    }
    static struct TimerPeriodGuard {
      TimerPeriodGuard() { timeBeginPeriod(1); }
      ~TimerPeriodGuard() { timeEndPeriod(1); }
    } timerPeriodGuard;
    static LARGE_INTEGER qpcFreq{};
    if (qpcFreq.QuadPart == 0)
      QueryPerformanceFrequency(&qpcFreq);
    static LARGE_INTEGER lastQpc{};
    if (lastQpc.QuadPart == 0)
      QueryPerformanceCounter(&lastQpc);

    if (!g_menuOpen && entities.items.size() <= 1) {
      Sleep(16);
      QueryPerformanceCounter(&lastQpc);
    } else {
      const int effCap = rosesp_logic::ComputeEffectiveOverlayFpsCap(
          settings.fpsBoostEnabled, settings.fpsOverlayCap, g_menuOpen,
          entities.items.size() <= 1);
      const bool useSpin = rosesp_logic::ShouldUseSpinWaitPacing(
          settings.fpsBoostEnabled, settings.fpsLowOverheadOverlay,
          (settings.aimbot && g_aimHeld > 0) ||
              (settings.enabled && settings.silentAim && g_silentAim.active));
      const double targetSec = 1.0 / static_cast<double>(effCap);
      LARGE_INTEGER nowQpc{};
      for (;;) {
        QueryPerformanceCounter(&nowQpc);
        const double elapsed =
            static_cast<double>(nowQpc.QuadPart - lastQpc.QuadPart) /
            static_cast<double>(qpcFreq.QuadPart);
        if (elapsed >= targetSec)
          break;
        const double remMs = (targetSec - elapsed) * 1000.0;
        if (!useSpin) {
          const DWORD sleepMs =
              (remMs >= 2.0) ? static_cast<DWORD>(remMs - 0.5) : 1u;
          Sleep(sleepMs);
          if (remMs < 1.5)
            break;
        } else if (remMs > 1.8) {
          Sleep(1);
        } else {
          SwitchToThread();
        }
      }
      lastQpc = nowQpc;
    }
  }

done:
  g_silentAim.Restore();
  g_telekill.Reset(false);
  g_noGrass.Restore();
  g_fastDrop.Shutdown();
  g_fpsBooster.Restore();
  DestroySurface(ov);
  if (ov.hwnd)
    DestroyWindow(ov.hwnd);
  if (g_proc)
    CloseHandle(g_proc);
  return 0;
}

void Usage() {
  std::printf(
      "ros esp - external overlay for ROS Legacy\n"
      "\n"
      "  rosep.exe [process] [--seconds N]\n"
      "\n"
      "  default process is ros64.exe. --seconds bounds the run, which is\n"
      "  what the scheduled-task launcher needs for a one-shot test.\n"
      "\n"
      "  F1    toggle the overlay\n"
      "  F2    characters / local player only\n"
      "  F3    hide the readout\n"
      "  F12   quit\n"
      "\n"
      "  --debug  log every classified character each second\n"
      "\n"
      "Needs elevation with SeDebugPrivilege. No driver, no injection.\n");
}

} // namespace

#ifdef ROS_REQUIRE_KEYAUTH
static std::string g_authSessionId;
static std::string g_authBaseUrl;
static std::atomic<bool> g_authStopHeartbeat{false};

void ApplyAuthMeta(const std::string &resp) {
  std::string holder;
  int64_t expiry = 0, serverTime = 0;
  keyauth::json::GetString(resp, "holder", holder);
  keyauth::json::GetInt64(resp, "expiry", expiry);
  keyauth::json::GetInt64(resp, "server_time", serverTime);
  std::lock_guard<std::mutex> lk(g_authMetaMtx);
  if (!holder.empty())
    g_authHolder = holder;
  if (expiry > 0)
    g_authExpiry = expiry;
  if (serverTime > 0)
    g_authSkew = serverTime - static_cast<int64_t>(std::time(nullptr));
}

void StartPayloadHeartbeatThread() {
  std::thread([]() {
    constexpr int kMaxHeartbeatTransportFails = 6;
    int transportFails = 0;
    while (!g_authStopHeartbeat.load()) {
      for (unsigned long ms = 0;
           ms < loader_cfg::kHeartbeatIntervalMs && !g_authStopHeartbeat.load();
           ms += 1000) {
        Sleep(1000);
      }
      if (g_authStopHeartbeat.load())
        break;
      const std::string form =
          "sessionid=" + keyauth::UrlEncode(g_authSessionId);
      std::string resp, err;
      if (!keyauth::HttpPostForm(g_authBaseUrl + "/api/check", form, resp, err,
                                 g_authSessionId)) {
        if (++transportFails >= kMaxHeartbeatTransportFails)
          ExitProcess(0);
        continue;
      }
      transportFails = 0;
      bool ok = false;
      if (!keyauth::json::GetBool(resp, "success", ok) || !ok) {
        ExitProcess(0);
      }
      ApplyAuthMeta(resp);
    }
  }).detach();
}

void LogoutPayloadSession() {
  g_authStopHeartbeat = true;
  if (g_authSessionId.empty() || g_authBaseUrl.empty())
    return;
  const std::string form = "sessionid=" + keyauth::UrlEncode(g_authSessionId);
  std::string resp, err;
  keyauth::HttpPostForm(g_authBaseUrl + "/api/logout", form, resp, err,
                        g_authSessionId);
  g_authSessionId.clear();
}

bool VerifyLoaderSessionPipe(uint64_t pipeHandleVal) {
  if (pipeHandleVal == 0)
    return false;
  HANDLE hPipe = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(pipeHandleVal));
  char buf[1024]{};
  DWORD total = 0;
  while (total < sizeof(buf) - 1) {
    DWORD got = 0;
    if (!ReadFile(hPipe, buf + total,
                  static_cast<DWORD>(sizeof(buf) - 1 - total), &got, nullptr) ||
        got == 0)
      break;
    total += got;
  }
  CloseHandle(hPipe);
  if (total == 0)
    return false;

  std::string sid, appName;
  std::string raw(buf, total);
  SecureZeroMemory(buf, sizeof(buf));
  size_t pos = 0;
  while (pos < raw.size()) {
    size_t nl = raw.find('\n', pos);
    if (nl == std::string::npos)
      nl = raw.size();
    std::string line = keyauth::TrimAscii(raw.substr(pos, nl - pos));
    pos = nl + 1;
    const size_t eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string k = line.substr(0, eq);
    const std::string v = line.substr(eq + 1);
    if (k == "sessionid")
      sid = v;
    else if (k == "name")
      appName = v;
  }
  if (sid.empty() || appName != loader_cfg::kAppName)
    return false;

  std::string base = loader_cfg::kApiBaseUrl;
  while (!base.empty() && base.back() == '/')
    base.pop_back();
  const std::string form = "sessionid=" + keyauth::UrlEncode(sid);
  std::string resp, err;
  if (!keyauth::HttpPostForm(base + "/api/check", form, resp, err, sid))
    return false;
  bool ok = false;
  if (!keyauth::json::GetBool(resp, "success", ok) || !ok)
    return false;

  g_authSessionId = sid;
  g_authBaseUrl = base;
  ApplyAuthMeta(resp);
  StartPayloadHeartbeatThread();
  return true;
}
#endif

int main(int argc, char **argv) {
  if (argc > 1 && (std::strcmp(argv[1], "-h") == 0 ||
                   std::strcmp(argv[1], "--help") == 0)) {
    Usage();
    return 0;
  }

  uint64_t authPipeHandle = 0;
  wchar_t name[64] = L"ros64.exe";
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
      g_runSeconds = std::atoi(argv[++i]);
      continue;
    }
    if (std::strcmp(argv[i], "--auth-pipe") == 0 && i + 1 < argc) {
      authPipeHandle = std::strtoull(argv[++i], nullptr, 10);
      continue;
    }
    if (std::strcmp(argv[i], "--force") == 0) {
      g_forceOverlay = true;
      continue;
    }
    if (std::strcmp(argv[i], "--debug") == 0) {
      g_debugEntities = true;
      continue;
    }
    MultiByteToWideChar(CP_ACP, 0, argv[i], -1, name, 64);
  }
#ifdef ROS_REQUIRE_KEYAUTH
  if (!VerifyLoaderSessionPipe(authPipeHandle))
    return 2;
  const int rc = Run(name);
  LogoutPayloadSession();
  return rc;
#else
  (void)authPipeHandle;
  return Run(name);
#endif
}
