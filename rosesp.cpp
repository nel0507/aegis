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

#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dwmapi.h>
#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

#include <d3d11.h>
#include <dxgi.h>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "nl_ui.hpp"
#include "updater.hpp"

#ifndef ROSESP_VERSION_STR
#define ROSESP_VERSION_STR "1.0.0"
#endif

#include "aegis_guard.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>

// The backend header leaves this declaration commented out on purpose, to keep
// <windows.h> out of it. The line below is the one it asks the caller to copy.
// It has to sit outside the anonymous namespace this file lives in, or the
// definition in the backend translation unit is a different, internal-linkage
// symbol and the call fails at link time.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                             WPARAM wParam, LPARAM lParam);

namespace {

// ---------------------------------------------------------------------------
// Offsets. Everything that depends on a specific game build lives here and
// nowhere else, so a patch means editing this block and nothing more.
// ---------------------------------------------------------------------------

// Active build RVAs (auto-selected on process attach for ROS Legacy and RoS Reloaded).
uint64_t kMainAppRva   = 0x31F53C0ULL;
uint64_t kRegistryRva  = 0x3202B70ULL;
const char* g_buildProfileName = "ROS Legacy";

constexpr uint64_t kMainAppClient     = 0x18;
constexpr uint64_t kClientEntityMap   = 0xFC0;
constexpr uint64_t kMapSentinel        = 0x08;
constexpr uint64_t kMapCount           = 0x10;
constexpr uint64_t kNodeNext           = 0x00;
constexpr uint64_t kNodeId             = 0x10;
constexpr uint64_t kNodeKey            = 0x18;
constexpr uint64_t kNodeSlot           = 0x20;
constexpr uint64_t kEntityShared       = 0x08;   // PyObject* ob_type (PyTypeObject*)
constexpr uint64_t kEntityPosition     = 0x1C;
constexpr uint64_t kEntityVelocity     = 0x28;
constexpr uint64_t kEntityYaw          = 0x44;
constexpr uint64_t kEntityPitch        = 0x48;
constexpr uint64_t kEntityType         = 0x50;
constexpr uint64_t kEntityFlagA        = 0x5C;
constexpr uint64_t kEntityFlagB        = 0x60;
constexpr uint64_t kEntityResource     = 0x10;   // -> archetype descriptor, holds the model name

// entity+0x1A4 is the character's own height in world units, live. A standing
// player reads 20, the same player crouched reads 14, so the box tracks posture
// without a slider and without a constant to re-guess per model.
constexpr uint64_t kEntityHeight       = 0x1A4;

// NeoX CPython 2.7 entity object layout (Win64, verified live on ros64.exe).
// Each entity in ClientApp's map is a PyObject (e.g. BattleGroundAvatar) whose
// instance __dict__ sits at +0x1B0 (secondary dict at +0x390) and carries the
// player's live display name under the "nickname" key.
constexpr uint64_t kPyObType           = 0x08;
constexpr uint64_t kPyTypeName         = 0x18;
constexpr uint64_t kPyStrSize          = 0x10;
constexpr uint64_t kPyStrData          = 0x20;
constexpr uint64_t kPyUnicodeLen       = 0x10;
constexpr uint64_t kPyUnicodePtr       = 0x18;
constexpr uint64_t kPyDictFill         = 0x10;
constexpr uint64_t kPyDictUsed         = 0x18;
constexpr uint64_t kPyDictMask         = 0x20;
constexpr uint64_t kPyDictTable        = 0x28;
constexpr uint64_t kEntityPyDict       = 0x1B0;
constexpr uint64_t kEntityPyDictAlt    = 0x390;

// The aim angles the engine actually uses are kEntityYaw / kEntityPitch above.
// The camera follows them, so writing them turns the character and the view
// together - which is the whole aimbot.

// Where the entity origin sits in the body. It is the ground contact point, not
// the middle: the local player's camera sits 18.8 units above it against a
// 20-unit body, which is eye level, and the terrain vertices under a standing
// player sit a fraction of a unit below it. The box therefore starts exactly at
// the origin and runs up by the entity's own height.
constexpr float kOriginFraction = 0.0f;

constexpr uint64_t kRegistrySpace     = 0x10;
constexpr uint64_t kSpaceCamera       = 0x900;
constexpr uint64_t kCameraFromSpace   = 0x18;
constexpr uint64_t kHolderFromCamera  = 0x38;
constexpr uint64_t kHolderEye         = 0xC8;
constexpr uint64_t kHolderBasis       = 0xE0;

// The render camera owns the projection it is actually drawing with. Chasing
// this instead of rebuilding it from a hard-coded 50 degrees is what makes
// scopes and zoom work: aiming down sights rewrites m[0] and m[5] every frame,
// and any box placed with the old value slides off the target.
constexpr uint64_t kCameraProjectionObj = 0x78;
constexpr uint64_t kProjectionMatrix    = 0x88;

// NeoX Python .data PyMethodDef / PyGetSetDef slots & PyTypeObjects (auto-selected per build).
uint64_t kRvaScreenToWorldMeth = 0x2D15CF8ULL;
uint64_t kRvaScreenToWorldFn   = 0x0358870ULL;
uint64_t kRvaHitByRayMeth      = 0x2DD0708ULL;
uint64_t kRvaHitByRayFn        = 0x08214F0ULL;
uint64_t kRvaSweepTestMeth     = 0x2DD06A8ULL;
uint64_t kRvaSweepTestFn       = 0x0821350ULL;
uint64_t kRvaModelHitByRayMeth = 0x2D20808ULL;
uint64_t kRvaModelHitByRayFn   = 0x035AA70ULL;
uint64_t kRvaHitModelsMeth     = 0x2D2E218ULL;
uint64_t kRvaHitModelsFn       = 0x0380D60ULL;
uint64_t kRvaHitModelsExMeth   = 0x2D2E238ULL;
uint64_t kRvaHitModelsExFn     = 0x0380D90ULL;
uint64_t kRvaPickRayMeth       = 0x2D2E1F8ULL;
uint64_t kRvaPickRayFn         = 0x0380D30ULL;
uint64_t kRvaCamWorldRotGet    = 0x2D30560ULL;
uint64_t kRvaCamWorldRotFn     = 0x038CD80ULL;
uint64_t kRvaCamWorldXfGet     = 0x2D30628ULL;
uint64_t kRvaCamWorldXfFn      = 0x038D640ULL;
uint64_t kRvaMath3dVecType     = 0x2DDFF50ULL;
uint64_t kRvaWorldCamType      = 0x2D15D70ULL;

// NeoX collision.character .data PyMethodDef / PyGetSetDef slots & C++ layout
// (auto-selected per build). Patching .data method/getset cells requires
// zero .text writes and drives the engine's own PhysX Character controller.
uint64_t kRvaCharSetWalkDirMeth   = 0x2DCE8C8ULL;
uint64_t kRvaCharSetWalkDirFn     = 0x08167C0ULL;
uint64_t kRvaCharSetVelIntMeth    = 0x2DCE908ULL;
uint64_t kRvaCharSetVelIntFn      = 0x08160C0ULL;
uint64_t kRvaCharSetFallSpeedMeth = 0x2DCE988ULL;
uint64_t kRvaCharSetFallSpeedFn   = 0x0816BE0ULL;
uint64_t kRvaCharSetGravityMeth   = 0x2DCEA48ULL;
uint64_t kRvaCharSetGravityFn     = 0x0817410ULL;
uint64_t kRvaCharSetVertVelSet    = 0x2DCEFB0ULL;
uint64_t kRvaCharSetVertVelFn     = 0x08174B0ULL;
uint64_t kRvaCharPyTypePtr        = 0x32B54B8ULL;

constexpr uint32_t kCharPyCppPtrOff         = 0x010u; // PyObject+0x10 -> C++ Character*
constexpr uint32_t kCharPosOff              = 0x030u; // float[3] world pos (10u = 1m)
constexpr uint32_t kCharFallSpeedValOff     = 0x070u; // uint32_t XOR-encoded positive fallSpeed
constexpr uint32_t kCharFallSpeedKeyOff     = 0x078u; // uint64_t* XOR key ptr
constexpr uint32_t kCharOnFallThreshOff     = 0x0A8u; // float m_onFallThreshold (negative)
constexpr uint32_t kCharGravityValOff       = 0x0B0u; // uint32_t XOR-encoded negative gravity
constexpr uint32_t kCharGravityKeyOff       = 0x0B8u; // uint64_t* XOR key ptr
constexpr uint32_t kCharOnTouchGroundCbOff  = 0x0D8u; // PyObject* m_onTouchGroundCallback
constexpr uint32_t kCharOnFallCbOff         = 0x0E8u; // PyObject* m_onFallCallback
constexpr uint32_t kCharOnGroundOff         = 0x10Au; // uint8_t onGround (0 = airborne)
constexpr uint32_t kCharImpactVVelOff       = 0x114u; // float m_impactVerticalVelocity
constexpr uint32_t kCharVertVelOff          = 0x118u; // float verticalVelocity (neg = down)
constexpr uint32_t kCharWalkDirXOff         = 0x13Cu; // float walkDirection.x (scaled *60)
constexpr uint32_t kCharWalkDirYOff         = 0x140u; // float walkDirection.y (scaled *60)
constexpr uint32_t kCharWalkDirZOff         = 0x144u; // float walkDirection.z (scaled *60)
uint64_t kRvaPyObjectCall         = 0x11F84B0ULL;
uint64_t kRvaPyCFunctionType      = 0x2E667A0ULL;

struct BuildProfile {
    const char* name;
    uint32_t    timeDateStamp;
    uint64_t    sizeOfImage;
    uint64_t    mainAppRva;
    uint64_t    registryRva;
    uint64_t    screenToWorldMeth;
    uint64_t    screenToWorldFn;
    uint64_t    hitByRayMeth;
    uint64_t    hitByRayFn;
    uint64_t    sweepTestMeth;
    uint64_t    sweepTestFn;
    uint64_t    modelHitByRayMeth;
    uint64_t    modelHitByRayFn;
    uint64_t    hitModelsMeth;
    uint64_t    hitModelsFn;
    uint64_t    hitModelsExMeth;
    uint64_t    hitModelsExFn;
    uint64_t    pickRayMeth;
    uint64_t    pickRayFn;
    uint64_t    camWorldRotGet;
    uint64_t    camWorldRotFn;
    uint64_t    camWorldXfGet;
    uint64_t    camWorldXfFn;
    uint64_t    math3dVecType;
    uint64_t    worldCamType;
    uint64_t    charSetWalkDirMeth;
    uint64_t    charSetWalkDirFn;
    uint64_t    charSetVelIntMeth;
    uint64_t    charSetVelIntFn;
    uint64_t    charSetFallSpeedMeth;
    uint64_t    charSetFallSpeedFn;
    uint64_t    charSetGravityMeth;
    uint64_t    charSetGravityFn;
    uint64_t    charSetVertVelSet;
    uint64_t    charSetVertVelFn;
    uint64_t    charPyTypePtr;
    uint64_t    pyObjectCall;
    uint64_t    pyCFunctionType;
};

constexpr BuildProfile kBuildProfiles[] = {
    {
        "ROS Legacy", 0x62386513u, 0x5AEA000ULL,
        0x31F53C0ULL, 0x3202B70ULL,
        0x2D15CF8ULL, 0x0358870ULL,
        0x2DD0708ULL, 0x08214F0ULL,
        0x2DD06A8ULL, 0x0821350ULL,
        0x2D20808ULL, 0x035AA70ULL,
        0x2D2E218ULL, 0x0380D60ULL,
        0x2D2E238ULL, 0x0380D90ULL,
        0x2D2E1F8ULL, 0x0380D30ULL,
        0x2D30560ULL, 0x038CD80ULL,
        0x2D30628ULL, 0x038D640ULL,
        0x2DDFF50ULL, 0x2D15D70ULL,
        0x2DCE8C8ULL, 0x08167C0ULL,
        0x2DCE908ULL, 0x08160C0ULL,
        0x2DCE988ULL, 0x0816BE0ULL,
        0x2DCEA48ULL, 0x0817410ULL,
        0x2DCEFB0ULL, 0x08174B0ULL,
        0x32B54B8ULL, 0x11F84B0ULL, 0x2E667A0ULL,
    },
    {
        "RoS Reloaded", 0x621E2F77u, 0x5DF6000ULL,
        0x33701A0ULL, 0x337D950ULL,
        0x2E90CF8ULL, 0x03588D0ULL,
        0x2F4B708ULL, 0x0821450ULL,
        0x2F4B6A8ULL, 0x08212B0ULL,
        0x2E9B808ULL, 0x035AAD0ULL,
        0x2EA9218ULL, 0x0380DC0ULL,
        0x2EA9238ULL, 0x0380DF0ULL,
        0x2EA91F8ULL, 0x0380D90ULL,
        0x2EAB560ULL, 0x038CDE0ULL,
        0x2EAB628ULL, 0x038D6A0ULL,
        0x2F5AF50ULL, 0x2E90D70ULL,
        0x2F498C8ULL, 0x0816720ULL,
        0x2F49908ULL, 0x0816020ULL,
        0x2F49988ULL, 0x0816B40ULL,
        0x2F49A48ULL, 0x0817370ULL,
        0x2F49FB0ULL, 0x0817410ULL,
        0x3430298ULL, 0x11F7B50ULL, 0x2FE1880ULL,
    },
};

void SyncBuildProfileHookTables();

// NeoX scene graph and skeletal mesh rig offsets (verified live on ros64.exe).
//   Scene          *(reg + 0x10)
//   MgrMap         *(scene + 0x8E0)    MSVC std::map<uint32_t, SpaceObjMgr*>
//   ModelMgr       MgrMap[4]           neox::world::ModelMgr
//   ModelSet       *(ModelMgr + 0x08)  MSVC std::set<Model*> RB-tree
//   ModelSkeletal  +0x038 SpaceNode*, +0x118 MeshSkelSegment* vec, +0x660 SkeletalAnim*
//   SpaceNode      +0x028 child vec (24B stride, child SpaceNode* at +0x08)
//                  +0x040 owner Model*, +0x148 worldMatrix[16] (row-vector C2W)
//   SkeletalAnim   +0x030 parent hierarchy[N][4] (parent index at +2)
//                  +0xCB0 SkelAnimsData** -> +0x170 boneCount, +0x210 char[N][32] names
//                  +0xCE0 float[N][16] live component-space 4x4 bone matrices
//   Socket         MeshData+0x1B0 Socket* vec; Socket+0x0C name, +0x58 localMatrix[16]*
constexpr uint64_t kSceneMgrMap          = 0x8E0;
constexpr uint32_t kMgrKeyModel          = 4;
constexpr uint64_t kModelMgrSetHead      = 0x08;
constexpr uint64_t kRbLeft               = 0x00;
constexpr uint64_t kRbParent             = 0x08;
constexpr uint64_t kRbRight              = 0x10;
constexpr uint64_t kRbIsNil              = 0x19;
constexpr uint64_t kRbKey                = 0x20;
constexpr uint64_t kRbVal                = 0x28;

constexpr uint64_t kModelSpaceNode       = 0x38;
constexpr uint64_t kModelVisibleFlagA    = 0xA4;
constexpr uint64_t kModelVisibleFlagB    = 0xA5;
constexpr uint64_t kModelSegmentsBegin   = 0x118;
constexpr uint64_t kModelLastRenderFrame = 0x25C;
constexpr uint64_t kModelSkeletalAnim    = 0x660;
constexpr uint64_t kSegmentMeshData      = 0x20;
constexpr uint64_t kMeshDataSocketsBegin = 0x1B0;
constexpr uint64_t kMeshDataSocketsEnd   = 0x1B8;
constexpr uint64_t kSocketName           = 0x0C;
constexpr uint64_t kSocketLocalMatrixPtr = 0x58;

constexpr uint64_t kSpaceNodeChildBegin  = 0x28;
constexpr uint64_t kSpaceNodeChildEnd    = 0x30;
constexpr uint64_t kSpaceNodeChildStride = 24;
constexpr uint64_t kSpaceNodeChildPtr    = 0x08;
constexpr uint64_t kSpaceNodeOwner       = 0x40;
constexpr uint64_t kSpaceNodeWorldMatrix = 0x148;

constexpr uint64_t kSkelAnimHierarchy    = 0x30;
constexpr uint64_t kSkelAnimDataVecBegin = 0xCB0;
constexpr uint64_t kSkelAnimBoneMatrices = 0xCE0;
constexpr uint64_t kSkelDataBoneCount    = 0x170;
constexpr uint64_t kSkelDataBoneNames    = 0x210;
constexpr uint32_t kMaxRigBones          = 256;

constexpr float kFovYDegrees = 50.0f;
constexpr float kNearPlane   = 5.0f;
constexpr float kFarPlane    = 100000.0f;

// Guard rails. The entity map is walked through a sentinel-terminated list
// that lives in the target's heap, so every hop is bounded and every pointer
// is range-checked before it is dereferenced.
constexpr int kMaxEntities = 4096;

// ---------------------------------------------------------------------------
// Memory access
// ---------------------------------------------------------------------------

HANDLE g_proc = nullptr;
bool   g_writeOk = false;      // handle carries PROCESS_VM_WRITE
bool   g_allowWrites = false;  // silent aim is on this frame
uint64_t g_base = 0;
uint64_t g_imageLo = 0;
uint64_t g_imageHi = 0;

bool ReadMem(uint64_t va, void* out, size_t len)
{
    if (!g_proc || !va)
        return false;
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(va), out, len, &got))
        return false;
    return got == len;
}

// Silent aim is the one feature in this program that writes to the game, and it
// writes exactly two floats: the local player's aim angles, for the length of a
// single click, restored immediately. Everything else reads.
//
// The gate is the feature switch, not the handle. Write rights are requested
// when the process is opened because a handle cannot be upgraded later, but this
// function refuses every write while silent aim is off - so a normal ESP run
// touches nothing, whatever rights the handle happens to carry.
bool WriteMem(uint64_t va, const void* src, size_t len)
{
    if (!g_proc || !g_writeOk || !g_allowWrites || !va)
        return false;
    SIZE_T put = 0;
    if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), src, len, &put))
        return false;
    return put == len;
}

template <typename T>
bool Read(uint64_t va, T& out)
{
    return ReadMem(va, &out, sizeof(T));
}

// A pointer that survives the range check is either inside the module image or
// somewhere in the process heap. Both are above 0x10000 and below the user
// address limit; anything else is corruption or a stale node.
// Set by --seconds; zero means run until the game exits or F12 is pressed.
int g_runSeconds = 0;

// --force means "start and stay up even without the game": it tolerates a
// failed SeDebugPrivilege and keeps the process alive in standby waiting for
// the game to appear. It is what launch.ps1 passes on every relaunch.
bool g_forceStart = false;

// --pin is the separate, deliberate "paint over every window" switch, for a
// verification run where a screenshot has to show the boxes while another
// window owns the foreground. It used to be the same flag as --force, which
// meant every launch silently disabled the foreground gate.
bool g_pinOverlay = false;

// --debug prints one line per classified character each second, so a wrong box
// can be traced back to the id, tag and signal that put it on the screen.
bool g_debugEntities = false;

// --teamsnap writes the raw record of every character twice, eight seconds
// apart, so a team field can be found by diffing instead of by guessing.
bool g_teamSnap = false;

// Heartbeat state: how many boxes went to the screen last frame, and when the
// last report line was written.
int g_lastOnScreen = 0;
ULONGLONG g_lastReport = 0;
ULONGLONG g_lastDiag = 0;

// ---------------------------------------------------------------------------
// Frame cost meter
// ---------------------------------------------------------------------------
// Most of this process's CPU goes into ReadProcessMemory pointer walks, so
// "the overlay feels heavy" has to be split per stage or every optimisation is
// a guess. Six QPC reads and one print a second cost less than the printf.
enum PerfSlot : int {
    PERF_ENT = 0,   // camera resolve + entity collection
    PERF_SKEL,      // scene skeleton walk
    PERF_RIDE,      // rider / seat resolution
    PERF_TICK,      // silent aim + aimbot + render + present
    PERF_TOTAL,     // whole frame body
    PERF_SLOT_COUNT
};

double g_perfAcc[PERF_SLOT_COUNT]{};
double g_perfMax[PERF_SLOT_COUNT]{};
int    g_perfFrames = 0;
double g_perfWinStart = 0.0;
double g_perfCpuStart = 0.0;
double g_qpcInvFreq = 0.0;

inline double QpcSec()
{
    if (g_qpcInvFreq <= 0.0) {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        g_qpcInvFreq = f.QuadPart > 0 ? 1.0 / static_cast<double>(f.QuadPart) : 1e-7;
    }
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * g_qpcInvFreq;
}

inline void PerfAddSlot(int slot, double sec)
{
    g_perfAcc[slot] += sec;
    if (sec > g_perfMax[slot])
        g_perfMax[slot] = sec;
}

// Kernel + user time of this process, in seconds. GetProcessTimes is cheap and
// reports 100 ns units, which is finer than the one-second window it feeds.
double ProcessCpuSeconds()
{
    FILETIME created{}, exited{}, kern{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kern, &user))
        return 0.0;
    auto ft = [](const FILETIME& t) {
        ULARGE_INTEGER v{};
        v.LowPart = t.dwLowDateTime;
        v.HighPart = t.dwHighDateTime;
        return static_cast<double>(v.QuadPart) * 1e-7;
    };
    return ft(kern) + ft(user);
}

bool PlausiblePointer(uint64_t p)
{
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
uint64_t DeobfuscatePointer(uint64_t v, uint64_t key)
{
    const uint64_t doubled = ~v << 1;
    const uint64_t mixed   = ((doubled ^ (v >> 1)) & 0x5555555555555555ull) ^ doubled;
    return mixed ^ key;
}

// ---------------------------------------------------------------------------
// Process setup
// ---------------------------------------------------------------------------

bool EnableDebugPrivilege()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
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
    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(token);
    return ok && err == ERROR_SUCCESS;
}

char g_modBaseDiag[160] = "";

std::vector<DWORD> FindProcessIds(const wchar_t* name)
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0 && pe.cntThreads > 0) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

DWORD FindProcessId(const wchar_t* name)
{
    auto pids = FindProcessIds(name);
    return pids.empty() ? 0 : pids.front();
}

bool ValidatePeImageAt(uint64_t addr, uint64_t* sizeOut)
{
    if (!g_proc || addr < 0x10000ull)
        return false;
    uint16_t mz = 0;
    uint32_t e_lfanew = 0;
    uint32_t peSig = 0;
    uint32_t sizeOfImage = 0;
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr), &mz, sizeof(mz), &got) ||
        got != sizeof(mz) || mz != 0x5A4D)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + 0x3C), &e_lfanew, sizeof(e_lfanew), &got) ||
        got != sizeof(e_lfanew) || e_lfanew < 0x40 || e_lfanew > 0x1000)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + e_lfanew), &peSig, sizeof(peSig), &got) ||
        got != sizeof(peSig) || peSig != 0x00004550)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + e_lfanew + 0x50), &sizeOfImage, sizeof(sizeOfImage), &got) ||
        got != sizeof(sizeOfImage) || sizeOfImage < 0x10000)
        return false;
    if (sizeOut)
        *sizeOut = sizeOfImage;
    return true;
}

uint64_t ModuleBase(DWORD pid, const wchar_t* name, uint64_t* sizeOut)
{
    uint64_t base = 0;
    DWORD thErr = 0, psapiErr = 0, pebRpmErr = 0, directErr = 0;
    LONG ntStatus = 0;
    int vqImages = 0;

    // 1) Try Toolhelp first (with brief retries for ERROR_BAD_LENGTH / ERROR_PARTIAL_COPY on Win10).
    for (int attempt = 0; attempt < 3 && !base; ++attempt) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap == INVALID_HANDLE_VALUE) {
            thErr = GetLastError();
            Sleep(10);
            continue;
        }
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me)) {
            do {
                if (_wcsicmp(me.szModule, name) == 0) {
                    base = reinterpret_cast<uint64_t>(me.modBaseAddr);
                    if (sizeOut)
                        *sizeOut = me.modBaseSize;
                    break;
                }
            } while (Module32NextW(snap, &me));
        } else {
            thErr = GetLastError();
        }
        CloseHandle(snap);
    }

    // 2) Fallback via PSAPI EnumProcessModulesEx (1024 slots; falls back to mods[0] if name lookup fails).
    if (!base && g_proc) {
        HMODULE mods[1024]{};
        DWORD needed = 0;
        if (EnumProcessModulesEx(g_proc, mods, sizeof(mods), &needed, LIST_MODULES_64BIT)) {
            const DWORD count = (std::min)(static_cast<DWORD>(sizeof(mods) / sizeof(mods[0])),
                                           needed / static_cast<DWORD>(sizeof(HMODULE)));
            for (DWORD i = 0; i < count; ++i) {
                wchar_t modName[MAX_PATH]{};
                if (GetModuleBaseNameW(g_proc, mods[i], modName, MAX_PATH) &&
                    _wcsicmp(modName, name) == 0) {
                    MODULEINFO mi{};
                    if (GetModuleInformation(g_proc, mods[i], &mi, sizeof(mi))) {
                        base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                        if (sizeOut)
                            *sizeOut = mi.SizeOfImage;
                    } else {
                        base = reinterpret_cast<uint64_t>(mods[i]);
                    }
                    break;
                }
            }
            if (!base && count > 0 && mods[0]) {
                MODULEINFO mi{};
                if (GetModuleInformation(g_proc, mods[0], &mi, sizeof(mi))) {
                    base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                    if (sizeOut)
                        *sizeOut = mi.SizeOfImage;
                } else {
                    base = reinterpret_cast<uint64_t>(mods[0]);
                    if (sizeOut) {
                        uint64_t peSz = 0;
                        *sizeOut = ValidatePeImageAt(base, &peSz) ? peSz : 0x6000000ull;
                    }
                }
            }
        } else {
            psapiErr = GetLastError();
        }
    }

    // 3) Fallback: PEB->ImageBaseAddress via NtQueryInformationProcess.
    if (!base && g_proc) {
        using FnNtQueryInfo = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
        auto nt = reinterpret_cast<FnNtQueryInfo>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
        if (nt) {
            struct PebBasicInfo {
                PVOID Reserved1;
                PVOID PebBaseAddress;
                PVOID Reserved2[2];
                ULONG_PTR UniqueProcessId;
                PVOID Reserved3;
            } pbi{};
            ntStatus = nt(g_proc, 0, &pbi, sizeof(pbi), nullptr);
            if (ntStatus >= 0 && pbi.PebBaseAddress) {
                uint64_t imgBase = 0;
                SIZE_T got = 0;
                const auto pebImgAddr = reinterpret_cast<LPCVOID>(
                    reinterpret_cast<uintptr_t>(pbi.PebBaseAddress) + 0x10);
                if (ReadProcessMemory(g_proc, pebImgAddr, &imgBase, sizeof(imgBase), &got) &&
                    got == sizeof(imgBase) && imgBase >= 0x10000ull) {
                    base = imgBase;
                    if (sizeOut) {
                        uint64_t peSz = 0;
                        *sizeOut = ValidatePeImageAt(base, &peSz) ? peSz : 0x6000000ull;
                    }
                } else {
                    pebRpmErr = GetLastError();
                }
            }
        }
    }

    // 4) Fallback: direct preferred base (0x140000000) PE header probe.
    if (!base && g_proc) {
        uint64_t peSz = 0;
        if (ValidatePeImageAt(0x140000000ull, &peSz) && peSz >= 0x1000000ull) {
            base = 0x140000000ull;
            if (sizeOut) *sizeOut = peSz;
        } else {
            directErr = GetLastError();
        }
    }

    // 5) Fallback: VirtualQueryEx scan for MEM_IMAGE matching target filename or >48 MB PE image.
    if (!base && g_proc) {
        uintptr_t cursor = 0x10000;
        MEMORY_BASIC_INFORMATION mbi{};
        while (cursor < 0x00007FFFFFFFFFFFull &&
               VirtualQueryEx(g_proc, reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) == sizeof(mbi)) {
            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE && mbi.AllocationBase == mbi.BaseAddress) {
                ++vqImages;
                const uint64_t cand = reinterpret_cast<uint64_t>(mbi.BaseAddress);
                wchar_t mappedPath[MAX_PATH]{};
                bool nameMatch = false;
                if (GetMappedFileNameW(g_proc, mbi.BaseAddress, mappedPath, MAX_PATH) > 0) {
                    const wchar_t* slash = std::wcsrchr(mappedPath, L'\\');
                    const wchar_t* fileOnly = slash ? (slash + 1) : mappedPath;
                    if (_wcsicmp(fileOnly, name) == 0)
                        nameMatch = true;
                }
                uint64_t peSz = 0;
                if (nameMatch) {
                    base = cand;
                    if (sizeOut)
                        *sizeOut = ValidatePeImageAt(cand, &peSz) ? peSz : 0x6000000ull;
                    break;
                }
                if (ValidatePeImageAt(cand, &peSz) && peSz >= 0x3000000ull) {
                    base = cand;
                    if (sizeOut) *sizeOut = peSz;
                    break;
                }
            }
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (next <= cursor) break;
            cursor = next;
        }
    }

    if (!base) {
        std::snprintf(g_modBaseDiag, sizeof(g_modBaseDiag),
                      "th=%lu psapi=%lu nt=0x%lX pebRpm=%lu dir=%lu vqImg=%d",
                      static_cast<unsigned long>(thErr),
                      static_cast<unsigned long>(psapiErr),
                      static_cast<unsigned long>(ntStatus),
                      static_cast<unsigned long>(pebRpmErr),
                      static_cast<unsigned long>(directErr),
                      vqImages);
    }
    return base;
}

// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------

struct Camera {
    float eye[3]{};
    float basis[9]{};     // right, up, forward, each three floats
    float view[16]{};     // row-vector world -> view
    float proj[16]{};
    uint64_t holder = 0;             // camera+0x38, live SpaceNode resolved each tick
    uint64_t cameraObj = 0;          // live camera object (B)
    uint64_t projectionObject = 0;   // camera+0x78, owns the live projection
    bool projFromEngine = false;
    bool valid = false;
};

// Row-vector convention: v_view[c] = sum over r of v[r] * m[r * 4 + c].
// The basis vector for output axis c therefore belongs in COLUMN c. Writing
// the triple into the rows instead transposes the camera, which still produces
// a coherent-looking scene but puts everything in the wrong place.
void BuildView(Camera& cam)
{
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

void BuildProjection(Camera& cam, int width, int height)
{
    const float fov = kFovYDegrees * 3.14159265358979f / 180.0f;
    const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height)
                                    : 16.0f / 9.0f;
    const float ph = 1.0f / std::tan(fov * 0.5f);
    const float pw = ph / aspect;

    std::memset(cam.proj, 0, sizeof(cam.proj));
    cam.proj[0]  = pw;
    cam.proj[5]  = ph;
    cam.proj[10] = kFarPlane / (kFarPlane - kNearPlane);
    cam.proj[11] = 1.0f;
    cam.proj[14] = -kNearPlane * kFarPlane / (kFarPlane - kNearPlane);
}

bool ReadEngineProjection(const Camera& cam, float out[16])
{
    if (!cam.projectionObject)
        return false;
    if (!ReadMem(cam.projectionObject + kProjectionMatrix, out, sizeof(float) * 16))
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

bool ResolveCamera(Camera& cam)
{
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
    cam.holder = holder;
    cam.cameraObj = camera;

    uint64_t projectionObject = 0;
    if (Read(camera + kCameraProjectionObj, projectionObject) &&
        PlausiblePointer(projectionObject))
        cam.projectionObject = projectionObject;

    uint8_t holderCamBuf[0x3C]{};
    if (!ReadMem(holder + kHolderEye, holderCamBuf, sizeof(holderCamBuf)))
        return false;
    std::memcpy(cam.eye, holderCamBuf + 0x00, sizeof(cam.eye));
    std::memcpy(cam.basis, holderCamBuf + (kHolderBasis - kHolderEye), sizeof(cam.basis));

    for (int i = 0; i < 9; ++i) {
        if (!std::isfinite(cam.basis[i]) || std::fabs(cam.basis[i]) > 4.0f)
            return false;
    }

    // A basis that is not orthonormal means the object is mid-update or the
    // offset has shifted under a patch. Refusing here is better than drawing
    // boxes from a half-written transform.
    const float rr = cam.basis[0] * cam.basis[0] + cam.basis[1] * cam.basis[1] +
                     cam.basis[2] * cam.basis[2];
    const float uu = cam.basis[3] * cam.basis[3] + cam.basis[4] * cam.basis[4] +
                     cam.basis[5] * cam.basis[5];
    const float ff = cam.basis[6] * cam.basis[6] + cam.basis[7] * cam.basis[7] +
                     cam.basis[8] * cam.basis[8];
    if (std::fabs(rr - 1.0f) > 0.05f || std::fabs(uu - 1.0f) > 0.05f ||
        std::fabs(ff - 1.0f) > 0.05f)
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

ScreenPoint WorldToScreen(const Camera& cam, const float world[3])
{
    ScreenPoint sp;
    const float v[4] = { world[0], world[1], world[2], 1.0f };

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

    // Projects a world-space joint into viewport pixel space and clips behind-camera
    // or offscreen coordinates. Returns false if the joint must not be drawn.
    bool WorldToScreenClipped(const Camera& cam, const float world[3],
                            int width, int height, ImVec2& out)
    {
        if (!std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2]))
            return false;
        const ScreenPoint sp = WorldToScreen(cam, world);
        if (sp.behind || !std::isfinite(sp.x) || !std::isfinite(sp.y))
            return false;
        const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
        const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
        if (!std::isfinite(sx) || !std::isfinite(sy))
            return false;
        if (sx < 0.0f || sx > static_cast<float>(width) ||
            sy < 0.0f || sy > static_cast<float>(height))
            return false;
        out = ImVec2(sx, sy);
        return true;
}

// ---------------------------------------------------------------------------
// Skeletal Rig Overlay
//
// Reads live animated bone transforms from NeoX's neox::world::ModelSkeletal
// via Scene -> ModelMgr -> SkeletalAnim -> bone matrix palette (+0xCE0) and
// applies each mesh's live SpaceNode component-to-world matrix (+0x148) every
// frame. Bone names and indices are resolved dynamically per SkelAnimsData
// asset so both 68-bone female rigs and 59-bone male rigs bind cleanly.
// Transforms are never cached across frames.
// ---------------------------------------------------------------------------

enum BoneId : int {
    BONE_PELVIS = 0,
    BONE_SPINEROOT,
    BONE_SPINE,
    BONE_SPINE1,
    BONE_SPINE2,
    BONE_NECK,
    BONE_HEAD,
    BONE_L_CLAVICLE,
    BONE_L_SHOULDER,
    BONE_L_ELBOW,
    BONE_L_WRIST,
    BONE_R_CLAVICLE,
    BONE_R_SHOULDER,
    BONE_R_ELBOW,
    BONE_R_WRIST,
    BONE_L_HIP,
    BONE_L_KNEE,
    BONE_L_ANKLE,
    BONE_L_TOE,
    BONE_R_HIP,
    BONE_R_KNEE,
    BONE_R_ANKLE,
    BONE_R_TOE,
    BONE_WEAPON_ROOT,
    BONE_COUNT
};

struct BoneNameSpec {
    BoneId id;
    const char* primary;
    const char* fallback;
};

constexpr BoneNameSpec kBoneNameTable[BONE_COUNT] = {
    { BONE_PELVIS,      "biped pelvis",     nullptr },
    { BONE_SPINEROOT,   "biped spineroot",  "biped" },
    { BONE_SPINE,       "biped spine",      nullptr },
    { BONE_SPINE1,      "biped spine1",     nullptr },
    { BONE_SPINE2,      "biped spine2",     nullptr },
    { BONE_NECK,        "biped neck",       nullptr },
    { BONE_HEAD,        "biped head",       nullptr },
    { BONE_L_CLAVICLE,  "biped l clavicle", nullptr },
    { BONE_L_SHOULDER,  "biped l upperarm", nullptr },
    { BONE_L_ELBOW,     "biped l forearm",  nullptr },
    { BONE_L_WRIST,     "biped l hand",     nullptr },
    { BONE_R_CLAVICLE,  "biped r clavicle", nullptr },
    { BONE_R_SHOULDER,  "biped r upperarm", nullptr },
    { BONE_R_ELBOW,     "biped r forearm",  nullptr },
    { BONE_R_WRIST,     "biped r hand",     nullptr },
    { BONE_L_HIP,       "biped l thigh",    nullptr },
    { BONE_L_KNEE,      "biped l calf",     nullptr },
    { BONE_L_ANKLE,     "biped l foot",     nullptr },
    { BONE_L_TOE,       "biped l toe0",     nullptr },
    { BONE_R_HIP,       "biped r thigh",    nullptr },
    { BONE_R_KNEE,      "biped r calf",     nullptr },
    { BONE_R_ANKLE,     "biped r foot",     nullptr },
    { BONE_R_TOE,       "biped r toe0",     nullptr },
    { BONE_WEAPON_ROOT, "b_weapon_root",    nullptr },
};

struct RawBonePair {
    int16_t parent = -1;
    int16_t child = -1;
    bool allowOriginChild = false;
};

struct RigTopology {
    uint32_t boneCount = 0;
    int16_t index[BONE_COUNT]{};
    int16_t parentOf[kMaxRigBones]{};
    bool hasHierarchy = false;
    std::vector<RawBonePair> drawPairs;
    bool isHumanoid = false;
};

struct MuzzleSocketInfo {
    bool hasMuzzle = false;
    float localPos[3]{};
};

struct FrameSkeleton {
    uint64_t model = 0;
    uint64_t spaceNode = 0;
    uint64_t skelAnim = 0;
    uint64_t skelAnimsData = 0;
    float worldMatrix[16]{};
    float origin[3]{};
    uint8_t visA4 = 0;
    uint8_t visA5 = 0;
    uint32_t lastRenderFrame = 0;
    bool matched = false;
};

struct FrameVehicleModel {
    uint64_t model = 0;
    uint64_t spaceNode = 0;
    float worldMatrix[16]{};
    float origin[3]{};
    bool matched = false;
};

struct SkeletonSegment {
    float a[3]{};
    float b[3]{};
};

struct LiveSkeletonPose {
    SkeletonSegment segments[32]{};
    int segmentCount = 0;
    float headPos[3]{};
    float headTop[3]{};
    bool hasHead = false;
    bool hasHeadTop = false;
    float pelvisPos[3]{};
    bool hasPelvis = false;
    float footLPos[3]{};
    bool hasFootL = false;
    float footRPos[3]{};
    bool hasFootR = false;
    float wristR[3]{};
    bool hasWristR = false;
    float weaponGrip[3]{};
    bool hasWeaponGrip = false;
    float weaponMuzzle[3]{};
    bool hasWeaponMuzzle = false;
};

// Asset-only topology lookups (never store bone transforms) + per-frame list.
// All cleared in ShutdownSkeletonState on overlay teardown and match change.
uint64_t g_modelSkeletalVt = 0;
std::unordered_set<uint64_t> g_nonSkeletalVts;
std::unordered_map<uint64_t, RigTopology> g_rigTopologyCache;
std::unordered_map<uint64_t, MuzzleSocketInfo> g_weaponMuzzleCache;
std::vector<FrameSkeleton> g_frameSkeletons;
std::vector<FrameVehicleModel> g_frameVehicleModels;
std::unordered_map<uint32_t, uint64_t> g_vehSpaceNodeCache;
uint32_t g_sceneMaxRenderFrame = 0;
int g_lastSkelNodes = 0;
int g_lastSkelModels = 0;
int g_lastSkelDrawn = 0;
int g_lastSkelVisPass = 0;
bool   g_aimToggled = false;
bool   g_aimKeyPrev = false;
float  g_aimResX = 0.0f;
float  g_aimResY = 0.0f;
double g_aimLastSec = 0.0;
uint32_t g_aimLastTargetId = 0;
uint32_t g_aimLockedId = 0;
double g_aimSwitchUntilSec = 0.0;
float  g_aimFilteredYaw = 0.0f;
float  g_aimFilteredPitch = 0.0f;
float  g_aimPrevStepYaw = 0.0f;
float  g_aimPrevStepPitch = 0.0f;
bool   g_aimFilterPrimed = false;
float  g_aimWorldPos[3] = { 0.0f, 0.0f, 0.0f };
bool   g_aimWorldPrimed = false;
double g_aimLockGraceUntilSec = 0.0;
float  g_rcsFilteredYaw = 0.0f;
float  g_rcsFilteredPitch = 0.0f;
// Closed-loop per-axis mouse gain trim (SendInput mode only). pxPerDeg comes
// from the projection matrix, which assumes 1 count = 1 screen px; the game's
// real sensitivity is a guess on top of that. Too high and every tick passes
// the bone (push, overshoot, push back - the crosshair climbing off the enemy
// while the key is held); too low and it creeps and stalls short of him. The
// camera reports the result next tick, so each axis judges its last push by
// what happened to its own error and shrinks/grows its counts accordingly.
// Trim is a property of the game, not the target: it survives target switches
// and key releases, and resets only when aimGain itself changes.
float  g_aimTrimYaw = 1.0f;
float  g_aimTrimPitch = 1.0f;
float  g_aimTrimSeed = 0.0f;         // aimGain value the trim was learned against
float  g_aimLastDeltaYawDeg = 0.0f;    // raw axis delta when the last step went out
float  g_aimLastDeltaPitchDeg = 0.0f;
int    g_aimPushYaw = 0;             // sign of angular step sent last tick, per axis
int    g_aimPushPitch = 0;
float  g_hipfireVfov = kFovYDegrees;
char   g_cameraFovStatus[96] = "idle (default ~50 deg)";

// Ray-redirect targeting runtime telemetry & lock state.
//
// One bit per patchable PyMethodDef slot. The host mirror is what teardown and
// the 2 s re-verify pass work from: a slot is only restored when it still
// carries the stub we wrote, so a value the game replaced after us is never
// clobbered on the way out.
enum : uint32_t {
    kSilentSlotS2w    = 1u << 0,
    kSilentSlotHbr    = 1u << 1,
    kSilentSlotSwp    = 1u << 2,
    kSilentSlotMhbr   = 1u << 3,
    kSilentSlotMray   = 1u << 4,
    kSilentSlotMrayEx = 1u << 5,
    kSilentSlotPick   = 1u << 6,
    kSilentSlotRayAll = kSilentSlotHbr | kSilentSlotSwp | kSilentSlotMhbr |
                        kSilentSlotMray | kSilentSlotMrayEx | kSilentSlotPick,
};

char     g_silentStatus[128] = "idle";
bool     g_silentLockedValid = false;
bool     g_silentArmed = false;
uint32_t g_silentLockedId = 0;
float    g_silentLockedPos[3] = { 0.0f, 0.0f, 0.0f };
float    g_silentLockedConeDeg = 0.0f;
float    g_silentLockedDistM = 0.0f;
uint32_t g_silentS2wCalls = 0;
uint32_t g_silentS2wRedirs = 0;
uint32_t g_silentHbrCalls = 0;
uint32_t g_silentHbrRedirs = 0;
uint32_t g_silentHbrShortSkip = 0;
uint32_t g_silentHbrDotSkip = 0;
uint32_t g_silentSwpCalls = 0;
uint32_t g_silentSwpRedirs = 0;
uint32_t g_silentMhbrCalls = 0;
uint32_t g_silentMhbrRedirs = 0;
uint32_t g_silentMrayCalls = 0;
uint32_t g_silentMrayRedirs = 0;
uint32_t g_silentMrayExCalls = 0;
uint32_t g_silentMrayExRedirs = 0;
uint32_t g_silentPickCalls = 0;
uint32_t g_silentPickRedirs = 0;
float    g_silentLastS2wP0[3] = { 0.0f, 0.0f, 0.0f };
float    g_silentLastS2wDir[3] = { 0.0f, 0.0f, 0.0f };
float    g_silentLastHbrStart[3] = { 0.0f, 0.0f, 0.0f };
float    g_silentLastHbrLen = 0.0f;
uint32_t g_silentHookMask = 0;          // patched slots, mirrored for the panel
float    g_silentDotS2w = -1.0f;        // engine screen ray vs camera forward, -1 = unknown
uint8_t  g_silentAimSrc = 0;            // 0 body, 1 held pose, 2 live rig (diagnostic)
float    g_silentAimLeadM = 0.0f;       // lead applied to the published point, metres
bool     g_silentReinstallRequest = false;

// One-time fallback log gates (prevent per-frame log spam on unknown rigs/builds).
bool   g_loggedHeadFallback = false;
bool   g_loggedMemStageFallback[3] = { false, false, false };

// Anti-flicker 3D world-space pose hold (100 ms across transient bone drops)
// + sub-pixel box dimension smoothing so boxes never strobe or stair-step.
struct PoseHoldEntry {
    LiveSkeletonPose pose;
    float origin[3]{};
    ULONGLONG lastSeenMs = 0;
};
std::unordered_map<uint32_t, PoseHoldEntry> g_poseHoldCache;

struct BoxDimEntry {
    float w = 0.0f;
    float h = 0.0f;
    ULONGLONG lastSeenMs = 0;
    double lastSec = 0.0;
    bool valid = false;
};
std::unordered_map<uint32_t, BoxDimEntry> g_boxDimCache;

// Runtime write-verification state for memory aim mode (auto-fallthrough if
// a candidate target is reverted or ignored by the engine on the next tick).
int   g_aimMemStage = 0;       // 0 = holder SpaceNode, 1 = localPawn angles, 2 = SendInput fallback
int   g_aimMemMisses = 0;
bool  g_aimMemVerifyPending = false;
float g_aimMemPreYaw = 0.0f;
float g_aimMemPrePitch = 0.0f;
float g_aimMemWantDYaw = 0.0f;
float g_aimMemWantDPitch = 0.0f;

void ResetAimRuntimeState()
{
    g_aimResX = 0.0f;
    g_aimResY = 0.0f;
    g_aimLastSec = 0.0;
    g_aimLastTargetId = 0;
    g_aimLockedId = 0;
    g_aimSwitchUntilSec = 0.0;
    g_aimLockGraceUntilSec = 0.0;
    g_aimFilteredYaw = 0.0f;
    g_aimFilteredPitch = 0.0f;
    g_aimPrevStepYaw = 0.0f;
    g_aimPrevStepPitch = 0.0f;
    g_aimFilterPrimed = false;
    g_aimWorldPrimed = false;
    g_rcsFilteredYaw = 0.0f;
    g_rcsFilteredPitch = 0.0f;
    g_aimMemVerifyPending = false;
    g_aimPushYaw = 0;
    g_aimPushPitch = 0;
    g_aimLastDeltaYawDeg = 0.0f;
    g_aimLastDeltaPitchDeg = 0.0f;
}

void ResetAimMemProbe()
{
    g_aimMemStage = 0;
    g_aimMemMisses = 0;
    g_aimMemVerifyPending = false;
}

void ShutdownSkeletonState()
{
    g_frameSkeletons.clear();
    g_frameSkeletons.shrink_to_fit();
    g_frameVehicleModels.clear();
    g_frameVehicleModels.shrink_to_fit();
    g_vehSpaceNodeCache.clear();
    g_rigTopologyCache.clear();
    g_weaponMuzzleCache.clear();
    g_poseHoldCache.clear();
    g_boxDimCache.clear();
    g_nonSkeletalVts.clear();
    g_modelSkeletalVt = 0;
    g_sceneMaxRenderFrame = 0;
    g_lastSkelNodes = 0;
    g_lastSkelModels = 0;
    g_lastSkelDrawn = 0;
    g_lastSkelVisPass = 0;
    g_aimToggled = false;
    g_aimKeyPrev = false;
    ResetAimRuntimeState();
    // Preserve proven g_aimMemStage across match transitions within the same
    // process so the first aim press of a new match never re-tests reverted stages.
}

inline void TransformPoint4x4(const float m[16], const float p[3], float out[3])
{
    out[0] = p[0] * m[0] + p[1] * m[4] + p[2] * m[8]  + m[12];
    out[1] = p[0] * m[1] + p[1] * m[5] + p[2] * m[9]  + m[13];
    out[2] = p[0] * m[2] + p[1] * m[6] + p[2] * m[10] + m[14];
}

inline void TransformDir4x4(const float m[16], const float v[3], float out[3])
{
    out[0] = v[0] * m[0] + v[1] * m[4] + v[2] * m[8];
    out[1] = v[0] * m[1] + v[1] * m[5] + v[2] * m[9];
    out[2] = v[0] * m[2] + v[1] * m[6] + v[2] * m[10];
}

bool InMainImage(uint64_t p)
{
    return p >= g_imageLo && p < g_imageHi;
}

std::string ReadRttiClassName(uint64_t vt)
{
    if (!InMainImage(vt))
        return {};
    uint64_t col = 0;
    if (!Read(vt - 8, col) || !InMainImage(col))
        return {};
    uint32_t sig = 0, tdRva = 0;
    if (!Read(col, sig) || sig != 1)
        return {};
    if (!Read(col + 0x0C, tdRva))
        return {};
    const uint64_t td = g_base + tdRva;
    if (!InMainImage(td))
        return {};
    char name[96]{};
    if (!ReadMem(td + 0x10, name, sizeof(name) - 1) || name[0] != '.')
        return {};
    return std::string(name);
}

bool IsModelSkeletalVtable(uint64_t vt)
{
    if (!InMainImage(vt))
        return false;
    if (g_modelSkeletalVt)
        return vt == g_modelSkeletalVt;
    if (g_nonSkeletalVts.count(vt))
        return false;
    if (ReadRttiClassName(vt) == ".?AVModelSkeletal@world@neox@@") {
        g_modelSkeletalVt = vt;
        return true;
    }
    if (g_nonSkeletalVts.size() < 2048)
        g_nonSkeletalVts.insert(vt);
    return false;
}

const RigTopology* ResolveRigTopology(uint64_t sad, uint64_t skelAnim = 0)
{
    auto it = g_rigTopologyCache.find(sad);
    if (it != g_rigTopologyCache.end())
        return &it->second;

    RigTopology rig;
    for (int i = 0; i < BONE_COUNT; ++i)
        rig.index[i] = -1;
    for (uint32_t i = 0; i < kMaxRigBones; ++i)
        rig.parentOf[i] = -1;

    uint32_t boneCount = 0;
    uint64_t namesPtr = 0;
    bool readOk = false;
    if (Read(sad + kSkelDataBoneCount, boneCount) &&
        boneCount >= 16 && boneCount <= kMaxRigBones &&
        Read(sad + kSkelDataBoneNames, namesPtr) && PlausiblePointer(namesPtr)) {
        std::vector<char> names(static_cast<size_t>(boneCount) * 32);
        if (ReadMem(namesPtr, names.data(), names.size())) {
            readOk = true;
            rig.boneCount = boneCount;
            for (int b = 0; b < BONE_COUNT; ++b) {
                const BoneNameSpec& spec = kBoneNameTable[b];
                for (uint32_t i = 0; i < boneCount; ++i) {
                    char nm[33]{};
                    std::memcpy(nm, &names[static_cast<size_t>(i) * 32], 32);
                    if (_stricmp(nm, spec.primary) == 0) {
                        rig.index[spec.id] = static_cast<int16_t>(i);
                        break;
                    }
                }
                if (rig.index[spec.id] < 0 && spec.fallback) {
                    for (uint32_t i = 0; i < boneCount; ++i) {
                        char nm[33]{};
                        std::memcpy(nm, &names[static_cast<size_t>(i) * 32], 32);
                        if (_stricmp(nm, spec.fallback) == 0) {
                            rig.index[spec.id] = static_cast<int16_t>(i);
                            break;
                        }
                    }
                }
            }

            // Extra head bone name fallbacks ("head", "Bip01 Head", "head_01", "b_head").
            if (rig.index[BONE_HEAD] < 0) {
                static const char* kHeadAliases[] = {
                    "head", "bip01 head", "head_01", "b_head"
                };
                for (const char* alias : kHeadAliases) {
                    for (uint32_t i = 0; i < boneCount; ++i) {
                        char nm[33]{};
                        std::memcpy(nm, &names[static_cast<size_t>(i) * 32], 32);
                        if (_stricmp(nm, alias) == 0) {
                            rig.index[BONE_HEAD] = static_cast<int16_t>(i);
                            break;
                        }
                    }
                    if (rig.index[BONE_HEAD] >= 0)
                        break;
                }
            }

            // Read the real RefSkeleton parent hierarchy inline at SkeletalAnim+0x030
            // (4 bytes per bone, signed parent index at byte +2). This recovers bones
            // whose names are blank/corrupted on 59-bone male rigs (e.g. spine2 [56]
            // and spineroot [57]) and connects exact parent->child pairs per mesh.
            if (skelAnim) {
                std::vector<uint8_t> hb(static_cast<size_t>(boneCount) * 4);
                if (ReadMem(skelAnim + kSkelAnimHierarchy, hb.data(), hb.size())) {
                    int validParents = 0;
                    for (uint32_t i = 0; i < boneCount; ++i) {
                        const int8_t p = static_cast<int8_t>(hb[static_cast<size_t>(i) * 4 + 2]);
                        if (p >= 0 && static_cast<uint32_t>(p) < boneCount &&
                            static_cast<uint32_t>(p) != i) {
                            rig.parentOf[i] = static_cast<int16_t>(p);
                            ++validParents;
                        }
                    }
                    rig.hasHierarchy = (validParents >= 10);
                }
            }

            // Recover missing spine2 / spine1 / spineroot via RefSkeleton parents.
            if (rig.hasHierarchy) {
                if (rig.index[BONE_SPINE2] < 0 && rig.index[BONE_NECK] >= 0) {
                    const int16_t p = rig.parentOf[rig.index[BONE_NECK]];
                    if (p >= 0 && p != rig.index[BONE_PELVIS])
                        rig.index[BONE_SPINE2] = p;
                }
                if (rig.index[BONE_SPINE1] < 0 && rig.index[BONE_SPINE2] >= 0) {
                    const int16_t p = rig.parentOf[rig.index[BONE_SPINE2]];
                    if (p >= 0 && p != rig.index[BONE_PELVIS] && p != rig.index[BONE_SPINE])
                        rig.index[BONE_SPINE1] = p;
                }
                if (rig.index[BONE_SPINEROOT] < 0 && rig.index[BONE_SPINE] >= 0) {
                    const int16_t p = rig.parentOf[rig.index[BONE_SPINE]];
                    if (p >= 0 && p != rig.index[BONE_PELVIS])
                        rig.index[BONE_SPINEROOT] = p;
                }
            }

            rig.isHumanoid = rig.index[BONE_HEAD] >= 0 &&
                             rig.index[BONE_NECK] >= 0 &&
                             rig.index[BONE_PELVIS] >= 0 &&
                             rig.index[BONE_L_SHOULDER] >= 0 &&
                             rig.index[BONE_R_SHOULDER] >= 0;

            if (rig.isHumanoid) {
                auto addPair = [&](int16_t parent, int16_t child, bool allowOrig = false) {
                    if (parent < 0 || child < 0 || parent == child)
                        return;
                    if (static_cast<uint32_t>(parent) >= boneCount ||
                        static_cast<uint32_t>(child) >= boneCount)
                        return;
                    for (const auto& ex : rig.drawPairs) {
                        if ((ex.parent == parent && ex.child == child) ||
                            (ex.parent == child && ex.child == parent))
                            return;
                    }
                    rig.drawPairs.push_back({ parent, child, allowOrig });
                };

                const int16_t head    = rig.index[BONE_HEAD];
                const int16_t neck    = rig.index[BONE_NECK];
                const int16_t pelvis  = rig.index[BONE_PELVIS];
                const int16_t spine2  = rig.index[BONE_SPINE2];
                const int16_t spine1  = rig.index[BONE_SPINE1];
                const int16_t spine   = rig.index[BONE_SPINE];

                // Head -> neck.
                addPair(neck, head);

                // Spine chain: walk live RefSkeleton parents from neck down to
                // pelvis/biped, stopping before biped root (ground origin).
                int16_t torsoAnchor = (spine2 >= 0) ? spine2 : neck;
                bool spineLinked = false;
                if (rig.hasHierarchy) {
                    int16_t cur = neck;
                    for (int hop = 0; hop < 6 && cur >= 0; ++hop) {
                        const int16_t par = rig.parentOf[cur];
                        if (par < 0)
                            break;
                        // Stop at pelvis or biped (same world pos as pelvis),
                        // never step past pelvis into ground-origin biped root.
                        if (par == pelvis) {
                            addPair(pelvis, cur);
                            spineLinked = true;
                            break;
                        }
                        if (rig.parentOf[par] < 0) {
                            addPair(pelvis, cur);
                            spineLinked = true;
                            break;
                        }
                        addPair(par, cur);
                        cur = par;
                        if (rig.index[BONE_SPINEROOT] >= 0 && cur == rig.index[BONE_SPINEROOT]) {
                            addPair(pelvis, cur);
                            spineLinked = true;
                            break;
                        }
                    }
                }
                if (!spineLinked) {
                    const int16_t sTop = (spine2 >= 0) ? spine2 : ((spine1 >= 0) ? spine1 : spine);
                    if (sTop >= 0) {
                        addPair(sTop, neck);
                        int16_t prev = sTop;
                        if (spine1 >= 0 && spine1 != prev) { addPair(spine1, prev); prev = spine1; }
                        if (spine >= 0 && spine != prev)   { addPair(spine, prev);  prev = spine; }
                        addPair(pelvis, prev);
                    } else {
                        addPair(pelvis, neck);
                    }
                }

                // Arms (left & right): clavicle -> parent (spine2 or neck),
                // clavicle -> upperarm -> forearm -> hand.
                auto addArm = [&](BoneId clav, BoneId sh, BoneId el, BoneId wr) {
                    const int16_t c = rig.index[clav];
                    const int16_t s = rig.index[sh];
                    const int16_t e = rig.index[el];
                    const int16_t w = rig.index[wr];
                    if (c >= 0) {
                        int16_t cPar = torsoAnchor;
                        if (rig.hasHierarchy && rig.parentOf[c] >= 0) {
                            const int16_t hp = rig.parentOf[c];
                            if (hp == spine2 || hp == neck || hp == spine1)
                                cPar = hp;
                        }
                        addPair(cPar, c);
                        addPair(c, s);
                    } else {
                        addPair(torsoAnchor, s);
                    }
                    addPair(s, e);
                    addPair(e, w);
                };
                addArm(BONE_L_CLAVICLE, BONE_L_SHOULDER, BONE_L_ELBOW, BONE_L_WRIST);
                addArm(BONE_R_CLAVICLE, BONE_R_SHOULDER, BONE_R_ELBOW, BONE_R_WRIST);

                // Legs (left & right): pelvis -> thigh -> calf -> foot (-> toe).
                auto addLeg = [&](BoneId hip, BoneId knee, BoneId ankle, BoneId toe) {
                    const int16_t h = rig.index[hip];
                    const int16_t k = rig.index[knee];
                    const int16_t a = rig.index[ankle];
                    const int16_t t = rig.index[toe];
                    addPair(pelvis, h);
                    addPair(h, k);
                    addPair(k, a, true);
                    addPair(a, t, true);
                };
                addLeg(BONE_L_HIP, BONE_L_KNEE, BONE_L_ANKLE, BONE_L_TOE);
                addLeg(BONE_R_HIP, BONE_R_KNEE, BONE_R_ANKLE, BONE_R_TOE);
            }
        }
    }
    if (!readOk)
        return nullptr;

    if (g_rigTopologyCache.size() > 256)
        g_rigTopologyCache.clear();
    auto inserted = g_rigTopologyCache.emplace(sad, std::move(rig));
    return &inserted.first->second;
}

const MuzzleSocketInfo* ResolveWeaponMuzzleSocket(uint64_t weaponModel)
{
    uint64_t segBegin = 0, seg0 = 0, meshData = 0;
    if (!Read(weaponModel + kModelSegmentsBegin, segBegin) || !PlausiblePointer(segBegin))
        return nullptr;
    if (!Read(segBegin, seg0) || !PlausiblePointer(seg0))
        return nullptr;
    if (!Read(seg0 + kSegmentMeshData, meshData) || !PlausiblePointer(meshData))
        return nullptr;

    auto it = g_weaponMuzzleCache.find(meshData);
    if (it != g_weaponMuzzleCache.end())
        return &it->second;

    MuzzleSocketInfo info;
    uint64_t sb = 0, se = 0;
    if (Read(meshData + kMeshDataSocketsBegin, sb) &&
        Read(meshData + kMeshDataSocketsEnd, se) &&
        PlausiblePointer(sb) && se > sb && (se - sb) <= 1024) {
        const size_t n = static_cast<size_t>((se - sb) / 8);
        for (size_t i = 0; i < n && i < 64; ++i) {
            uint64_t sock = 0;
            if (!Read(sb + i * 8, sock) || !PlausiblePointer(sock))
                continue;
            char nm[24]{};
            if (!ReadMem(sock + kSocketName, nm, 20))
                continue;
            if (std::strcmp(nm, "HP_gunfire") == 0 ||
                std::strcmp(nm, "fire") == 0 ||
                std::strcmp(nm, "muzzle") == 0) {
                uint64_t matPtr = 0;
                float mat[16]{};
                if (Read(sock + kSocketLocalMatrixPtr, matPtr) &&
                    PlausiblePointer(matPtr) &&
                    ReadMem(matPtr, mat, sizeof(mat)) &&
                    std::isfinite(mat[12]) && std::isfinite(mat[13]) && std::isfinite(mat[14])) {
                    info.localPos[0] = mat[12];
                    info.localPos[1] = mat[13];
                    info.localPos[2] = mat[14];
                    info.hasMuzzle = true;
                    break;
                }
            }
        }
    }

    if (g_weaponMuzzleCache.size() > 512)
        g_weaponMuzzleCache.clear();
    auto inserted = g_weaponMuzzleCache.emplace(meshData, info);
    return &inserted.first->second;
}

void CollectSceneSkeletons(std::vector<FrameSkeleton>& out)
{
    out.clear();
    g_frameVehicleModels.clear();
    // One reserve instead of a growth ladder on the first frames of every
    // match; clear() keeps the capacity afterwards.
    if (out.capacity() < 64)
        out.reserve(64);
    if (g_frameVehicleModels.capacity() < 32)
        g_frameVehicleModels.reserve(32);
    g_lastSkelNodes = 0;
    g_lastSkelModels = 0;
    g_sceneMaxRenderFrame = 0;

    uint64_t reg = 0, scene = 0, mgrHead = 0, mgrRoot = 0;
    if (!Read(g_base + kRegistryRva, reg) || !PlausiblePointer(reg))
        return;
    if (!Read(reg + kRegistrySpace, scene) || !PlausiblePointer(scene))
        return;
    if (!Read(scene + kSceneMgrMap, mgrHead) || !PlausiblePointer(mgrHead))
        return;
    if (!Read(mgrHead + kRbParent, mgrRoot) || !PlausiblePointer(mgrRoot) || mgrRoot == mgrHead)
        return;

    // Locate neox::world::ModelMgr (key == 4) in Scene's manager RB-tree.
    uint64_t modelMgr = 0;
    {
        // Persistent scratch. This walk runs every frame, and two fresh vectors
        // plus two fresh hash sets per frame was pure allocator traffic: the
        // contents are thrown away at the top of each call anyway.
        static std::vector<uint64_t> mgrStack;
        static std::unordered_set<uint64_t> mgrVisited;
        mgrStack.clear();
        mgrVisited.clear();
        mgrStack.push_back(mgrRoot);
        while (!mgrStack.empty() && mgrVisited.size() < 128) {
            const uint64_t cur = mgrStack.back();
            mgrStack.pop_back();
            if (!PlausiblePointer(cur) || cur == mgrHead || !mgrVisited.insert(cur).second)
                continue;
            uint8_t isNil = 1;
            if (!Read(cur + kRbIsNil, isNil) || isNil != 0)
                continue;
            uint64_t left = 0, right = 0, val = 0;
            uint32_t key = 0;
            if (!Read(cur + kRbLeft, left) || !Read(cur + kRbRight, right) ||
                !Read(cur + kRbKey, key) || !Read(cur + kRbVal, val))
                continue;
            if (key == kMgrKeyModel) {
                modelMgr = val;
                break;
            }
            if (PlausiblePointer(right) && right != mgrHead)
                mgrStack.push_back(right);
            if (PlausiblePointer(left) && left != mgrHead)
                mgrStack.push_back(left);
        }
    }
    if (!PlausiblePointer(modelMgr))
        return;

    uint64_t setHead = 0, setRoot = 0;
    if (!Read(modelMgr + kModelMgrSetHead, setHead) || !PlausiblePointer(setHead))
        return;
    if (!Read(setHead + kRbParent, setRoot) || !PlausiblePointer(setRoot) || setRoot == setHead)
        return;

    static std::vector<uint64_t> stack;
    static std::unordered_set<uint64_t> visited;
    stack.clear();
    visited.clear();
    if (stack.capacity() < 128)
        stack.reserve(128);
    if (visited.bucket_count() < 512)
        visited.reserve(512);
    stack.push_back(setRoot);

    while (!stack.empty() && visited.size() < 8192) {
        const uint64_t cur = stack.back();
        stack.pop_back();
        if (!PlausiblePointer(cur) || cur == setHead || !visited.insert(cur).second)
            continue;

        uint8_t nodeBuf[0x30]{};
        if (!ReadMem(cur, nodeBuf, sizeof(nodeBuf)))
            continue;
        if (nodeBuf[kRbIsNil] != 0)
            continue;

        uint64_t left = 0, right = 0, v20 = 0, v28 = 0;
        std::memcpy(&left,  nodeBuf + kRbLeft,  sizeof(left));
        std::memcpy(&right, nodeBuf + kRbRight, sizeof(right));
        std::memcpy(&v20,   nodeBuf + kRbKey,   sizeof(v20));
        std::memcpy(&v28,   nodeBuf + kRbVal,   sizeof(v28));

        if (PlausiblePointer(right) && right != setHead)
            stack.push_back(right);
        if (PlausiblePointer(left) && left != setHead)
            stack.push_back(left);

        ++g_lastSkelNodes;
        uint64_t model = 0;
        if (PlausiblePointer(v28)) {
            uint64_t vt = 0;
            if (Read(v28, vt) && IsModelSkeletalVtable(vt))
                model = v28;
        }
        if (!model && PlausiblePointer(v20) && v20 != v28) {
            uint64_t vt = 0;
            if (Read(v20, vt) && IsModelSkeletalVtable(vt))
                model = v20;
        }
        if (!model)
            continue;
        ++g_lastSkelModels;

        uint64_t sa = 0, sn = 0;
        if (!Read(model + kModelSpaceNode, sn) || !PlausiblePointer(sn))
            continue;

        bool isHumanoidRig = false;
        uint64_t sad = 0;
        if (Read(model + kModelSkeletalAnim, sa) && PlausiblePointer(sa)) {
            uint64_t dataVec = 0;
            if (Read(sa + kSkelAnimDataVecBegin, dataVec) && PlausiblePointer(dataVec) &&
                Read(dataVec, sad) && PlausiblePointer(sad)) {
                const RigTopology* rig = ResolveRigTopology(sad, sa);
                if (rig && rig->isHumanoid)
                    isHumanoidRig = true;
            }
        }

        if (!isHumanoidRig) {
            // Non-humanoid ModelSkeletal entries include live vehicles (cars,
            // jeeps, bikes, boats) whose SpaceNode holds the exact GPU-rendered
            // interpolated world matrix (+0x148) with zero script-tick lag.
            FrameVehicleModel fvm;
            fvm.model = model;
            fvm.spaceNode = sn;
            if (ReadMem(sn + kSpaceNodeWorldMatrix, fvm.worldMatrix, sizeof(fvm.worldMatrix))) {
                bool finite = true;
                for (int i = 0; i < 16; ++i) {
                    if (!std::isfinite(fvm.worldMatrix[i])) {
                        finite = false;
                        break;
                    }
                }
                if (finite) {
                    const float rx2 = fvm.worldMatrix[0] * fvm.worldMatrix[0] +
                                      fvm.worldMatrix[1] * fvm.worldMatrix[1] +
                                      fvm.worldMatrix[2] * fvm.worldMatrix[2];
                    if (rx2 > 0.01f && rx2 < 100.0f) {
                        fvm.origin[0] = fvm.worldMatrix[12];
                        fvm.origin[1] = fvm.worldMatrix[13];
                        fvm.origin[2] = fvm.worldMatrix[14];
                        g_frameVehicleModels.push_back(fvm);
                    }
                }
            }
            continue;
        }

        // Only track render frame counter across humanoid rigs and ignore
        // non-counter / float-like values so unrelated models never poison
        // g_sceneMaxRenderFrame.
        uint32_t renderFrame = 0;
        if (Read(model + kModelLastRenderFrame, renderFrame) &&
            renderFrame > 0 && renderFrame < 0x0FFFFFFFu &&
            renderFrame > g_sceneMaxRenderFrame)
            g_sceneMaxRenderFrame = renderFrame;

        FrameSkeleton fs;
        fs.model = model;
        fs.spaceNode = sn;
        fs.skelAnim = sa;
        fs.skelAnimsData = sad;
        Read(model + kModelVisibleFlagA, fs.visA4);
        Read(model + kModelVisibleFlagB, fs.visA5);
        fs.lastRenderFrame = (renderFrame < 0x0FFFFFFFu) ? renderFrame : 0;
        if (!ReadMem(sn + kSpaceNodeWorldMatrix, fs.worldMatrix, sizeof(fs.worldMatrix)))
            continue;
        bool finite = true;
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(fs.worldMatrix[i])) {
                finite = false;
                break;
            }
        }
        if (!finite)
            continue;
        fs.origin[0] = fs.worldMatrix[12];
        fs.origin[1] = fs.worldMatrix[13];
        fs.origin[2] = fs.worldMatrix[14];
        out.push_back(fs);
    }

    g_lastSkelVisPass = 0;
    for (const auto& fs : out) {
        if (g_sceneMaxRenderFrame == 0 || fs.lastRenderFrame == 0 ||
            fs.lastRenderFrame + 8 >= g_sceneMaxRenderFrame)
            ++g_lastSkelVisPass;
    }
}

bool IsFrameSkeletonVisible(const FrameSkeleton& fs)
{
    // If the render-frame field is not a live counter on this build (zero or
    // degenerate), do not drop valid skeletons.
    if (g_sceneMaxRenderFrame == 0 || fs.lastRenderFrame == 0)
        return true;
    return fs.lastRenderFrame + 8 >= g_sceneMaxRenderFrame;
}

const FrameSkeleton* FindEntitySkeleton(const float pos[3], float maxRadius = 16.0f)
{
    float bestD2 = maxRadius * maxRadius;
    const FrameSkeleton* best = nullptr;
    for (const auto& fs : g_frameSkeletons) {
        const float dx = fs.origin[0] - pos[0];
        const float dy = fs.origin[1] - pos[1];
        const float dz = fs.origin[2] - pos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bestD2) {
            bestD2 = d2;
            best = &fs;
        }
    }
    return best;
}

// Resolves a single target point's live world position directly from
// SkeletalAnim's current animation matrix palette (+0xCE0) and SpaceNode's
// component-to-world matrix (+0x148) with no cached pose.
// aimBoneChoice: 0 = crown, 1 = head, 2 = neck, 3 = chest (spine2), 4 = pelvis.
bool ReadAimBoneWorldPos(const FrameSkeleton& skel, int aimBoneChoice,
                         float crownOffset, float outPos[3],
                         bool& outCollapsedDead, bool skipDowned = true)
{
    outCollapsedDead = false;
    const RigTopology* rig = ResolveRigTopology(skel.skelAnimsData, skel.skelAnim);
    if (!rig || !rig->isHumanoid || rig->boneCount == 0 || rig->boneCount > kMaxRigBones)
        return false;

    uint64_t matPtr = 0;
    if (!Read(skel.skelAnim + kSkelAnimBoneMatrices, matPtr) || !PlausiblePointer(matPtr))
        return false;

    auto readBoneMatAndWorld = [&](BoneId bid, float bmOut[16], float wOut[3]) -> bool {
        const int16_t idx = rig->index[bid];
        if (idx < 0 || static_cast<uint32_t>(idx) >= rig->boneCount)
            return false;
        if (!ReadMem(matPtr + static_cast<uint64_t>(idx) * 64, bmOut, sizeof(float) * 16))
            return false;
        if (!std::isfinite(bmOut[12]) || !std::isfinite(bmOut[13]) || !std::isfinite(bmOut[14]))
            return false;
        // Reject un-animated identity/zeroed bone sitting at feet origin.
        if (std::fabs(bmOut[12]) + std::fabs(bmOut[13]) + std::fabs(bmOut[14]) < 0.05f)
            return false;
        const float comp[3] = { bmOut[12], bmOut[13], bmOut[14] };
        TransformPoint4x4(skel.worldMatrix, comp, wOut);
        return std::isfinite(wOut[0]) && std::isfinite(wOut[1]) && std::isfinite(wOut[2]);
    };
    auto readBoneWorld = [&](BoneId bid, float wOut[3]) -> bool {
        float bm[16]{};
        return readBoneMatAndWorld(bid, bm, wOut);
    };

    // Dead/ragdoll/prone check: head & pelvis collapsed flat on ground plane.
    // Gated by skipDowned so disabling it allows targeting prone players.
    float headBm[16]{}, headW[3]{}, pelvisW[3]{};
    const bool haveHead = readBoneMatAndWorld(BONE_HEAD, headBm, headW);
    const bool havePelvis = readBoneWorld(BONE_PELVIS, pelvisW);
    if (skipDowned && haveHead && havePelvis) {
        const float headAboveGround = headW[1] - skel.origin[1];
        const float torsoRise = std::fabs(headW[1] - pelvisW[1]);
        if (headAboveGround < 3.0f && torsoRise < 1.5f) {
            outCollapsedDead = true;
            return false;
        }
    }

    // Crown (0) and Head (1): resolve skull-up direction from live biped head
    // bone local X axis (row 0 of headBm, verified pointing straight up through
    // the skull crown on NeoX Biped rigs), validated against neck->head, and
    // apply upward offset so lock sits on the forehead/crown instead of the neck.
    if (aimBoneChoice == 0 || aimBoneChoice == 1) {
        float neckW[3]{};
        const bool haveNeck = readBoneWorld(BONE_NECK, neckW);

        if (haveHead) {
            float upW[3] = { 0.0f, 1.0f, 0.0f };
            bool haveUp = false;
            if (std::isfinite(headBm[0]) && std::isfinite(headBm[1]) && std::isfinite(headBm[2])) {
                const float r0[3] = { headBm[0], headBm[1], headBm[2] };
                TransformDir4x4(skel.worldMatrix, r0, upW);
                const float len = std::sqrt(upW[0] * upW[0] + upW[1] * upW[1] + upW[2] * upW[2]);
                if (len > 0.5f && len < 2.0f) {
                    upW[0] /= len;
                    upW[1] /= len;
                    upW[2] /= len;
                    // Confirm skull axis points away from neck (flip guard).
                    if (haveNeck) {
                        const float d = (headW[0] - neckW[0]) * upW[0] +
                                        (headW[1] - neckW[1]) * upW[1] +
                                        (headW[2] - neckW[2]) * upW[2];
                        if (d > -0.05f)
                            haveUp = true;
                    } else if (upW[1] > -0.2f) {
                        haveUp = true;
                    }
                }
            }
            if (!haveUp && haveNeck) {
                const float dx = headW[0] - neckW[0];
                const float dy = headW[1] - neckW[1];
                const float dz = headW[2] - neckW[2];
                const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (len > 0.05f) {
                    upW[0] = dx / len;
                    upW[1] = dy / len;
                    upW[2] = dz / len;
                    haveUp = true;
                }
            }
            if (!haveUp) {
                upW[0] = 0.0f; upW[1] = 1.0f; upW[2] = 0.0f;
            }

            const float lift = (aimBoneChoice == 0) ? crownOffset : (crownOffset * 0.60f);
            outPos[0] = headW[0] + upW[0] * lift;
            outPos[1] = headW[1] + upW[1] * lift;
            outPos[2] = headW[2] + upW[2] * lift;
            return true;
        }

        // Head bone missing: fall back to neck + upward lift, NEVER spine/pelvis.
        if (haveNeck) {
            if (!g_loggedHeadFallback) {
                g_loggedHeadFallback = true;
                std::printf("fallback: head bone missing on rig (boneCount=%u) -> using neck + lift\n",
                            rig->boneCount);
            }
            const float lift = (aimBoneChoice == 0) ? (crownOffset + 0.65f) : (crownOffset * 0.60f + 0.65f);
            outPos[0] = neckW[0];
            outPos[1] = neckW[1] + lift;
            outPos[2] = neckW[2];
            return true;
        }
        return false;
    }

    if (aimBoneChoice == 2) {
        if (readBoneWorld(BONE_NECK, outPos))
            return true;
        if (haveHead) {
            std::memcpy(outPos, headW, sizeof(headW));
            return true;
        }
        return false;
    }

    if (aimBoneChoice == 3) {
        if (readBoneWorld(BONE_SPINE2, outPos))
            return true;
        if (readBoneWorld(BONE_SPINE1, outPos))
            return true;
        return readBoneWorld(BONE_SPINE, outPos);
    }

    if (havePelvis) {
        std::memcpy(outPos, pelvisW, sizeof(pelvisW));
        return true;
    }
    return false;
}

// Reads the character's live bone matrices and evaluates every verified
// parent->child joint pair from RefSkeleton hierarchy (sa+0x030).
// Rejects un-animated origin bones and anatomically impossible segments (>7.5u)
// so lines can never fan from ground origin or a shared center.
bool ReadLiveSkeletonPose(const FrameSkeleton& skel, LiveSkeletonPose& pose, bool readMuzzle = true)
{
    pose = LiveSkeletonPose{};
    const RigTopology* rig = ResolveRigTopology(skel.skelAnimsData, skel.skelAnim);
    if (!rig || !rig->isHumanoid || rig->boneCount == 0 || rig->boneCount > kMaxRigBones ||
        rig->drawPairs.empty())
        return false;

    uint64_t matPtr = 0;
    if (!Read(skel.skelAnim + kSkelAnimBoneMatrices, matPtr) || !PlausiblePointer(matPtr))
        return false;

    float boneMats[kMaxRigBones * 16];
    const size_t bytes = static_cast<size_t>(rig->boneCount) * 16 * sizeof(float);
    if (!ReadMem(matPtr, boneMats, bytes))
        return false;

    auto evalRawJoint = [&](int16_t rawIdx, bool allowOrigin, float wOut[3]) -> bool {
        if (rawIdx < 0 || static_cast<uint32_t>(rawIdx) >= rig->boneCount)
            return false;
        const float* bm = &boneMats[static_cast<size_t>(rawIdx) * 16];
        if (!std::isfinite(bm[12]) || !std::isfinite(bm[13]) || !std::isfinite(bm[14]))
            return false;
        if (!allowOrigin &&
            (std::fabs(bm[12]) + std::fabs(bm[13]) + std::fabs(bm[14]) < 0.05f))
            return false;
        const float comp[3] = { bm[12], bm[13], bm[14] };
        TransformPoint4x4(skel.worldMatrix, comp, wOut);
        return std::isfinite(wOut[0]) && std::isfinite(wOut[1]) && std::isfinite(wOut[2]);
    };

    // Maximum anatomical parent->child bone segment length in NeoX world units
    // (standing height = 20u; longest valid bone is thigh/calf ~5.8u).
    constexpr float kMaxBoneSegSq = 7.5f * 7.5f;
    constexpr float kMinBoneSegSq = 0.04f * 0.04f;

    for (const RawBonePair& pair : rig->drawPairs) {
        if (pose.segmentCount >= 32)
            break;
        float wParent[3]{}, wChild[3]{};
        if (!evalRawJoint(pair.parent, false, wParent))
            continue;
        if (!evalRawJoint(pair.child, pair.allowOriginChild, wChild))
            continue;
        const float dx = wChild[0] - wParent[0];
        const float dy = wChild[1] - wParent[1];
        const float dz = wChild[2] - wParent[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < kMinBoneSegSq || d2 > kMaxBoneSegSq)
            continue;
        SkeletonSegment& seg = pose.segments[pose.segmentCount++];
        std::memcpy(seg.a, wParent, sizeof(seg.a));
        std::memcpy(seg.b, wChild, sizeof(seg.b));
    }

    if (pose.segmentCount < 4)
        return false;

    // Anatomical landmarks for live bone-bounded 2D box computation.
    if (evalRawJoint(rig->index[BONE_PELVIS], false, pose.pelvisPos))
        pose.hasPelvis = true;
    if (evalRawJoint(rig->index[BONE_L_TOE], false, pose.footLPos) ||
        evalRawJoint(rig->index[BONE_L_ANKLE], false, pose.footLPos))
        pose.hasFootL = true;
    if (evalRawJoint(rig->index[BONE_R_TOE], false, pose.footRPos) ||
        evalRawJoint(rig->index[BONE_R_ANKLE], false, pose.footRPos))
        pose.hasFootR = true;

    // Head crown stub: extend along live biped head up axis (row 0 of head matrix).
    const int16_t headIdx = rig->index[BONE_HEAD];
    const int16_t neckIdx = rig->index[BONE_NECK];
    if (evalRawJoint(headIdx, false, pose.headPos)) {
        pose.hasHead = true;
        const float* hbm = &boneMats[static_cast<size_t>(headIdx) * 16];
        float upW[3] = { 0.0f, 1.0f, 0.0f };
        bool haveUp = false;
        if (std::isfinite(hbm[0]) && std::isfinite(hbm[1]) && std::isfinite(hbm[2])) {
            const float r0[3] = { hbm[0], hbm[1], hbm[2] };
            TransformDir4x4(skel.worldMatrix, r0, upW);
            const float len = std::sqrt(upW[0] * upW[0] + upW[1] * upW[1] + upW[2] * upW[2]);
            if (len > 0.5f && len < 2.0f) {
                upW[0] /= len; upW[1] /= len; upW[2] /= len;
                haveUp = true;
            }
        }
        if (!haveUp) {
            float neckW[3]{};
            if (evalRawJoint(neckIdx, false, neckW)) {
                const float dx = pose.headPos[0] - neckW[0];
                const float dy = pose.headPos[1] - neckW[1];
                const float dz = pose.headPos[2] - neckW[2];
                const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (len > 0.05f) {
                    upW[0] = dx / len; upW[1] = dy / len; upW[2] = dz / len;
                    haveUp = true;
                }
            }
        }
        if (!haveUp) { upW[0] = 0.0f; upW[1] = 1.0f; upW[2] = 0.0f; }
        pose.headTop[0] = pose.headPos[0] + upW[0] * 1.8f;
        pose.headTop[1] = pose.headPos[1] + upW[1] * 1.8f;
        pose.headTop[2] = pose.headPos[2] + upW[2] * 1.8f;
        pose.hasHeadTop = true;
    }

    // Held weapon & muzzle (only traversed when Enemy Laser or Looking-At-You Alert is enabled).
    float wRoot[3]{};
    if (readMuzzle &&
        evalRawJoint(rig->index[BONE_R_WRIST], false, pose.wristR) &&
        evalRawJoint(rig->index[BONE_WEAPON_ROOT], false, wRoot)) {
        pose.hasWristR = true;
        const float wx = wRoot[0] - pose.wristR[0];
        const float wy = wRoot[1] - pose.wristR[1];
        const float wz = wRoot[2] - pose.wristR[2];
        if (wx * wx + wy * wy + wz * wz < 5.0f * 5.0f) {
            uint64_t cb = 0, ce = 0;
            if (Read(skel.spaceNode + kSpaceNodeChildBegin, cb) &&
                Read(skel.spaceNode + kSpaceNodeChildEnd, ce) &&
                PlausiblePointer(cb) && ce > cb && (ce - cb) <= kSpaceNodeChildStride * 48) {
                const size_t n = static_cast<size_t>((ce - cb) / kSpaceNodeChildStride);
                float bestDist2 = 3.0f * 3.0f;
                uint64_t heldModel = 0;
                float heldWorldM[16]{};

                for (size_t i = 0; i < n; ++i) {
                    uint64_t childSn = 0;
                    if (!Read(cb + i * kSpaceNodeChildStride + kSpaceNodeChildPtr, childSn) ||
                        !PlausiblePointer(childSn))
                        continue;
                    uint64_t owner = 0;
                    if (!Read(childSn + kSpaceNodeOwner, owner) || !PlausiblePointer(owner))
                        continue;
                    float wm[16]{};
                    if (!ReadMem(childSn + kSpaceNodeWorldMatrix, wm, sizeof(wm)))
                        continue;
                    if (!std::isfinite(wm[12]) || !std::isfinite(wm[13]) || !std::isfinite(wm[14]))
                        continue;
                    const float dx = wm[12] - wRoot[0];
                    const float dy = wm[13] - wRoot[1];
                    const float dz = wm[14] - wRoot[2];
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 < bestDist2) {
                        const MuzzleSocketInfo* msi = ResolveWeaponMuzzleSocket(owner);
                        if (msi) {
                            bestDist2 = d2;
                            heldModel = owner;
                            std::memcpy(heldWorldM, wm, sizeof(heldWorldM));
                        }
                    }
                }

                if (heldModel) {
                    std::memcpy(pose.weaponGrip, wRoot, sizeof(pose.weaponGrip));
                    pose.hasWeaponGrip = true;
                    const MuzzleSocketInfo* msi = ResolveWeaponMuzzleSocket(heldModel);
                    if (msi && msi->hasMuzzle) {
                        TransformPoint4x4(heldWorldM, msi->localPos, pose.weaponMuzzle);
                        const float mx = pose.weaponMuzzle[0] - wRoot[0];
                        const float my = pose.weaponMuzzle[1] - wRoot[1];
                        const float mz = pose.weaponMuzzle[2] - wRoot[2];
                        if (std::isfinite(pose.weaponMuzzle[0]) &&
                            std::isfinite(pose.weaponMuzzle[1]) &&
                            std::isfinite(pose.weaponMuzzle[2]) &&
                            mx * mx + my * my + mz * mz < 14.0f * 14.0f)
                            pose.hasWeaponMuzzle = true;
                    }
                }
            }
        }
    }

    return true;
}

void DrawEntitySkeleton(ImDrawList* dl, const Camera& cam, const LiveSkeletonPose& pose,
                        ImU32 colour, float thickness, int width, int height)
{
    for (int i = 0; i < pose.segmentCount; ++i) {
        ImVec2 pa, pb;
        if (WorldToScreenClipped(cam, pose.segments[i].a, width, height, pa) &&
            WorldToScreenClipped(cam, pose.segments[i].b, width, height, pb)) {
            dl->AddLine(pa, pb, colour, thickness);
        }
    }

    // Head -> skull crown stub.
    if (pose.hasHead && pose.hasHeadTop) {
        ImVec2 hPx, topPx;
        if (WorldToScreenClipped(cam, pose.headPos, width, height, hPx) &&
            WorldToScreenClipped(cam, pose.headTop, width, height, topPx))
            dl->AddLine(hPx, topPx, colour, thickness);
    }

    // Weapon-hand -> grip -> muzzle.
    if (pose.hasWristR && pose.hasWeaponGrip) {
        ImVec2 wrPx, gripPx;
        if (WorldToScreenClipped(cam, pose.wristR, width, height, wrPx) &&
            WorldToScreenClipped(cam, pose.weaponGrip, width, height, gripPx)) {
            dl->AddLine(wrPx, gripPx, colour, thickness);
            if (pose.hasWeaponMuzzle) {
                ImVec2 muzzlePx;
                if (WorldToScreenClipped(cam, pose.weaponMuzzle, width, height, muzzlePx))
                    dl->AddLine(gripPx, muzzlePx, colour, thickness);
            }
        }
    }
}

// Synthesizes a clean seated placeholder skeleton anchored to a vehicle's live
// seat world position and vehicle yaw when the seated pawn's skeletal mesh is
// not streamed or stops ticking on seat entry. Box, skeleton, and name all
// consume this same live pose so they stay glued to the moving vehicle.
void BuildSeatedPlaceholderSkeleton(const float seatPos[3], float yawRad,
                                    LiveSkeletonPose& pose)
{
    pose = LiveSkeletonPose{};
    const float sy = std::sin(yawRad);
    const float cy = std::cos(yawRad);
    // Vehicle forward = (sy, 0, cy), right = (cy, 0, -sy), up = (0, 1, 0).
    auto toWorld = [&](float rx, float uy, float fz, float out[3]) {
        out[0] = seatPos[0] + cy * rx + sy * fz;
        out[1] = seatPos[1] + uy;
        out[2] = seatPos[2] - sy * rx + cy * fz;
    };
    auto addSeg = [&](const float a[3], const float b[3]) {
        if (pose.segmentCount >= 32)
            return;
        SkeletonSegment& s = pose.segments[pose.segmentCount++];
        std::memcpy(s.a, a, sizeof(s.a));
        std::memcpy(s.b, b, sizeof(s.b));
    };

    float pelvis[3], chest[3], neck[3], head[3], headTop[3];
    float shL[3], elL[3], haL[3], shR[3], elR[3], haR[3];
    float knL[3], ftL[3], knR[3], ftR[3];

    toWorld( 0.0f,  0.0f,  0.0f, pelvis);
    toWorld( 0.0f,  4.2f,  0.3f, chest);
    toWorld( 0.0f,  5.8f,  0.4f, neck);
    toWorld( 0.0f,  7.1f,  0.5f, head);
    toWorld( 0.0f,  8.8f,  0.5f, headTop);

    toWorld(-2.1f,  5.2f,  0.4f, shL);
    toWorld(-2.4f,  3.2f,  2.2f, elL);
    toWorld(-1.6f,  3.4f,  4.2f, haL);

    toWorld( 2.1f,  5.2f,  0.4f, shR);
    toWorld( 2.4f,  3.2f,  2.2f, elR);
    toWorld( 1.6f,  3.4f,  4.2f, haR);

    toWorld(-1.4f,  0.2f,  3.8f, knL);
    toWorld(-1.4f, -3.6f,  4.4f, ftL);

    toWorld( 1.4f,  0.2f,  3.8f, knR);
    toWorld( 1.4f, -3.6f,  4.4f, ftR);

    addSeg(pelvis, chest);
    addSeg(chest, neck);
    addSeg(neck, head);
    addSeg(neck, shL);
    addSeg(shL, elL);
    addSeg(elL, haL);
    addSeg(neck, shR);
    addSeg(shR, elR);
    addSeg(elR, haR);
    addSeg(pelvis, knL);
    addSeg(knL, ftL);
    addSeg(pelvis, knR);
    addSeg(knR, ftR);

    std::memcpy(pose.headPos, head, sizeof(head));
    std::memcpy(pose.headTop, headTop, sizeof(headTop));
    std::memcpy(pose.pelvisPos, pelvis, sizeof(pelvis));
    std::memcpy(pose.footLPos, ftL, sizeof(ftL));
    std::memcpy(pose.footRPos, ftR, sizeof(ftR));
    pose.hasHead = true;
    pose.hasHeadTop = true;
    pose.hasPelvis = true;
    pose.hasFootL = true;
    pose.hasFootR = true;
}

// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------

struct Entity {
    uint32_t id = 0;
    uint32_t tag = 0;      // entity+0x00. Not a class id - see the classifier note.
    uint64_t address = 0;
    float pos[3]{};
    float vel[3]{};        // entity+0x28, world units per second
    float speed = 0.0f;
    float yaw = 0.0f;      // entity+0x44, radians
    float pitch = 0.0f;    // entity+0x48, radians
    float distance = 0.0f;
    uint32_t type = 0;     // entity+0x50. Reads 1 or 2 - candidate class byte.
    uint32_t flagA = 0;    // entity+0x5C
    uint32_t flagB = 0;    // entity+0x60
    std::string model;     // model name from the descriptor at entity+0x10
    std::string name;      // live nickname from entity+0x1B0 Python __dict__
    float bodyHeight = 0.0f;   // capsule height from the descriptor, 0 if unread
    int32_t  teamId = 0;       // battleGroundTeamID from Python __dict__
    int32_t  hp = 100;         // hp from Python __dict__ (live on self/teammates; server-side on enemies)
    int32_t  maxHp = 0;        // maxHp from Python __dict__
    int32_t  tmpHp = 0;        // tmpHP (boost / temporary HP) from Python __dict__
    int32_t  actualHp = 0;     // actualHP from Python __dict__
    int32_t  shieldHp = 0;     // shieldHp from Python __dict__ (replicated live on enemies)
    int32_t  maxShieldHp = 0;  // maxShieldHp from Python __dict__ (may be 0 on AoI-entered enemies)
    int32_t  maxTempShieldHp = 0; // maxTempShieldHp from Python __dict__
    int32_t  dtsHelmet = 0;    // dtsHelmet tier (0..3) from Python __dict__
    int32_t  dtsVest = 0;      // dtsVest tier (0..7) from Python __dict__
    bool hasHpField = false;   // true once hp was read from Python __dict__
    bool hasShieldField = false; // true once shieldHp was read from Python __dict__
    uint32_t vehicleEntId = 0; // active vehicleEntID / hangOnCarID when seated
    uint8_t  seatIndex = 0;    // seat slot parsed from sockNameOnCar
    bool     seatSocket = false; // sockNameOnCar present and non-empty this frame
    bool isVehicle = false;
    bool isProp = false;
    bool isLocalAvatar = false; // PyType == "PlayerBattleGroundAvatar"
    bool isTeammate = false;    // same teamId / teammate list / manual friend
    bool isDead = false;        // deadInGame != 0 or (maxHp > 0 && hp <= 0)
    bool isDowned = false;      // knockDownPlayerID != 0
    bool isHealing = false;     // isHealing != 0 (medkit/bandage active)
    bool isReloading = false;   // bulletReloading != 0 on local avatar
    bool isObserver = false;    // isObserver != 0 (spectator)
    bool isBot = false;         // [BOT] prefix or bot id range
    bool inPlane = false;       // inside drop plane before jump
    bool parachuting = false;   // glidePhase / fallPhase / dtsParaglidingInUse
    // Which part of the jump this entity is in, straight out of the dict:
    // 0 = on the ground, 1 = riding the drop plane, 2 = freefall, 3 = under
    // canopy. The bool above is enough to draw a box, not enough to tell a
    // diver from a glider, and those are different threats.
    int  airPhase = 0;
    // Downward speed, world units per second, measured from this entity's own
    // position across two frames. The engine publishes no velocity for any
    // entity (+0x28 is a per-entity constant and +0x1C is a display copy that
    // the server rewrites - OFFSETS.txt section 3), so a difference of two
    // samples is the only source that means anything.
    float fallRate = 0.0f;
    bool dictInVehicle = false;       // inVehicle / inLandVehicle / vehicleEntID from Python dict
    bool dictInVehicleStrict = false; // inVehicle / inLandVehicle live boolean flags only
    // Live GPU SpaceNode world transform (matched for vehicles & rigged characters)
    uint64_t spaceNode = 0;
    float worldMatrix[16]{};
    bool hasWorldMatrix = false;
    // A rider box invented from a vehicle, because the client never replicated
    // a pawn for him. It is a character for drawing and nothing else.
    bool synthetic = false;
    // Co-located with or attached to a vehicle body.
    bool riding = false;
    // Matched manual friend mark or friend name list.
    bool friendly = false;
    // Unified per-frame live skeletal pose (either real ModelSkeletal rig or
    // seated vehicle placeholder). Shared across box, skeleton, name, and aim.
    bool hasPose = false;
    bool poseFromRig = false;
    int  skelIndex = -1;
    LiveSkeletonPose pose{};
};

struct EntityList {
    std::vector<Entity> items;
    uint64_t clientApp = 0;
};

// entity+0x10 points at the resource descriptor for the entity's archetype, and
// that descriptor holds the model name as plain text. The pointer is shared
// between every entity of the same archetype - fifty scenery props all point at
// one address - so the name is cached per pointer and the string scan runs once
// per archetype rather than once per entity per frame.
std::unordered_map<uint64_t, std::string> g_modelNames;

std::string ReadModelName(uint64_t descriptor)
{
    if (!descriptor)
        return std::string();

    auto cached = g_modelNames.find(descriptor);
    if (cached != g_modelNames.end())
        return cached->second;

    std::string name;
    uint8_t buf[0x600]{};
    if (ReadMem(descriptor, buf, sizeof(buf))) {
        for (size_t i = 0; i + 5 <= sizeof(buf); ) {
            if (buf[i] < 0x20 || buf[i] >= 0x7F) { ++i; continue; }
            size_t j = i;
            while (j < sizeof(buf) && buf[j] >= 0x20 && buf[j] < 0x7F) ++j;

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
                name.assign(reinterpret_cast<const char*>(buf + i), j - i);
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
// Each entity in ClientApp's entity map is a NeoX CPython 2.7 PyObject (such
// as BattleGroundAvatar) whose instance __dict__ sits at entity+0x1B0 (with an
// optional secondary dict at +0x390). The player's display name is stored
// directly under the "nickname" key as a Python str or unicode object.
//
// Because CPython interns attribute-name strings, once the "nickname" key
// pointer and hash are located on the first avatar, every subsequent player
// resolves in O(1) via direct open-addressing probe and is cached per entity
// id for the duration of the match.
// ---------------------------------------------------------------------------

std::mutex g_nameMutex;
std::unordered_map<uint32_t, std::string> g_names;
// A name is only valid for the avatar object and the exact Python string it was
// read from. NeoX recycles entity ids as avatars are created and destroyed, and
// a nickname can populate after the entity already exists - either case used to
// leave a stale name attached to a live player under a reused id.
std::unordered_map<uint32_t, uint64_t> g_nameOwner;   // avatar PyObject* the name came from
std::unordered_map<uint32_t, uint64_t> g_nameValue;   // PyStringObject* the string came from

struct NameProbeState {
    ULONGLONG nextRetryMs = 0;
    uint8_t   attempts = 0;
};
std::unordered_map<uint32_t, NameProbeState> g_nameProbe;
std::unordered_map<uint64_t, std::string>    g_pyTypeNames;

struct PyKeySlot {
    const char* name = nullptr;
    uint64_t    keyPtr = 0;
    int64_t     hash = 0;
};

enum PyAttrKey : int {
    PYK_NICKNAME = 0,
    PYK_BASE_NICKNAME,
    PYK_PLAYER_NAME,
    PYK_TEAM_ID,
    PYK_HP,
    PYK_MAX_HP,
    PYK_TMP_HP,
    PYK_ACTUAL_HP,
    PYK_SHIELD_HP,
    PYK_MAX_SHIELD_HP,
    PYK_MAX_TEMP_SHIELD_HP,
    PYK_DTS_HELMET,
    PYK_DTS_VEST,
    PYK_IS_HEALING,
    PYK_HEAL_ENTITY_ID,
    PYK_RELOADING,
    PYK_DEAD,
    PYK_OBSERVER,
    PYK_KNOCKED,
    PYK_VEH_ENT_ID,
    PYK_HANG_CAR_ID,
    PYK_IN_VEHICLE,
    PYK_IN_LAND_VEH,
    PYK_SOCK_ON_CAR,
    PYK_PLANE_ID,
    PYK_GLIDE_PHASE,
    PYK_FALL_PHASE,
    PYK_PARAGLIDING,
    PYK_TEAM_ENT_IDS,
    PYK_FIXED_MATES,
    PYK_CLIENT_MATES,
    PYK_COUNT
};

PyKeySlot g_pyKeys[PYK_COUNT] = {
    { "nickname",               0, 0 },
    { "baseNickname",           0, 0 },
    { "playerName",             0, 0 },
    { "battleGroundTeamID",     0, 0 },
    { "hp",                     0, 0 },
    { "maxHp",                  0, 0 },
    { "tmpHP",                  0, 0 },
    { "actualHP",               0, 0 },
    { "shieldHp",               0, 0 },
    { "maxShieldHp",            0, 0 },
    { "maxTempShieldHp",        0, 0 },
    { "dtsHelmet",              0, 0 },
    { "dtsVest",                0, 0 },
    { "isHealing",              0, 0 },
    { "healEntityID",           0, 0 },
    { "bulletReloading",        0, 0 },
    { "deadInGame",             0, 0 },
    { "isObserver",             0, 0 },
    { "knockDownPlayerID",      0, 0 },
    { "vehicleEntID",           0, 0 },
    { "hangOnCarID",            0, 0 },
    { "inVehicle",              0, 0 },
    { "inLandVehicle",          0, 0 },
    { "sockNameOnCar",          0, 0 },
    { "planeID",                0, 0 },
    { "glidePhase",             0, 0 },
    { "fallPhase",              0, 0 },
    { "dtsParaglidingInUse",    0, 0 },
    { "battleTeamEntIDs",       0, 0 },
    { "fixedBattleTeamMateIds", 0, 0 },
    { "clientTeammates",        0, 0 },
};

bool g_pyKeysScannedBase = false;
bool g_pyKeysScannedLocal = false;
ULONGLONG g_lastPyKeyRescanMs = 0;
int32_t g_localTeamId = 0;
std::unordered_set<uint32_t> g_teammateIds;
std::unordered_map<uint32_t, int32_t> g_peakShield;
struct VitalTrailState {
    float hpTrail = 1.0f;
    float shieldTrail = 0.0f;
    ULONGLONG hpHoldUntilMs = 0;
    ULONGLONG shieldHoldUntilMs = 0;
    ULONGLONG lastUpdateMs = 0;
    bool initialized = false;
};
std::unordered_map<uint32_t, VitalTrailState> g_vitalTrail;
ULONGLONG g_lastTeamRefreshMs = 0;

std::string LookupName(uint32_t id)
{
    std::lock_guard<std::mutex> lock(g_nameMutex);
    auto it = g_names.find(id);
    return it == g_names.end() ? std::string() : it->second;
}

void ClearNameCache()
{
    {
        std::lock_guard<std::mutex> lock(g_nameMutex);
        g_names.clear();
        g_nameOwner.clear();
        g_nameValue.clear();
    }
    g_nameProbe.clear();
    g_pyTypeNames.clear();
    for (int i = 0; i < PYK_COUNT; ++i) {
        g_pyKeys[i].keyPtr = 0;
        g_pyKeys[i].hash = 0;
    }
    g_pyKeysScannedBase = false;
    g_pyKeysScannedLocal = false;
    g_lastPyKeyRescanMs = 0;
    g_localTeamId = 0;
    g_teammateIds.clear();
    g_peakShield.clear();
    g_vitalTrail.clear();
    g_lastTeamRefreshMs = 0;
    g_hipfireVfov = kFovYDegrees;
}

// ---------------------------------------------------------------------------
// Friend marking
//
// Matches player nicknames case-insensitively against a comma-separated friend
// list, alongside manual per-match entity id marking via hotkey.
// ---------------------------------------------------------------------------
std::vector<std::string> g_friendNames;

std::string LowerAscii(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);
    return out;
}

// Comma separated, spaces trimmed. Rebuilt only when the field is edited.
void SetFriendSpec(const char* spec)
{
    std::vector<std::string> list;
    std::string cur;
    for (const char* p = spec;; ++p) {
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

bool IsFriendName(const std::string& name)
{
    if (name.empty())
        return false;
    // The list is empty unless friend_spec is filled in, which is the normal
    // case. Checking that before LowerAscii() turns a per-entity, per-frame
    // heap allocation into a map-size test.
    std::lock_guard<std::mutex> lock(g_nameMutex);
    if (g_friendNames.empty())
        return false;
    const std::string low = LowerAscii(name);
    for (const auto& f : g_friendNames)
        if (f == low)
            return true;
    return false;
}

// ---------------------------------------------------------------------------
// Manual friend marking
//
// Point at a team-mate and press the mark key to flag his entity id for the
// rest of the match. Cleared on match transition since entity ids are reused.
//
// Main thread only: CollectEntities reads it, the key handler writes it.
// ---------------------------------------------------------------------------
std::unordered_set<uint32_t> g_manualFriends;

bool IsManualFriend(uint32_t id)
{
    return g_manualFriends.count(id) != 0;
}

void ToggleManualFriend(uint32_t id)
{
    if (!id)
        return;
    if (g_manualFriends.erase(id)) {
        std::printf("friend unmarked: %u  (%zu marked)\n", id, g_manualFriends.size());
        return;
    }
    if (g_manualFriends.size() >= 128)
        return;
    g_manualFriends.insert(id);
    std::printf("friend marked: %u  (%zu marked)\n", id, g_manualFriends.size());
}

size_t ManualFriendCount()
{
    return g_manualFriends.size();
}

size_t NameCount()
{
    std::lock_guard<std::mutex> lock(g_nameMutex);
    return g_names.size();
}

bool PlausibleDataAddress(uint64_t p)
{
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull;
}

std::string ReadPyTypeNameFromPtr(uint64_t tp)
{
    if (!PlausiblePointer(tp))
        return {};

    auto cached = g_pyTypeNames.find(tp);
    if (cached != g_pyTypeNames.end())
        return cached->second;

    uint64_t nmPtr = 0;
    if (!Read(tp + kPyTypeName, nmPtr) || !PlausibleDataAddress(nmPtr))
        return {};

    char nm[48]{};
    SIZE_T got = 0;
    if (!g_proc || !ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(nmPtr),
                                      nm, sizeof(nm) - 1, &got) || got < 2)
        return {};
    nm[got] = '\0';

    size_t len = 0;
    while (len < got && nm[len] != '\0') {
        const uint8_t ch = static_cast<uint8_t>(nm[len]);
        if (ch < 0x20 || ch >= 0x7F)
            return {};
        ++len;
    }
    if (len == 0)
        return {};

    std::string out(nm, len);
    if (g_pyTypeNames.size() < 512)
        g_pyTypeNames.emplace(tp, out);
    return out;
}

std::string ReadPyTypeName(uint64_t obj)
{
    if (!PlausiblePointer(obj))
        return {};
    uint64_t tp = 0;
    if (!Read(obj + kPyObType, tp) || !PlausiblePointer(tp))
        return {};
    return ReadPyTypeNameFromPtr(tp);
}

std::string SanitizeNickname(const std::string& raw)
{
    std::string clean;
    clean.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 0x20 || ch == 0x7F)
            continue;
        clean.push_back(static_cast<char>(ch));
    }
    const size_t a = clean.find_first_not_of(' ');
    if (a == std::string::npos)
        return {};
    const size_t b = clean.find_last_not_of(' ');
    clean = clean.substr(a, b - a + 1);
    if (clean.size() > 48) {
        size_t cut = 48;
        while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0) == 0x80)
            --cut;
        clean.resize(cut);
    }
    return clean;
}

std::string ReadPyStringObject(uint64_t obj)
{
    const std::string tp = ReadPyTypeName(obj);
    if (tp == "str") {
        uint64_t sz = 0;
        if (!Read(obj + kPyStrSize, sz) || sz == 0 || sz > 96)
            return {};
        char buf[97]{};
        if (!ReadMem(obj + kPyStrData, buf, static_cast<size_t>(sz)))
            return {};
        buf[sz] = '\0';
        return SanitizeNickname(std::string(buf, static_cast<size_t>(sz)));
    }
    if (tp == "unicode") {
        uint64_t sz = 0, ptr = 0;
        if (!Read(obj + kPyUnicodeLen, sz) || !Read(obj + kPyUnicodePtr, ptr))
            return {};
        if (sz == 0 || sz > 64 || !PlausibleDataAddress(ptr) || (ptr & 1) != 0)
            return {};
        std::vector<wchar_t> w(static_cast<size_t>(sz) + 1, 0);
        if (!ReadMem(ptr, w.data(), static_cast<size_t>(sz) * sizeof(wchar_t)))
            return {};
        char out[192]{};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(sz),
                                          out, static_cast<int>(sizeof(out)) - 1,
                                          nullptr, nullptr);
        if (n <= 0)
            return {};
        return SanitizeNickname(std::string(out, static_cast<size_t>(n)));
    }
    return {};
}

struct PyDictEntry {
    int64_t  hash;
    uint64_t key;
    uint64_t val;
};

struct PyDictView {
    uint64_t fill = 0;
    uint64_t used = 0;
    uint64_t mask = 0;
    uint64_t table = 0;
    size_t   entryCount = 0;
    bool     valid = false;
};

// NeoX CPython 2.7 uses a compact dict layout: ma_table (+0x28) holds `ma_fill`
// (+0x10) contiguous PyDictEntry records, while `ma_mask` (+0x20) sizes the
// separate hash-index table. Reading `mask + 1` entries overruns into adjacent
// entities' dicts on the heap and corrupts names/hp/team; reading `fill` stops
// cleanly at the exact end of this entity's entries.
PyDictView OpenPyDict(uint64_t dictObj)
{
    PyDictView v;
    if (!PlausiblePointer(dictObj))
        return v;
    uint8_t hdr[0x30]{};
    if (!ReadMem(dictObj, hdr, sizeof(hdr)))
        return v;
    uint64_t obType = 0;
    std::memcpy(&obType, hdr + kPyObType, sizeof(obType));
    if (ReadPyTypeNameFromPtr(obType) != "dict")
        return v;
    std::memcpy(&v.fill,  hdr + kPyDictFill,  sizeof(v.fill));
    std::memcpy(&v.used,  hdr + kPyDictUsed,  sizeof(v.used));
    std::memcpy(&v.mask,  hdr + kPyDictMask,  sizeof(v.mask));
    std::memcpy(&v.table, hdr + kPyDictTable, sizeof(v.table));
    if (v.used == 0 || !PlausiblePointer(v.table) || v.mask == 0 || v.mask > 16384 ||
        ((v.mask + 1) & v.mask) != 0)
        return v;
    const uint64_t count = (v.fill >= v.used && v.fill <= v.mask + 1)
        ? v.fill
        : (std::min)(v.used, v.mask + 1);
    if (count == 0 || count > 4096)
        return v;
    v.entryCount = static_cast<size_t>(count);
    v.valid = true;
    return v;
}

// Reusable scratch buffer for single-read Python dict scans (zero per-frame allocs).
std::vector<PyDictEntry> g_dictBuf;

// One-time scan of an avatar's __dict__ table entries to discover and cache
// interned key pointers for all live avatar attributes.
void DiscoverPyKeysFromEntries(const std::vector<PyDictEntry>& ents)
{
    for (const auto& en : ents) {
        if (!PlausiblePointer(en.key) || !PlausiblePointer(en.val))
            continue;
        const std::string ks = ReadPyStringObject(en.key);
        if (ks.empty())
            continue;
        for (int i = 0; i < PYK_COUNT; ++i) {
            if (!g_pyKeys[i].keyPtr && ks == g_pyKeys[i].name) {
                g_pyKeys[i].keyPtr = en.key;
                g_pyKeys[i].hash = en.hash;
                break;
            }
        }
    }
}

// Scans an already-loaded PyDictEntry table in local RAM (zero extra RPM calls)
// and populates outVals[attr] for every cached key pointer present in the dict.
// Exact interned keyPtr matches take priority to avoid Win64 32-bit hash collisions.
void ExtractPyDictValues(const std::vector<PyDictEntry>& ents, uint64_t outVals[PYK_COUNT])
{
    std::memset(outVals, 0, sizeof(uint64_t) * PYK_COUNT);
    for (const auto& en : ents) {
        if (!en.key || !PlausiblePointer(en.val))
            continue;
        for (int i = 0; i < PYK_COUNT; ++i) {
            if (!outVals[i] && g_pyKeys[i].keyPtr && en.key == g_pyKeys[i].keyPtr) {
                outVals[i] = en.val;
                break;
            }
        }
    }
}

// On Win64 (LLP64), CPython 2.7 PyIntObject stores a 32-bit signed C long
// at +0x10 (upper 32 bits of the qword are uninitialized heap padding).
bool ReadPyInt32(uint64_t obj, int32_t& out)
{
    if (!PlausiblePointer(obj))
        return false;
    const std::string tp = ReadPyTypeName(obj);
    if (tp != "int" && tp != "bool")
        return false;
    return Read(obj + 0x10, out);
}

// Reads CPython 2.7 PyIntObject, PyBoolObject, PyFloatObject (IEEE double at
// +0x10), or PyLongObject (ob_size at +0x10, 15-bit uint16 limbs at +0x18).
bool ReadPyNumberInt32(uint64_t obj, int32_t& out)
{
    if (!PlausiblePointer(obj))
        return false;
    const std::string tp = ReadPyTypeName(obj);
    if (tp == "int" || tp == "bool")
        return Read(obj + 0x10, out);
    if (tp == "float") {
        double dv = 0.0;
        if (!Read(obj + 0x10, dv) || !std::isfinite(dv))
            return false;
        out = static_cast<int32_t>(std::lround(dv));
        return true;
    }
    if (tp == "long") {
        int64_t sz = 0;
        if (!Read(obj + 0x10, sz))
            return false;
        if (sz == 0) {
            out = 0;
            return true;
        }
        const bool neg = sz < 0;
        const int64_t n = neg ? -sz : sz;
        if (n > 3)
            return false;
        uint16_t limbs[3]{};
        if (!ReadMem(obj + 0x18, limbs, static_cast<size_t>(n) * sizeof(uint16_t)))
            return false;
        int64_t acc = 0;
        for (int64_t i = n - 1; i >= 0; --i)
            acc = (acc << 15) | static_cast<int64_t>(limbs[i] & 0x7FFFu);
        if (neg)
            acc = -acc;
        out = static_cast<int32_t>(acc);
        return true;
    }
    return false;
}

// Infers armor/shield cap from live equipped helmet & vest tiers when the server
// replicates shieldHp > 0 on an AoI-entered enemy while leaving maxShieldHp == 0.
// Verified against live ros64.exe avatars:
//   H1(80) + V7(250) = 330, H2(150) + V5(200) = 350, H3(230) + V5(200) = 430,
//   H3(230) + V7(250) = 480.
inline int32_t GearInferredMaxShield(int32_t helmet, int32_t vest)
{
    int32_t h = 0;
    if (helmet == 1)      h = 80;
    else if (helmet == 2) h = 150;
    else if (helmet == 3) h = 230;
    else if (helmet >= 4) h = 250;

    int32_t v = 0;
    if (vest >= 1 && vest <= 4) v = 150;
    else if (vest == 5)         v = 200;
    else if (vest == 6)         v = 220;
    else if (vest == 7)         v = 250;
    else if (vest >= 8)         v = 280;
    return h + v;
}

void ReadPyIntListIntoSet(uint64_t listObj, std::unordered_set<uint32_t>& outSet)
{
    if (!PlausiblePointer(listObj))
        return;
    const std::string tp = ReadPyTypeName(listObj);
    if (tp != "list" && tp != "tuple")
        return;
    uint64_t sz = 0;
    if (!Read(listObj + 0x10, sz) || sz == 0 || sz > 64)
        return;
    uint64_t itemsPtr = 0;
    if (tp == "list") {
        if (!Read(listObj + 0x18, itemsPtr) || !PlausiblePointer(itemsPtr))
            return;
    } else {
        itemsPtr = listObj + 0x18;
    }
    std::vector<uint64_t> items(static_cast<size_t>(sz));
    if (!ReadMem(itemsPtr, items.data(), items.size() * sizeof(uint64_t)))
        return;
    for (uint64_t it : items) {
        int32_t v = 0;
        if (ReadPyInt32(it, v) && v > 0)
            outSet.insert(static_cast<uint32_t>(v));
    }
}

void ReadPyIntDictKeysIntoSet(uint64_t dictObj, std::unordered_set<uint32_t>& outSet)
{
    const PyDictView dv = OpenPyDict(dictObj);
    if (!dv.valid || dv.entryCount > 256)
        return;
    std::vector<PyDictEntry> ents(dv.entryCount);
    if (!ReadMem(dv.table, ents.data(), ents.size() * sizeof(PyDictEntry)))
        return;
    for (const auto& en : ents) {
        if (!PlausiblePointer(en.key) || !PlausiblePointer(en.val))
            continue;
        int32_t v = 0;
        if (ReadPyInt32(en.key, v) && v > 0)
            outSet.insert(static_cast<uint32_t>(v));
    }
}

uint8_t ParseSeatIndex(const std::string& sock)
{
    if (sock.empty())
        return 0;
    for (size_t i = sock.size(); i > 0; --i) {
        const char c = sock[i - 1];
        if (c >= '0' && c <= '9')
            return static_cast<uint8_t>(c - '0');
    }
    return 0;
}

// Reads live per-frame avatar attributes (team, health/dead/downed/observer,
// vehicle attachment & seat socket, parachute/plane state, and nickname) from
// entity+0x1B0 in a single table read per avatar using cached interned keys.
void ReadAvatarLiveState(Entity& e, uint64_t obj)
{
    const std::string cls = ReadPyTypeName(obj);
    if (cls.empty() || cls.find("Space") != std::string::npos)
        return;

    const bool isLocalCls = (cls == "PlayerBattleGroundAvatar");
    const bool isAvatarCls = isLocalCls || (cls.find("Avatar") != std::string::npos);
    if (!isAvatarCls)
        return;

    e.isLocalAvatar = isLocalCls;

    uint64_t dictObj = 0;
    if (!Read(obj + kEntityPyDict, dictObj) || !PlausiblePointer(dictObj))
        return;
    const PyDictView dv = OpenPyDict(dictObj);
    if (!dv.valid)
        return;

    g_dictBuf.resize(dv.entryCount);
    if (!ReadMem(dv.table, g_dictBuf.data(), g_dictBuf.size() * sizeof(PyDictEntry)))
        return;

    if (!g_pyKeysScannedBase) {
        const ULONGLONG nowMs = GetTickCount64();
        if (g_lastPyKeyRescanMs == 0 || nowMs - g_lastPyKeyRescanMs >= 250) {
            g_lastPyKeyRescanMs = nowMs;
            DiscoverPyKeysFromEntries(g_dictBuf);
            if (g_pyKeys[PYK_NICKNAME].keyPtr &&
                g_pyKeys[PYK_HP].keyPtr &&
                g_pyKeys[PYK_MAX_HP].keyPtr &&
                g_pyKeys[PYK_SHIELD_HP].keyPtr &&
                g_pyKeys[PYK_MAX_SHIELD_HP].keyPtr &&
                g_pyKeys[PYK_DTS_HELMET].keyPtr &&
                g_pyKeys[PYK_DTS_VEST].keyPtr &&
                g_pyKeys[PYK_IS_HEALING].keyPtr &&
                g_pyKeys[PYK_DEAD].keyPtr &&
                g_pyKeys[PYK_KNOCKED].keyPtr)
                g_pyKeysScannedBase = true;
        }
    }
    if (isLocalCls && !g_pyKeysScannedLocal) {
        DiscoverPyKeysFromEntries(g_dictBuf);
        g_pyKeysScannedLocal = true;
    }

    uint64_t vals[PYK_COUNT]{};
    ExtractPyDictValues(g_dictBuf, vals);

    // Nickname. A cached string is only reused when it belongs to the same
    // avatar object AND the same Python string object; anything else means the
    // id was recycled or the value changed, so it gets re-read.
    {
        const uint64_t nickPtr = vals[PYK_NICKNAME];
        bool reused = false;
        {
            std::lock_guard<std::mutex> lock(g_nameMutex);
            auto it = g_names.find(e.id);
            if (it != g_names.end() && nickPtr &&
                g_nameOwner[e.id] == obj && g_nameValue[e.id] == nickPtr) {
                e.name = it->second;
                reused = true;
            }
        }
        if (!reused) {
            const ULONGLONG nowMs = GetTickCount64();
            NameProbeState& st = g_nameProbe[e.id];
            if (nowMs >= st.nextRetryMs) {
                std::string nick;
                uint64_t srcPtr = 0;
                if (vals[PYK_NICKNAME]) {
                    nick = ReadPyStringObject(vals[PYK_NICKNAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_NICKNAME];
                }
                if (nick.empty() && vals[PYK_BASE_NICKNAME]) {
                    nick = ReadPyStringObject(vals[PYK_BASE_NICKNAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_BASE_NICKNAME];
                }
                if (nick.empty() && vals[PYK_PLAYER_NAME]) {
                    nick = ReadPyStringObject(vals[PYK_PLAYER_NAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_PLAYER_NAME];
                }
                if (nick.empty()) {
                    uint64_t altObj = 0;
                    if (Read(obj + kEntityPyDictAlt, altObj) && PlausiblePointer(altObj) &&
                        altObj != dictObj) {
                        const PyDictView altDv = OpenPyDict(altObj);
                        if (altDv.valid) {
                            std::vector<PyDictEntry> altEnts(altDv.entryCount);
                            if (ReadMem(altDv.table, altEnts.data(),
                                        altEnts.size() * sizeof(PyDictEntry))) {
                                uint64_t altVals[PYK_COUNT]{};
                                ExtractPyDictValues(altEnts, altVals);
                                if (altVals[PYK_NICKNAME]) {
                                    nick = ReadPyStringObject(altVals[PYK_NICKNAME]);
                                    if (!nick.empty())
                                        srcPtr = altVals[PYK_NICKNAME];
                                }
                            }
                        }
                    }
                }
                if (!nick.empty()) {
                    {
                        std::lock_guard<std::mutex> lock(g_nameMutex);
                        if (g_names.size() < 1024) {
                            g_names[e.id] = nick;
                            g_nameOwner[e.id] = obj;
                            g_nameValue[e.id] = srcPtr;
                        }
                    }
                    e.name = std::move(nick);
                    g_nameProbe.erase(e.id);
                } else {
                    // Retry cleanly at 1 Hz without giving up permanently so
                    // players whose nickname populates after island/plane still resolve.
                    if (st.attempts < 255)
                        ++st.attempts;
                    st.nextRetryMs = nowMs + (st.attempts < 10 ? 500 : 1000);
                }
            } else {
                // Retry window still closed: keep the previous label if there is
                // one instead of blanking the name for a frame.
                std::lock_guard<std::mutex> lock(g_nameMutex);
                auto it = g_names.find(e.id);
                if (it != g_names.end())
                    e.name = it->second;
            }
        }
    }

    // Bot flag. The [BOT] prefix is authoritative. The 8xxxxxx id block is only
    // consulted when no nickname resolved at all: real accounts can and do fall
    // inside that range, and flagging a named player as a bot both mislabelled
    // his box and hid him from the aim when the bot filter was on.
    e.isBot = (!e.name.empty() && e.name.rfind("[BOT]", 0) == 0) ||
              (e.name.empty() && e.id >= 8000000u && e.id < 9000000u);

    auto getInt = [&](PyAttrKey attr, int32_t& out) -> bool {
        return vals[attr] && ReadPyInt32(vals[attr], out);
    };

    // Team id & local teammate roster refresh.
    int32_t v = 0;
    if (getInt(PYK_TEAM_ID, v))
        e.teamId = v;

    if (isLocalCls) {
        if (e.teamId > 0)
            g_localTeamId = e.teamId;
        const ULONGLONG nowMs = GetTickCount64();
        if (g_lastTeamRefreshMs == 0 || nowMs - g_lastTeamRefreshMs >= 1000) {
            g_lastTeamRefreshMs = nowMs;
            g_teammateIds.clear();
            if (vals[PYK_TEAM_ENT_IDS])
                ReadPyIntListIntoSet(vals[PYK_TEAM_ENT_IDS], g_teammateIds);
            if (vals[PYK_FIXED_MATES])
                ReadPyIntListIntoSet(vals[PYK_FIXED_MATES], g_teammateIds);
            if (vals[PYK_CLIENT_MATES])
                ReadPyIntDictKeysIntoSet(vals[PYK_CLIENT_MATES], g_teammateIds);
        }
    }

    // Life / shield / gear / healing / observer / downed state.
    if (vals[PYK_HP] && ReadPyNumberInt32(vals[PYK_HP], v)) {
        e.hp = v;
        e.hasHpField = true;
    }
    if (vals[PYK_MAX_HP] && ReadPyNumberInt32(vals[PYK_MAX_HP], v))
        e.maxHp = v;
    if (vals[PYK_TMP_HP] && ReadPyNumberInt32(vals[PYK_TMP_HP], v) && v > 0)
        e.tmpHp = v;
    if (vals[PYK_ACTUAL_HP] && ReadPyNumberInt32(vals[PYK_ACTUAL_HP], v) && v > 0)
        e.actualHp = v;
    if (vals[PYK_DTS_HELMET] && ReadPyNumberInt32(vals[PYK_DTS_HELMET], v) && v > 0)
        e.dtsHelmet = v;
    if (vals[PYK_DTS_VEST] && ReadPyNumberInt32(vals[PYK_DTS_VEST], v) && v > 0)
        e.dtsVest = v;
    if (vals[PYK_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_SHIELD_HP], v)) {
        e.shieldHp = v;
        e.hasShieldField = true;
    }
    if (vals[PYK_MAX_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_MAX_SHIELD_HP], v))
        e.maxShieldHp = v;
    if (vals[PYK_MAX_TEMP_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_MAX_TEMP_SHIELD_HP], v) && v > 0)
        e.maxTempShieldHp = v;

    // Record peak shield capacity even when the server sends shieldHp > 0 with
    // maxShieldHp == 0 on AoI-entered enemies (verified live on ros64.exe).
    {
        const int32_t reportedMax = (e.maxShieldHp > 0 ? e.maxShieldHp : 0) +
                                    (e.maxTempShieldHp > 0 ? e.maxTempShieldHp : 0);
        const int32_t gearMax = (e.shieldHp > 0 || reportedMax > 0)
            ? GearInferredMaxShield(e.dtsHelmet, e.dtsVest)
            : 0;
        const int32_t candidatePeak = (std::max)((std::max)(reportedMax, gearMax),
                                                 (std::max)(0, e.shieldHp));
        if (candidatePeak > 0) {
            auto& peak = g_peakShield[e.id];
            if (candidatePeak > peak)
                peak = candidatePeak;
        }
    }

    int32_t healFlag = 0;
    if (getInt(PYK_IS_HEALING, healFlag) && healFlag != 0)
        e.isHealing = true;
    int32_t healEnt = 0;
    if (getInt(PYK_HEAL_ENTITY_ID, healEnt) && healEnt != 0)
        e.isHealing = true;
    int32_t reloadFlag = 0;
    if (getInt(PYK_RELOADING, reloadFlag) && reloadFlag != 0)
        e.isReloading = true;
    int32_t deadFlag = 0;
    if (getInt(PYK_DEAD, deadFlag) && deadFlag != 0)
        e.isDead = true;
    if (e.hasHpField && e.maxHp > 0 && e.hp <= 0)
        e.isDead = true;

    int32_t obsFlag = 0;
    if (getInt(PYK_OBSERVER, obsFlag) && obsFlag != 0)
        e.isObserver = true;

    int32_t knockFlag = 0;
    if (getInt(PYK_KNOCKED, knockFlag) && knockFlag != 0)
        e.isDowned = true;

    // Live vehicle attachment state.
    int32_t vehId = 0, hangId = 0, inVeh = 0, inLand = 0;
    getInt(PYK_VEH_ENT_ID, vehId);
    getInt(PYK_HANG_CAR_ID, hangId);
    getInt(PYK_IN_VEHICLE, inVeh);
    getInt(PYK_IN_LAND_VEH, inLand);
    if (vehId > 0)
        e.vehicleEntId = static_cast<uint32_t>(vehId);
    else if (hangId > 0)
        e.vehicleEntId = static_cast<uint32_t>(hangId);
    // Live attachment flags.
    e.dictInVehicleStrict = (inVeh != 0) || (inLand != 0);
    e.dictInVehicle = e.dictInVehicleStrict || (vehId > 0) || (hangId > 0);

    e.seatSocket = false;
    if (vals[PYK_SOCK_ON_CAR]) {
        const std::string sock = ReadPyStringObject(vals[PYK_SOCK_ON_CAR]);
        e.seatSocket = !sock.empty() && sock.size() < 64;
        if (e.dictInVehicle && e.seatSocket)
            e.seatIndex = ParseSeatIndex(sock);
    }

    // Live parachute / skydiving / drop-plane state.
    int32_t planeId = 0, glide = 0, fall = 0, para = 0;
    getInt(PYK_PLANE_ID, planeId);
    getInt(PYK_GLIDE_PHASE, glide);
    getInt(PYK_FALL_PHASE, fall);
    getInt(PYK_PARAGLIDING, para);
    e.parachuting = (glide > 0) || (fall > 0) || (para > 0);
    e.inPlane = (planeId > 0) && !e.parachuting;
    // glidePhase / fallPhase / dtsParaglidingInUse are three different phases
    // of the same jump, not three flags for one state: a player in freefall
    // reads fallPhase, a player under the canopy reads glidePhase or the
    // paraglider flag. Order matters - the canopy phase has to win, because the
    // freefall counter keeps its last value for a beat after the chute opens.
    e.airPhase = e.inPlane ? 1
               : (para > 0 || glide > 0) ? 3
               : (fall > 0) ? 2
               : 0;
}


// ---------------------------------------------------------------------------
// Airborne descent tracking
//
// The engine does not publish a velocity for anything. +0x28 is a per-entity
// constant (OFFSETS.txt section 3) and +0x1C is a display copy the server
// rewrites from its own authoritative position every tick, so neither can be
// read as "how fast is this player falling" and neither can be written to
// change it. What is left is the honest method: sample the ground contact
// point once per frame and divide the drop by the elapsed time.
//
// Two guards matter. dt is clamped, because a hitch that stalls the render
// loop for 400 ms would turn one real frame of movement into a four-times
// spike. The drop itself is bounded, because a respawn, a teleport onto the
// plane, or an entity id reused across matches would otherwise read as a
// two-kilometre-per-second dive for exactly one frame.
// ---------------------------------------------------------------------------
struct AirSample {
    float     lastY  = 0.0f;
    float     speed  = 0.0f;   // world units per second, downward positive
    ULONGLONG lastMs = 0;
};
std::unordered_map<uint32_t, AirSample> g_airTrack;

void UpdateAirTracking(EntityList& list, float smoothing)
{
    const ULONGLONG nowMs = GetTickCount64();
    const float kMaxDrop  = 5000.0f;                       // one frame, world units
    const float kSmooth   = (std::max)(0.0f, (std::min)(0.9f, smoothing));

    for (auto& e : list.items) {
        e.fallRate = 0.0f;
        if (e.airPhase == 0) {
            // Back on the ground - forget him. This is also the whole prune:
            // an id that stops jumping leaves the table on the frame it lands.
            g_airTrack.erase(e.id);
            continue;
        }

        auto it = g_airTrack.find(e.id);
        if (it == g_airTrack.end()) {
            if (g_airTrack.size() >= 256)
                continue;                                  // bound, never grows
            AirSample fresh;
            fresh.lastY  = e.pos[1];
            fresh.lastMs = nowMs;
            g_airTrack.emplace(e.id, fresh);
            continue;
        }

        AirSample& s = it->second;
        const float dt = static_cast<float>(nowMs - s.lastMs) * 0.001f;
        if (dt < 0.004f || dt > 0.500f) {
            // Too soon to divide by, or too late to trust. Re-anchor and keep
            // the last good number rather than printing a spike.
            s.lastY  = e.pos[1];
            s.lastMs = nowMs;
            e.fallRate = s.speed;
            continue;
        }

        const float drop = s.lastY - e.pos[1];
        if (drop > -kMaxDrop && drop < kMaxDrop) {
            const float instant = drop / dt;
            // Exponential smoothing that does not change with frame rate: the
            // per-frame factor is derived from the same 60 Hz reference.
            const float k = 1.0f - std::pow(kSmooth, 60.0f * dt);
            s.speed += (instant - s.speed) * k;
        }
        s.lastY  = e.pos[1];
        s.lastMs = nowMs;
        e.fallRate = s.speed;
    }
}


bool CollectEntities(EntityList& out, const Camera& cam){
    // clear() keeps the capacity, so the vector is only grown once per process
    // instead of reallocating (and copying every Entity) on the way up to the
    // per-frame entity count.
    out.items.clear();
    if (out.items.capacity() < static_cast<size_t>(kMaxEntities))
        out.items.reserve(static_cast<size_t>(kMaxEntities));

    // MainApp is a statically allocated object at the module global, not a
    // pointer to one: its first qword is its own vtable, and the ClientApp
    // reference sits at MainApp+0x18. Reading the global as if it were the
    // ClientApp yields the vtable and every later hop fails.
    const uint64_t mainApp = g_base + kMainAppRva;
    uint64_t clientApp = 0;
    if (!Read(mainApp + kMainAppClient, clientApp) || !PlausiblePointer(clientApp))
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
        return true;   // empty map is not an error

    for (int guard = 0; guard < kMaxEntities; ++guard) {
        if (!node || node == sentinel || !PlausiblePointer(node))
            break;

        uint8_t nodeBuf[0x28]{};
        if (!ReadMem(node, nodeBuf, sizeof(nodeBuf)))
            break;
        uint64_t next = 0, key = 0, slotPtr = 0;
        uint32_t id = 0;
        std::memcpy(&next,    nodeBuf + kNodeNext, sizeof(next));
        std::memcpy(&id,      nodeBuf + kNodeId,   sizeof(id));
        std::memcpy(&key,     nodeBuf + kNodeKey,  sizeof(key));
        std::memcpy(&slotPtr, nodeBuf + kNodeSlot, sizeof(slotPtr));

        if (PlausiblePointer(slotPtr)) {
            uint64_t slot = 0;
            if (Read(slotPtr, slot) && slot) {
                const uint64_t obj = DeobfuscatePointer(slot, key);
                if (PlausiblePointer(obj)) {
                    uint8_t hdr[0x64]{};
                    if (ReadMem(obj, hdr, sizeof(hdr))) {
                        Entity e;
                        e.id = id;
                        e.address = obj;
                        std::memcpy(&e.tag, hdr + 0x00, sizeof(e.tag));
                        std::memcpy(e.pos, hdr + kEntityPosition, sizeof(e.pos));
                        if (std::isfinite(e.pos[0]) && std::isfinite(e.pos[1]) &&
                            std::isfinite(e.pos[2])) {
                            std::memcpy(e.vel, hdr + kEntityVelocity, sizeof(e.vel));
                            if (std::isfinite(e.vel[0]) && std::isfinite(e.vel[1]) &&
                                std::isfinite(e.vel[2])) {
                                e.speed = std::sqrt(e.vel[0] * e.vel[0] +
                                                    e.vel[1] * e.vel[1] +
                                                    e.vel[2] * e.vel[2]);
                                if (!std::isfinite(e.speed) || e.speed > 1.0e5f)
                                    e.speed = 0.0f;
                            } else {
                                e.vel[0] = e.vel[1] = e.vel[2] = 0.0f;
                            }
                            std::memcpy(&e.yaw,   hdr + kEntityYaw,   sizeof(e.yaw));
                            std::memcpy(&e.pitch, hdr + kEntityPitch, sizeof(e.pitch));
                            if (!std::isfinite(e.yaw))   e.yaw = 0.0f;
                            if (!std::isfinite(e.pitch)) e.pitch = 0.0f;
                            std::memcpy(&e.type,  hdr + kEntityType,  sizeof(e.type));
                            std::memcpy(&e.flagA, hdr + kEntityFlagA, sizeof(e.flagA));
                            std::memcpy(&e.flagB, hdr + kEntityFlagB, sizeof(e.flagB));

                            uint64_t descriptor = 0;
                            std::memcpy(&descriptor, hdr + kEntityResource, sizeof(descriptor));
                            if (descriptor)
                                e.model = ReadModelName(descriptor);

                            ReadMem(obj + kEntityHeight, &e.bodyHeight, sizeof(e.bodyHeight));
                            if (!(e.bodyHeight >= 2.0f && e.bodyHeight <= 40.0f))
                                e.bodyHeight = 0.0f;

                            if (e.model.rfind("Land", 0) == 0)
                                e.isVehicle = true;
                            else if (e.model.rfind("Dts", 0) == 0 ||
                                     e.model == "AutoRoyaleProp" ||
                                     e.model == "LinePropBase" ||
                                     e.model == "ChallengeSpace" ||
                                     e.model == "isplay" ||
                                     e.model == "lPointRe" ||
                                     e.model == "ammate" ||
                                     e.model == "ClientTeammate" ||
                                     e.model == "Plane")
                                e.isProp = true;

                            if (!e.isVehicle && !e.isProp) {
                                ReadAvatarLiveState(e, obj);
                            }
                            e.friendly = IsFriendName(e.name) || IsManualFriend(e.id);
                            const float dx = e.pos[0] - cam.eye[0];
                            const float dy = e.pos[1] - cam.eye[1];
                            const float dz = e.pos[2] - cam.eye[2];
                            e.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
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

    // Resolve teammate flag after the full list pass so g_localTeamId and
    // g_teammateIds from PlayerBattleGroundAvatar are always current regardless
    // of node iteration order.
    uint32_t localAvatarId = 0;
    for (const auto& e : out.items) {
        if (e.isLocalAvatar) {
            localAvatarId = e.id;
            break;
        }
    }
    for (auto& e : out.items) {
        if (e.isVehicle || e.isProp)
            continue;
        const bool isSelf = e.isLocalAvatar || (localAvatarId && e.id == localAvatarId);
        if (isSelf) {
            e.isTeammate = false;
            continue;
        }
        const bool sameTeamId = (g_localTeamId > 0 && e.teamId == g_localTeamId);
        const bool inMateList = (g_teammateIds.count(e.id) != 0);
        e.isTeammate = sameTeamId || inMateList || e.friendly;
    }

    std::sort(out.items.begin(), out.items.end(),
              [](const Entity& a, const Entity& b) { return a.distance < b.distance; });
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
constexpr float     kTravelThreshold = 15.0f;  // world units (~2.2 m) in 1 s
constexpr ULONGLONG kAnchorMs        = 1000;
constexpr ULONGLONG kSettleMs        = 1500;
constexpr float kYawThreshold    = 1.0e-4f;  // radians; 0.006 degrees
constexpr float kHalfPi          = 1.57079633f;
// A prefab is authored facing a cardinal direction, so its yaw lands on a
// multiple of pi/2 exactly: 0, pi/2, pi, 3pi/2. A live capture showed an object
// reading +3.1416 - exactly pi - which yaw != 0 alone happily accepted. A
// player's facing is continuous and never sits on an axis.
constexpr float kAxisTolerance   = 2.0e-3f;  // radians; 0.11 degrees

bool YawIsPlayerLike(float yaw)
{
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
    float anchor[3]{};     // position at the last anchor tick
    float travel = 0.0f;   // net displacement since the anchor, world units
    float yaw = 0.0f;      // last observed facing, for id-only lookups
    ULONGLONG firstSeen = 0;
    ULONGLONG lastSeen = 0;
    ULONGLONG anchorTime = 0;
    int mountLock = 0;     // consecutive frames spent inside the local player
    bool moved = false;
    bool mounted = false;  // this is the vehicle the local player is riding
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
constexpr float    kMountRadius      = 8.0f;   // world units, ~1.2 m
constexpr int      kMountLockFrames  = 60;     // ~0.5 s at the render tick

// How close a character has to be to a vehicle body to be riding it. Collision
// keeps every standing character further away than this, so co-location is a
// rider whatever the record says about his facing or his model name.
//
// Horizontal and vertical are separate because the vehicle origin is the ground
// contact point and the seat is above it: on a truck the driver sits more than
// two metres up, which a single sphere would reject.
constexpr float    kRiderRadius      = 30.0f;  // horizontal, ~3.0 m
constexpr float    kRiderUp          = 60.0f;  // vertical, ~6 m
// A vehicle that has not moved or turned for this long is assumed parked.
constexpr ULONGLONG kRiderHoldMs     = 12000;

// Seat confirmation. "In a vehicle" as reported by the pawn's Python __dict__
// outlives the ride: the client keeps vehicleEntID (and often inVehicle) aimed
// at the car after the player climbs out, and a player standing beside the car
// he just left is inside kRiderRadius of it. Trusting either one welds his box
// to the vehicle for the rest of the match. These are the numbers that tell
// "sitting in that seat" apart from "standing next to it" - a seat sits two or
// three world units from the pawn occupying it and more than that from anyone
// kept outside the body by collision.
constexpr float    kSeatLatchR2      = 8.0f * 8.0f; // horizontal, per seat slot
constexpr float    kSeatLatchV       = 14.0f;       // vertical, per seat slot
// Body volume around the vehicle root: close enough to be in a seat, far
// enough to cover the hull and the roof. A player standing away from the car is
// outside this, so a remembered socket string cannot pin him to it.
constexpr float    kSeatHullR2       = 16.0f * 16.0f;
constexpr float    kSeatHullV        = 30.0f;
// On some archetypes the client stops updating the seated pawn entirely. Such
// a pawn does not move by so much as a millimetre while the vehicle drives, so
// an exact-stillness test separates "frozen while riding" from "climbed out".
constexpr float    kSeatPawnStill2   = 1.0f * 1.0f;
constexpr float    kSeatVehMoved2    = 6.0f * 6.0f;

// The entity's own +0x1A4 height is the cleanest class signal in the whole
// record: a character is 20 units standing and 14 crouched, and nothing else in
// the world carries those numbers. Scenery reads 15, vehicles read 15, and a
// body that has not streamed in yet reads 0.
//
// Zero means "not read", not "not a character", so it passes.
bool IsCharacterHeight(float h)
{
    if (!(h > 0.5f))
        return true;
    return (std::fabs)(h - 20.0f) < 1.5f || (std::fabs)(h - 14.0f) < 1.5f;
}

bool LooksLikeCharacter(const Entity& e)
{
    // A rider box built from a vehicle is a character by construction. It only
    // exists because a vehicle moved and nothing was standing beside it.
    if (e.synthetic)
        return true;

    // The model name settles the class outright, and it is the only test that
    // works on a parked vehicle: a bike sitting still carries a player-like
    // facing and no displacement at all, which is how one used to get a box.
    if (e.isVehicle || e.isProp)
        return false;

    // A seated player, resolved by co-location with a vehicle body. This has to
    // come before every heuristic below, because every one of them is wrong for
    // a seated body: the vehicle owns his facing, his position is the seat, and
    // the mount flag on his own track says "not a character". He is one, and
    // the only thing that still says so is that he is inside a vehicle.
    if (e.riding)
        return true;

    // A known character archetype settles it too, and this is the line that was
    // missing. monWing is the player archetype - the same string on every player
    // in the match - so an entity carrying it is a player whatever its facing or
    // travel says.
    //
    // That matters in exactly one state: seated. A player sitting in a vehicle
    // has his facing owned by the vehicle and his own position either frozen at
    // the seat or following the rig, so he reads yaw 0 with no net travel of his
    // own - which is precisely the state the tests below reject. He had a box
    // while he was running and lost it the moment he got in a car.
    if (e.model.rfind("mon", 0) == 0)
        return true;

    // The height field is a second, independent vote, and it is the one that
    // kills the static "isplay" scenery. Those objects sit at 15 units - the
    // same as a vehicle - and one of them was picking up a character box purely
    // because a car happened to be parked beside it and the rider test fired.
    if (!IsCharacterHeight(e.bodyHeight))
        return false;

    // Mounted is checked before the heuristics for the entities whose model name
    // did not resolve: the vehicle you are riding carries a player-like yaw, so
    // testing yaw first returned true for it before the mount flag was seen.
    auto it = g_tracks.find(e.id);
    if (it != g_tracks.end() && it->second.mounted)
        return false;
    if (YawIsPlayerLike(e.yaw))
        return true;
    return it != g_tracks.end() && it->second.moved;
}

void UpdateClassifier(const EntityList& entities, uint32_t localId)
{
    const ULONGLONG now = GetTickCount64();

    // The local player's position, needed before the loop so every candidate can
    // be measured against it.
    float localPos[3] = { 0.0f, 0.0f, 0.0f };
    bool haveLocal = false;
    if (localId) {
        for (const auto& e : entities.items) {
            if (e.id != localId)
                continue;
            std::memcpy(localPos, e.pos, sizeof(localPos));
            haveLocal = true;
            break;
        }
    }

    for (const auto& e : entities.items) {
        auto it = g_tracks.find(e.id);
        if (it == g_tracks.end()) {
            Track t;
            std::memcpy(t.last, e.pos, sizeof(t.last));
            std::memcpy(t.anchor, e.pos, sizeof(t.anchor));
            t.yaw = e.yaw;
            t.firstSeen = now;
            t.lastSeen = now;
            t.anchorTime = now;
            g_tracks.emplace(e.id, t);
            continue;
        }
        Track& t = it->second;
        t.yaw = e.yaw;
        t.lastSeen = now;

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

            // Riding detection: sustained co-location with the local player.
            if (haveLocal && e.id != localId) {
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
            } else {
                t.mountLock = 0;
                t.mounted = false;
            }
        }
        std::memcpy(t.last, e.pos, sizeof(t.last));
    }

    g_characterCount = 0;
    for (const auto& e : entities.items)
        if (LooksLikeCharacter(e))
            ++g_characterCount;

    // Forget anything that has not been seen for a while, so a map change does
    // not leave the previous world's roster in place.
    for (auto it = g_tracks.begin(); it != g_tracks.end(); ) {
        if (now - it->second.lastSeen > 30000)
            it = g_tracks.erase(it);
        else
            ++it;
    }
}

bool IsCharacter(const Entity& e, uint32_t localId)
{
    if (localId && e.id == localId)
        return true;
    return LooksLikeCharacter(e);
}

// Same test without an entity in hand, for the local-player pick, which has to
// ask about an id it chose on an earlier frame.
bool IsCharacterById(uint32_t id)
{
    auto it = g_tracks.find(id);
    if (it == g_tracks.end())
        return false;
    return (it->second.moved || YawIsPlayerLike(it->second.yaw)) && !it->second.mounted;
}

// ---------------------------------------------------------------------------
// Overlay
// ---------------------------------------------------------------------------

struct WindowSearch {
    DWORD pid = 0;
    HWND best = nullptr;
    LONG area = 0;
};

BOOL CALLBACK FindGameWindow(HWND hwnd, LPARAM lp)
{
    auto* ws = reinterpret_cast<WindowSearch*>(lp);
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

// The overlay renders through Direct3D 11 so Dear ImGui can drive it. GDI was
// fine for drawing six rectangles and it is hopeless for a menu: no scrollbars,
// no sliders, no font scaling. The swap chain stays on the bitblt model
// (DXGI_SWAP_EFFECT_DISCARD, one buffer) because a flip-model chain cannot be
// colour-keyed, and the colour key is what makes the window transparent.
struct Overlay {
    HWND hwnd = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain* swap = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    int width = 0;
    int height = 0;
    bool imgui = false;
};

constexpr wchar_t kOverlayClass[] = L"RosEspOverlay";

// The menu is the only thing that ever needs the mouse, so the window is
// click-through and unfocusable until it opens.
bool g_menuOpen = false;
std::atomic<bool> g_requestExit{ false };
bool g_menuKeyHeld = false;
char g_attachStatus[64] = "Starting...";
bool g_exitKeyHeld = false;
bool g_aimToggleKeyHeld = false;
bool g_silentToggleKeyHeld = false;
bool g_espToggleKeyHeld = false;

// Fast Drop runtime. Drives the NeoX collision.character physics controller via
// .data PyMethodDef / PyGetSetDef hooks (setWalkDirection, setFallSpeed,
// setGravity, verticalVelocity setter) with optional mouse+W dive assist.
enum : uint32_t {
    kFastDropSlotWalk   = 1u << 0,
    kFastDropSlotFall   = 1u << 1,
    kFastDropSlotGrav   = 1u << 2,
    kFastDropSlotVVel   = 1u << 3,
    kFastDropSlotVelInt = 1u << 4,
    kFastDropSlotAll    = kFastDropSlotWalk | kFastDropSlotFall |
                          kFastDropSlotGrav | kFastDropSlotVVel |
                          kFastDropSlotVelInt,
};

bool     g_fastDropKeyHeld = false;
bool     g_fastDropActive = false;      // Character physics boost or dive input active
bool     g_fastDropAnyWrite = false;    // at least one physics boost or dive input went out
float    g_fastDropBaseRate = 0.0f;     // m/s at the moment the drop engaged
float    g_fastDropPeakRate = 0.0f;     // m/s, highest reading while dropping
int      g_fastDropWrites = 0;          // dive input frames pushed
char     g_fastDropStatus[192] = "off";
char     g_fastDropHookStatus[128] = "idle";
uint32_t g_fastDropHookMask = 0;
uint32_t g_fastDropWalkCalls = 0;
uint32_t g_fastDropWalkMods = 0;
uint32_t g_fastDropFallCalls = 0;
uint32_t g_fastDropFallMods = 0;
uint32_t g_fastDropGravCalls = 0;
uint32_t g_fastDropGravMods = 0;
uint32_t g_fastDropVVelCalls = 0;
uint32_t g_fastDropVVelMods = 0;
uint32_t g_fastDropRestores = 0;
uint32_t g_fastDropDistSkips = 0;
float    g_fastDropLastOrigFall = 0.0f;
float    g_fastDropLastAppliedFall = 0.0f;
float    g_fastDropLastOrigGrav = 0.0f;
float    g_fastDropLastOrigWalkY = 0.0f;
float    g_fastDropLastOrigVVel = 0.0f;

int   g_fastDropSign = 1;             // +1 = positive mouse dy looks down
float g_fastDropLastStepDeg = 0.0f;   // "down" degrees the last push asked for
float g_fastDropPrevPitchDeg = 0.0f;  // pitch read back after that push
bool  g_fastDropHavePrevPitch = false;
int   g_fastDropWrongWay = 0;         // consecutive pushes that moved the wrong way
bool  g_fastDropSignLogged = false;
bool  g_fastDropWCtrl = false;        // W is down because we put it down
int   g_fastDropLastPhase = -1;       // phase of the previous frame, for the log
ULONGLONG g_fastDropLogMs = 0;

struct Settings;
void FastDropReleaseInputs(const char* why);
void DisarmFastDropHook(const Settings& s);
void ShutdownFastDropHook();

// Fast Speed runtime (strictly isolated horizontal movement multiplier).
bool      g_fastSpeedKeyHeld = false;
bool      g_fastSpeedActive = false;
char      g_fastSpeedStatus[160] = "off";
uint32_t  g_fastSpeedCalls = 0;
uint32_t  g_fastSpeedMods = 0;
uint32_t  g_fastSpeedVelIntCalls = 0;
uint32_t  g_fastSpeedRestores = 0;
uint32_t  g_fastSpeedNoFallClamps = 0;
bool      g_fastSpeedNoFallActive = false;
float     g_fastSpeedOrigMps = 0.0f;
float     g_fastSpeedAppliedMps = 0.0f;
bool      g_fastSpeedPrevActive = false;
float     g_fastSpeedPrevMult = 1.0f;
ULONGLONG g_fastSpeedLogMs = 0;
void DisarmFastSpeed(const Settings& s);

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
int  g_bindTarget = 0;        // 0 = aim key, 1 = trigger key
bool g_bindRelease = false;   // swallow the click that armed the capture
bool g_bindDown[256] = {};    // keys already held when the capture armed
ULONGLONG g_bindReadyAtMs = 0;

// Screenshot request state. The capture itself happens after the frame that
// contains the menu has been presented, so the pixels on screen are the pixels
// in the file.
bool      g_screenshotPending = false;
bool      g_screenshotKeyHeld = false;
bool      g_screenshotForcedMenu = false;   // menu drawn only for this capture
ULONGLONG g_screenshotToastUntilMs = 0;
char      g_screenshotToast[128] = {};

std::string ScreenshotDir();

void ArmKeyBind(int target)
{
    g_bindTarget = target;
    g_bindArmed = true;
    g_bindRelease = true;
    g_bindReadyAtMs = 0;
    // Anything already held is not the answer. Once a held key is released,
    // PollAimKeyBind clears its slot so it can be pressed intentionally (e.g. LMB).
    for (int vk = 0; vk < 256; ++vk)
        g_bindDown[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
}

const char* KeyName(int vk)
{
    switch (vk) {
    case 0x00:         return "none";
    case VK_LBUTTON:   return "left mouse";
    case VK_RBUTTON:   return "right mouse";
    case VK_MBUTTON:   return "middle mouse";
    case VK_XBUTTON1:  return "mouse 4";
    case VK_XBUTTON2:  return "mouse 5";
    case VK_SHIFT:     return "shift";
    case VK_CONTROL:   return "ctrl";
    case VK_MENU:      return "alt";
    case VK_LSHIFT:    return "left shift";
    case VK_RSHIFT:    return "right shift";
    case VK_LCONTROL:  return "left ctrl";
    case VK_RCONTROL:  return "right ctrl";
    case VK_LMENU:     return "left alt";
    case VK_RMENU:     return "right alt";
    case VK_SPACE:     return "space";
    case VK_TAB:       return "tab";
    case VK_CAPITAL:   return "caps lock";
    case VK_INSERT:    return "insert";
    case VK_DELETE:    return "delete";
    case VK_HOME:      return "home";
    case VK_END:       return "end";
    case VK_PRIOR:     return "page up";
    case VK_NEXT:      return "page down";
    default: break;
    }
    // One static buffer: every caller uses the string before calling again.
    static char buf[32];
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        std::snprintf(buf, sizeof(buf), "%c", static_cast<char>(vk));
    else if (vk >= VK_F1 && vk <= VK_F24)
        std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
    else
        std::snprintf(buf, sizeof(buf), "vk 0x%02X", vk);
    return buf;
}

// Called once per frame. Returns the VK that was pressed, or 0 if nothing was.
// Escape cancels without binding, which is the only way out other than picking
// a key.
int PollAimKeyBind()
{
    if (!g_bindArmed)
        return 0;

    // Wait for the click that armed the capture to come up, then clear LMB
    // from g_bindDown so a fresh left click can be bound cleanly.
    if (g_bindRelease) {
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
            return 0;
        g_bindDown[VK_LBUTTON] = false;
        g_bindRelease = false;
        g_bindReadyAtMs = GetTickCount64() + 100;
        return 0;
    }

    if (GetTickCount64() < g_bindReadyAtMs)
        return 0;

    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
        g_bindArmed = false;
        return 0;
    }

    for (int vk = 1; vk < 256; ++vk) {
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (!down) {
            g_bindDown[vk] = false;
            continue;
        }
        if (g_bindDown[vk])
            continue;   // still held from before capture armed
        g_bindArmed = false;
        return vk;
    }
    return 0;
}

void ReleaseTarget(Overlay& ov)
{
    if (ov.rtv) {
        ov.rtv->Release();
        ov.rtv = nullptr;
    }
}

bool CreateDevice(Overlay& ov)
{
    static const D3D_FEATURE_LEVEL want[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        want, static_cast<UINT>(sizeof(want) / sizeof(want[0])), D3D11_SDK_VERSION,
        &ov.device, &got, &ov.ctx);
    if (FAILED(hr) || !ov.device || !ov.ctx) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            want, static_cast<UINT>(sizeof(want) / sizeof(want[0])), D3D11_SDK_VERSION,
            &ov.device, &got, &ov.ctx);
    }
    return SUCCEEDED(hr) && ov.device && ov.ctx;
}

bool CreateTarget(Overlay& ov, int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (ov.swap && ov.rtv && ov.width == width && ov.height == height)
        return true;

    ReleaseTarget(ov);

    if (ov.swap) {
        if (FAILED(ov.swap->ResizeBuffers(0, static_cast<UINT>(width),
                                          static_cast<UINT>(height),
                                          DXGI_FORMAT_UNKNOWN, 0)))
            return false;
    } else {
        IDXGIDevice* dxgiDevice = nullptr;
        if (FAILED(ov.device->QueryInterface(__uuidof(IDXGIDevice),
                                             reinterpret_cast<void**>(&dxgiDevice))))
            return false;
        // Minimize GPU/DWM frame queuing delay from DXGI's default 3 frames down to 1.
        {
            IDXGIDevice1* dxgiDevice1 = nullptr;
            if (SUCCEEDED(dxgiDevice->QueryInterface(__uuidof(IDXGIDevice1),
                                                     reinterpret_cast<void**>(&dxgiDevice1))) &&
                dxgiDevice1) {
                dxgiDevice1->SetMaximumFrameLatency(1);
                dxgiDevice1->Release();
            }
        }
        IDXGIAdapter* adapter = nullptr;
        dxgiDevice->GetAdapter(&adapter);
        IDXGIFactory* factory = nullptr;
        if (adapter)
            adapter->GetParent(__uuidof(IDXGIFactory),
                               reinterpret_cast<void**>(&factory));

        bool ok = false;
        if (factory) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 1;
            sd.BufferDesc.Width = static_cast<UINT>(width);
            sd.BufferDesc.Height = static_cast<UINT>(height);
            sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.BufferDesc.RefreshRate.Numerator = 60;
            sd.BufferDesc.RefreshRate.Denominator = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = ov.hwnd;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            ok = SUCCEEDED(factory->CreateSwapChain(ov.device, &sd, &ov.swap));
            factory->Release();
        }
        if (adapter)
            adapter->Release();
        if (dxgiDevice)
            dxgiDevice->Release();
        if (!ok)
            return false;
    }

    ID3D11Texture2D* back = nullptr;
    if (FAILED(ov.swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                  reinterpret_cast<void**>(&back))) || !back)
        return false;
    const HRESULT hr = ov.device->CreateRenderTargetView(back, nullptr, &ov.rtv);
    back->Release();
    if (FAILED(hr))
        return false;

    ov.width = width;
    ov.height = height;
    return true;
}

void DestroySurface(Overlay& ov)
{
    ShutdownSkeletonState();
    if (ov.imgui) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        ov.imgui = false;
    }
    ReleaseTarget(ov);
    if (ov.swap) { ov.swap->Release(); ov.swap = nullptr; }
    if (ov.ctx) { ov.ctx->Release(); ov.ctx = nullptr; }
    if (ov.device) { ov.device->Release(); ov.device = nullptr; }
    ov.width = 0;
    ov.height = 0;
}

// True when the game window, or any window owned by the same process, has
// focus. Checking the exact HWND alone is not enough: the engine creates and
// focuses child windows of its own while the top-level one stays the parent.
bool IsGameForeground(HWND game)
{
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

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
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

bool CreateOverlay(Overlay& ov, HINSTANCE instance)
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOverlayClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    // WS_EX_TRANSPARENT makes the window click-through, WS_EX_NOACTIVATE keeps
    // the game focused, WS_EX_TOOLWINDOW keeps it out of the taskbar and out
    // of any alt-tab list the anti-cheat might walk.
    ov.hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kOverlayClass, L"AEGIS ESP", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
    if (!ov.hwnd)
        return false;

    // Use DWM per-pixel alpha composition (LWA_ALPHA + full-sheet DWM frame
    // extension). Works reliably across all Windows 10 & Windows 11 builds/GPUs
    // where LWA_COLORKEY with DX11 swapchains can render invisible.
    SetLayeredWindowAttributes(ov.hwnd, RGB(0, 0, 0), 255, LWA_ALPHA);
    const MARGINS margins = { -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(ov.hwnd, &margins);

    if (!CreateDevice(ov))
        return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the config lives in our own file
    io.LogFilename = nullptr;
    nl::InitFontsAndStyle(io);

    if (!ImGui_ImplWin32_Init(ov.hwnd))
        return false;
    if (!ImGui_ImplDX11_Init(ov.device, ov.ctx))
        return false;
    ov.imgui = true;
    return true;
}

bool  g_streamProofApplied = false;
bool  g_streamProofInit = false;
DWORD g_streamProofAffinity = WDA_NONE;

// Applies DWM capture exclusion (WDA_EXCLUDEFROMCAPTURE on Windows 10 2004+ /
// Windows 11, with WDA_MONITOR fallback on older builds) so the overlay and
// menu stay visible on the local monitor while hidden from OBS, Discord,
// Twitch, YouTube, Kick, TikTok Live, Zoom, Teams, DXGI Desktop Duplication,
// Windows Graphics Capture, and BitBlt captures.
void SyncStreamProof(HWND hwnd, bool enable, bool forceVerify = false)
{
    if (!hwnd)
        return;
    if (g_streamProofInit && !forceVerify && enable == g_streamProofApplied)
        return;

    const DWORD want = enable ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
    if (g_streamProofInit && enable == g_streamProofApplied) {
        DWORD current = WDA_NONE;
        if (GetWindowDisplayAffinity(hwnd, &current) &&
            (current == want || (enable && current == WDA_MONITOR))) {
            g_streamProofAffinity = current;
            return;
        }
    }

    DWORD desired = want;
    BOOL ok = SetWindowDisplayAffinity(hwnd, desired);
    if (!ok && enable) {
        desired = WDA_MONITOR;
        ok = SetWindowDisplayAffinity(hwnd, desired);
    }

    DWORD verified = WDA_NONE;
    if (GetWindowDisplayAffinity(hwnd, &verified))
        g_streamProofAffinity = verified;
    else
        g_streamProofAffinity = ok ? desired : WDA_NONE;

    g_streamProofApplied = enable;
    g_streamProofInit = true;

    std::printf("stream proof %s (affinity 0x%02lX%s)\n",
                enable ? "ON" : "OFF",
                static_cast<unsigned long>(g_streamProofAffinity),
                !ok ? ", SetWindowDisplayAffinity failed" : "");
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

struct Settings {
    // Out-of-the-box defaults match Preset 0 ("Best Config") so any fresh run
    // starts immediately in a tuned, ready-to-play configuration.
    bool enabled = true;           // master ESP toggle (ON by default; toggleable via Menu or F1)
    bool showAll = true;           // internal filter: players + vehicles only
    bool showHud = false;
    bool drawSelf = false;     // your own box; off unless asked for
    bool drawBox = true;
    bool drawSkeleton = true;
    float skeletonThickness = 1.6f;
    float skeletonColor[4] = { 1.00f, 0.92f, 0.25f, 1.00f };
    bool drawNames = true;
    bool drawLabel = true;
    bool drawVehicles = true;  // vehicles are named, not mistaken for players
    // The capsule in the descriptor sets the height per archetype, so these are
    // only the fallback for a model whose descriptor could not be read, plus a
    // trim for the cases where the capsule and the visible mesh disagree.
    float boxOffset = 0.0f;    // trim in world units; negative walks the box down
    float boxHeight = 20.0f;   // fallback only, used when no capsule is present
    float crouchScale = 0.78f; // visual height scale for crouched 14u capsule
    int maxDistance = 10000;   // world units (0 = unlimited, else max draw distance)

    // Airborne display. Both of these are read-only on purpose: the descent
    // number comes from UpdateAirTracking, which measures the position stream,
    // because this engine exposes no writable descent, gravity or move-speed
    // field at any offset that has been proven (OFFSETS.txt section 3 records
    // +0x1C rubber-banding and +0x28 as a constant, both tested).
    bool  airTags = true;        // phase + measured descent on every jumper
    bool  fastDropMeter = true;  // your own descent, drawn over the HUD
    // Fast Drop (Character physics hook + optional dive input assist).
    // Hooks the NeoX collision.character .data PyMethodDef / PyGetSetDef slots
    // to scale fallSpeed, gravity, verticalVelocity, and walkDirection.y while
    // airborne, with automatic ground/disarm restoration.
    bool  fastDropArmed = true;
    int   fastDropKey = VK_F7;        // F7 toggles (or holds) Fast Drop in game
    float fastDropSpeedMult = 2.5f;   // descent speed multiplier (1.0x .. 6.0x)
    bool  fastDropCanopy = true;      // also accelerate under parachute canopy
    bool  fastDropHoldMode = false;   // false = toggle key, true = hold key
    bool  fastDropDiveAssist = false; // optional SendInput mouse-down + W assist
    float fastDropPitchDeg = 75.0f;   // dive angle below horizon (assist mode)
    bool  fastDropHoldW = true;       // hold forward W (assist mode)

    // Fast Speed: independent horizontal movement multiplier (scales Character
    // walkDirection X/Z uniformly; supports both slow-down <1.0x and boost >1.0x).
    bool  fastSpeedEnabled = false;
    float fastSpeedMult = 1.50f;      // horizontal speed multiplier (0.25x .. 5.00x)
    bool  fastSpeedNoFall = true;     // clamp downward fall speed while fast speed is active
    int   fastSpeedKey = VK_F10;      // F10 toggles Fast Speed in game
    // Landing watch. The damage itself is applied by the game's landing handler
    // and this client owns no field that suppresses it, so this arms
    // measurement, not immunity - see UpdateLandingWatch().
    bool  noFallDamage = true;
    float airMinFall = 0.0f;     // m/s; below this a jumper is not shown as falling
    float airSmooth = 0.55f;     // 0 = raw per-frame, 0.9 = almost static

    // Aimbot: bone-bound live targeting with scope-scaled FOV cone, target lock,
    // low-pass delta filtering, velocity prediction, frame-rate-independent
    // smoothing, hold/toggle activation, visibility/downed/team filtering.
    bool aimbot = true;
    int aimPreset = 4;             // 0 = Smooth, 1 = Legit, 2 = Snap, 3 = Blatant, 4 = Custom
    int aimKey = VK_SHIFT;         // Shift key by default; 0 means always on (or LMB-only if aimAlsoLmb is set)
    int aimToggleKey = VK_F8;      // F8 toggles Enable Aimbot master switch
    bool aimAlsoLmb = false;       // also engage aimbot while holding left mouse button (OFF by default)
    int aimMode = 0;               // 0 = mouse (SendInput), 1 = memory (auto-fallback)
    int aimActivation = 0;         // 0 = hold, 1 = toggle
    int aimBone = 0;               // 0 = crown, 1 = head, 2 = neck, 3 = chest, 4 = pelvis
    float aimCrownOffset = 1.35f;  // upward offset from biped head joint to skull center/crown (world units)
    float aimFovDeg = 6.0f;        // base hipfire angular FOV cone in degrees
    float aimSmoothFactor = 3.5f;  // 1.0 = instant, higher = slower (dt-normalized)
    float aimFilter = 0.75f;       // low-pass keep weight (0.75 -> prev*0.75 + new*0.25 at 60Hz)
    float aimGain = 1.35f;         // mouse counts per projected pixel
    float aimHead = 0.88f;         // fallback height fraction when rig unstreamed
    int aimMaxDistance = 10000;     // world units (0 = unlimited)
    bool aimVisCheck = false;      // optional rig render-frame freshness check
    bool aimSkipDowned = true;     // reject dead / downed / knocked targets
    bool teamFilter = true;        // exclude squadmates from ESP, radar, and targeting
    bool skipBots = false;         // optional bot exclusion alongside teammate/spectator filter
    bool aimHitscan = true;        // lock directly onto target bone (disable velocity lead)
    float aimProjSpeed = 8000.0f;  // world units/sec (~800 m/s rifle round)
    bool aimRcs = false;           // subtract live camera recoil/punch angle
    float aimRcsStrength = 1.0f;   // recoil compensation multiplier
    bool showFov = false;          // draw projected FOV cone circle (OFF by default)
    float fovColor[4] = { 1.00f, 0.35f, 0.35f, 0.85f };
    float aimLead = 0.00f;         // legacy config field (superseded by aimProjSpeed)

    // Vehicles are drawn as named boxes on their own switch. Hiding them is a
    // separate, harder switch: it drops them before anything is drawn at all,
    // including the model-name label, so a parked bike cannot leave a name
    // floating over nothing.
    bool hideVehicles = false;
    // Radar. A top-down picture of the same entity list the boxes come from,
    // rotated so the camera's forward points up. Every dot is a position that
    // was read this frame, so the radar and the boxes cannot disagree.
    bool showRadar = false;
    float radarRange = 600.0f;   // world units, 60 m
    float radarSize = 190.0f;    // diameter in pixels
    float radarColor[4] = { 0.20f, 0.85f, 0.45f, 1.00f };
    // Snaplines: one line from the bottom edge of the screen to the foot of each
    // box. At range the box is a few pixels and the label is unreadable, but the
    // angle of the line still says exactly where to turn.
    bool showSnaplines = false;
    float snaplineColor[4] = { 0.20f, 0.85f, 0.45f, 0.55f };
    // Off-screen arrows. An enemy outside the view is otherwise only a dot on
    // the radar; the arrow puts him on the edge of the screen, in the direction
    // the projection already computed.
    bool showOffscreen = true;
    float offscreenColor[4] = { 1.00f, 0.45f, 0.20f, 0.95f };
    float boxColor[4] = { 0.10f, 0.90f, 0.40f, 1.00f };
    float textColor[4] = { 0.95f, 0.95f, 0.95f, 1.00f };
    float localColor[4] = { 0.30f, 0.65f, 1.00f, 1.00f };
    float vehicleColor[4] = { 0.85f, 0.75f, 0.20f, 1.00f };
    uint32_t localPlayerId = 0;

    // Friend marking. There is no team field in this client - six hunts and a
    // string sweep found nothing keyed by team - so the account handle is the
    // only per-player identity it gives up that is stable for a whole match.
    // The list is comma separated and matched case-insensitively.
    char friendSpec[256] = "";
    bool friendSkipAim = true;   // keep the aim off a marked handle
    float friendColor[4] = { 0.35f, 0.72f, 1.00f, 1.00f };
    int friendKey = 0;           // unbound by default so F8 is dedicated to Aimbot toggle

    // Enhanced ESP visuals (Best Config tuned defaults).
    int   boxStyle = 1;                  // 0 = full, 1 = corner, 2 = 3d oriented
    bool  boxOutline = true;             // dark outline around box edges
    bool  boxAccent = false;             // non-occluding inner accent brackets
    bool  drawHealthBar = true;          // live HP bar from entity Python __dict__
    int   healthBarPos = 0;              // 0 = left side, 1 = bottom
    bool  drawHealthText = false;        // numeric HP readout when damaged
    bool  drawHeadDot = false;           // distance-scaled head circle & dot
    float headColor[4] = { 1.00f, 0.30f, 0.35f, 1.00f };
    bool  visColorSplit = true;          // visible vs occluded rig color split
    float visColor[4] = { 0.20f, 0.95f, 0.45f, 1.00f };
    float occColor[4] = { 0.95f, 0.34f, 0.25f, 1.00f };
    bool  drawEnemyLaser = false;        // enemy weapon muzzle / view ray
    float laserLength = 35.0f;           // world units (3.5m default)
    float laserColor[4] = { 1.00f, 0.38f, 0.25f, 1.00f };
    bool  lookingAtYouAlert = true;      // alert when enemy aims within cone of camera
    float lookingAtYouDeg = 12.0f;       // half-angle cone in degrees
    bool  drawBadges = true;             // DOWN / BOT / T# / PARA / VEH / AIMING badges
    bool  teamColorMode = false;         // deterministic per-squad color from teamId
    float downedColor[4] = { 0.65f, 0.65f, 0.75f, 1.00f };
    float botColor[4] = { 0.95f, 0.74f, 0.25f, 1.00f };
    bool  showThreatHud = true;          // top-center proximity & aiming alert banner
    float threatRadius = 500.0f;         // world units (50m default)
    bool  radarShowFacing = true;        // enemy facing chevron on radar
    bool  radarShowRings = true;         // meter labels on radar distance rings
    bool  offscreenShowDist = true;      // meter label & proximity scaling on off-screen arrows
    bool  dynamicEspFade = true;         // distance-based fade & clutter culling
    int   skeletonMaxDist = 10000;       // world units (1000m default — visible at all ranges)
    int   detailMaxDist = 5000;          // world units (500m default when dynamic fade is on)
    float fadeStartDist = 1500.0f;       // world units (150m default)
    int   menuKey = VK_INSERT;           // toggle/close menu hotkey (default INSERT)
    int   exitKey = VK_END;              // close cheat hotkey (default END)
    int   screenshotKey = VK_F6;         // capture key (game + overlay + menu)
    int   espToggleKey = VK_F1;          // toggles Enable ESP (was a hardcoded F1 poll)
    bool  screenshotIncludeMenu = true;  // menu is drawn into the capture even when closed
    bool  showWatermark = true;          // top-right Aegis Crimson Obsidian watermark pill
    bool  streamProof = false;           // exclude overlay & menu from screen/stream capture
    // Café-box budget mode. Off by default so a normal machine keeps the exact
    // 120 Hz behaviour; on, the overlay paces at 60 Hz and refreshes the scene
    // rig list every other frame. Nothing is disabled - only the refresh rate
    // of work that is already a frame or two stale inside the game engine.
    bool  lowEndMode = false;
    bool  cameraFovOverride = false;     // adjust live camera vertical FOV via projection matrix
    float cameraFovDeg = 65.0f;          // target vertical FOV in degrees (game default ~50)
    bool  cameraFovSkipAds = true;       // auto-pause camera FOV override while scoped / ADS
    bool  silentAim = true;              // ray-redirect targeting ON by default
    int   silentAimKey = VK_LBUTTON;     // Left Click activation bind by default
    int   silentToggleKey = VK_F9;       // F9 toggles Enable Silent Aim master switch
    float silentAimFov = 8.0f;           // angular FOV cone in degrees (8 deg default)
    int   silentAimBone = 0;             // 0 = crown, 1 = head, 2 = neck, 3 = chest, 4 = pelvis
    bool  silentAimLmbOnly = true;       // only redirect rays while silentAimKey is held
    bool  silentAimRayHook = true;       // also redirect long forward scene_col.hit_by_ray queries
    bool  silentAimPredict = true;       // apply velocity lead prediction when projectile speed is active
    bool  silentAimDrawFov = false;      // draw FOV ring and locked target bone marker (OFF by default)
    int   silentAimHitChance = 100;      // per-shot probability (10..100%)
    int   silentAimMaxDist = 10000;      // world units, 0 = unlimited (own budget, not the aimbot's)
    bool  silentAimLockStick = true;     // hold the lock until a challenger is clearly closer
    float silentAimMinDot = 0.85f;       // stub gate: min dot(ray, camera forward) to redirect
    bool  silentAimBodyCone = true;      // count a body part in the cone, not just the aim point
    int   activeConfigPreset = 0;        // 0 = Best Config, 1 = Legit, 2 = Aggressive, 3 = Performance, 4 = Custom
};

// ---------------------------------------------------------------------------
// Config
//
// The overlay runs elevated from a scheduled task, so the working directory is
// not the one it was launched from. The path is resolved next to the binary
// instead, which is the only place guaranteed to be writable and stable.
// ---------------------------------------------------------------------------

std::string ConfigPath()
{
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n)
        return "rosesp.ini";
    std::wstring w(path, n);
    const size_t slash = w.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        w.resize(slash + 1);
    w += L"rosesp.ini";
    char narrow[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, narrow, sizeof(narrow), nullptr, nullptr);
    return std::string(narrow);
}

std::string ConfigSlotPath(int slot)
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    else
        p.clear();
    char name[32]{};
    std::snprintf(name, sizeof(name), "rosesp_slot%d.ini", (std::max)(1, (std::min)(3, slot)));
    p += name;
    return p;
}

bool ConfigSlotExists(int slot)
{
    const std::string p = ConfigSlotPath(slot);
    const DWORD attr = GetFileAttributesA(p.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

const char* ConfigPresetName(int preset)
{
    switch (preset) {
    case 0:  return "Best Config";
    case 1:  return "Legit";
    case 2:  return "Aggressive";
    case 3:  return "Performance";
    default: return "Custom";
    }
}

// Same folder as the config. The dump answers questions the screen cannot: what
// a mounted character's entity record actually contains, and whether it is in
// the list at all.
std::string DumpPath()
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    p += "rosesp_entities.txt";
    return p;
}

// ---------------------------------------------------------------------------
// Team snap
//
// The last unknown that actually costs rounds. There is no team field yet, and
// the aim paths had no friendly gate until the handle list landed - and the
// handle list only covers people whose account string the client holds, which
// turns out to be nobody but the local player.
//
// So: dump the raw record of every character, twice, eight seconds apart. A
// field that is a team id has to survive both rounds unchanged, hold two or
// three distinct values across the cast, and split the cast into groups of
// similar size. Whatever the local player himself carries is his team by
// definition, so the split does not need to be guessed - it is anchored on him.
// ---------------------------------------------------------------------------
void WriteTeamSnap(const EntityList& entities, uint32_t localId, int round)
{
    std::string path = DumpPath();
    const size_t slash = path.find_last_of("\\/");
    if (slash != std::string::npos)
        path.resize(slash + 1);
    path += "rosesp_teamsnap.txt";

    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), round == 0 ? "w" : "a") != 0 || !f)
        return;

    constexpr SIZE_T kWindow = 0x800;
    std::vector<uint8_t> buf(kWindow);

    std::fprintf(f, "round %d  local %u  ents %zu\n",
                 round, localId, entities.items.size());

    for (const auto& e : entities.items) {
        if (!IsCharacter(e, localId) || e.synthetic || !e.address)
            continue;
        SIZE_T got = 0;
        ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(e.address),
                          buf.data(), kWindow, &got);
        if (got < 64)
            continue;
        std::fprintf(f, "ent %u h %.1f d %.1f bytes %zu\n", e.id,
                     static_cast<double>(e.bodyHeight),
                     static_cast<double>(e.distance),
                     static_cast<size_t>(got));
        for (size_t i = 0; i < got; i += 32) {
            const size_t n = (std::min)(static_cast<size_t>(32), got - i);
            for (size_t k = 0; k < n; ++k)
                std::fprintf(f, "%02X", buf[i + k]);
            std::fprintf(f, "\n");
        }
    }
    std::fclose(f);
}

bool SaveConfigToPath(const Settings& s, const std::string& path)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "w") != 0 || !f)
        return false;
    std::fprintf(f, "config_preset %d\n", s.activeConfigPreset);
    std::fprintf(f, "enable_esp %d\n", s.enabled ? 1 : 0);
    std::fprintf(f, "enable_aimbot %d\n", s.aimbot ? 1 : 0);
    std::fprintf(f, "draw_box %d\n", s.drawBox ? 1 : 0);
    std::fprintf(f, "draw_skeleton %d\n", s.drawSkeleton ? 1 : 0);
    std::fprintf(f, "skeleton_thickness %.3f\n", static_cast<double>(s.skeletonThickness));
    std::fprintf(f, "skeleton_color %.3f %.3f %.3f\n",
                 s.skeletonColor[0], s.skeletonColor[1], s.skeletonColor[2]);
    std::fprintf(f, "draw_names %d\n", s.drawNames ? 1 : 0);
    std::fprintf(f, "draw_label %d\n", s.drawLabel ? 1 : 0);
    std::fprintf(f, "air_tags %d\n", s.airTags ? 1 : 0);
    std::fprintf(f, "fast_drop_meter %d\n", s.fastDropMeter ? 1 : 0);
    std::fprintf(f, "air_min_fall %.2f\n", s.airMinFall);
    std::fprintf(f, "air_smooth %.2f\n", s.airSmooth);
    std::fprintf(f, "draw_self %d\n", s.drawSelf ? 1 : 0);
    std::fprintf(f, "draw_vehicles %d\n", s.drawVehicles ? 1 : 0);
    std::fprintf(f, "show_hud %d\n", s.showHud ? 1 : 0);
    std::fprintf(f, "box_height %.3f\n", static_cast<double>(s.boxHeight));
    std::fprintf(f, "box_offset %.3f\n", static_cast<double>(s.boxOffset));
    std::fprintf(f, "crouch_scale %.3f\n", static_cast<double>(s.crouchScale));
    std::fprintf(f, "max_distance %d\n", s.maxDistance);
    std::fprintf(f, "aim_key %d\n", s.aimKey);
    std::fprintf(f, "aim_toggle_key %d\n", s.aimToggleKey);
    std::fprintf(f, "aim_also_lmb %d\n", s.aimAlsoLmb ? 1 : 0);
    std::fprintf(f, "aim_preset %d\n", s.aimPreset);
    std::fprintf(f, "aim_mode %d\n", s.aimMode);
    std::fprintf(f, "aim_activation %d\n", s.aimActivation);
    std::fprintf(f, "aim_bone %d\n", s.aimBone);
    std::fprintf(f, "aim_crown_offset %.3f\n", static_cast<double>(s.aimCrownOffset));
    std::fprintf(f, "aim_fov_deg %.3f\n", static_cast<double>(s.aimFovDeg));
    std::fprintf(f, "aim_smooth_factor %.3f\n", static_cast<double>(s.aimSmoothFactor));
    std::fprintf(f, "aim_filter %.3f\n", static_cast<double>(s.aimFilter));
    std::fprintf(f, "aim_gain %.3f\n", static_cast<double>(s.aimGain));
    std::fprintf(f, "aim_head %.3f\n", static_cast<double>(s.aimHead));
    std::fprintf(f, "aim_range %d\n", s.aimMaxDistance);
    std::fprintf(f, "aim_vis_check %d\n", s.aimVisCheck ? 1 : 0);
    std::fprintf(f, "aim_skip_downed %d\n", s.aimSkipDowned ? 1 : 0);
    std::fprintf(f, "team_filter %d\n", s.teamFilter ? 1 : 0);
    std::fprintf(f, "skip_bots %d\n", s.skipBots ? 1 : 0);
    std::fprintf(f, "aim_hitscan %d\n", s.aimHitscan ? 1 : 0);
    std::fprintf(f, "aim_proj_speed %.1f\n", static_cast<double>(s.aimProjSpeed));
    std::fprintf(f, "aim_rcs %d\n", s.aimRcs ? 1 : 0);
    std::fprintf(f, "aim_rcs_strength %.3f\n", static_cast<double>(s.aimRcsStrength));
    std::fprintf(f, "show_fov %d\n", s.showFov ? 1 : 0);
    std::fprintf(f, "fov_color %.3f %.3f %.3f\n",
                 s.fovColor[0], s.fovColor[1], s.fovColor[2]);
    std::fprintf(f, "hide_vehicles %d\n", s.hideVehicles ? 1 : 0);
    std::fprintf(f, "show_radar %d\n", s.showRadar ? 1 : 0);
    std::fprintf(f, "radar_range %.3f\n", static_cast<double>(s.radarRange));
    std::fprintf(f, "radar_size %.3f\n", static_cast<double>(s.radarSize));
    std::fprintf(f, "radar_color %.3f %.3f %.3f\n",
                 s.radarColor[0], s.radarColor[1], s.radarColor[2]);
    std::fprintf(f, "show_snaplines %d\n", s.showSnaplines ? 1 : 0);
    std::fprintf(f, "snapline_color %.3f %.3f %.3f %.3f\n",
                 s.snaplineColor[0], s.snaplineColor[1],
                 s.snaplineColor[2], s.snaplineColor[3]);
    std::fprintf(f, "show_offscreen %d\n", s.showOffscreen ? 1 : 0);
    std::fprintf(f, "offscreen_color %.3f %.3f %.3f\n",
                 s.offscreenColor[0], s.offscreenColor[1], s.offscreenColor[2]);
    std::fprintf(f, "box_color %.3f %.3f %.3f\n", s.boxColor[0], s.boxColor[1], s.boxColor[2]);
    std::fprintf(f, "text_color %.3f %.3f %.3f\n", s.textColor[0], s.textColor[1], s.textColor[2]);
    std::fprintf(f, "vehicle_color %.3f %.3f %.3f\n",
                 s.vehicleColor[0], s.vehicleColor[1], s.vehicleColor[2]);
    // One token on purpose: the reader below is a token scanner, and a handle
    // with a space in it would split the line. Commas survive, and the list is
    // rebuilt from them on load.
    {
        char flat[sizeof(s.friendSpec)]{};
        size_t w = 0;
        for (size_t r = 0; s.friendSpec[r] && w + 1 < sizeof(flat); ++r)
            if (s.friendSpec[r] != ' ' && s.friendSpec[r] != '\t')
                flat[w++] = s.friendSpec[r];
        std::fprintf(f, "friend_list %s\n", flat[0] ? flat : "-");
    }
    std::fprintf(f, "friend_skip_aim %d\n", s.friendSkipAim ? 1 : 0);
    std::fprintf(f, "friend_color %.3f %.3f %.3f\n",
                 s.friendColor[0], s.friendColor[1], s.friendColor[2]);
    std::fprintf(f, "friend_key %d\n", s.friendKey);
    std::fprintf(f, "box_style %d\n", s.boxStyle);
    std::fprintf(f, "box_outline %d\n", s.boxOutline ? 1 : 0);
    std::fprintf(f, "box_accent %d\n", s.boxAccent ? 1 : 0);
    std::fprintf(f, "draw_health_bar %d\n", s.drawHealthBar ? 1 : 0);
    std::fprintf(f, "health_bar_pos %d\n", s.healthBarPos);
    std::fprintf(f, "draw_health_text %d\n", s.drawHealthText ? 1 : 0);
    std::fprintf(f, "draw_head_dot %d\n", s.drawHeadDot ? 1 : 0);
    std::fprintf(f, "head_color %.3f %.3f %.3f\n", s.headColor[0], s.headColor[1], s.headColor[2]);
    std::fprintf(f, "vis_color_split %d\n", s.visColorSplit ? 1 : 0);
    std::fprintf(f, "vis_color %.3f %.3f %.3f\n", s.visColor[0], s.visColor[1], s.visColor[2]);
    std::fprintf(f, "occ_color %.3f %.3f %.3f\n", s.occColor[0], s.occColor[1], s.occColor[2]);
    std::fprintf(f, "draw_enemy_laser %d\n", s.drawEnemyLaser ? 1 : 0);
    std::fprintf(f, "laser_length %.3f\n", static_cast<double>(s.laserLength));
    std::fprintf(f, "laser_color %.3f %.3f %.3f\n", s.laserColor[0], s.laserColor[1], s.laserColor[2]);
    std::fprintf(f, "looking_at_you_alert %d\n", s.lookingAtYouAlert ? 1 : 0);
    std::fprintf(f, "looking_at_you_deg %.3f\n", static_cast<double>(s.lookingAtYouDeg));
    std::fprintf(f, "draw_badges %d\n", s.drawBadges ? 1 : 0);
    std::fprintf(f, "team_color_mode %d\n", s.teamColorMode ? 1 : 0);
    std::fprintf(f, "downed_color %.3f %.3f %.3f\n", s.downedColor[0], s.downedColor[1], s.downedColor[2]);
    std::fprintf(f, "bot_color %.3f %.3f %.3f\n", s.botColor[0], s.botColor[1], s.botColor[2]);
    std::fprintf(f, "show_threat_hud %d\n", s.showThreatHud ? 1 : 0);
    std::fprintf(f, "threat_radius %.3f\n", static_cast<double>(s.threatRadius));
    std::fprintf(f, "radar_show_facing %d\n", s.radarShowFacing ? 1 : 0);
    std::fprintf(f, "radar_show_rings %d\n", s.radarShowRings ? 1 : 0);
    std::fprintf(f, "offscreen_show_dist %d\n", s.offscreenShowDist ? 1 : 0);
    std::fprintf(f, "dynamic_esp_fade %d\n", s.dynamicEspFade ? 1 : 0);
    std::fprintf(f, "skeleton_max_dist %d\n", s.skeletonMaxDist);
    std::fprintf(f, "detail_max_dist %d\n", s.detailMaxDist);
    std::fprintf(f, "fade_start_dist %.3f\n", static_cast<double>(s.fadeStartDist));
    // Menu & close-cheat hotkeys are session-only: always store defaults (INSERT / END)
    // so closing and reopening the cheat always resets both binds to default.
    std::fprintf(f, "menu_key %d\n", VK_INSERT);
    std::fprintf(f, "exit_key %d\n", VK_END);
    std::fprintf(f, "screenshot_key %d\n", s.screenshotKey);
    std::fprintf(f, "esp_toggle_key %d\n", s.espToggleKey);
    std::fprintf(f, "no_fall_damage %d\n", s.noFallDamage ? 1 : 0);
    std::fprintf(f, "fast_drop_armed %d\n", s.fastDropArmed ? 1 : 0);
    std::fprintf(f, "fast_drop_key %d\n", s.fastDropKey);
    std::fprintf(f, "fast_drop_speed %.3f\n", static_cast<double>(s.fastDropSpeedMult));
    std::fprintf(f, "fast_drop_canopy %d\n", s.fastDropCanopy ? 1 : 0);
    std::fprintf(f, "fast_drop_hold_mode %d\n", s.fastDropHoldMode ? 1 : 0);
    std::fprintf(f, "fast_drop_dive_assist %d\n", s.fastDropDiveAssist ? 1 : 0);
    std::fprintf(f, "fast_drop_pitch %.3f\n", static_cast<double>(s.fastDropPitchDeg));
    std::fprintf(f, "fast_drop_hold_w %d\n", s.fastDropHoldW ? 1 : 0);
    std::fprintf(f, "fast_speed_enabled %d\n", s.fastSpeedEnabled ? 1 : 0);
    std::fprintf(f, "fast_speed_mult %.3f\n", static_cast<double>(s.fastSpeedMult));
    std::fprintf(f, "fast_speed_no_fall %d\n", s.fastSpeedNoFall ? 1 : 0);
    std::fprintf(f, "fast_speed_key %d\n", s.fastSpeedKey);
    std::fprintf(f, "screenshot_include_menu %d\n", s.screenshotIncludeMenu ? 1 : 0);
    std::fprintf(f, "show_watermark %d\n", s.showWatermark ? 1 : 0);
    std::fprintf(f, "stream_proof %d\n", s.streamProof ? 1 : 0);
    std::fprintf(f, "low_end_mode %d\n", s.lowEndMode ? 1 : 0);
    std::fprintf(f, "camera_fov_override %d\n", s.cameraFovOverride ? 1 : 0);
    std::fprintf(f, "camera_fov_deg %.3f\n", static_cast<double>(s.cameraFovDeg));
    std::fprintf(f, "camera_fov_skip_ads %d\n", s.cameraFovSkipAds ? 1 : 0);
    std::fprintf(f, "silent_aim %d\n", s.silentAim ? 1 : 0);
    std::fprintf(f, "silent_key %d\n", s.silentAimKey);
    std::fprintf(f, "silent_toggle_key %d\n", s.silentToggleKey);
    std::fprintf(f, "silent_fov %.3f\n", static_cast<double>(s.silentAimFov));
    std::fprintf(f, "silent_bone %d\n", s.silentAimBone);
    std::fprintf(f, "silent_lmb_only %d\n", s.silentAimLmbOnly ? 1 : 0);
    std::fprintf(f, "silent_ray_hook %d\n", s.silentAimRayHook ? 1 : 0);
    std::fprintf(f, "silent_predict %d\n", s.silentAimPredict ? 1 : 0);
    std::fprintf(f, "silent_draw_fov %d\n", s.silentAimDrawFov ? 1 : 0);
    std::fprintf(f, "silent_hit_chance %d\n", s.silentAimHitChance);
    std::fprintf(f, "silent_max_dist %d\n", s.silentAimMaxDist);
    std::fprintf(f, "silent_min_dot %.3f\n", static_cast<double>(s.silentAimMinDot));
    std::fprintf(f, "silent_body_cone %d\n", s.silentAimBodyCone ? 1 : 0);
    std::fprintf(f, "silent_lock_stick %d\n", s.silentAimLockStick ? 1 : 0);
    std::fclose(f);
    return true;
}

void SaveConfig(const Settings& s)
{
    SaveConfigToPath(s, ConfigPath());
}

// Built-in configuration presets so new users launch straight into a tuned
// setup and can switch profiles with one click in SYSTEM -> Configs / Settings.
//   0 = Best Config (Recommended)
//   1 = Legit / Low-Profile
//   2 = Aggressive
//   3 = Performance (Low-End PC)
void ApplyConfigPreset(Settings& s, int preset, bool preserveBindsAndFriends = true)
{
    const int clampedPreset = (preset >= 0 && preset <= 3) ? preset : 0;
    const uint32_t keepLocalId = s.localPlayerId;
    char keepFriends[sizeof(s.friendSpec)]{};
    std::memcpy(keepFriends, s.friendSpec, sizeof(keepFriends));
    const int keepAimKey      = s.aimKey;
    const int keepAimTogKey   = s.aimToggleKey;
    const int keepSilKey      = s.silentAimKey;
    const int keepSilTogKey   = s.silentToggleKey;
    const int keepEspTogKey   = s.espToggleKey;
    const int keepDropKey     = s.fastDropKey;
    const int keepSpeedKey    = s.fastSpeedKey;
    const int keepFriendKey   = s.friendKey;
    const int keepShotKey     = s.screenshotKey;
    const int keepMenuKey     = s.menuKey;
    const int keepExitKey     = s.exitKey;
    const bool keepStreamPrf  = s.streamProof;

    s = Settings{};
    s.localPlayerId = keepLocalId;
    s.activeConfigPreset = clampedPreset;

    if (clampedPreset == 1) {
        // Legit / Low-Profile
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = false;
        s.drawSkeleton = false;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = false;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = false;
        s.showThreatHud = false;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = false;
        s.airTags = true;
        s.fastDropMeter = false;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 2000;
        s.detailMaxDist = 3000;
        s.fadeStartDist = 1200.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 1;
        s.aimFovDeg = 4.5f;
        s.aimSmoothFactor = 6.0f;
        s.aimFilter = 0.80f;
        s.aimGain = 1.20f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 5.0f;
        s.silentAimBone = 1;
        s.silentAimHitChance = 75;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.88f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 1.8f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = false;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.25f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    } else if (clampedPreset == 2) {
        // Aggressive
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = true;
        s.drawSkeleton = true;
        s.skeletonThickness = 1.8f;
        s.drawHeadDot = true;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = true;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = true;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = true;
        s.showOffscreen = true;
        s.offscreenShowDist = true;
        s.showThreatHud = true;
        s.threatRadius = 600.0f;
        s.showRadar = true;
        s.radarShowFacing = true;
        s.radarShowRings = true;
        s.drawEnemyLaser = true;
        s.lookingAtYouAlert = true;
        s.airTags = true;
        s.fastDropMeter = true;
        s.dynamicEspFade = false;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = true;
        s.aimBone = 0;
        s.aimFovDeg = 12.0f;
        s.aimSmoothFactor = 1.8f;
        s.aimFilter = 0.55f;
        s.aimGain = 1.40f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = true;

        s.silentAim = true;
        s.silentAimFov = 15.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.80f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 4.0f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = true;
        s.fastSpeedMult = 2.00f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    } else if (clampedPreset == 3) {
        // Performance (Low-End PC)
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = false;
        s.boxAccent = false;
        s.drawSkeleton = false;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = false;
        s.visColorSplit = false;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = false;
        s.showThreatHud = true;
        s.threatRadius = 450.0f;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = false;
        s.airTags = true;
        s.fastDropMeter = false;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 1500;
        s.detailMaxDist = 2500;
        s.fadeStartDist = 1200.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 0;
        s.aimFovDeg = 6.0f;
        s.aimSmoothFactor = 3.5f;
        s.aimFilter = 0.75f;
        s.aimGain = 1.35f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 8.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.85f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 2.5f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.50f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = true;
    } else {
        // 0: Best Config (Recommended) — matches Settings{} defaults explicitly
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = false;
        s.drawSkeleton = true;
        s.skeletonThickness = 1.6f;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = true;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = true;
        s.offscreenShowDist = true;
        s.showThreatHud = true;
        s.threatRadius = 500.0f;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = true;
        s.lookingAtYouDeg = 12.0f;
        s.airTags = true;
        s.fastDropMeter = true;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 10000;
        s.detailMaxDist = 5000;
        s.fadeStartDist = 1500.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 0;
        s.aimCrownOffset = 1.35f;
        s.aimFovDeg = 6.0f;
        s.aimSmoothFactor = 3.5f;
        s.aimFilter = 0.75f;
        s.aimGain = 1.35f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 8.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.85f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 2.5f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.50f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    }

    if (preserveBindsAndFriends) {
        std::memcpy(s.friendSpec, keepFriends, sizeof(s.friendSpec));
        SetFriendSpec(s.friendSpec);
        s.aimKey          = keepAimKey;
        s.aimToggleKey    = keepAimTogKey;
        s.silentAimKey    = keepSilKey;
        s.silentToggleKey = keepSilTogKey;
        s.espToggleKey    = keepEspTogKey;
        s.fastDropKey     = keepDropKey;
        s.fastSpeedKey    = keepSpeedKey;
        s.friendKey       = keepFriendKey;
        s.screenshotKey   = keepShotKey;
        s.menuKey         = keepMenuKey;
        s.exitKey         = keepExitKey;
        s.streamProof     = keepStreamPrf;
    } else {
        SetFriendSpec(s.friendSpec);
    }
}

bool LoadConfigFromPath(Settings& s, const std::string& path, bool createDefaultIfMissing)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "r") != 0 || !f) {
        if (createDefaultIfMissing) {
            // First run: apply Best Config automatically and persist rosesp.ini.
            ApplyConfigPreset(s, 0, false);
            SaveConfigToPath(s, path);
        }
        return false;
    }
    const uint32_t keepLocalId = s.localPlayerId;
    s = Settings{};
    s.localPlayerId = keepLocalId;
    bool sawConfigPreset = false;
    bool sawEnableEsp = false;
    bool sawEnableAimbot = false;
    bool sawSilentAim = false;
    bool sawAimToggleKey = false;
    char key[64]{};
    while (std::fscanf(f, "%63s", key) == 1) {
        // Parsed before the main chain and out of it on purpose: MSVC stops at
        // ~128 nested blocks (C1061) and every `else if` in that chain counts as
        // one. Two sibling statements add nothing to the depth; two more `else
        // if` entries were enough to break the build.
        if (std::strcmp(key, "config_preset") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.activeConfigPreset = (std::max)(0, (std::min)(4, v));
                sawConfigPreset = true;
            }
            continue;
        }
        if (std::strcmp(key, "esp_toggle_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.espToggleKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "no_fall_damage") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.noFallDamage = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_armed") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropArmed = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_speed") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastDropSpeedMult = (std::max)(1.0f, (std::min)(6.0f, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_canopy") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropCanopy = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_hold_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropHoldMode = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_dive_assist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropDiveAssist = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_pitch") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastDropPitchDeg = (std::max)(20.0f, (std::min)(85.0f, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_hold_w") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropHoldW = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_enabled") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedEnabled = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_mult") == 0) {
            float v = 1.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastSpeedMult = (std::max)(0.25f, (std::min)(5.00f, v));
            continue;
        }
        if (std::strcmp(key, "fast_speed_no_fall") == 0) {
            int v = 1;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedNoFall = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "show_watermark") == 0) {
            int v = 1;
            if (std::fscanf(f, "%d", &v) == 1)
                s.showWatermark = v != 0;
            continue;
        }

        if (std::strcmp(key, "enable_esp") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) { s.enabled = v != 0; sawEnableEsp = true; } }
        else if (std::strcmp(key, "enable_aimbot") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) { s.aimbot = v != 0; sawEnableAimbot = true; } }
        else if (std::strcmp(key, "draw_box") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawBox = v != 0; }
        else if (std::strcmp(key, "draw_skeleton") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawSkeleton = v != 0; }
        else if (std::strcmp(key, "skeleton_thickness") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.skeletonThickness = (std::max)(1.0f, (std::min)(5.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "skeleton_color") == 0) { std::fscanf(f, "%f %f %f", &s.skeletonColor[0], &s.skeletonColor[1], &s.skeletonColor[2]); }
        else if (std::strcmp(key, "draw_names") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawNames = v != 0; }
        else if (std::strcmp(key, "draw_label") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawLabel = v != 0; }
        else if (std::strcmp(key, "air_tags") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.airTags = v != 0; }
        else if (std::strcmp(key, "fast_drop_meter") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.fastDropMeter = v != 0; }
        else if (std::strcmp(key, "air_min_fall") == 0) { float v = 0.0f; if (std::fscanf(f, "%f", &v) == 1) s.airMinFall = (std::max)(0.0f, (std::min)(80.0f, v)); }
        else if (std::strcmp(key, "air_smooth") == 0) { float v = 0.0f; if (std::fscanf(f, "%f", &v) == 1) s.airSmooth = (std::max)(0.0f, (std::min)(0.90f, v)); }
        else if (std::strcmp(key, "draw_self") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawSelf = v != 0; }
        else if (std::strcmp(key, "draw_vehicles") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawVehicles = v != 0; }
        else if (std::strcmp(key, "players_only") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "show_hud") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showHud = v != 0; }
        else if (std::strcmp(key, "box_height") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.boxHeight = static_cast<float>(v); }
        else if (std::strcmp(key, "box_offset") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.boxOffset = static_cast<float>(v); }
        else if (std::strcmp(key, "crouch_scale") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.crouchScale = (std::max)(0.50f, (std::min)(1.00f, static_cast<float>(v))); }
        else if (std::strcmp(key, "max_distance") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.maxDistance = (std::max)(0, (std::min)(20000, v)); }
        else if (std::strcmp(key, "aim_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimKey = (std::max)(0, (std::min)(255, v)); }
        else if (std::strcmp(key, "aim_toggle_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) { s.aimToggleKey = (std::max)(0, (std::min)(255, v)); sawAimToggleKey = true; } }
        else if (std::strcmp(key, "aim_also_lmb") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimAlsoLmb = v != 0; }
        else if (std::strcmp(key, "aimbot") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) { s.aimbot = v != 0; sawEnableAimbot = true; } }
        else if (std::strcmp(key, "aim_preset") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimPreset = (std::max)(0, (std::min)(4, v)); }
        else if (std::strcmp(key, "aim_mode") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimMode = (v == 1) ? 1 : 0; }
        else if (std::strcmp(key, "aim_activation") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimActivation = (v == 1) ? 1 : 0; }
        else if (std::strcmp(key, "aim_bone") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimBone = (std::max)(0, (std::min)(4, v)); }
        else if (std::strcmp(key, "aim_crown_offset") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimCrownOffset = (std::max)(0.5f, (std::min)(3.5f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_fov_deg") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimFovDeg = (std::max)(1.0f, (std::min)(45.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_smooth_factor") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimSmoothFactor = (std::max)(1.0f, (std::min)(30.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_filter") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimFilter = (std::max)(0.0f, (std::min)(0.95f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_vis_check") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimVisCheck = v != 0; }
        else if (std::strcmp(key, "aim_skip_downed") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimSkipDowned = v != 0; }
        else if (std::strcmp(key, "team_filter") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.teamFilter = v != 0; }
        else if (std::strcmp(key, "skip_bots") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.skipBots = v != 0; }
        else if (std::strcmp(key, "aim_hitscan") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimHitscan = v != 0; }
        else if (std::strcmp(key, "aim_proj_speed") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimProjSpeed = (std::max)(1000.0f, (std::min)(25000.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_rcs") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimRcs = v != 0; }
        else if (std::strcmp(key, "aim_rcs_strength") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimRcsStrength = (std::max)(0.0f, (std::min)(1.5f, static_cast<float>(v))); }
        else if (std::strcmp(key, "aim_fov") == 0) { double v = 0; std::fscanf(f, "%lf", &v); }
        else if (std::strcmp(key, "aim_smooth") == 0) { double v = 0; std::fscanf(f, "%lf", &v); }
        else if (std::strcmp(key, "aim_gain") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimGain = static_cast<float>(v); }
        else if (std::strcmp(key, "aim_head") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimHead = static_cast<float>(v); }
        else if (std::strcmp(key, "aim_range") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.aimMaxDistance = (std::max)(0, (std::min)(20000, v)); }
        else if (std::strcmp(key, "aim_lead") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.aimLead = static_cast<float>(v); }
        else if (std::strcmp(key, "triggerbot") == 0 || std::strcmp(key, "trigger_key") == 0 ||
                 std::strcmp(key, "trigger_mode") == 0 || std::strcmp(key, "trigger_delay") == 0 ||
                 std::strcmp(key, "trigger_hold_ms") == 0 ||
                 std::strcmp(key, "silent_mode") == 0) {
            int v = 0; std::fscanf(f, "%d", &v);
        }
        else if (std::strcmp(key, "trigger_radius") == 0) {
            double v = 0; std::fscanf(f, "%lf", &v);
        }
        else if (std::strcmp(key, "silent_aim") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) { s.silentAim = v != 0; sawSilentAim = true; } }
        else if (std::strcmp(key, "silent_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimKey = (std::max)(0, (std::min)(255, v)); }
        else if (std::strcmp(key, "silent_toggle_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentToggleKey = (std::max)(0, (std::min)(255, v)); }
        else if (std::strcmp(key, "silent_fov") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.silentAimFov = (std::max)(1.0f, (std::min)(45.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "silent_bone") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimBone = (std::max)(0, (std::min)(4, v)); }
        else if (std::strcmp(key, "silent_lmb_only") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimLmbOnly = v != 0; }
        else if (std::strcmp(key, "silent_ray_hook") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimRayHook = v != 0; }
        else if (std::strcmp(key, "silent_predict") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimPredict = v != 0; }
        else if (std::strcmp(key, "silent_draw_fov") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimDrawFov = v != 0; }
        else if (std::strcmp(key, "silent_hit_chance") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimHitChance = (std::max)(10, (std::min)(100, v)); }
        else if (std::strcmp(key, "silent_max_dist") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimMaxDist = (std::max)(0, (std::min)(20000, v)); }
        else if (std::strcmp(key, "silent_min_dot") == 0) { float v = 0.85f; if (std::fscanf(f, "%f", &v) == 1) s.silentAimMinDot = (std::max)(0.20f, (std::min)(0.995f, v)); }
        else if (std::strcmp(key, "silent_body_cone") == 0) { int v = 1; if (std::fscanf(f, "%d", &v) == 1) s.silentAimBodyCone = v != 0; }
        else if (std::strcmp(key, "silent_lock_stick") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.silentAimLockStick = v != 0; }
        else if (std::strcmp(key, "silent_hold") == 0 || std::strcmp(key, "silent_return") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "show_fov") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showFov = v != 0; }
        else if (std::strcmp(key, "fov_color") == 0) { std::fscanf(f, "%f %f %f", &s.fovColor[0], &s.fovColor[1], &s.fovColor[2]); }
        else if (std::strcmp(key, "hide_vehicles") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.hideVehicles = v != 0; }
        else if (std::strcmp(key, "show_radar") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showRadar = v != 0; }
        else if (std::strcmp(key, "radar_range") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.radarRange = static_cast<float>(v); }
        else if (std::strcmp(key, "radar_size") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.radarSize = static_cast<float>(v); }
        else if (std::strcmp(key, "radar_color") == 0) { std::fscanf(f, "%f %f %f", &s.radarColor[0], &s.radarColor[1], &s.radarColor[2]); }
        else if (std::strcmp(key, "show_snaplines") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showSnaplines = v != 0; }
        else if (std::strcmp(key, "snapline_color") == 0) { std::fscanf(f, "%f %f %f %f", &s.snaplineColor[0], &s.snaplineColor[1], &s.snaplineColor[2], &s.snaplineColor[3]); }
        else if (std::strcmp(key, "show_offscreen") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showOffscreen = v != 0; }
        else if (std::strcmp(key, "offscreen_color") == 0) { std::fscanf(f, "%f %f %f", &s.offscreenColor[0], &s.offscreenColor[1], &s.offscreenColor[2]); }
        else if (std::strcmp(key, "box_color") == 0) { std::fscanf(f, "%f %f %f", &s.boxColor[0], &s.boxColor[1], &s.boxColor[2]); }
        else if (std::strcmp(key, "text_color") == 0) { std::fscanf(f, "%f %f %f", &s.textColor[0], &s.textColor[1], &s.textColor[2]); }
        else if (std::strcmp(key, "vehicle_color") == 0) { std::fscanf(f, "%f %f %f", &s.vehicleColor[0], &s.vehicleColor[1], &s.vehicleColor[2]); }
        else if (std::strcmp(key, "friend_list") == 0) {
            char v[sizeof(s.friendSpec)]{};
            if (std::fscanf(f, "%255s", v) == 1) {
                if (std::strcmp(v, "-") == 0 || std::strcmp(v, "friend_skip_aim") == 0)
                    s.friendSpec[0] = '\0';
                else
                    std::snprintf(s.friendSpec, sizeof(s.friendSpec), "%s", v);
                SetFriendSpec(s.friendSpec);
            }
        }
        else if (std::strcmp(key, "friend_skip_aim") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.friendSkipAim = v != 0; }
        else if (std::strcmp(key, "friend_color") == 0) { std::fscanf(f, "%f %f %f", &s.friendColor[0], &s.friendColor[1], &s.friendColor[2]); }
        else if (std::strcmp(key, "friend_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.friendKey = v; }
        else if (std::strcmp(key, "box_style") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.boxStyle = (std::max)(0, (std::min)(2, v)); }
        else if (std::strcmp(key, "box_outline") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.boxOutline = v != 0; }
        else if (std::strcmp(key, "box_accent") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.boxAccent = v != 0; }
        else if (std::strcmp(key, "draw_health_bar") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawHealthBar = v != 0; }
        else if (std::strcmp(key, "health_bar_pos") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.healthBarPos = (v == 1) ? 1 : 0; }
        else if (std::strcmp(key, "draw_health_text") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawHealthText = v != 0; }
        else if (std::strcmp(key, "draw_head_dot") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawHeadDot = v != 0; }
        else if (std::strcmp(key, "head_color") == 0) { std::fscanf(f, "%f %f %f", &s.headColor[0], &s.headColor[1], &s.headColor[2]); }
        else if (std::strcmp(key, "vis_color_split") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.visColorSplit = v != 0; }
        else if (std::strcmp(key, "vis_color") == 0) { std::fscanf(f, "%f %f %f", &s.visColor[0], &s.visColor[1], &s.visColor[2]); }
        else if (std::strcmp(key, "occ_color") == 0) { std::fscanf(f, "%f %f %f", &s.occColor[0], &s.occColor[1], &s.occColor[2]); }
        else if (std::strcmp(key, "draw_enemy_laser") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawEnemyLaser = v != 0; }
        else if (std::strcmp(key, "laser_length") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.laserLength = (std::max)(10.0f, (std::min)(120.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "laser_color") == 0) { std::fscanf(f, "%f %f %f", &s.laserColor[0], &s.laserColor[1], &s.laserColor[2]); }
        else if (std::strcmp(key, "looking_at_you_alert") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.lookingAtYouAlert = v != 0; }
        else if (std::strcmp(key, "looking_at_you_deg") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.lookingAtYouDeg = (std::max)(3.0f, (std::min)(30.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "draw_badges") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.drawBadges = v != 0; }
        else if (std::strcmp(key, "team_color_mode") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.teamColorMode = v != 0; }
        else if (std::strcmp(key, "downed_color") == 0) { std::fscanf(f, "%f %f %f", &s.downedColor[0], &s.downedColor[1], &s.downedColor[2]); }
        else if (std::strcmp(key, "bot_color") == 0) { std::fscanf(f, "%f %f %f", &s.botColor[0], &s.botColor[1], &s.botColor[2]); }
        else if (std::strcmp(key, "show_threat_hud") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.showThreatHud = v != 0; }
        else if (std::strcmp(key, "threat_radius") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.threatRadius = (std::max)(100.0f, (std::min)(2000.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "show_target_lock") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "radar_show_facing") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.radarShowFacing = v != 0; }
        else if (std::strcmp(key, "radar_show_rings") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.radarShowRings = v != 0; }
        else if (std::strcmp(key, "offscreen_show_dist") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.offscreenShowDist = v != 0; }
        else if (std::strcmp(key, "dynamic_esp_fade") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.dynamicEspFade = v != 0; }
        else if (std::strcmp(key, "skeleton_max_dist") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.skeletonMaxDist = (std::max)(100, (std::min)(10000, v)); }
        else if (std::strcmp(key, "detail_max_dist") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.detailMaxDist = (std::max)(100, (std::min)(10000, v)); }
        else if (std::strcmp(key, "fade_start_dist") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.fadeStartDist = (std::max)(50.0f, (std::min)(8000.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "menu_key") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "exit_key") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "screenshot_key") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.screenshotKey = v; }
        else if (std::strcmp(key, "screenshot_include_menu") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.screenshotIncludeMenu = v != 0; }
        else if (std::strcmp(key, "stream_proof") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.streamProof = v != 0; }
        else if (std::strcmp(key, "low_end_mode") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.lowEndMode = v != 0; }
        else if (std::strcmp(key, "camera_fov_override") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.cameraFovOverride = v != 0; }
        else if (std::strcmp(key, "camera_fov_deg") == 0) { double v = 0; if (std::fscanf(f, "%lf", &v) == 1) s.cameraFovDeg = (std::max)(40.0f, (std::min)(110.0f, static_cast<float>(v))); }
        else if (std::strcmp(key, "camera_fov_skip_ads") == 0) { int v = 0; if (std::fscanf(f, "%d", &v) == 1) s.cameraFovSkipAds = v != 0; }
        else { char rest[256]{}; std::fgets(rest, sizeof(rest), f); }
    }
    std::fclose(f);
    // Always default menu toggle and close-cheat hotkeys to INSERT / END on load.
    s.menuKey = VK_INSERT;
    s.exitKey = VK_END;
    // Free F8 if migrating from an older config that had friend_key on F8 before aim_toggle_key existed.
    if (!sawAimToggleKey && s.friendKey == s.aimToggleKey)
        s.friendKey = 0;
    // Migrate legacy Best Config 300m skeleton cutoff to full 1000m range so
    // long-distance skeletons are immediately visible without manual slider edits.
    if (s.activeConfigPreset == 0 && s.skeletonMaxDist == 3000)
        s.skeletonMaxDist = 10000;
    if (!sawConfigPreset)
        s.activeConfigPreset = 4; // legacy/manual file without preset tag -> Custom
    if (!sawEnableEsp)
        s.enabled = true;
    if (!sawEnableAimbot)
        s.aimbot = true;
    if (!sawSilentAim)
        s.silentAim = true;
    return true;
}

void LoadConfig(Settings& s)
{
    LoadConfigFromPath(s, ConfigPath(), true);
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

inline ImU32 ToU32(const float c[4])
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], 1.0f));
}

// Scales RGB brightness smoothly while keeping non-black pixels above the
// LWA_COLORKEY (RGB 0,0,0) threshold so distant faded ESP never punches holes.
inline ImU32 ScaleColLuma(ImU32 col, float scale)
{
    const float k = (std::max)(0.35f, (std::min)(1.25f, scale));
    int r = static_cast<int>(static_cast<float>((col >> IM_COL32_R_SHIFT) & 0xFF) * k);
    int g = static_cast<int>(static_cast<float>((col >> IM_COL32_G_SHIFT) & 0xFF) * k);
    int b = static_cast<int>(static_cast<float>((col >> IM_COL32_B_SHIFT) & 0xFF) * k);
    const int a = static_cast<int>((col >> IM_COL32_A_SHIFT) & 0xFF);
    if (r < 14 && g < 14 && b < 14) {
        r = (std::max)(r, 14);
        g = (std::max)(g, 14);
        b = (std::max)(b, 14);
    }
    r = (std::min)(255, (std::max)(0, r));
    g = (std::min)(255, (std::max)(0, g));
    b = (std::min)(255, (std::max)(0, b));
    return IM_COL32(r, g, b, a);
}

// Deterministic high-contrast squad color from teamId using golden-angle hue.
inline ImU32 TeamIdColor(int32_t teamId)
{
    const float hue = std::fmod(std::fabs(static_cast<float>(teamId)) * 0.61803398875f, 1.0f);
    float r = 0.0f, g = 0.0f, b = 0.0f;
    ImGui::ColorConvertHSVtoRGB(hue, 0.78f, 0.96f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Smooth red -> yellow -> green health bar color.
inline ImU32 HealthGradientColor(float frac)
{
    const float f = (std::max)(0.0f, (std::min)(1.0f, frac));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (f >= 0.5f) {
        const float t = (f - 0.5f) * 2.0f;
        r = 0.96f + (0.18f - 0.96f) * t;
        g = 0.84f + (0.90f - 0.84f) * t;
        b = 0.18f + (0.36f - 0.18f) * t;
    } else {
        const float t = f * 2.0f;
        r = 0.94f + (0.96f - 0.94f) * t;
        g = 0.20f + (0.84f - 0.20f) * t;
        b = 0.20f + (0.18f - 0.20f) * t;
    }
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Four-way dark outlined text safe against RGB(0,0,0) colour key.
inline void DrawOutlinedText(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text)
{
    const ImU32 shadow = IM_COL32(16, 16, 16, 255);
    dl->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x - 1.0f, pos.y + 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x + 1.0f, pos.y - 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x - 1.0f, pos.y - 1.0f), shadow, text);
    dl->AddText(pos, col, text);
}

inline bool IsEntityRigVisible(const Entity& e)
{
    if (!e.poseFromRig || e.skelIndex < 0)
        return false;
    const size_t idx = static_cast<size_t>(e.skelIndex);
    if (idx >= g_frameSkeletons.size())
        return false;
    return IsFrameSkeletonVisible(g_frameSkeletons[idx]);
}

// Horizontal unit forward direction on the ground plane: uses live SpaceNode
// worldMatrix row 2 when rigged, falling back to entity yaw.
inline bool GetEntityHorizontalForward(const Entity& e, float& outFx, float& outFz)
{
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        const float* m = g_frameSkeletons[static_cast<size_t>(e.skelIndex)].worldMatrix;
        const float fx = m[8];
        const float fz = m[10];
        const float len = std::sqrt(fx * fx + fz * fz);
        if (std::isfinite(len) && len > 1e-3f) {
            outFx = fx / len;
            outFz = fz / len;
            return true;
        }
    }
    if (std::isfinite(e.yaw)) {
        outFx = std::sin(e.yaw);
        outFz = std::cos(e.yaw);
        return true;
    }
    return false;
}

// World-space enemy aim ray: prefers live weapon grip -> muzzle socket,
// falling back to head + horizontal forward/pitch.
inline bool GetEntityAimRay(const Entity& e, const Settings& s,
                            float outOrigin[3], float outDir[3])
{
    if (e.hasPose && e.pose.hasWeaponGrip && e.pose.hasWeaponMuzzle) {
        const float dx = e.pose.weaponMuzzle[0] - e.pose.weaponGrip[0];
        const float dy = e.pose.weaponMuzzle[1] - e.pose.weaponGrip[1];
        const float dz = e.pose.weaponMuzzle[2] - e.pose.weaponGrip[2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::isfinite(len) && len > 0.25f && len < 25.0f) {
            outOrigin[0] = e.pose.weaponMuzzle[0];
            outOrigin[1] = e.pose.weaponMuzzle[1];
            outOrigin[2] = e.pose.weaponMuzzle[2];
            outDir[0] = dx / len;
            outDir[1] = dy / len;
            outDir[2] = dz / len;
            return true;
        }
    }

    float fx = 0.0f, fz = 0.0f;
    if (!GetEntityHorizontalForward(e, fx, fz))
        return false;
    const float pitch = std::isfinite(e.pitch) ? e.pitch : 0.0f;
    const float cp = std::cos(pitch);
    const float sp = -std::sin(pitch);

    if (e.hasPose && e.pose.hasHead) {
        outOrigin[0] = e.pose.headPos[0];
        outOrigin[1] = e.pose.headPos[1];
        outOrigin[2] = e.pose.headPos[2];
    } else {
        const float h = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
        outOrigin[0] = e.pos[0];
        outOrigin[1] = e.pos[1] + h * 0.88f;
        outOrigin[2] = e.pos[2];
    }
    outDir[0] = fx * cp;
    outDir[1] = sp;
    outDir[2] = fz * cp;
    const float len = std::sqrt(outDir[0] * outDir[0] + outDir[1] * outDir[1] + outDir[2] * outDir[2]);
    if (len < 1e-4f)
        return false;
    outDir[0] /= len;
    outDir[1] /= len;
    outDir[2] /= len;
    return true;
}

inline void DrawCornerBox(ImDrawList* dl, float x0, float y0, float x1, float y1,
                          ImU32 col, float thickness, bool outline)
{
    const float bw = x1 - x0;
    const float bh = y1 - y0;
    const float cw = (std::max)(3.0f, (std::min)(22.0f, bw * 0.28f));
    const float ch = (std::max)(3.0f, (std::min)(24.0f, bh * 0.22f));

    auto strokeCorners = [&](ImU32 c, float th) {
        // Top-left
        dl->AddLine(ImVec2(x0, y0), ImVec2(x0 + cw, y0), c, th);
        dl->AddLine(ImVec2(x0, y0), ImVec2(x0, y0 + ch), c, th);
        // Top-right
        dl->AddLine(ImVec2(x1, y0), ImVec2(x1 - cw, y0), c, th);
        dl->AddLine(ImVec2(x1, y0), ImVec2(x1, y0 + ch), c, th);
        // Bottom-left
        dl->AddLine(ImVec2(x0, y1), ImVec2(x0 + cw, y1), c, th);
        dl->AddLine(ImVec2(x0, y1), ImVec2(x0, y1 - ch), c, th);
        // Bottom-right
        dl->AddLine(ImVec2(x1, y1), ImVec2(x1 - cw, y1), c, th);
        dl->AddLine(ImVec2(x1, y1), ImVec2(x1, y1 - ch), c, th);
    };

    if (outline)
        strokeCorners(IM_COL32(16, 16, 16, 255), thickness + 2.0f);
    strokeCorners(col, thickness);
}

inline bool DrawOriented3DBox(ImDrawList* dl, const Camera& cam, const Entity& e,
                              const Settings& s, int width, int height,
                              ImU32 col, float thickness, bool outline,
                              const float visShift[3] = nullptr)
{
    float fx = 0.0f, fz = 1.0f;
    if (!GetEntityHorizontalForward(e, fx, fz))
        return false;
    const float rx = fz;
    const float rz = -fx;

    const float sxOff = visShift ? visShift[0] : 0.0f;
    const float syOff = visShift ? visShift[1] : 0.0f;
    const float szOff = visShift ? visShift[2] : 0.0f;

    float cx = e.pos[0];
    float cz = e.pos[2];
    const float bodyH = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
    float minY = e.pos[1] + s.boxOffset;
    float maxY = minY + bodyH;

    if (e.hasPose) {
        if (e.pose.hasPelvis) {
            cx = e.pose.pelvisPos[0];
            cz = e.pose.pelvisPos[2];
        }
        if (e.pose.hasFootL && e.pose.hasFootR)
            minY = (std::min)(e.pose.footLPos[1], e.pose.footRPos[1]) - 0.5f;
        if (e.pose.hasHeadTop)
            maxY = e.pose.headTop[1] + 0.6f;
        else if (e.pose.hasHead)
            maxY = e.pose.headPos[1] + 2.4f;
    }

    cx += sxOff;
    cz += szOff;
    minY += syOff;
    maxY += syOff;

    const float hSpan = (std::max)(6.0f, maxY - minY);
    const float hw = hSpan * 0.23f;
    const float hd = hSpan * 0.21f;

    ImVec2 pts[8]{};
    const float sxSign[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
    const float szSign[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
    for (int i = 0; i < 4; ++i) {
        const float wx = cx + rx * (sxSign[i] * hw) + fx * (szSign[i] * hd);
        const float wz = cz + rz * (sxSign[i] * hw) + fz * (szSign[i] * hd);
        const float botW[3] = { wx, minY, wz };
        const float topW[3] = { wx, maxY, wz };
        const ScreenPoint sb = WorldToScreen(cam, botW);
        const ScreenPoint st = WorldToScreen(cam, topW);
        if (sb.behind || st.behind)
            return false;
        pts[i]     = ImVec2((sb.x * 0.5f + 0.5f) * static_cast<float>(width),
                            (0.5f - sb.y * 0.5f) * static_cast<float>(height));
        pts[i + 4] = ImVec2((st.x * 0.5f + 0.5f) * static_cast<float>(width),
                            (0.5f - st.y * 0.5f) * static_cast<float>(height));
        if (!std::isfinite(pts[i].x) || !std::isfinite(pts[i].y) ||
            !std::isfinite(pts[i + 4].x) || !std::isfinite(pts[i + 4].y))
            return false;
    }

    auto strokeEdges = [&](ImU32 c, float th) {
        for (int i = 0; i < 4; ++i) {
            const int n = (i + 1) & 3;
            dl->AddLine(pts[i], pts[n], c, th);
            dl->AddLine(pts[i + 4], pts[n + 4], c, th);
            dl->AddLine(pts[i], pts[i + 4], c, th);
        }
    };

    if (outline)
        strokeEdges(IM_COL32(16, 16, 16, 255), thickness + 2.0f);
    strokeEdges(col, thickness);
    return true;
}

// Smooth red -> amber -> cyan gradient for live enemy shield/armor bar.
inline ImU32 ShieldGradientColor(float frac)
{
    const float f = (std::max)(0.0f, (std::min)(1.0f, frac));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (f >= 0.5f) {
        const float t = (f - 0.5f) * 2.0f;
        r = 0.96f + (0.28f - 0.96f) * t;
        g = 0.72f + (0.76f - 0.72f) * t;
        b = 0.22f + (1.00f - 0.22f) * t;
    } else {
        const float t = f * 2.0f;
        r = 0.95f + (0.96f - 0.95f) * t;
        g = 0.24f + (0.72f - 0.24f) * t;
        b = 0.22f + (0.22f - 0.22f) * t;
    }
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Always renders a high-contrast Health bar on every living character plus a
// live Armor/Shield bar beside it whenever the entity carries (or broke) armor:
//   - HP bar: exact live hp/actualHp/maxHp on self, teammates, downed state, or
//     any entity whose server replicates hp < maxHp; vivid full green bar on
//     living enemies whose flesh HP is withheld by the ROS Legacy server.
//   - Shield/Armor bar: live server-replicated shieldHp on all armored enemies,
//     using maxShieldHp (+ maxTempShieldHp) when present and falling back to
//     gear-tier inferred capacity (dtsHelmet + dtsVest) / observed peak whenever
//     the server sends shieldHp > 0 with maxShieldHp == 0.
//   - Smooth decaying damage-drop trail, minimum readable bar length at range,
//     and exact bottom-extent reporting so badges never overlap bottom bars/text.
inline int DrawHealthAndShieldBar(ImDrawList* dl, float x0, float y0, float x1, float y1,
                                  const Entity& e, bool isLocal, int posMode,
                                  bool drawText, float fade, float* outBottomExtent = nullptr)
{
    if (outBottomExtent)
        *outBottomExtent = 0.0f;
    if (e.isDead)
        return 0;

    int32_t peakShield = 0;
    {
        auto it = g_peakShield.find(e.id);
        if (it != g_peakShield.end())
            peakShield = it->second;
    }

    const int32_t reportedMaxShield = (e.maxShieldHp > 0 ? e.maxShieldHp : 0) +
                                      (e.maxTempShieldHp > 0 ? e.maxTempShieldHp : 0);
    const int32_t gearMaxShield = GearInferredMaxShield(e.dtsHelmet, e.dtsVest);
    const int32_t curShield = (std::max)(0, e.shieldHp);
    int32_t effMaxShield = (reportedMaxShield > 0) ? reportedMaxShield : gearMaxShield;
    if (peakShield > effMaxShield)
        effMaxShield = peakShield;
    if (curShield > effMaxShield)
        effMaxShield = curShield;

    const bool hasActiveShield = (curShield > 0) || (reportedMaxShield > 0 && e.shieldHp >= 0);
    const bool armorBroken = (effMaxShield > 0) &&
                             ((!hasActiveShield && peakShield > 0) || (hasActiveShield && curShield == 0));
    const bool drawShieldBar = (effMaxShield > 0) && (hasActiveShield || armorBroken);

    const int32_t effMaxHp = (e.maxHp > 0) ? e.maxHp : 100;
    int32_t rawHp = e.hasHpField ? e.hp : effMaxHp;
    if (e.actualHp > 0 && e.actualHp < rawHp)
        rawHp = e.actualHp;
    const int32_t effHp = (std::max)(0, (std::min)(rawHp, effMaxHp));
    const bool hasLiveHp = e.isDowned || isLocal || e.isTeammate || e.friendly ||
                           (e.hasHpField && effHp < effMaxHp);

    float hpFrac = 1.0f;
    if (e.isDowned)
        hpFrac = (hasLiveHp && effHp < effMaxHp && effHp > 0)
            ? (static_cast<float>(effHp) / static_cast<float>(effMaxHp))
            : 0.15f;
    else if (hasLiveHp)
        hpFrac = static_cast<float>(effHp) / static_cast<float>(effMaxHp);
    hpFrac = (std::max)(0.0f, (std::min)(1.0f, hpFrac));

    float shieldFrac = 0.0f;
    if (drawShieldBar && effMaxShield > 0)
        shieldFrac = (std::max)(0.0f, (std::min)(1.0f, static_cast<float>(curShield) / static_cast<float>(effMaxShield)));

    // Update smooth per-entity damage trail so live HP / armor hits flash visibly.
    const ULONGLONG nowMs = GetTickCount64();
    VitalTrailState& tr = g_vitalTrail[e.id];
    if (!tr.initialized) {
        tr.hpTrail = hpFrac;
        tr.shieldTrail = shieldFrac;
        tr.lastUpdateMs = nowMs;
        tr.initialized = true;
    } else {
        const float dtSec = (std::min)(0.25f, static_cast<float>(nowMs - tr.lastUpdateMs) * 0.001f);
        tr.lastUpdateMs = nowMs;
        if (hpFrac < tr.hpTrail - 0.005f) {
            if (tr.hpHoldUntilMs == 0)
                tr.hpHoldUntilMs = nowMs + 140;
            else if (nowMs >= tr.hpHoldUntilMs)
                tr.hpTrail = (std::max)(hpFrac, tr.hpTrail - dtSec * 0.85f);
        } else {
            tr.hpTrail = hpFrac;
            tr.hpHoldUntilMs = 0;
        }
        if (shieldFrac < tr.shieldTrail - 0.005f) {
            if (tr.shieldHoldUntilMs == 0)
                tr.shieldHoldUntilMs = nowMs + 140;
            else if (nowMs >= tr.shieldHoldUntilMs)
                tr.shieldTrail = (std::max)(shieldFrac, tr.shieldTrail - dtSec * 0.85f);
        } else {
            tr.shieldTrail = shieldFrac;
            tr.shieldHoldUntilMs = 0;
        }
    }

    const int totalSlots = 1 + (drawShieldBar ? 1 : 0);
    const ImU32 outlineCol = IM_COL32(14, 14, 14, 255);
    const ImU32 tickCol    = IM_COL32(16, 18, 24, 255);
    int barsDrawn = 0;
    float lastTextY = -1000.0f;
    float bottomExtent = 0.0f;

    const float bh = y1 - y0;
    const float bw = x1 - x0;
    if (posMode == 0 && bh < 2.0f) return 0;
    if (posMode != 0 && bw < 2.0f) return 0;

    // Guarantee a crisp readable bar even on distant / prone targets.
    const float visH = (std::max)(bh, 16.0f);
    const float midY = (y0 + y1) * 0.5f;
    const float barY0 = midY - visH * 0.5f;
    const float barY1 = midY + visH * 0.5f;
    const float barW  = (visH >= 48.0f) ? 5.0f : 4.0f;
    const float leftPitch = barW + 4.0f;

    const float visW = (std::max)(bw, 30.0f);
    const float midX = (x0 + x1) * 0.5f;
    const float barX0 = midX - visW * 0.5f;
    const float barX1 = midX + visW * 0.5f;
    const float barH  = (visW >= 48.0f) ? 5.0f : 4.0f;
    const float botPitch = barH + 4.0f;

    auto drawOneBar = [&](int slot, float frac, float trailFrac, ImU32 fillCol, ImU32 trailCol,
                          ImU32 trackCol, ImU32 frameCol, ImU32 textCol,
                          bool showNum, const char* numText) {
        frac = (std::max)(0.0f, (std::min)(1.0f, frac));
        trailFrac = (std::max)(frac, (std::min)(1.0f, trailFrac));
        if (posMode == 0) {
            const float bx1 = x0 - 5.0f - static_cast<float>(slot) * leftPitch;
            const float bx0 = bx1 - barW;
            dl->AddRectFilled(ImVec2(bx0 - 1.0f, barY0 - 1.0f), ImVec2(bx1 + 1.0f, barY1 + 1.0f), trackCol);
            dl->AddRect(ImVec2(bx0 - 1.0f, barY0 - 1.0f), ImVec2(bx1 + 1.0f, barY1 + 1.0f), frameCol, 0.0f, 0, 1.0f);

            const float trailTop = barY1 - visH * trailFrac;
            const float fillTop  = barY1 - visH * frac;
            if (fillTop - trailTop >= 1.0f)
                dl->AddRectFilled(ImVec2(bx0, trailTop), ImVec2(bx1, fillTop), trailCol);
            if (barY1 - fillTop >= 1.0f) {
                dl->AddRectFilled(ImVec2(bx0, fillTop), ImVec2(bx1, barY1), fillCol);
                if (frac > 0.04f && frac < 0.99f)
                    dl->AddLine(ImVec2(bx0, fillTop), ImVec2(bx1, fillTop),
                                ScaleColLuma(IM_COL32(250, 250, 250, 255), fade), 1.0f);
            }
            if (visH >= 28.0f) {
                for (int q = 1; q <= 3; ++q) {
                    const float qy = barY1 - visH * (0.25f * static_cast<float>(q));
                    dl->AddLine(ImVec2(bx0, qy), ImVec2(bx1, qy), tickCol, 1.0f);
                }
            }

            if (drawText && showNum && numText && numText[0] != '\0') {
                const ImVec2 sz = ImGui::CalcTextSize(numText);
                const float outerLeft = x0 - 5.0f - static_cast<float>(totalSlots - 1) * leftPitch - barW;
                float ty = fillTop - sz.y * 0.5f;
                ty = (std::max)(barY0 - 2.0f, (std::min)(barY1 - sz.y + 2.0f, ty));
                if (std::fabs(ty - lastTextY) < sz.y + 1.0f)
                    ty = lastTextY + sz.y + 1.0f;
                lastTextY = ty;
                DrawOutlinedText(dl, ImVec2(outerLeft - sz.x - 4.0f, ty), textCol, numText);
            }
        } else {
            const float by0 = y1 + 5.0f + static_cast<float>(slot) * botPitch;
            const float by1 = by0 + barH;
            dl->AddRectFilled(ImVec2(barX0 - 1.0f, by0 - 1.0f), ImVec2(barX1 + 1.0f, by1 + 1.0f), trackCol);
            dl->AddRect(ImVec2(barX0 - 1.0f, by0 - 1.0f), ImVec2(barX1 + 1.0f, by1 + 1.0f), frameCol, 0.0f, 0, 1.0f);

            const float trailRight = barX0 + visW * trailFrac;
            const float fillRight  = barX0 + visW * frac;
            if (trailRight - fillRight >= 1.0f)
                dl->AddRectFilled(ImVec2(fillRight, by0), ImVec2(trailRight, by1), trailCol);
            if (fillRight - barX0 >= 1.0f) {
                dl->AddRectFilled(ImVec2(barX0, by0), ImVec2(fillRight, by1), fillCol);
                if (frac > 0.04f && frac < 0.99f)
                    dl->AddLine(ImVec2(fillRight, by0), ImVec2(fillRight, by1),
                                ScaleColLuma(IM_COL32(250, 250, 250, 255), fade), 1.0f);
            }
            if (visW >= 28.0f) {
                for (int q = 1; q <= 3; ++q) {
                    const float qx = barX0 + visW * (0.25f * static_cast<float>(q));
                    dl->AddLine(ImVec2(qx, by0), ImVec2(qx, by1), tickCol, 1.0f);
                }
            }
            const float barEnd = (by1 + 2.0f) - y1;
            if (barEnd > bottomExtent)
                bottomExtent = barEnd;

            if (drawText && showNum && numText && numText[0] != '\0') {
                const ImVec2 sz = ImGui::CalcTextSize(numText);
                const float ty = y1 + 5.0f + static_cast<float>(totalSlots) * botPitch +
                                 static_cast<float>(slot) * (sz.y + 1.0f);
                DrawOutlinedText(dl, ImVec2(midX - sz.x * 0.5f, ty), textCol, numText);
                const float txtEnd = (ty + sz.y + 2.0f) - y1;
                if (txtEnd > bottomExtent)
                    bottomExtent = txtEnd;
            }
        }
    };

    // Slot 0: Health bar (always visible on living characters).
    {
        ImU32 col = ScaleColLuma(HealthGradientColor(hpFrac), fade);
        const ImU32 hpTrack = (hpFrac < 0.99f)
            ? IM_COL32(68, 30, 34, 255)
            : IM_COL32(42, 46, 58, 255);
        const ImU32 hpTrailCol = ScaleColLuma(IM_COL32(255, 215, 200, 255), fade);
        ImU32 hpTxtCol = ScaleColLuma(IM_COL32(248, 248, 248, 255), fade);
        char txt[24]{};
        bool showNum = false;
        if (e.isDowned) {
            col = ScaleColLuma(IM_COL32(235, 55, 55, 255), fade);
            hpTxtCol = ScaleColLuma(IM_COL32(255, 95, 95, 255), fade);
            if (hasLiveHp && effHp > 0 && effHp < effMaxHp)
                std::snprintf(txt, sizeof(txt), "DN %d", effHp);
            else
                std::snprintf(txt, sizeof(txt), "DOWN");
            showNum = true;
        } else if (e.isHealing) {
            const float pulse = 0.85f + 0.15f * std::sin(static_cast<float>(nowMs % 1000) * 0.006283185f);
            col = ScaleColLuma(IM_COL32(75, 245, 155, 255), fade * pulse);
            hpTxtCol = ScaleColLuma(IM_COL32(120, 255, 175, 255), fade);
            if (hasLiveHp && effHp < effMaxHp)
                std::snprintf(txt, sizeof(txt), "%d+", effHp);
            else
                std::snprintf(txt, sizeof(txt), "HEAL");
            showNum = true;
        } else if (hasLiveHp) {
            if (effHp < effMaxHp) {
                if (e.tmpHp > 0)
                    std::snprintf(txt, sizeof(txt), "%d+%d", effHp, e.tmpHp);
                else
                    std::snprintf(txt, sizeof(txt), "%d", effHp);
                showNum = true;
            } else if ((posMode == 0 ? visH : visW) >= 34.0f) {
                std::snprintf(txt, sizeof(txt), "%d", effHp);
                showNum = true;
            }
        }
        drawOneBar(barsDrawn, hpFrac, tr.hpTrail, col, hpTrailCol, hpTrack, outlineCol, hpTxtCol, showNum, txt);
        ++barsDrawn;
    }

    // Slot 1: Live Armor / Shield bar (server-replicated on all armored enemies).
    if (drawShieldBar) {
        const ImU32 sCol = !armorBroken
            ? ScaleColLuma(ShieldGradientColor(shieldFrac), fade)
            : ScaleColLuma(IM_COL32(235, 65, 65, 255), fade);
        const ImU32 sTrack = armorBroken
            ? IM_COL32(66, 28, 32, 255)
            : IM_COL32(34, 46, 62, 255);
        const ImU32 sTrailCol = ScaleColLuma(IM_COL32(255, 200, 120, 255), fade);
        const ImU32 sFrame = armorBroken
            ? ScaleColLuma(IM_COL32(235, 65, 65, 255), fade)
            : outlineCol;
        const ImU32 sTxtCol = armorBroken
            ? ScaleColLuma(IM_COL32(255, 95, 95, 255), fade)
            : ScaleColLuma(IM_COL32(130, 220, 255, 255), fade);
        char txt[24]{};
        bool showNum = false;
        if (armorBroken) {
            std::snprintf(txt, sizeof(txt), "0 AR");
            showNum = true;
        } else if (curShield < effMaxShield || (posMode == 0 ? visH : visW) >= 28.0f) {
            std::snprintf(txt, sizeof(txt), "%d AR", curShield);
            showNum = true;
        }
        drawOneBar(barsDrawn, shieldFrac, tr.shieldTrail, sCol, sTrailCol, sTrack, sFrame, sTxtCol, showNum, txt);
        ++barsDrawn;
    }

    if (outBottomExtent)
        *outBottomExtent = bottomExtent;
    return barsDrawn;
}

inline void DrawBadgePill(ImDrawList* dl, float x, float y, const char* text,
                          ImU32 accentCol, float& outWidth)
{
    const ImVec2 sz = ImGui::CalcTextSize(text);
    const float padX = 4.0f;
    const float padY = 1.0f;
    const float w = sz.x + padX * 2.0f;
    const float h = sz.y + padY * 2.0f;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(12, 16, 26, 255), 3.0f);
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), accentCol, 3.0f, 0, 1.0f);
    dl->AddText(ImVec2(x + padX, y + padY), accentCol, text);
    outWidth = w;
}

// Motion
//
// entity+0x28 is not a velocity - two entities held 101.0 there for fifteen
// seconds without moving, so it is a per-entity constant. Everything downstream
// of it was therefore fed a fixed number: the fifty-millisecond prediction never
// moved the box, and the lean vector was the same length whether the player was
// sprinting or standing.
//
// Velocity is measured instead, from the position history this tracker already
// keeps, and smoothed. That number is real, so the prediction cancels the lag
// between the read and the frame, and the lean points where the body is actually
// going.
//
// Cadence is time-driven, not distance-driven. Distance-driven looked correct
// on paper and blurred on screen: the old rate was 1.6 radians per world unit,
// and at a sprint of 80 units per second that is 128 rad/s - twenty gait cycles
// a second. Real cadence barely changes with speed; stride length does. A walk
// is about 1.35 Hz, a sprint about 1.7 Hz, and the eye reads that rate long
// before it reads the feet.
// ---------------------------------------------------------------------------
struct MotionState {
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float vel[3] = { 0.0f, 0.0f, 0.0f };   // world units per second, smoothed
    float fwd[3] = { 0.0f, 0.0f, 1.0f };   // last direction of travel, unit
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
    // Last frame a real character was resolved inside this vehicle. Held so a
    // player who just climbed out does not come straight back as a synthetic
    // ghost rider sitting in the seat he left.
    ULONGLONG coveredAt = 0;
};

std::unordered_map<uint32_t, VehRiderState> g_vehRiders;

// Per-character seat confirmation: which vehicle the pawn was last seen
// actually sitting in, and where both of them were at that moment. The vehicle
// id in the pawn's dict is not enough on its own - it survives the ride - so
// the attachment is only honoured while this record backs it up.
struct SeatLatch {
    uint32_t  vehId = 0;
    ULONGLONG seatMs = 0;          // last frame the pawn was proven at a seat
    float     pawnAt[3]{};         // pawn origin when the latch was refreshed
    float     vehAt[3]{};          // vehicle origin at the same moment
    float     prevPawnPos[3]{};    // previous frame raw pawn origin (independent exit test)
    float     prevVehPos[3]{};     // previous frame vehicle origin
    bool      hasPrev = false;
};

std::unordered_map<uint32_t, SeatLatch> g_seatLatch;

// Defined with the other status helpers; declared here so the rider resolver
// can record seat transitions when the overlay is running with --debug.
void WriteStatusLog(const char* fmt, ...);

double NowSeconds()
{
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
const MotionState& MotionUpdate(uint32_t id, const float pos[3])
{
    const double now = NowSeconds();
    auto& m = g_motion[id];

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
    // Frame-rate-independent fast exponential velocity filter (~35 ms time constant)
    // so vehicle accelerations, turns, and stops settle with minimal lag at any Hz.
    const float k = 1.0f - std::exp(-dt * 28.0f);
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
void MotionPrune()
{
    const double now = NowSeconds();
    for (auto it = g_motion.begin(); it != g_motion.end(); ) {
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
void DrawOffscreenArrow(ImDrawList* dl, float width, float height,
                        float sx, float sy, ImU32 colour,
                        float distMeters, bool showDist, bool aimingAlert)
{
    const float cx = width * 0.5f;
    const float cy = height * 0.5f;
    const float dx = sx - cx;
    const float dy = sy - cy;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.0f || width < 80.0f || height < 80.0f)
        return;

    const float ux = dx / len;
    const float uy = dy / len;

    // Proximity factor: closer off-screen threats render brighter & slightly larger.
    const float prox = 1.0f - (std::max)(0.0f, (std::min)(1.0f, (distMeters - 15.0f) / 85.0f));
    const ImU32 finalCol = aimingAlert
        ? IM_COL32(255, 55, 55, 255)
        : ScaleColLuma(colour, 0.55f + 0.55f * prox);

    // Walk out from the centre until one axis hits the margin, which pins the
    // arrow to the edge without letting it land in a corner it does not belong
    // in.
    const float margin = 36.0f;
    const float hx = cx - margin;
    const float hy = cy - margin;
    const float t = (std::min)(hx / ((std::fabs)(ux) + 1.0e-4f),
                               hy / ((std::fabs)(uy) + 1.0e-4f));
    const ImVec2 tip(cx + ux * t, cy + uy * t);

    const float size = (aimingAlert ? 14.0f : (9.5f + 4.0f * prox));
    const ImVec2 base(tip.x - ux * size, tip.y - uy * size);
    const ImVec2 left(base.x - uy * size * 0.58f, base.y + ux * size * 0.58f);
    const ImVec2 right(base.x + uy * size * 0.58f, base.y - ux * size * 0.58f);

    dl->AddTriangleFilled(tip, left, right, finalCol);
    dl->AddTriangle(tip, left, right, IM_COL32(16, 16, 16, 255), aimingAlert ? 1.8f : 1.0f);

    if (showDist && distMeters > 0.5f) {
        char distBuf[20]{};
        std::snprintf(distBuf, sizeof(distBuf), aimingAlert ? "! %.0fm" : "%.0fm", distMeters);
        const ImVec2 dsz = ImGui::CalcTextSize(distBuf);
        const ImVec2 labelPos(base.x - ux * 16.0f - dsz.x * 0.5f,
                              base.y - uy * 16.0f - dsz.y * 0.5f);
        DrawOutlinedText(dl, labelPos, finalCol, distBuf);
    }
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
// Every dot is the same position the boxes are drawn from, in the same frame, so
// the two views cannot disagree. A dot that is missing here is a box that is
// missing there, which makes the radar a second opinion rather than a second
// implementation.
// ---------------------------------------------------------------------------
void DrawRadar(ImDrawList* dl, const Settings& s, const Camera& cam,
               const EntityList& entities, const float localPos[3],
               bool haveLocal, int width, int height)
{
    if (!s.showRadar || s.radarSize < 40.0f || s.radarRange < 1.0f)
        return;

    const float radius = s.radarSize * 0.5f;
    const ImVec2 mid(radius + 16.0f, radius + 16.0f);
    if (mid.x + radius > static_cast<float>(width) ||
        mid.y + radius > static_cast<float>(height))
        return;

    const ImU32 ring = ToU32(s.radarColor);
    const ImU32 dim = IM_COL32(120, 130, 125, 90);

    dl->AddCircleFilled(mid, radius, IM_COL32(8, 12, 10, 170), 64);
    dl->AddCircle(mid, radius, ring, 64, 1.6f);

    // Quarter rings, so a dot's distance is readable without a number on it.
    for (int i = 1; i <= 3; ++i) {
        const float rr = radius * (0.25f * static_cast<float>(i));
        dl->AddCircle(mid, rr, dim, 48, 1.0f);
        if (s.radarShowRings && radius >= 65.0f) {
            char rb[16]{};
            const float meters = (s.radarRange * 0.1f) * (0.25f * static_cast<float>(i));
            std::snprintf(rb, sizeof(rb), "%.0fm", meters);
            dl->AddText(ImVec2(mid.x + 3.0f, mid.y - rr + 1.0f),
                        IM_COL32(150, 165, 185, 220), rb);
        }
    }
    dl->AddLine(ImVec2(mid.x - radius, mid.y), ImVec2(mid.x + radius, mid.y), dim, 1.0f);
    dl->AddLine(ImVec2(mid.x, mid.y - radius), ImVec2(mid.x, mid.y + radius), dim, 1.0f);

    // Camera right and forward, flattened to the ground plane. forward points up
    // the radar, right points across it.
    float fx = cam.basis[6], fz = cam.basis[8];
    float rx = cam.basis[0], rz = cam.basis[2];
    const float fl = std::sqrt(fx * fx + fz * fz);
    const float rl = std::sqrt(rx * rx + rz * rz);
    if (fl < 1e-4f || rl < 1e-4f)
        return;
    fx /= fl; fz /= fl;
    rx /= rl; rz /= rl;

    // A view cone, so the radar says which way the screen is looking.
    dl->AddTriangleFilled(
        mid,
        ImVec2(mid.x - radius * 0.30f, mid.y - radius * 0.92f),
        ImVec2(mid.x + radius * 0.30f, mid.y - radius * 0.92f),
        IM_COL32(40, 70, 55, 90));

    if (!haveLocal)
        return;

    const float range = s.radarRange;
    const float r2 = range * range;
    const ImU32 charCol = ToU32(s.boxColor);
    const ImU32 vehCol = ToU32(s.vehicleColor);
    const ImU32 friendCol = ToU32(s.friendColor);
    const ImU32 downedCol = ToU32(s.downedColor);
    const ImU32 botCol = ToU32(s.botColor);
    const ImU32 visCol = ToU32(s.visColor);
    const ImU32 occCol = ToU32(s.occColor);

    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId)
            continue;
        if (!e.isVehicle && !e.isProp) {
            if ((s.teamFilter && e.isTeammate) || e.isDead || e.isObserver || e.inPlane)
                continue;
            if (s.skipBots && e.isBot)
                continue;
        }
        const float dx = e.pos[0] - localPos[0];
        const float dz = e.pos[2] - localPos[2];
        if (dx * dx + dz * dz > r2)
            continue;
        if (s.maxDistance > 0 && e.distance > static_cast<float>(s.maxDistance))
            continue;

        // World offset to radar pixels: forward up, right across.
        const float fwd = dx * fx + dz * fz;
        const float rgt = dx * rx + dz * rz;
        const ImVec2 at(mid.x + (rgt / range) * radius,
                        mid.y - (fwd / range) * radius);

        if (e.isVehicle) {
            if (s.hideVehicles)
                continue;
            // An occupied car is not the same threat as a parked one, and on a
            // top-down view the two look identical without a mark.
            bool occupied = false;
            for (const auto& o : entities.items) {
                if (o.isVehicle || o.isProp)
                    continue;
                if (!IsCharacter(o, s.localPlayerId))
                    continue;
                const float ox = o.pos[0] - e.pos[0];
                const float oy = o.pos[1] - e.pos[1];
                const float oz = o.pos[2] - e.pos[2];
                if (ox * ox + oz * oz < kRiderRadius * kRiderRadius &&
                    (std::fabs)(oy) < kRiderUp) {
                    occupied = true;
                    break;
                }
            }
            dl->AddRectFilled(ImVec2(at.x - 2.5f, at.y - 2.5f),
                              ImVec2(at.x + 2.5f, at.y + 2.5f), vehCol);
            if (occupied)
                dl->AddCircle(at, 5.5f, charCol, 12, 1.5f);
        } else if (e.isProp) {
            continue;
        } else {
            ImU32 dotCol = charCol;
            if (e.friendly)
                dotCol = friendCol;
            else if (e.isDowned)
                dotCol = downedCol;
            else if (s.teamColorMode && e.teamId > 0)
                dotCol = TeamIdColor(e.teamId);
            else if (s.visColorSplit)
                dotCol = IsEntityRigVisible(e) ? visCol : occCol;
            else if (e.isBot)
                dotCol = botCol;

            if (s.radarShowFacing) {
                float efx = 0.0f, efz = 0.0f;
                if (GetEntityHorizontalForward(e, efx, efz)) {
                    // Project enemy horizontal forward into camera-relative radar axes.
                    const float df = efx * fx + efz * fz;
                    const float dr = efx * rx + efz * rz;
                    const float dlen = std::sqrt(df * df + dr * dr);
                    if (dlen > 1e-3f) {
                        const float ux = dr / dlen;
                        const float uy = -df / dlen;
                        const ImVec2 tip(at.x + ux * 10.0f, at.y + uy * 10.0f);
                        const ImVec2 wL(at.x + ux * 8.5f - uy * 4.0f, at.y + uy * 8.5f + ux * 4.0f);
                        const ImVec2 wR(at.x + ux * 8.5f + uy * 4.0f, at.y + uy * 8.5f - ux * 4.0f);
                        dl->AddTriangleFilled(at, wL, wR, ScaleColLuma(dotCol, 0.55f));
                        dl->AddLine(at, tip, dotCol, 1.3f);
                    }
                }
            }
            dl->AddCircleFilled(at, 3.2f, dotCol, 10);
            dl->AddCircle(at, 3.2f, IM_COL32(16, 16, 16, 255), 10, 1.0f);
        }
    }

    // You, at the centre, pointing up.
    dl->AddTriangleFilled(ImVec2(mid.x, mid.y - 5.0f),
                          ImVec2(mid.x - 4.0f, mid.y + 4.0f),
                          ImVec2(mid.x + 4.0f, mid.y + 4.0f), ToU32(s.localColor));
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
int   g_aimCand = 0;      // entities that survived the filters this frame
int   g_aimHit  = 0;      // 1 when a target was picked
float g_aimErr  = -1.0f;  // crosshair distance of that target, in pixels
int   g_aimHeld = -1;     // -1 disabled, 0 key up, 1 key down
int   g_aimSent = 0;      // mouse moves sent this frame
int   g_aimFails = 0;     // SendInput calls that were rejected

// Visual height used by both the ESP box and fallback aim point when an enemy
// is beyond skeletal streaming distance.
float EffectiveBodyHeight(const Entity& e, const Settings& s)
{
    float h = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
    if (!e.isVehicle && !e.isProp && h >= 10.0f && h < 17.0f)
        h *= s.crouchScale;
    return h;
}

constexpr float kPi       = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kDegToRad = kPi / 180.0f;

float NormalizeYawDeg(float yaw)
{
    while (yaw > 180.0f)  yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    return yaw;
}

float ClampPitchDeg(float pitch)
{
    return (std::max)(-89.0f, (std::min)(89.0f, pitch));
}

// Detects live ADS / scope zoom directly from the engine's live projection
// matrix (cam.proj[5] = 1 / tan(vfov/2)). Updates baseline hipfire vFOV when
// un-scoped and scales the effective aim cone by (curVfov / hipfireVfov),
// clamped to <= 4.0 deg while scoped so wide presets never blow out.
struct ScopeState {
    float curVfov = kFovYDegrees;
    float zoomRatio = 1.0f;
    bool  scoped = false;
};

ScopeState GetScopeState(const Camera& cam)
{
    ScopeState st;
    if (cam.valid && cam.proj[5] > 0.05f) {
        st.curVfov = 2.0f * std::atan(1.0f / cam.proj[5]) * kRadToDeg;
        // Recompute hipfire baseline every tick whenever the projection sits in
        // normal hipfire range (44..75 deg), with no RMB latch so toggle-ADS and
        // un-scoping recover on the very first tick.
        if (st.curVfov >= 44.0f && st.curVfov <= 75.0f) {
            if (st.curVfov > g_hipfireVfov)
                g_hipfireVfov = st.curVfov;
            else
                g_hipfireVfov += (st.curVfov - g_hipfireVfov) * 0.12f;
        }
        g_hipfireVfov = (std::max)(45.0f, (std::min)(75.0f, g_hipfireVfov));
        st.zoomRatio = (std::max)(0.05f, (std::min)(1.0f, st.curVfov / g_hipfireVfov));
        st.scoped = (st.zoomRatio < 0.88f);
    }
    return st;
}

// Applies one of the four named aim presets (Smooth / Legit / Snap / Blatant)
// immediately without requiring aimbot to be toggled off and back on.
void ApplyAimPreset(Settings& s, int preset)
{
    s.aimPreset = (std::max)(0, (std::min)(4, preset));
    switch (s.aimPreset) {
    case 0: // Smooth
        s.aimFovDeg       = 6.0f;
        s.aimSmoothFactor = 11.0f;
        s.aimFilter       = 0.82f;
        s.aimGain         = 1.15f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 1: // Legit
        s.aimFovDeg       = 8.0f;
        s.aimSmoothFactor = 6.0f;
        s.aimFilter       = 0.75f;
        s.aimGain         = 1.35f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 2: // Snap
        s.aimFovDeg       = 14.0f;
        s.aimSmoothFactor = 2.5f;
        s.aimFilter       = 0.65f;
        s.aimGain         = 1.50f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 3: // Blatant
        s.aimFovDeg       = 28.0f;
        s.aimSmoothFactor = 1.2f;
        s.aimFilter       = 0.55f;
        s.aimGain         = 1.60f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    default: // Custom
        break;
    }
}

float EffectiveAimFovDeg(const Camera& cam, const Settings& s, ScopeState* outScope = nullptr)
{
    const ScopeState st = GetScopeState(cam);
    if (outScope)
        *outScope = st;
    if (st.scoped) {
        const float scaled = s.aimFovDeg * st.zoomRatio;
        return (std::max)(0.5f, (std::min)(4.0f, scaled));
    }
    return s.aimFovDeg;
}

// Silent aim compares world-space angles in camera space, so a fixed number of
// degrees is not a fixed amount of screen. The moment a scope narrows the
// vertical FOV, the same 8 deg reaches further out in pixels and the drawn ring
// grows with the magnification - the cone "opens up" exactly when the player is
// trying to be precise. Scaling by the same zoomRatio the aimbot uses puts the
// gate back on the screen-space budget, and drawing the ring from THIS value is
// what keeps the picture and the gate the same number instead of two opinions.
float EffectiveSilentFovDeg(const Camera& cam, const Settings& s, ScopeState* outScope = nullptr)
{
    const ScopeState st = GetScopeState(cam);
    if (outScope)
        *outScope = st;
    if (st.scoped) {
        // Strict ratio, no ceiling: a 4 deg cap here would make the ring jump
        // smaller the moment a scope engages, which is the same bug wearing a
        // different shape. Floor stays so the gate never collapses to nothing.
        const float scaled = s.silentAimFov * st.zoomRatio;
        return (std::max)(0.5f, (std::min)(45.0f, scaled));
    }
    return (std::max)(1.0f, (std::min)(45.0f, s.silentAimFov));
}

// Converts angular FOV cone (degrees) to viewport pixel radius using live
// vertical projection so the drawn ring matches ADS and zoom scopes exactly.
float FovConeRadiusPx(const Camera& cam, float fovDeg, int height)
{
    const float clamped = (std::max)(0.5f, (std::min)(60.0f, fovDeg));
    const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
    return std::tan(clamped * kDegToRad) * projY * (static_cast<float>(height) * 0.5f);
}

// Computes target angular delta directly in camera space using the live
// orthonormal camera basis (right, up, forward):
//   deltaYawDeg   horizontal angle from crosshair (+ = right of crosshair)
//   deltaPitchDeg vertical angle from crosshair   (+ = above crosshair)
//   coneAngleDeg  3D angle in degrees between camera forward and target ray.
// Working in camera space matches WorldToScreen identically and avoids
// 1/cos(pitch) yaw blowup when aiming steeply up or down.
bool ComputeAimAngleDelta(const Camera& cam, const float aimPoint[3],
                          float& outDeltaYawDeg, float& outDeltaPitchDeg,
                          float& outConeAngleDeg)
{
    const float dx = aimPoint[0] - cam.eye[0];
    const float dy = aimPoint[1] - cam.eye[1];
    const float dz = aimPoint[2] - cam.eye[2];
    const float dLen = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dLen < 1.0e-4f)
        return false;

    const float vRight = dx * cam.basis[0] + dy * cam.basis[1] + dz * cam.basis[2];
    const float vUp    = dx * cam.basis[3] + dy * cam.basis[4] + dz * cam.basis[5];
    const float vFwd   = dx * cam.basis[6] + dy * cam.basis[7] + dz * cam.basis[8];
    if (vFwd <= 0.001f)
        return false;

    const float cosCone = (std::max)(-1.0f, (std::min)(1.0f, vFwd / dLen));
    const float horizFwd = std::hypot(vFwd, vRight);
    outConeAngleDeg  = std::acos(cosCone) * kRadToDeg;
    outDeltaYawDeg   = std::atan2(vRight, vFwd) * kRadToDeg;
    outDeltaPitchDeg = std::atan2(vUp,    horizFwd) * kRadToDeg;
    return std::isfinite(outDeltaYawDeg) && std::isfinite(outDeltaPitchDeg) &&
           std::isfinite(outConeAngleDeg);
}

// Compensates for projectile flight time using target velocity with 2-step
// intercept convergence and an idle micro-jitter gate:
//   aim_point += target_velocity * t_intercept
// Skipped when hitscan mode is enabled.
void ApplyProjectilePrediction(const Entity& e, const Camera& cam,
                               const Settings& s, float pos[3])
{
    if (s.aimHitscan || s.aimProjSpeed <= 1.0f)
        return;
    auto it = g_motion.find(e.id);
    if (it == g_motion.end())
        return;
    const MotionState& m = it->second;
    if (!std::isfinite(m.vel[0]) || !std::isfinite(m.vel[1]) || !std::isfinite(m.vel[2]) ||
        !std::isfinite(m.speed) || m.speed > 500.0f)
        return;
    // Ignore tiny idle jitter so stationary targets stay rock-steady.
    const float horizSpeed = std::hypot(m.vel[0], m.vel[2]);
    if (horizSpeed < 1.5f)
        return;
    const float dx = pos[0] - cam.eye[0];
    const float dy = pos[1] - cam.eye[1];
    const float dz = pos[2] - cam.eye[2];
    float travelTime = (std::min)(0.50f, std::sqrt(dx * dx + dy * dy + dz * dz) / s.aimProjSpeed);
    // 2nd-order intercept refinement for moving targets / vehicles.
    const float px1 = dx + m.vel[0] * travelTime;
    const float pz1 = dz + m.vel[2] * travelTime;
    travelTime = (std::min)(0.50f, std::sqrt(px1 * px1 + dy * dy + pz1 * pz1) / s.aimProjSpeed);
    // Horizontal XZ lead only: vertical velocity spikes on terrain slopes,
    // jumps, and vehicle suspension throw the aim point above the head.
    pos[0] += m.vel[0] * travelTime;
    pos[2] += m.vel[2] * travelTime;
}

// Resolves the target's live bone world position (crown / head / neck / chest / pelvis)
// using the EXACT same per-frame matched rig / seated vehicle pose that ESP draws,
// falling back to posture-scaled live position when unstreamed.
bool ResolveTargetAimPoint(const Entity& e, const Camera& cam, const Settings& s,
                           bool enforceVis, float out[3], bool& outCollapsedDead)
{
    outCollapsedDead = false;
    const FrameSkeleton* fs = nullptr;
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        fs = &g_frameSkeletons[static_cast<size_t>(e.skelIndex)];
    } else if (!e.riding) {
        fs = FindEntitySkeleton(e.pos, e.parachuting ? 40.0f : 16.0f);
    }
    if (fs) {
        if (enforceVis && !IsFrameSkeletonVisible(*fs))
            return false;
        if (ReadAimBoneWorldPos(*fs, s.aimBone, s.aimCrownOffset, out,
                                outCollapsedDead, s.aimSkipDowned)) {
            ApplyProjectilePrediction(e, cam, s, out);
            return true;
        }
        if (outCollapsedDead)
            return false;
    }

    // Seated vehicle placeholder pose: target the live vehicle-attached head/pelvis.
    if (e.hasPose && !e.poseFromRig && e.pose.hasHead) {
        if (s.aimBone == 4 && e.pose.hasPelvis) {
            std::memcpy(out, e.pose.pelvisPos, sizeof(e.pose.pelvisPos));
        } else if (s.aimBone == 3 && e.pose.hasPelvis) {
            out[0] = (e.pose.headPos[0] + e.pose.pelvisPos[0]) * 0.5f;
            out[1] = (e.pose.headPos[1] + e.pose.pelvisPos[1]) * 0.5f;
            out[2] = (e.pose.headPos[2] + e.pose.pelvisPos[2]) * 0.5f;
        } else if (s.aimBone == 0 && e.pose.hasHeadTop) {
            out[0] = (e.pose.headPos[0] + e.pose.headTop[0]) * 0.5f;
            out[1] = (e.pose.headPos[1] + e.pose.headTop[1]) * 0.5f;
            out[2] = (e.pose.headPos[2] + e.pose.headTop[2]) * 0.5f;
        } else {
            std::memcpy(out, e.pose.headPos, sizeof(e.pose.headPos));
        }
        ApplyProjectilePrediction(e, cam, s, out);
        return true;
    }

    // Fallback when enemy is beyond skeletal streaming radius.
    const float h = EffectiveBodyHeight(e, s);
    float frac = 0.96f;
    if (s.aimBone == 0)      frac = (std::max)(0.94f, s.aimHead);
    else if (s.aimBone == 1) frac = 0.91f;
    else if (s.aimBone == 2) frac = 0.83f;
    else if (s.aimBone == 3) frac = 0.70f;
    else if (s.aimBone == 4) frac = 0.52f;
    if (e.bodyHeight > 0.5f && e.bodyHeight < 10.0f)
        frac = (std::min)(frac, 0.75f);
    out[0] = e.pos[0];
    out[1] = e.pos[1] + s.boxOffset + h * frac;
    out[2] = e.pos[2];
    ApplyProjectilePrediction(e, cam, s, out);
    return true;
}

// Wrapper retained for triggerbot / silent aim / friend mark paths so every
// consumer targets the exact same live bone + transform point.
void AimPoint(const Entity& e, const Settings& s, float out[3])
{
    bool collapsed = false;
    const FrameSkeleton* fs = nullptr;
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        fs = &g_frameSkeletons[static_cast<size_t>(e.skelIndex)];
    } else if (!e.riding) {
        fs = FindEntitySkeleton(e.pos, e.parachuting ? 40.0f : 16.0f);
    }
    if (fs && ReadAimBoneWorldPos(*fs, s.aimBone, s.aimCrownOffset, out,
                                  collapsed, s.aimSkipDowned))
        return;
    if (e.hasPose && !e.poseFromRig && e.pose.hasHead) {
        std::memcpy(out, e.pose.headPos, sizeof(e.pose.headPos));
        return;
    }
    const float h = EffectiveBodyHeight(e, s);
    float frac = 0.96f;
    if (s.aimBone == 0)      frac = (std::max)(0.94f, s.aimHead);
    else if (s.aimBone == 1) frac = 0.91f;
    else if (s.aimBone == 2) frac = 0.83f;
    else if (s.aimBone == 3) frac = 0.70f;
    else if (s.aimBone == 4) frac = 0.52f;
    if (e.bodyHeight > 0.5f && e.bodyHeight < 10.0f)
        frac = (std::min)(frac, 0.75f);
    out[0] = e.pos[0];
    out[1] = e.pos[1] + s.boxOffset + h * frac;
    out[2] = e.pos[2];
}

bool IsAimCandidate(const Entity& e, const Settings& settings)
{
    if (e.id == settings.localPlayerId || e.isLocalAvatar)
        return false;
    if (e.isVehicle || e.isProp)
        return false;
    if (!IsCharacter(e, settings.localPlayerId))
        return false;
    // Team, spectator, dead, drop-plane, and optional bot filters (shared with ESP).
    if (settings.teamFilter && e.isTeammate)
        return false;
    if (settings.friendSkipAim && e.friendly)
        return false;
    if (e.isDead || e.isObserver || e.inPlane)
        return false;
    if (settings.skipBots && e.isBot)
        return false;
    // Reject dead / unstreamed entities.
    if (!e.riding && !e.parachuting && e.bodyHeight > 0.0f && e.bodyHeight < 2.0f)
        return false;
    // Reject downed / knocked / crawling targets when configured.
    if (settings.aimSkipDowned &&
        (e.isDowned || (!e.riding && !e.parachuting && e.bodyHeight >= 2.0f && e.bodyHeight < 8.5f)))
        return false;
    if (settings.aimMaxDistance > 0 && e.distance > static_cast<float>(settings.aimMaxDistance))
        return false;
    return true;
}

struct SelectedAimTarget {
    const Entity* entity = nullptr;
    float aimPos[3]{};
    float deltaYawDeg = 0.0f;
    float deltaPitchDeg = 0.0f;
    float coneAngleDeg = 0.0f;
    float distance = 0.0f;
};

// Target selector: filters dead/downed/teammates/spectators/occluded, enforces
// scope-scaled FOV cone, and prioritizes smallest angular separation from crosshair.
bool SelectBestAimTarget(const Camera& cam, const EntityList& entities,
                         const Settings& settings, SelectedAimTarget& out,
                         int* outCandCount)
{
    out = SelectedAimTarget{};
    int cands = 0;
    bool found = false;
    constexpr float kAngleTieDeg = 0.15f;
    const float fovLimitDeg = EffectiveAimFovDeg(cam, settings);

    for (const auto& e : entities.items) {
        if (!IsAimCandidate(e, settings))
            continue;

        float aimPos[3]{};
        bool collapsedDead = false;
        if (!ResolveTargetAimPoint(e, cam, settings, settings.aimVisCheck,
                                   aimPos, collapsedDead))
            continue;
        if (collapsedDead)
            continue;
        ++cands;

        float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
        if (!ComputeAimAngleDelta(cam, aimPos, dYaw, dPitch, coneDeg))
            continue;

        // Strict scope-aware FOV cone gate.
        if (coneDeg > fovLimitDeg)
            continue;

        bool better = !found;
        if (found) {
            if (coneDeg + kAngleTieDeg < out.coneAngleDeg)
                better = true;
            else if (std::fabs(coneDeg - out.coneAngleDeg) <= kAngleTieDeg &&
                     e.distance < out.distance)
                better = true;
        }
        if (better) {
            found = true;
            out.entity = &e;
            std::memcpy(out.aimPos, aimPos, sizeof(aimPos));
            out.deltaYawDeg = NormalizeYawDeg(dYaw);
            out.deltaPitchDeg = ClampPitchDeg(dPitch);
            out.coneAngleDeg = coneDeg;
            out.distance = e.distance;
        }
    }

    if (outCandCount)
        *outCandCount = cands;
    return found;
}

void UpdateAimbot(const Camera& cam, const EntityList& entities, Settings& settings,
                  int width, int height)
{
    g_aimCand = 0;
    g_aimHit = 0;
    g_aimErr = -1.0f;
    g_aimHeld = -1;

    const double nowSec = NowSeconds();

    if (!settings.aimbot) {
        g_aimToggled = false;
        g_aimKeyPrev = false;
        ResetAimRuntimeState();
        return;
    }
    if (!cam.valid || !settings.localPlayerId || g_menuOpen) {
        ResetAimRuntimeState();
        return;
    }

    // Hold or Toggle activation, with optional secondary LMB hold trigger.
    // Releasing / toggling off immediately clears target lock, low-pass state,
    // and sub-pixel residuals.
    const bool primaryDown = (settings.aimKey != 0)
        ? ((GetAsyncKeyState(settings.aimKey) & 0x8000) != 0)
        : !settings.aimAlsoLmb;
    const bool lmbDown = settings.aimAlsoLmb &&
                         (settings.aimKey != VK_LBUTTON) &&
                         ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
    bool active = false;
    if (settings.aimActivation == 1 && settings.aimKey != 0) {
        if (primaryDown && !g_aimKeyPrev)
            g_aimToggled = !g_aimToggled;
        g_aimKeyPrev = primaryDown;
        active = g_aimToggled || lmbDown;
    } else {
        g_aimToggled = false;
        g_aimKeyPrev = primaryDown;
        active = primaryDown || lmbDown;
    }

    g_aimHeld = active ? 1 : 0;
    if (!active) {
        ResetAimRuntimeState();
        return;
    }

    ScopeState scope{};
    const float effectiveFovDeg = EffectiveAimFovDeg(cam, settings, &scope);

    // Sticky target-lock on key press: keep interpolating toward the locked
    // target without re-picking mid-pull unless it dies, becomes invalid, or
    // leaves the extended sticky FOV cone (with 120 ms flicker grace so 1-frame
    // vis/bone glitches never break target lock).
    SelectedAimTarget target;
    bool haveTarget = false;
    if (g_aimLockedId != 0) {
        const Entity* lockedEnt = nullptr;
        for (const auto& e : entities.items) {
            if (e.id == g_aimLockedId) {
                lockedEnt = &e;
                break;
            }
        }
        if (lockedEnt && IsAimCandidate(*lockedEnt, settings)) {
            float aimPos[3]{};
            bool collapsedDead = false;
            if (ResolveTargetAimPoint(*lockedEnt, cam, settings, settings.aimVisCheck,
                                      aimPos, collapsedDead)) {
                if (!collapsedDead) {
                    float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
                    if (ComputeAimAngleDelta(cam, aimPos, dYaw, dPitch, coneDeg)) {
                        const float keepFov = (std::min)(45.0f, (std::max)(effectiveFovDeg * 1.65f, effectiveFovDeg + 3.0f));
                        if (coneDeg <= keepFov) {
                            target.entity = lockedEnt;
                            std::memcpy(target.aimPos, aimPos, sizeof(aimPos));
                            target.deltaYawDeg = NormalizeYawDeg(dYaw);
                            target.deltaPitchDeg = ClampPitchDeg(dPitch);
                            target.coneAngleDeg = coneDeg;
                            target.distance = lockedEnt->distance;
                            g_aimCand = 1;
                            g_aimLockGraceUntilSec = nowSec + 0.120;
                            haveTarget = true;
                        }
                    }
                }
            } else if (!collapsedDead && g_aimWorldPrimed && nowSec < g_aimLockGraceUntilSec) {
                // Brief vis/bone flicker: hold target smoothly at last world lock point.
                float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
                if (ComputeAimAngleDelta(cam, g_aimWorldPos, dYaw, dPitch, coneDeg)) {
                    const float keepFov = (std::min)(45.0f, (std::max)(effectiveFovDeg * 1.65f, effectiveFovDeg + 3.0f));
                    if (coneDeg <= keepFov) {
                        target.entity = lockedEnt;
                        std::memcpy(target.aimPos, g_aimWorldPos, sizeof(g_aimWorldPos));
                        target.deltaYawDeg = NormalizeYawDeg(dYaw);
                        target.deltaPitchDeg = ClampPitchDeg(dPitch);
                        target.coneAngleDeg = coneDeg;
                        target.distance = lockedEnt->distance;
                        g_aimCand = 1;
                        haveTarget = true;
                    }
                }
            }
        }
        if (!haveTarget) {
            g_aimLockedId = 0;
            g_aimLockGraceUntilSec = 0.0;
            g_aimFilterPrimed = false;
            g_aimWorldPrimed = false;
            g_aimFilteredYaw = 0.0f;
            g_aimFilteredPitch = 0.0f;
            g_aimPrevStepYaw = 0.0f;
            g_aimPrevStepPitch = 0.0f;
            g_aimResX = 0.0f;
            g_aimResY = 0.0f;
            g_aimPushYaw = 0;
            g_aimPushPitch = 0;
        }
    }

    if (!haveTarget) {
        if (!SelectBestAimTarget(cam, entities, settings, target, &g_aimCand)) {
            ResetAimRuntimeState();
            return;
        }
        if (target.entity) {
            g_aimLockedId = target.entity->id;
            g_aimLockGraceUntilSec = nowSec + 0.120;
        }
    }

    g_aimHit = 1;
    g_aimErr = target.coneAngleDeg;

    // Reset residuals & filter whenever the locked target changes so zero stale
    // angular delta carries over from a previous enemy. When switching directly
    // from one target to another while held, apply a brief 90 ms ease-in ramp
    // so target handoff is smooth with zero double-pull twitch.
    if (target.entity && target.entity->id != g_aimLastTargetId) {
        const bool switchedFromPrevious = (g_aimLastTargetId != 0);
        g_aimResX = 0.0f;
        g_aimResY = 0.0f;
        g_aimFilteredYaw = 0.0f;
        g_aimFilteredPitch = 0.0f;
        g_aimPrevStepYaw = 0.0f;
        g_aimPrevStepPitch = 0.0f;
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
        g_aimFilterPrimed = false;
        g_aimWorldPrimed = false;
        g_aimLastTargetId = target.entity->id;
        if (switchedFromPrevious)
            g_aimSwitchUntilSec = nowSec + 0.090;
    }

    // Frame-rate-independent dt scaling (60 Hz reference).
    constexpr float kTargetRate = 60.0f;
    float dt = (g_aimLastSec > 0.0) ? static_cast<float>(nowSec - g_aimLastSec)
                                    : (1.0f / kTargetRate);
    dt = (std::max)(0.001f, (std::min)(0.05f, dt));
    g_aimLastSec = nowSec;
    const float dtTicks = dt * kTargetRate;

    // Adaptive One-Euro-style world-space target filter: suppresses micro-jitter on
    // stationary/peeking bone reads (alpha ~0.28) while tracking fast sprints/vehicles
    // with near-zero lag (alpha -> 0.95). Turning your own camera has zero lag.
    if (!g_aimWorldPrimed) {
        std::memcpy(g_aimWorldPos, target.aimPos, sizeof(g_aimWorldPos));
        g_aimWorldPrimed = true;
    } else {
        const float wdx = target.aimPos[0] - g_aimWorldPos[0];
        const float wdy = target.aimPos[1] - g_aimWorldPos[1];
        const float wdz = target.aimPos[2] - g_aimWorldPos[2];
        const float moveDist = std::sqrt(wdx * wdx + wdy * wdy + wdz * wdz);
        if (moveDist > 25.0f) {
            std::memcpy(g_aimWorldPos, target.aimPos, sizeof(g_aimWorldPos));
        } else {
            const float worldSpeed = moveDist / dt; // u/sec
            const float baseAlpha = (std::max)(0.26f, (std::min)(0.96f, 0.26f + (worldSpeed / 42.0f) * 0.70f));
            const float worldAlpha = 1.0f - std::pow(1.0f - baseAlpha, dtTicks);
            g_aimWorldPos[0] += wdx * worldAlpha;
            g_aimWorldPos[1] += wdy * worldAlpha;
            g_aimWorldPos[2] += wdz * worldAlpha;
        }
        std::memcpy(target.aimPos, g_aimWorldPos, sizeof(target.aimPos));
        float fdYaw = 0.0f, fdPitch = 0.0f, fCone = 0.0f;
        if (ComputeAimAngleDelta(cam, target.aimPos, fdYaw, fdPitch, fCone)) {
            target.deltaYawDeg = NormalizeYawDeg(fdYaw);
            target.deltaPitchDeg = ClampPitchDeg(fdPitch);
            target.coneAngleDeg = fCone;
            g_aimErr = fCone;
        }
    }

    // Continuous-time exponential decay + sticky inner tracking boost:
    // smooth pull-in from afar, tighter lock onto strafing targets inside core cone.
    const float smooth = (std::max)(1.0f, settings.aimSmoothFactor);
    const float baseStepScale = (smooth <= 1.001f)
        ? 1.0f
        : (1.0f - std::pow((std::max)(0.0f, 1.0f - (1.0f / smooth)), dtTicks));
    const float coreFrac = 1.0f - (std::min)(1.0f, target.coneAngleDeg / 2.0f);
    const float stickyBoost = (smooth <= 1.001f) ? 1.0f : (1.0f + coreFrac * 0.55f);
    float stepScale = (std::min)(1.0f, baseStepScale * stickyBoost);
    if (g_aimSwitchUntilSec > nowSec) {
        const float rem = static_cast<float>(g_aimSwitchUntilSec - nowSec);
        const float ramp = (std::max)(0.25f, 1.0f - (rem / 0.090f) * 0.75f);
        stepScale *= ramp;
    }

    // Stronger dt-normalized low-pass filter on angular delta:
    //   at 60 Hz with default aimFilter=0.75 -> smoothed = prev * 0.75 + new * 0.25
    const float baseKeep = (std::max)(0.0f, (std::min)(0.95f, settings.aimFilter));
    const float keep = (baseKeep > 0.001f) ? std::pow(baseKeep, dtTicks) : 0.0f;
    const float gainNew = 1.0f - keep;

    // Per-tick 2D radial angular ceiling & anti-tremor settle dead-zone.
    const float maxDegPerTick = (scope.scoped ? (2.0f * scope.zoomRatio + 0.25f) : 4.5f) * dtTicks;
    const float deadZoneDeg = scope.scoped ? (0.016f * scope.zoomRatio) : 0.028f;
    // Fast 2nd-order step velocity smoothing eliminates micro-jerk without adding tracking lag.
    const float velBlend = (smooth <= 1.25f) ? 1.0f : (1.0f - std::pow(0.45f, dtTicks));

    // In SendInput mode (aimMode == 0), cap max step by 1 / effectiveGain so
    // aimGain > 1.0 can never overshoot past the target center and cause shaking.
    const bool isMouseMode = !(settings.aimMode == 1 && g_writeOk && g_aimMemStage < 2);
    const float gainGuard = isMouseMode ? (std::max)(1.0f, settings.aimGain) : 1.0f;
    const float nonOvershootFrac = isMouseMode ? (0.90f / gainGuard) : 1.0f;

    auto computeSmoothedStep = [&](float normYawDeg, float normPitchDeg,
                                   float& outStepYawDeg, float& outStepPitchDeg) -> bool {
        // Normalize yaw to [-180, 180] BEFORE filtering or dividing by smooth factor.
        const float dYaw = NormalizeYawDeg(normYawDeg);
        const float dPitch = ClampPitchDeg(normPitchDeg);

        if (!g_aimFilterPrimed) {
            g_aimFilteredYaw   = dYaw   * (std::max)(gainNew, 0.35f);
            g_aimFilteredPitch = dPitch * (std::max)(gainNew, 0.35f);
            g_aimPrevStepYaw   = 0.0f;
            g_aimPrevStepPitch = 0.0f;
            g_aimFilterPrimed  = true;
        } else {
            // Softly bleed opposite-sign momentum on center crossing without hard step cuts.
            if (g_aimFilteredYaw * dYaw < 0.0f) {
                g_aimFilteredYaw *= 0.30f;
                g_aimPrevStepYaw *= 0.30f;
            }
            if (g_aimFilteredPitch * dPitch < 0.0f) {
                g_aimFilteredPitch *= 0.30f;
                g_aimPrevStepPitch *= 0.30f;
            }

            g_aimFilteredYaw   = g_aimFilteredYaw   * keep + dYaw   * gainNew;
            g_aimFilteredPitch = g_aimFilteredPitch * keep + dPitch * gainNew;
        }

        // Anti-tremor settle zone: hold dead-steady once crosshair is parked on bone.
        const bool yawDead   = (std::fabs(dYaw)   < deadZoneDeg && std::fabs(g_aimFilteredYaw)   < deadZoneDeg * 1.4f);
        const bool pitchDead = (std::fabs(dPitch) < deadZoneDeg && std::fabs(g_aimFilteredPitch) < deadZoneDeg * 1.4f);
        if (yawDead) {
            g_aimFilteredYaw = 0.0f;
            g_aimPrevStepYaw *= 0.5f;
            g_aimResX = 0.0f;
        }
        if (pitchDead) {
            g_aimFilteredPitch = 0.0f;
            g_aimPrevStepPitch *= 0.5f;
            g_aimResY = 0.0f;
        }
        if (yawDead && pitchDead) {
            outStepYawDeg = 0.0f;
            outStepPitchDeg = 0.0f;
            return false;
        }

        auto computeAxisStep = [&](float filtered, float raw, float& prevStep) -> float {
            if (filtered == 0.0f) {
                prevStep = 0.0f;
                return 0.0f;
            }
            float desired = filtered * stepScale;
            // Blend output velocity for fluid, jerk-free hand glide.
            float step = prevStep + (desired - prevStep) * velBlend;
            if (step * raw < 0.0f)
                step = desired;
            // Never step past remaining angular delta after mouse gain scaling (zero overshoot).
            const float maxAllowed = std::fabs(raw) * nonOvershootFrac;
            if (std::fabs(step) > maxAllowed)
                step = (step > 0.0f) ? maxAllowed : -maxAllowed;
            prevStep = step;
            return step;
        };

        outStepYawDeg   = computeAxisStep(g_aimFilteredYaw,   dYaw,   g_aimPrevStepYaw);
        outStepPitchDeg = computeAxisStep(g_aimFilteredPitch, dPitch, g_aimPrevStepPitch);

        // 2D radial speed clamp preserves straight-line diagonal trajectories.
        const float stepMag = std::hypot(outStepYawDeg, outStepPitchDeg);
        if (stepMag > maxDegPerTick && stepMag > 1.0e-6f) {
            const float s = maxDegPerTick / stepMag;
            outStepYawDeg   *= s;
            outStepPitchDeg *= s;
            g_aimPrevStepYaw   = outStepYawDeg;
            g_aimPrevStepPitch = outStepPitchDeg;
        }
        return (outStepYawDeg != 0.0f || outStepPitchDeg != 0.0f);
    };

    // Mode 1: memory write path with live next-tick readback verification and
    // automatic fallthrough (holder SpaceNode -> localPawn angles -> SendInput).
    if (settings.aimMode == 1 && g_writeOk && g_aimMemStage < 2) {
        const float curCamYaw = std::atan2(cam.basis[6], cam.basis[8]);
        const float curCamPitch = -std::asin((std::max)(-1.0f, (std::min)(1.0f, cam.basis[7])));

        if (g_aimMemVerifyPending) {
            g_aimMemVerifyPending = false;
            const float gotDYaw = NormalizeYawDeg((curCamYaw - g_aimMemPreYaw) * kRadToDeg) * kDegToRad;
            const float gotDPitch = curCamPitch - g_aimMemPrePitch;
            const float wantMag = std::fabs(g_aimMemWantDYaw) + std::fabs(g_aimMemWantDPitch);
            if (wantMag > 0.003f) {
                const float proj = gotDYaw * g_aimMemWantDYaw + gotDPitch * g_aimMemWantDPitch;
                const float wantSq = g_aimMemWantDYaw * g_aimMemWantDYaw +
                                     g_aimMemWantDPitch * g_aimMemWantDPitch;
                if (proj < wantSq * 0.15f) {
                    if (++g_aimMemMisses >= 3) {
                        if (g_aimMemStage >= 0 && g_aimMemStage < 3 && !g_loggedMemStageFallback[g_aimMemStage]) {
                            g_loggedMemStageFallback[g_aimMemStage] = true;
                            std::printf("fallback: aim mem stage %d reverted/shadow (dCam %.4f,%.4f vs want %.4f,%.4f) -> stage %d\n",
                                        g_aimMemStage,
                                        static_cast<double>(gotDYaw), static_cast<double>(gotDPitch),
                                        static_cast<double>(g_aimMemWantDYaw), static_cast<double>(g_aimMemWantDPitch),
                                        g_aimMemStage + 1);
                        }
                        ++g_aimMemStage;
                        g_aimMemMisses = 0;
                    }
                } else {
                    g_aimMemMisses = 0;
                }
            }
        }

        if (g_aimMemStage < 2) {
            const float dxW = target.aimPos[0] - cam.eye[0];
            const float dyW = target.aimPos[1] - cam.eye[1];
            const float dzW = target.aimPos[2] - cam.eye[2];
            const float dLen = std::sqrt(dxW * dxW + dyW * dyW + dzW * dzW);
            if (dLen > 1.0e-4f) {
                const float wantYaw = std::atan2(dxW, dzW);
                const float wantPitch = (std::max)(-1.2f, (std::min)(1.2f,
                    -std::asin((std::max)(-1.0f, (std::min)(1.0f, dyW / dLen)))));
                float stepYawDeg = 0.0f, stepPitchDeg = 0.0f;
                if (!computeSmoothedStep((wantYaw - curCamYaw) * kRadToDeg,
                                         (wantPitch - curCamPitch) * kRadToDeg,
                                         stepYawDeg, stepPitchDeg))
                    return;

                const float stepYawRad = stepYawDeg * kDegToRad;
                const float stepPitchRad = stepPitchDeg * kDegToRad;
                const float nextYaw = NormalizeYawDeg((curCamYaw + stepYawRad) * kRadToDeg) * kDegToRad;
                const float nextPitch = (std::max)(-1.2f, (std::min)(1.2f, curCamPitch + stepPitchRad));

                bool wrote = false;
                if (g_aimMemStage == 0 && PlausiblePointer(cam.holder)) {
                    const float cy = std::cos(nextYaw), sy = std::sin(nextYaw);
                    const float cp = std::cos(nextPitch), sp = std::sin(nextPitch);
                    const float f[3] = { sy * cp, -sp, cy * cp };
                    const float r[3] = { cy, 0.0f, -sy };
                    const float u[3] = { sy * sp, cp, cy * sp };
                    float nb[9] = { r[0], r[1], r[2], u[0], u[1], u[2], f[0], f[1], f[2] };
                    wrote = WriteMem(cam.holder + 0x60, nb, sizeof(nb)) &&
                            WriteMem(cam.holder + kHolderBasis, nb, sizeof(nb));
                } else if (g_aimMemStage == 1) {
                    const Entity* self = nullptr;
                    for (const auto& e : entities.items) {
                        if (e.id == settings.localPlayerId) { self = &e; break; }
                    }
                    if (self && self->address) {
                        wrote = WriteMem(self->address + kEntityYaw, &nextYaw, sizeof(nextYaw)) &&
                                WriteMem(self->address + kEntityPitch, &nextPitch, sizeof(nextPitch));
                        WriteMem(self->address + 0x84, &nextYaw, sizeof(nextYaw));
                        WriteMem(self->address + 0x88, &nextPitch, sizeof(nextPitch));
                    }
                }

                if (wrote) {
                    g_aimPushYaw = 0;
                    g_aimPushPitch = 0;
                    g_aimMemPreYaw = curCamYaw;
                    g_aimMemPrePitch = curCamPitch;
                    g_aimMemWantDYaw = stepYawRad;
                    g_aimMemWantDPitch = stepPitchRad;
                    g_aimMemVerifyPending = true;
                    ++g_aimSent;
                    return;
                }
                ++g_aimFails;
            }
        }
    }

    // Normalize yaw delta into [-180, 180] BEFORE filtering or dividing.
    float deltaYaw = NormalizeYawDeg(target.deltaYawDeg);
    float deltaPitch = ClampPitchDeg(target.deltaPitchDeg);

    // Optional recoil compensation: lightly smoothed live camera recoil punch
    // while firing so spray compensation glides smoothly without shaking.
    const bool rcsFiring = settings.aimRcs && settings.aimRcsStrength > 0.0f &&
                           (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (rcsFiring) {
        const Entity* self = nullptr;
        for (const auto& e : entities.items) {
            if (e.id == settings.localPlayerId) {
                self = &e;
                break;
            }
        }
        if (self) {
            const float fLen = std::sqrt(cam.basis[6] * cam.basis[6] +
                                         cam.basis[7] * cam.basis[7] +
                                         cam.basis[8] * cam.basis[8]);
            if (fLen > 1.0e-5f) {
                const float curYaw   = std::atan2(cam.basis[6] / fLen, cam.basis[8] / fLen) * kRadToDeg;
                const float curPitch = ClampPitchDeg(
                    std::asin((std::max)(-1.0f, (std::min)(1.0f, cam.basis[7] / fLen))) * kRadToDeg);
                const float baseYaw   = NormalizeYawDeg(self->yaw * kRadToDeg);
                const float basePitch = ClampPitchDeg(-self->pitch * kRadToDeg);
                const float punchYaw   = (std::max)(-12.0f, (std::min)(12.0f, NormalizeYawDeg(curYaw - baseYaw)));
                const float punchPitch = (std::max)(-12.0f, (std::min)(12.0f, curPitch - basePitch));
                const float rcsAlpha   = 1.0f - std::pow(0.45f, dtTicks);
                g_rcsFilteredYaw   += (punchYaw   - g_rcsFilteredYaw)   * rcsAlpha;
                g_rcsFilteredPitch += (punchPitch - g_rcsFilteredPitch) * rcsAlpha;
                const float cosPitch   = (std::max)(0.2f, std::cos(curPitch * kDegToRad));
                deltaYaw   = NormalizeYawDeg(deltaYaw - g_rcsFilteredYaw * cosPitch * settings.aimRcsStrength);
                deltaPitch = ClampPitchDeg(deltaPitch - g_rcsFilteredPitch * settings.aimRcsStrength);
            }
        }
    } else {
        g_rcsFilteredYaw = 0.0f;
        g_rcsFilteredPitch = 0.0f;
    }

    // Closed-loop trim: judge last tick's counts by this tick's axis error,
    // then scale this tick's. Mouse mode only - memory mode writes angles
    // directly and has no counts-per-degree guess to learn. A push that lands
    // on the other side of the bone, or leaves the error bigger than it found
    // it, was too big: shrink that axis. Error that collapsed without flipping
    // is evidence the gain is at least this high, so creep up - that creep is
    // what stops the slow approach that stalls short of the enemy. The gates
    // (axis was pushed, error was real) keep target motion and the user's own
    // mouse from being read as calibration. Trim is per-axis because vertical
    // and horizontal sensitivity are independent guesses in every game.
    if (settings.aimGain != g_aimTrimSeed) {
        g_aimTrimYaw = 1.0f;
        g_aimTrimPitch = 1.0f;
        g_aimTrimSeed = settings.aimGain;
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
    }
    if (isMouseMode) {
        if (g_aimPushYaw != 0 && std::fabs(g_aimLastDeltaYawDeg) > 0.15f) {
            const float prevYaw = std::fabs(g_aimLastDeltaYawDeg);
            const float nowYaw = std::fabs(deltaYaw);
            const bool flippedYaw = (deltaYaw > 0.0f) != (g_aimLastDeltaYawDeg > 0.0f);
            if (flippedYaw && nowYaw > prevYaw * 0.5f)
                g_aimTrimYaw = (std::max)(0.25f, g_aimTrimYaw * 0.62f);
            else if (nowYaw > prevYaw * 1.04f)
                g_aimTrimYaw = (std::max)(0.25f, g_aimTrimYaw * 0.72f);
            else if (!flippedYaw && nowYaw < prevYaw * 0.80f)
                g_aimTrimYaw = (std::min)(2.50f, g_aimTrimYaw * 1.03f);
        }
        if (g_aimPushPitch != 0 && std::fabs(g_aimLastDeltaPitchDeg) > 0.15f) {
            const float prevPitch = std::fabs(g_aimLastDeltaPitchDeg);
            const float nowPitch = std::fabs(deltaPitch);
            const bool flippedPitch = (deltaPitch > 0.0f) != (g_aimLastDeltaPitchDeg > 0.0f);
            if (flippedPitch && nowPitch > prevPitch * 0.5f)
                g_aimTrimPitch = (std::max)(0.25f, g_aimTrimPitch * 0.62f);
            else if (nowPitch > prevPitch * 1.04f)
                g_aimTrimPitch = (std::max)(0.25f, g_aimTrimPitch * 0.72f);
            else if (!flippedPitch && nowPitch < prevPitch * 0.80f)
                g_aimTrimPitch = (std::min)(2.50f, g_aimTrimPitch * 1.03f);
        }
    }

    float stepYawDeg = 0.0f, stepPitchDeg = 0.0f;
    if (!computeSmoothedStep(deltaYaw, deltaPitch, stepYawDeg, stepPitchDeg))
        return;

    // Convert camera-space angular step (deg) into relative mouse counts via
    // live engine projection focal lengths. Clear opposing sub-pixel residuals
    // on direction change and avoid 1-count rounding spikes on sub-0.55px micro-errors.
    const float projX = (cam.proj[0] > 0.05f) ? cam.proj[0] : 1.0f;
    const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
    const float pxPerDegX = (projX * static_cast<float>(width)  * 0.5f) * kDegToRad;
    const float pxPerDegY = (projY * static_cast<float>(height) * 0.5f) * kDegToRad;

    const float rawPxX = (stepYawDeg * pxPerDegX) * settings.aimGain * g_aimTrimYaw;
    const float rawPxY = (-stepPitchDeg * pxPerDegY) * settings.aimGain * g_aimTrimPitch;
    if (rawPxX * g_aimResX < 0.0f) g_aimResX = 0.0f;
    if (rawPxY * g_aimResY < 0.0f) g_aimResY = 0.0f;
    const float wantX = rawPxX + g_aimResX;
    const float wantY = rawPxY + g_aimResY;

    if (!std::isfinite(wantX) || !std::isfinite(wantY)) {
        ResetAimRuntimeState();
        return;
    }

    const float limit = scope.scoped ? 120.0f : 260.0f;
    const float moveX = (std::max)(-limit, (std::min)(limit, wantX));
    const float moveY = (std::max)(-limit, (std::min)(limit, wantY));

    // Only emit a 1-count step when rounded magnitude >= 0.65 px so borderline 0.5px
    // values never oscillate +1 / -1 across adjacent frames.
    auto quantizeMouseDelta = [](float movePx) -> LONG {
        if (std::fabs(movePx) < 0.65f)
            return 0;
        return static_cast<LONG>(std::lround(movePx));
    };
    const LONG dx = quantizeMouseDelta(moveX);
    const LONG dy = quantizeMouseDelta(moveY);
    g_aimResX = (std::max)(-0.95f, (std::min)(0.95f, moveX - static_cast<float>(dx)));
    g_aimResY = (std::max)(-0.95f, (std::min)(0.95f, moveY - static_cast<float>(dy)));

    if (dx == 0 && dy == 0)
        return;

    // Mode 0: SendInput relative mouse movement.
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    if (SendInput(1, &in, sizeof(INPUT)) == 1) {
        ++g_aimSent;
        // Record what went out so next tick can judge it. Presence is gated on
        // counts actually sent for that axis; sign is the angular direction
        // asked for (dy is inverted vs pitch by design above).
        g_aimPushYaw = (dx != 0)
            ? ((stepYawDeg > 0.0f) ? 1 : (stepYawDeg < 0.0f) ? -1 : 0) : 0;
        g_aimPushPitch = (dy != 0)
            ? ((stepPitchDeg > 0.0f) ? 1 : (stepPitchDeg < 0.0f) ? -1 : 0) : 0;
        g_aimLastDeltaYawDeg = deltaYaw;
        g_aimLastDeltaPitchDeg = deltaPitch;
    } else {
        ++g_aimFails;
    }
}

float WrapPi(float a)
{
    while (a > 3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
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
// Computes a seat's live world position from its parent vehicle's active root
// transform (preferring full 3D SpaceNode worldMatrix when available, falling
// back to v.pos + v.yaw) and seat index (parsed from sockNameOnCar).
void ComputeVehicleSeatPos(const Entity& v, uint8_t seatIdx, float outPos[3])
{
    const bool isTwoWheeler = (v.model.find("Bike") != std::string::npos ||
                               v.model.find("Motor") != std::string::npos);
    const uint8_t idx = seatIdx & 3u;
    float rx = 0.0f, uy = 6.0f, fz = 1.5f;
    if (isTwoWheeler) {
        rx = 0.0f;
        uy = 5.5f;
        fz = (idx == 0) ? 0.5f : -3.5f;
    } else {
        static constexpr float kSeatOffsets[4][3] = {
            { -2.6f, 6.0f,  1.8f }, // driver / seat 0
            {  2.6f, 6.0f,  1.8f }, // front passenger / seat 1
            { -2.6f, 6.0f, -3.8f }, // rear left / seat 2
            {  2.6f, 6.0f, -3.8f }, // rear right / seat 3
        };
        rx = kSeatOffsets[idx][0];
        uy = kSeatOffsets[idx][1];
        fz = kSeatOffsets[idx][2];
    }

    if (v.hasWorldMatrix) {
        const float localSeat[3] = { rx, uy, fz };
        TransformPoint4x4(v.worldMatrix, localSeat, outPos);
        if (std::isfinite(outPos[0]) && std::isfinite(outPos[1]) && std::isfinite(outPos[2]))
            return;
    }

    const float sy = std::sin(v.yaw);
    const float cy = std::cos(v.yaw);
    outPos[0] = v.pos[0] + cy * rx + sy * fz;
    outPos[1] = v.pos[1] + uy;
    outPos[2] = v.pos[2] - sy * rx + cy * fz;
}

void ResolveRiders(EntityList& entities, const Camera& cam, uint32_t localId, bool readMuzzle = true)
{
    const ULONGLONG nowMs = GetTickCount64();

    // Reset per-frame skeletal rig & vehicle model match flags.
    for (auto& fs : g_frameSkeletons)
        fs.matched = false;
    for (auto& fm : g_frameVehicleModels)
        fm.matched = false;

    auto updateDist = [&](Entity& e) {
        if (!cam.valid)
            return;
        const float dx = e.pos[0] - cam.eye[0];
        const float dy = e.pos[1] - cam.eye[1];
        const float dz = e.pos[2] - cam.eye[2];
        e.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    // Index all live vehicles by entity id and bind each vehicle to its live
    // GPU-rendered SpaceNode world matrix (from ModelMgr) BEFORE resolving
    // riders. This eliminates the 30-60 ms entity+0x1C script-tick lag on fast
    // vehicles and gives full 3D pitch/roll/yaw orientation on hills.
    std::vector<size_t> vehicleIdx;
    std::unordered_map<uint32_t, size_t> vehById;
    for (size_t i = 0; i < entities.items.size(); ++i) {
        Entity& v = entities.items[i];
        v.spaceNode = 0;
        v.hasWorldMatrix = false;
        if (!v.isVehicle)
            continue;

        vehicleIdx.push_back(i);
        vehById[v.id] = i;

        if (!g_frameVehicleModels.empty()) {
            int bestFm = -1;
            // 1. Prefer previously bound SpaceNode for stable O(1) lock across frames.
            auto cacheIt = g_vehSpaceNodeCache.find(v.id);
            if (cacheIt != g_vehSpaceNodeCache.end()) {
                for (size_t fi = 0; fi < g_frameVehicleModels.size(); ++fi) {
                    const FrameVehicleModel& fm = g_frameVehicleModels[fi];
                    if (fm.matched || fm.spaceNode != cacheIt->second)
                        continue;
                    const float dx = fm.origin[0] - v.pos[0];
                    const float dy = fm.origin[1] - v.pos[1];
                    const float dz = fm.origin[2] - v.pos[2];
                    if (dx * dx + dz * dz <= 95.0f * 95.0f && std::fabs(dy) <= 50.0f) {
                        bestFm = static_cast<int>(fi);
                        break;
                    }
                }
            }
            // 2. Otherwise match nearest unmatched vehicle model within 65u horiz.
            if (bestFm < 0) {
                float bestD2 = 65.0f * 65.0f;
                for (size_t fi = 0; fi < g_frameVehicleModels.size(); ++fi) {
                    const FrameVehicleModel& fm = g_frameVehicleModels[fi];
                    if (fm.matched)
                        continue;
                    const float dx = fm.origin[0] - v.pos[0];
                    const float dy = fm.origin[1] - v.pos[1];
                    const float dz = fm.origin[2] - v.pos[2];
                    const float h2 = dx * dx + dz * dz;
                    if (h2 < bestD2 && std::fabs(dy) <= 40.0f) {
                        bestD2 = h2;
                        bestFm = static_cast<int>(fi);
                    }
                }
            }
            if (bestFm >= 0) {
                FrameVehicleModel& fm = g_frameVehicleModels[static_cast<size_t>(bestFm)];
                fm.matched = true;
                v.spaceNode = fm.spaceNode;
                v.hasWorldMatrix = true;
                std::memcpy(v.worldMatrix, fm.worldMatrix, sizeof(v.worldMatrix));
                std::memcpy(v.pos, fm.origin, sizeof(v.pos));
                const float fwdLen = std::hypot(fm.worldMatrix[8], fm.worldMatrix[10]);
                if (fwdLen > 0.25f)
                    v.yaw = std::atan2(fm.worldMatrix[8], fm.worldMatrix[10]);
                updateDist(v);
                if (g_vehSpaceNodeCache.size() > 256)
                    g_vehSpaceNodeCache.clear();
                g_vehSpaceNodeCache[v.id] = fm.spaceNode;
            }
        }
    }

    const auto findNearestVehicle = [&](const float p[3]) -> int {
        constexpr float h2 = (kRiderRadius + 14.0f) * (kRiderRadius + 14.0f);
        float bestD2 = h2;
        int bestIdx = -1;
        for (size_t vi : vehicleIdx) {
            const Entity& v = entities.items[vi];
            const float dx = p[0] - v.pos[0];
            const float dy = p[1] - v.pos[1];
            const float dz = p[2] - v.pos[2];
            const float horiz2 = dx * dx + dz * dz;
            if (horiz2 < bestD2 && (std::fabs)(dy) < kRiderUp) {
                bestD2 = horiz2;
                bestIdx = static_cast<int>(vi);
            }
        }
        return bestIdx;
    };

    // Is the pawn sitting in that seat right now? A body in the seat is near
    // the seat origin; a body standing outside the vehicle stays clear.
    const auto seatHoldsPawn = [](const float seatPos[3], const float pawnPos[3]) {
        const float dx = pawnPos[0] - seatPos[0];
        const float dy = pawnPos[1] - seatPos[1];
        const float dz = pawnPos[2] - seatPos[2];
        return (dx * dx + dz * dz) <= kSeatLatchR2 && (std::fabs)(dy) <= kSeatLatchV;
    };

    // Track which vehicles already have replicated passengers/drivers so we do
    // not emit duplicate synthetic riders on top of real players.
    std::unordered_set<uint32_t> coveredVehicles;
    std::unordered_map<uint32_t, uint8_t> vehSeatCursor;

    // Pass 1: resolve active vehicle attachment & seat transforms for every
    // real character. If the player's Python __dict__ reports vehicleEntID /
    // hangOnCarID (or inVehicle + nearby vehicle), overwrite e.pos with the
    // vehicle's live world position + seat offset so stale entry-point pawn
    // positions never freeze ESP. On vehicle exit (vehicleEntId == 0 and
    // !dictInVehicle), e.pos immediately returns to the live pawn transform.
    //
    // The dict alone cannot decide that: the client keeps vehicleEntID aimed at
    // the car after the player climbs out, and the old code reseated e.pos the
    // moment an id resolved, which welded the box to a vehicle he had left. The
    // seat is now taken only while the pawn corroborates it - either it sits at
    // that seat, or the client froze it where it climbed in while the vehicle
    // itself drove away. Everything else releases on the same frame.
    for (auto& e : entities.items) {
        e.riding = false;
        e.hasPose = false;
        e.poseFromRig = false;
        e.skelIndex = -1;
        if (e.synthetic || e.isVehicle || e.isProp)
            continue;

        // The pawn's own origin this frame, read before any seat snap can
        // overwrite it. It is the only independent witness of the attachment.
        const float pawnPos[3] = { e.pos[0], e.pos[1], e.pos[2] };

        int vehSlot = -1;
        if (e.vehicleEntId != 0) {
            auto it = vehById.find(e.vehicleEntId);
            if (it != vehById.end())
                vehSlot = static_cast<int>(it->second);
        }
        if (vehSlot < 0 && e.dictInVehicle && !vehicleIdx.empty()) {
            vehSlot = findNearestVehicle(pawnPos);
        }
        if (vehSlot < 0 && !vehicleIdx.empty()) {
            const bool isMon = e.model.rfind("mon", 0) == 0;
            if (isMon || IsCharacterHeight(e.bodyHeight)) {
                // Only treat proximity as riding when co-located very tightly
                // inside a moving vehicle (avoid tagging players standing next
                // to a parked car).
                const int nearIdx = findNearestVehicle(pawnPos);
                if (nearIdx >= 0) {
                    const Entity& v = entities.items[static_cast<size_t>(nearIdx)];
                    const float dx = pawnPos[0] - v.pos[0];
                    const float dy = pawnPos[1] - v.pos[1];
                    const float dz = pawnPos[2] - v.pos[2];
                    const auto mo = g_motion.find(v.id);
                    const bool vehMoving = (mo != g_motion.end() && mo->second.speed > 2.0f);
                    if (vehMoving && (dx * dx + dz * dz) < 16.0f * 16.0f && (std::fabs)(dy) < 25.0f)
                        vehSlot = nearIdx;
                }
            }
        }

        const auto prevLatchIt = g_seatLatch.find(e.id);
        const bool wasLatched = (prevLatchIt != g_seatLatch.end() && prevLatchIt->second.seatMs != 0);

        if (vehSlot < 0) {
            if (wasLatched)
                g_poseHoldCache.erase(e.id);
            g_seatLatch.erase(e.id);
            continue;
        }

        const Entity& v = entities.items[static_cast<size_t>(vehSlot)];

        // Ground-truth on-foot exit checks (beat lingering Python dict flags so
        // an enemy who exits a vehicle NEVER gets left behind / welded to the car):
        //   1. A live humanoid skeletal rig stands right at pawnPos outside the cabin.
        //   2. pawnPos is outside the tight cabin and moving independently of the vehicle.
        const float vdx = pawnPos[0] - v.pos[0];
        const float vdy = pawnPos[1] - v.pos[1];
        const float vdz = pawnPos[2] - v.pos[2];
        const float pawnToVehH2 = vdx * vdx + vdz * vdz;

        bool provenOnFoot = false;
        if (pawnToVehH2 > 14.5f * 14.5f) {
            for (const auto& fs : g_frameSkeletons) {
                const float pdx = fs.origin[0] - pawnPos[0];
                const float pdy = fs.origin[1] - pawnPos[1];
                const float pdz = fs.origin[2] - pawnPos[2];
                if (pdx * pdx + pdz * pdz <= 10.0f * 10.0f && std::fabs(pdy) <= 16.0f) {
                    const float rvx = fs.origin[0] - v.pos[0];
                    const float rvz = fs.origin[2] - v.pos[2];
                    if (rvx * rvx + rvz * rvz > 15.5f * 15.5f) {
                        provenOnFoot = true;
                        break;
                    }
                }
            }
            if (!provenOnFoot && prevLatchIt != g_seatLatch.end() &&
                prevLatchIt->second.hasPrev && prevLatchIt->second.vehId == v.id) {
                const float dpx = pawnPos[0] - prevLatchIt->second.prevPawnPos[0];
                const float dpz = pawnPos[2] - prevLatchIt->second.prevPawnPos[2];
                const float dvx = v.pos[0]   - prevLatchIt->second.prevVehPos[0];
                const float dvz = v.pos[2]   - prevLatchIt->second.prevVehPos[2];
                const float pawnStep2 = dpx * dpx + dpz * dpz;
                const float relStep2  = (dpx - dvx) * (dpx - dvx) + (dpz - dvz) * (dpz - dvz);
                if (pawnStep2 > 0.45f * 0.45f && relStep2 > 0.45f * 0.45f)
                    provenOnFoot = true;
            }
        }

        if (provenOnFoot) {
            if (wasLatched)
                g_poseHoldCache.erase(e.id);
            g_seatLatch.erase(e.id);
            continue;
        }

        uint8_t seat = e.seatIndex;
        if (seat == 0 && vehSeatCursor.count(v.id))
            seat = vehSeatCursor[v.id];

        float seatPos[3]{};
        ComputeVehicleSeatPos(v, seat, seatPos);
        bool atSeat = seatHoldsPawn(seatPos, pawnPos);
        if (!atSeat) {
            // A stale or unparsed seat index must not read as "he climbed out",
            // so every slot is tested before the pawn is called absent.
            for (uint8_t alt = 1; alt < 4 && !atSeat; ++alt) {
                float altPos[3]{};
                ComputeVehicleSeatPos(v, static_cast<uint8_t>((seat + alt) & 3u), altPos);
                atSeat = seatHoldsPawn(altPos, pawnPos);
            }
        }

        // Strict cabin volume: tight 14.5u (1.45m) when parked so a player
        // standing beside the door after exiting is NEVER pulled back inside;
        // wider 34u while the vehicle is actively driving to absorb script lag.
        const auto vMo = g_motion.find(v.id);
        const float vehSpeed = (vMo != g_motion.end()) ? vMo->second.speed : 0.0f;
        const bool vehFast = (vehSpeed > 8.0f);
        const float hullR = vehFast ? 34.0f : 14.5f;
        const float hullV = vehFast ? 30.0f : 22.0f;
        const bool insideHull = pawnToVehH2 <= (hullR * hullR) &&
                                (std::fabs)(vdy) < hullV;
        const bool liveSeat = atSeat ||
                              ((e.seatSocket || e.dictInVehicleStrict) && insideHull) ||
                              (e.dictInVehicle && vehFast && insideHull);

        SeatLatch& sl = g_seatLatch[e.id];
        if (sl.vehId != v.id) {
            sl = SeatLatch{};
            sl.vehId = v.id;
            std::memcpy(sl.pawnAt, pawnPos, sizeof(sl.pawnAt));
            std::memcpy(sl.vehAt, v.pos, sizeof(sl.vehAt));
        }
        if (liveSeat) {
            sl.seatMs = nowMs;
            std::memcpy(sl.pawnAt, pawnPos, sizeof(sl.pawnAt));
            std::memcpy(sl.vehAt, v.pos, sizeof(sl.vehAt));
        }
        std::memcpy(sl.prevPawnPos, pawnPos, sizeof(sl.prevPawnPos));
        std::memcpy(sl.prevVehPos, v.pos, sizeof(sl.prevVehPos));
        sl.hasPrev = true;

        // Seated means the pawn still reads inside the cabin, OR it was confirmed
        // at a seat earlier in this ride and froze at the boarding point while
        // this vehicle is still actively carrying a rider (moving or rig in cabin).
        bool seated = liveSeat;
        if (!seated && sl.seatMs != 0 && (e.dictInVehicleStrict || e.seatSocket)) {
            const float px = pawnPos[0] - sl.pawnAt[0];
            const float py = pawnPos[1] - sl.pawnAt[1];
            const float pz = pawnPos[2] - sl.pawnAt[2];
            const float mx = v.pos[0] - sl.vehAt[0];
            const float my = v.pos[1] - sl.vehAt[1];
            const float mz = v.pos[2] - sl.vehAt[2];
            const bool pawnFrozen = (px * px + py * py + pz * pz) <= kSeatPawnStill2;
            const bool vehicleMoved = (mx * mx + my * my + mz * mz) > kSeatVehMoved2;
            bool rigInCabin = false;
            if (pawnFrozen && vehicleMoved && !vehFast) {
                for (const auto& fs : g_frameSkeletons) {
                    const float rdx = fs.origin[0] - v.pos[0];
                    const float rdy = fs.origin[1] - v.pos[1];
                    const float rdz = fs.origin[2] - v.pos[2];
                    if (rdx * rdx + rdz * rdz <= 16.0f * 16.0f && std::fabs(rdy) <= 22.0f) {
                        rigInCabin = true;
                        break;
                    }
                }
            }
            seated = pawnFrozen && vehicleMoved && (vehFast || rigInCabin);
        }

        if (!seated) {
            // He climbed out. Drop the attachment and flush cached seated pose now;
            // box, skeleton, name, and aim all follow the live pawn from this frame.
            if (wasLatched)
                g_poseHoldCache.erase(e.id);
            if (g_debugEntities) {
                auto held = g_seatLatch.find(e.id);
                if (held != g_seatLatch.end() && held->second.seatMs != 0)
                    WriteStatusLog("seat: release id=#%u veh=#%u after %llums",
                                   e.id, held->second.vehId,
                                   static_cast<unsigned long long>(nowMs - held->second.seatMs));
            }
            g_seatLatch.erase(e.id);
            continue;
        }

        if (!wasLatched)
            g_poseHoldCache.erase(e.id);
        e.riding = true;
        e.vehicleEntId = v.id;
        coveredVehicles.insert(v.id);
        vehSeatCursor[v.id] = static_cast<uint8_t>((seat + 1) & 3u);

        ComputeVehicleSeatPos(v, seat, e.pos);
        e.yaw = v.yaw;
        updateDist(e);
    }

    // Pass 2: bind each character (on-foot, parachuting, or riding a vehicle)
    // to ONE unified live pose per frame so box, skeleton, name, and aimbot
    // all consume the exact same live transform and cannot diverge.
    for (auto& e : entities.items) {
        if (e.synthetic || e.isVehicle || e.isProp)
            continue;
        const bool isChar = IsCharacter(e, localId) || e.riding || e.parachuting;
        if (!isChar || e.isDead || e.isObserver || e.inPlane)
            continue;

        // Wider search radius when riding or parachuting because the attached
        // skeletal mesh origin sits at the vehicle's exact seat socket.
        const float maxMatchR = e.parachuting ? 50.0f : (e.riding ? 48.0f : 18.0f);
        float bestD2 = maxMatchR * maxMatchR;
        int bestIdx = -1;
        for (size_t si = 0; si < g_frameSkeletons.size(); ++si) {
            if (g_frameSkeletons[si].matched)
                continue;
            const float dx = g_frameSkeletons[si].origin[0] - e.pos[0];
            const float dy = g_frameSkeletons[si].origin[1] - e.pos[1];
            const float dz = g_frameSkeletons[si].origin[2] - e.pos[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < bestD2) {
                bestD2 = d2;
                bestIdx = static_cast<int>(si);
            }
        }

        if (bestIdx >= 0) {
            LiveSkeletonPose pose;
            const FrameSkeleton& matchedSkel = g_frameSkeletons[static_cast<size_t>(bestIdx)];
            if (ReadLiveSkeletonPose(matchedSkel, pose, readMuzzle)) {
                g_frameSkeletons[static_cast<size_t>(bestIdx)].matched = true;
                e.pose = pose;
                e.hasPose = true;
                e.poseFromRig = true;
                e.skelIndex = bestIdx;
                e.spaceNode = matchedSkel.spaceNode;
                e.hasWorldMatrix = true;
                std::memcpy(e.worldMatrix, matchedSkel.worldMatrix, sizeof(e.worldMatrix));
                // Always anchor e.pos to the live GPU-rendered rig origin (including
                // seated vehicle riders!) so box, skeleton, head dot, distance,
                // radar, and velocity tracking stay 100% locked to the actual mesh.
                std::memcpy(e.pos, matchedSkel.origin, sizeof(e.pos));
                updateDist(e);
                if (g_poseHoldCache.size() > 512)
                    g_poseHoldCache.clear();
                PoseHoldEntry& ph = g_poseHoldCache[e.id];
                ph.pose = pose;
                std::memcpy(ph.origin, e.pos, sizeof(ph.origin));
                ph.lastSeenMs = nowMs;
            }
        }

        // 3D world-space pose hold (up to 100 ms) across transient skeleton drops:
        // translates cached 3D bone pose by live pawn/vehicle displacement so both
        // box and skeleton track seamlessly through live camera projection with zero flicker.
        if (!e.hasPose) {
            auto phIt = g_poseHoldCache.find(e.id);
            if (phIt != g_poseHoldCache.end() && nowMs - phIt->second.lastSeenMs <= 100) {
                const float ox = e.pos[0] - phIt->second.origin[0];
                const float oy = e.pos[1] - phIt->second.origin[1];
                const float oz = e.pos[2] - phIt->second.origin[2];
                const float maxDisp = e.riding ? 35.0f : 8.0f;
                if (ox * ox + oy * oy + oz * oz < maxDisp * maxDisp) {
                    LiveSkeletonPose held = phIt->second.pose;
                    auto shiftPt = [&](float p[3]) { p[0] += ox; p[1] += oy; p[2] += oz; };
                    if (held.hasHead)         shiftPt(held.headPos);
                    if (held.hasHeadTop)      shiftPt(held.headTop);
                    if (held.hasPelvis)       shiftPt(held.pelvisPos);
                    if (held.hasFootL)        shiftPt(held.footLPos);
                    if (held.hasFootR)        shiftPt(held.footRPos);
                    if (held.hasWristR)       shiftPt(held.wristR);
                    if (held.hasWeaponGrip)   shiftPt(held.weaponGrip);
                    if (held.hasWeaponMuzzle) shiftPt(held.weaponMuzzle);
                    for (int si = 0; si < held.segmentCount; ++si) {
                        shiftPt(held.segments[si].a);
                        shiftPt(held.segments[si].b);
                    }
                    e.pose = held;
                    e.hasPose = true;
                    e.poseFromRig = false;
                    e.skelIndex = -1;
                }
            }
        }

        // Fallback for vehicle riders whose seated skeletal mesh is not streamed
        // or stopped ticking: synthesize a seated placeholder skeleton directly
        // at the live vehicle seat position and vehicle yaw.
        if (e.riding && !e.hasPose) {
            BuildSeatedPlaceholderSkeleton(e.pos, e.yaw, e.pose);
            e.hasPose = true;
            e.poseFromRig = false;
            e.skelIndex = -1;
        }
    }

    // Feed motion tracker AFTER live vehicle / parachute / rig transforms are
    // resolved so velocity prediction tracks moving vehicles & falling players.
    for (auto& e : entities.items) {
        if (e.synthetic)
            continue;
        MotionUpdate(e.id, e.pos);
    }

    if (vehicleIdx.empty())
        return;

    // Pass 3: if a vehicle is actively moving or steering with no replicated
    // real passenger/driver attached, emit a synthetic rider anchored to the
    // vehicle's live root position with a seated placeholder skeleton.
    std::vector<Entity> extra;
    for (size_t vi : vehicleIdx) {
        const Entity& v = entities.items[vi];

        auto& st = g_vehRiders[v.id];
        if (st.firstSeen == 0) {
            st.firstSeen = nowMs;
            st.anchorTime = nowMs;
            std::memcpy(st.anchorPos, v.pos, sizeof(st.anchorPos));
            st.lastYaw = v.yaw;
        }
        st.lastSeen = nowMs;

        auto mo = g_motion.find(v.id);
        const float vehSpeed = (mo != g_motion.end()) ? mo->second.speed : 0.0f;
        // Require real driving speed (> 1.8 m/s) or steering while moving so
        // suspension wobble or a coasting empty car NEVER spawns a ghost rider.
        const bool fastMove = (vehSpeed > 18.0f);

        bool slowMove = false;
        if (nowMs - st.anchorTime >= 1000) {
            const float ax = v.pos[0] - st.anchorPos[0];
            const float ay = v.pos[1] - st.anchorPos[1];
            const float az = v.pos[2] - st.anchorPos[2];
            const float disp = std::sqrt(ax * ax + ay * ay + az * az);
            if (nowMs - st.firstSeen >= 400 && disp > 14.0f && disp < 400.0f)
                slowMove = true;
            std::memcpy(st.anchorPos, v.pos, sizeof(st.anchorPos));
            st.anchorTime = nowMs;
        }

        const float dYaw = std::fabs(WrapPi(v.yaw - st.lastYaw));
        st.lastYaw = v.yaw;
        const bool yawMove = (nowMs - st.firstSeen >= 500 && vehSpeed > 6.0f && dYaw > 0.04f);

        if (fastMove || slowMove || yawMove) {
            st.lastActiveAt = nowMs;
            // Only mark active if this vehicle wasn't just vacated by a real player,
            // or if it genuinely accelerated again (> 3.5 m/s) after > 1.5s.
            if (!st.hadPawn || (vehSpeed > 35.0f && nowMs - st.coveredAt > 1500)) {
                st.active = true;
                st.hadPawn = false;
            }
        }

        // Never spawn an enemy rider on the vehicle the local player is riding.
        auto tr = g_tracks.find(v.id);
        if (tr != g_tracks.end() && tr->second.mounted)
            continue;

        bool covered = (coveredVehicles.count(v.id) != 0);
        if (!covered) {
            for (const auto& o : entities.items) {
                if (o.isVehicle || o.isProp || o.synthetic)
                    continue;
                if (!IsCharacter(o, localId))
                    continue;
                const float dx = o.pos[0] - v.pos[0];
                const float dy = o.pos[1] - v.pos[1];
                const float dz = o.pos[2] - v.pos[2];
                if (dx * dx + dz * dz < kRiderRadius * kRiderRadius &&
                    (std::fabs)(dy) < kRiderUp) {
                    covered = true;
                    break;
                }
            }
        }
        if (covered) {
            st.hadPawn = true;
            st.active = false;
            st.coveredAt = nowMs;
            continue;
        }

        // Check if an unmatched live humanoid rig sits strictly inside this vehicle's cabin
        // (tight 14.5u radius so bystanders outside the door never trigger a ghost rider).
        int bestSynRig = -1;
        float bestSynD2 = 14.5f * 14.5f;
        for (size_t si = 0; si < g_frameSkeletons.size(); ++si) {
            if (g_frameSkeletons[si].matched)
                continue;
            const float rdx = g_frameSkeletons[si].origin[0] - v.pos[0];
            const float rdy = g_frameSkeletons[si].origin[1] - v.pos[1];
            const float rdz = g_frameSkeletons[si].origin[2] - v.pos[2];
            const float d2 = rdx * rdx + rdz * rdz;
            if (d2 < bestSynD2 && std::fabs(rdy) <= 22.0f) {
                bestSynD2 = d2;
                bestSynRig = static_cast<int>(si);
            }
        }

        // A character was resolved inside this vehicle a moment ago and is not
        // one now: he climbed out. Never invent a ghost rider on a vacated car.
        if (st.coveredAt != 0 && nowMs - st.coveredAt <= kRiderHoldMs && bestSynRig < 0)
            continue;

        // Drop synthetic rider immediately (within 600 ms) once a vehicle stops
        // moving and has no humanoid rig inside, so empty parked cars NEVER hold
        // a stuck ghost box.
        constexpr ULONGLONG kSynthStopClearMs = 600;
        if (bestSynRig < 0 && (!st.active || nowMs - st.lastActiveAt > kSynthStopClearMs)) {
            st.active = false;
            continue;
        }

        Entity rider = v;
        rider.isVehicle = false;
        rider.isProp = false;
        rider.synthetic = true;
        rider.riding = true;
        rider.vehicleEntId = v.id;
        rider.bodyHeight = 20.0f;
        rider.model = "rider";
        ComputeVehicleSeatPos(v, 0, rider.pos);

        bool boundRealRig = false;
        if (bestSynRig >= 0) {
            LiveSkeletonPose pose;
            const FrameSkeleton& fs = g_frameSkeletons[static_cast<size_t>(bestSynRig)];
            if (ReadLiveSkeletonPose(fs, pose, readMuzzle)) {
                g_frameSkeletons[static_cast<size_t>(bestSynRig)].matched = true;
                rider.pose = pose;
                rider.hasPose = true;
                rider.poseFromRig = true;
                rider.skelIndex = bestSynRig;
                rider.spaceNode = fs.spaceNode;
                rider.hasWorldMatrix = true;
                std::memcpy(rider.worldMatrix, fs.worldMatrix, sizeof(rider.worldMatrix));
                std::memcpy(rider.pos, fs.origin, sizeof(rider.pos));
                boundRealRig = true;
            }
        }
        updateDist(rider);
        if (!boundRealRig) {
            BuildSeatedPlaceholderSkeleton(rider.pos, v.yaw, rider.pose);
            rider.hasPose = true;
            rider.poseFromRig = false;
            rider.skelIndex = -1;
        }
        extra.push_back(rider);
    }

    for (auto& r : extra)
        entities.items.push_back(r);

    for (auto it = g_vehRiders.begin(); it != g_vehRiders.end(); ) {
        if (nowMs - it->second.lastSeen > 30000)
            it = g_vehRiders.erase(it);
        else
            ++it;
    }

    g_characterCount = 0;
    for (const auto& e : entities.items)
        if (LooksLikeCharacter(e))
            ++g_characterCount;
}

void DisarmSilentAim(const Settings& s);

void SyncRuntimeAfterConfigChange(Settings& settings, HWND hwnd)
{
    g_bindArmed = false;
    SyncStreamProof(hwnd, settings.streamProof, true);
    if (!settings.aimbot) {
        g_aimToggled = false;
        g_aimKeyPrev = false;
        ResetAimRuntimeState();
    }
    if (!settings.silentAim) {
        DisarmSilentAim(settings);
    }
    if (!settings.fastDropArmed) {
        DisarmFastDropHook(settings);
        FastDropReleaseInputs("config");
        g_fastDropActive = false;
    } else if (!settings.fastDropDiveAssist) {
        FastDropReleaseInputs("config");
    }
    if (!settings.fastSpeedEnabled) {
        DisarmFastSpeed(settings);
    }
}

// ---------------------------------------------------------------------------
// Landing watch ("No fall damage")
// ---------------------------------------------------------------------------
// Fall damage is applied by the game's own landing handler and the damage
// number lives server-side: the avatar's Python __dict__ mirror is what this
// overlay reads, and the client owns no field that suppresses the hit. There is
// no writable descent, gravity, fall-immunity or damage attribute on the entity
// (+0x1C is a display copy the server rewrites, +0x28 is a per-entity constant),
// and in-place PyLong writes are not on the table - values below 257 are
// interned by the interpreter, so poking one would rewrite that number
// process-wide.
//
// So the option measures instead of pretending. With it on, every landing is
// timed against the measured peak descent and the hp before and after: the
// answer to "how much damage does this build actually do at 52 m/s" ends up on
// screen and in the status log instead of being guessed at. Nothing in this
// path writes to the game.
char g_landStatus[192] = "no landing recorded this session";

struct LandingWatch {
    bool    prevAir = false;
    float   peakFall = 0.0f;
    int32_t hpBefore = -1;
};
LandingWatch g_landWatch;
int g_landCount = 0;

void UpdateLandingWatch(const EntityList& entities, const Settings& s)
{
    if (!s.noFallDamage) {
        g_landWatch.prevAir = false;
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
        return;
    }

    const Entity* self = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) {
            self = &e;
            break;
        }
    }
    if (!self) {
        g_landWatch.prevAir = false;
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
        return;
    }

    const bool airborne = (self->airPhase == 2 || self->airPhase == 3);
    if (airborne) {
        if (self->fallRate > g_landWatch.peakFall)
            g_landWatch.peakFall = self->fallRate;
        if (g_landWatch.hpBefore < 0 && self->hasHpField)
            g_landWatch.hpBefore = self->hp;
    } else if (g_landWatch.prevAir) {
        ++g_landCount;
        const double mps = static_cast<double>(g_landWatch.peakFall) * 0.1;
        if (g_landWatch.hpBefore >= 0 && self->hasHpField) {
            std::snprintf(g_landStatus, sizeof(g_landStatus),
                          "#%d  peak %.1f m/s  hp %d -> %d (%+d)",
                          g_landCount, mps, g_landWatch.hpBefore,
                          self->hp, self->hp - g_landWatch.hpBefore);
            std::printf("fall: landing #%d peak %.1f m/s  hp %d -> %d (%+d)\n",
                        g_landCount, mps, g_landWatch.hpBefore,
                        self->hp, self->hp - g_landWatch.hpBefore);
        } else {
            std::snprintf(g_landStatus, sizeof(g_landStatus),
                          "#%d  peak %.1f m/s  hp not published",
                          g_landCount, mps);
            std::printf("fall: landing #%d peak %.1f m/s  hp not published\n",
                        g_landCount, mps);
        }
    }

    g_landWatch.prevAir = airborne;
    if (!airborne) {
        g_landWatch.peakFall = 0.0f;
        g_landWatch.hpBefore = -1;
    }
}

// Synthesizes a stance- and gait-accurate 3D world-space skeleton for distant
// or LOD-culled characters whose live ModelSkeletal bone palette is no longer
// streamed by NeoX. Matches standing, crouched, prone/downed, and parachuting
// proportions cleanly against the entity's ground contact point & body height.
void BuildDistantFallbackSkeleton(const Entity& e, float bodyH, float boxOffset,
                                  const float visShift[3], LiveSkeletonPose& pose)
{
    pose = LiveSkeletonPose{};
    const float h = (std::max)(4.0f, bodyH);
    const float baseX = e.pos[0] + visShift[0];
    const float baseY = e.pos[1] + h * kOriginFraction + boxOffset + visShift[1];
    const float baseZ = e.pos[2] + visShift[2];

    float fx = 0.0f, fz = 1.0f;
    float phase = 0.0f, amp = 0.0f;
    auto moIt = g_motion.find(e.id);
    if (moIt != g_motion.end()) {
        phase = moIt->second.phase;
        amp = moIt->second.amp;
        if (amp > 0.12f) {
            const float fl = std::hypot(moIt->second.fwd[0], moIt->second.fwd[2]);
            if (fl > 0.01f) {
                fx = moIt->second.fwd[0] / fl;
                fz = moIt->second.fwd[2] / fl;
            }
        }
    }
    if (amp <= 0.12f) {
        if (!GetEntityHorizontalForward(e, fx, fz)) {
            fx = 0.0f;
            fz = 1.0f;
        }
    }
    const float rx = fz;
    const float rz = -fx;

    auto toWorld = [&](float lat, float up, float fwd, float out[3]) {
        out[0] = baseX + rx * lat + fx * fwd;
        out[1] = baseY + up;
        out[2] = baseZ + rz * lat + fz * fwd;
    };
    auto addSeg = [&](const float a[3], const float b[3]) {
        if (pose.segmentCount >= 32)
            return;
        SkeletonSegment& s = pose.segments[pose.segmentCount++];
        std::memcpy(s.a, a, sizeof(s.a));
        std::memcpy(s.b, b, sizeof(s.b));
    };

    float pelvis[3], chest[3], neck[3], head[3], headTop[3];
    float shL[3], elL[3], haL[3], shR[3], elR[3], haR[3];
    float knL[3], ftL[3], knR[3], ftR[3];

    const bool isProne = e.isDowned || (!e.parachuting && h < 9.0f);
    const bool isCrouch = !isProne && !e.parachuting && h < 17.0f;

    if (isProne) {
        const float torsoY = (std::max)(2.2f, h * 0.45f);
        toWorld( 0.0f, torsoY * 0.70f, -1.5f, pelvis);
        toWorld( 0.0f, torsoY * 0.90f,  2.2f, chest);
        toWorld( 0.0f, torsoY * 1.05f,  4.4f, neck);
        toWorld( 0.0f, torsoY * 1.25f,  5.8f, head);
        toWorld( 0.0f, torsoY * 1.45f,  6.8f, headTop);

        toWorld(-2.1f, torsoY * 0.92f,  3.8f, shL);
        toWorld(-2.7f, torsoY * 0.40f,  5.6f, elL);
        toWorld(-1.2f, torsoY * 0.65f,  7.5f, haL);

        toWorld( 2.1f, torsoY * 0.92f,  3.8f, shR);
        toWorld( 2.7f, torsoY * 0.40f,  5.6f, elR);
        toWorld( 1.2f, torsoY * 0.65f,  7.5f, haR);

        toWorld(-1.5f, torsoY * 0.50f, -5.8f, knL);
        toWorld(-1.7f, torsoY * 0.25f, -9.8f, ftL);
        toWorld( 1.5f, torsoY * 0.50f, -5.8f, knR);
        toWorld( 1.7f, torsoY * 0.25f, -9.8f, ftR);
    } else {
        const float gaitAmp = e.parachuting ? 0.0f : amp;
        const float swing = std::sin(phase) * gaitAmp;
        const float lean = isCrouch ? (h * 0.14f) : (gaitAmp * h * 0.08f);

        const float hipH   = isCrouch ? (h * 0.42f) : (h * 0.52f);
        const float chestH = h * 0.72f;
        const float shH    = h * 0.81f;
        const float neckH  = h * 0.86f;
        const float headH  = h * 0.92f;
        const float topH   = h * 0.99f;
        const float shHalf = (std::max)(1.6f, h * 0.115f);
        const float hipHalf = (std::max)(1.0f, h * 0.068f);
        const float legStride = isCrouch ? (h * 0.18f) : (h * 0.22f);
        const float armSwing = h * 0.16f;

        toWorld( 0.0f, hipH,   isCrouch ? -0.8f : 0.0f, pelvis);
        toWorld( 0.0f, chestH, lean * 0.65f, chest);
        toWorld( 0.0f, neckH,  lean, neck);
        toWorld( 0.0f, headH,  lean * 1.15f, head);
        toWorld( 0.0f, topH,   lean * 1.15f, headTop);

        // Arms
        const float handLF = -swing * armSwing + (isCrouch ? 1.8f : 0.6f);
        const float handRF =  swing * armSwing + (isCrouch ? 1.8f : 0.6f);
        toWorld(-shHalf,        shH,        lean, shL);
        toWorld(-shHalf * 1.15f, h * 0.64f, lean * 0.5f + handLF * 0.55f, elL);
        toWorld(-shHalf * 0.95f, h * 0.50f, lean * 0.4f + handLF, haL);

        toWorld( shHalf,        shH,        lean, shR);
        toWorld( shHalf * 1.15f, h * 0.64f, lean * 0.5f + handRF * 0.55f, elR);
        toWorld( shHalf * 0.95f, h * 0.50f, lean * 0.4f + handRF, haR);

        // Legs
        const float footLF =  swing * legStride;
        const float footRF = -swing * legStride;
        const float liftL  = (std::max)(0.0f, -swing) * hipH * 0.14f;
        const float liftR  = (std::max)(0.0f,  swing) * hipH * 0.14f;
        const float kneeBias = isCrouch ? (h * 0.18f) : (h * 0.05f);

        toWorld(-hipHalf,        hipH * 0.52f + liftL * 0.5f, footLF * 0.55f + kneeBias, knL);
        toWorld(-hipHalf * 1.05f, liftL,                      footLF, ftL);

        toWorld( hipHalf,        hipH * 0.52f + liftR * 0.5f, footRF * 0.55f + kneeBias, knR);
        toWorld( hipHalf * 1.05f, liftR,                      footRF, ftR);
    }

    addSeg(pelvis, chest);
    addSeg(chest, neck);
    addSeg(neck, head);
    addSeg(neck, shL);
    addSeg(shL, elL);
    addSeg(elL, haL);
    addSeg(neck, shR);
    addSeg(shR, elR);
    addSeg(elR, haR);
    addSeg(pelvis, knL);
    addSeg(knL, ftL);
    addSeg(pelvis, knR);
    addSeg(knR, ftR);

    std::memcpy(pose.headPos, head, sizeof(head));
    std::memcpy(pose.headTop, headTop, sizeof(headTop));
    std::memcpy(pose.pelvisPos, pelvis, sizeof(pelvis));
    std::memcpy(pose.footLPos, ftL, sizeof(ftL));
    std::memcpy(pose.footRPos, ftR, sizeof(ftR));
    pose.hasHead = true;
    pose.hasHeadTop = true;
    pose.hasPelvis = true;
    pose.hasFootL = true;
    pose.hasFootR = true;
}

void RenderFrame(Overlay& ov, Settings& settings, const Camera& cam,
                 const EntityList& entities, int width, int height)
{
    if (!ov.imgui)
        return;
    if (!CreateTarget(ov, width, height))
        return;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImU32 boxCol = ToU32(settings.boxColor);
    const ImU32 skelCol = ToU32(settings.skeletonColor);
    const ImU32 friendCol = ToU32(settings.friendColor);
    const ImU32 textCol = ToU32(settings.textColor);
    const ImU32 localCol = ToU32(settings.localColor);

    // Reset per-frame skeleton match flags (g_frameSkeletons is already
    // refreshed before UpdateAimbot in the main loop).
    for (auto& fs : g_frameSkeletons)
        fs.matched = false;

    const int centreX = width / 2;
    const int centreY = height / 2;
    g_lastOnScreen = 0;
    g_lastSkelDrawn = 0;

    // Once a second is enough to keep the motion map from growing with every
    // player that leaves the match.
    {
        static ULONGLONG lastPrune = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - lastPrune > 1000) {
            lastPrune = now;
            MotionPrune();
        }
    }

    int friendCount = 0;

    // The fov circle belongs to the aimbot module and renders independently of
    // Enable ESP whenever both Enable Aimbot and FOV circle are on.
    if (settings.aimbot && settings.showFov && cam.valid) {
        const float effFovDeg = EffectiveAimFovDeg(cam, settings);
        const float fovPx = FovConeRadiusPx(cam, effFovDeg, height);
        const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
        dl->AddCircle(mid, fovPx + 1.0f, IM_COL32(16, 16, 16, 110), 128, 1.0f);
        dl->AddCircle(mid, fovPx, ToU32(settings.fovColor), 128, 1.6f);
    }

    // Ray-redirect FOV ring and locked target bone indicator.
    if (settings.silentAim && settings.silentAimDrawFov && cam.valid && !g_menuOpen) {
        const float sFovPx = FovConeRadiusPx(cam, EffectiveSilentFovDeg(cam, settings), height);
        const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
        const ImU32 ringCol = g_silentLockedValid
            ? (g_silentArmed ? IM_COL32(60, 240, 255, 220) : IM_COL32(80, 210, 255, 165))
            : IM_COL32(110, 175, 220, 115);
        dl->AddCircle(mid, sFovPx + 1.0f, IM_COL32(10, 14, 20, 110), 128, 1.0f);
        dl->AddCircle(mid, sFovPx, ringCol, 128, 1.4f);
        if (g_silentLockedValid) {
            ImVec2 lockPt{};
            if (WorldToScreenClipped(cam, g_silentLockedPos, width, height, lockPt)) {
                const ImU32 mkCol = g_silentArmed ? IM_COL32(255, 95, 120, 240)
                                                  : IM_COL32(70, 235, 255, 215);
                if (g_silentArmed)
                    dl->AddLine(mid, lockPt, IM_COL32(255, 95, 120, 140), 1.2f);
                const float r = 4.5f;
                dl->AddQuad(ImVec2(lockPt.x, lockPt.y - r),
                            ImVec2(lockPt.x + r, lockPt.y),
                            ImVec2(lockPt.x, lockPt.y + r),
                            ImVec2(lockPt.x - r, lockPt.y),
                            mkCol, 1.6f);
            }
        }
    }

    // All enemy/world/HUD/radar visual overlays are strictly gated behind the
    // master Enable ESP toggle. Aimbot alone draws zero markers on enemies.
    if (settings.enabled) {

    // Where the local player is, if the list still carries him. Everything
    // inside the mount radius of that point is either him or the vehicle he is
    // sitting on, and neither deserves a box: one is under the camera and the
    // other is the same thing. This also covers the case where the local pick
    // landed on the vehicle instead of the player - the pair gets hidden
    // together instead of the player drawing a box on himself.
    float localAt[3] = { 0.0f, 0.0f, 0.0f };
    bool haveLocalAt = false;
    // Same pass, same entity: the Fast Drop meter reads the local player's own
    // air phase and measured descent, which are collected with everyone else's.
    int   localAirPhase = 0;
    float localFallRate = 0.0f;
    if (settings.localPlayerId) {
        for (const auto& e : entities.items) {
            if (e.id == settings.localPlayerId) {
                std::memcpy(localAt, e.pos, sizeof(localAt));
                haveLocalAt = true;
                localAirPhase = e.airPhase;
                localFallRate = e.fallRate;
                break;
            }
        }
    }

    // The entity under the camera is either the player or the vehicle he is
    // sitting on, and neither deserves a box. The local-player pick can land on
    // either one - on a bike it lands on the bike, because a bike is nearer the
    // eye and passes every character test - so instead of trusting the id, the
    // single nearest entity to the eye is hidden outright. That is always self.
    uint32_t selfNearest = 0;
    if (cam.valid) {
        // Only something inside two metres of the eye can be your own body.
        // The old rule hid whatever was nearest, which also hid the player you
        // are spectating - the camera sits behind him, not inside him.
        float best = 20.0f * 20.0f;
        for (const auto& e : entities.items) {
            const float dx = e.pos[0] - cam.eye[0];
            const float dy = e.pos[1] - cam.eye[1];
            const float dz = e.pos[2] - cam.eye[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < best) { best = d2; selfNearest = e.id; }
        }
    }

    const ImU32 visCol = ToU32(settings.visColor);
    const ImU32 occCol = ToU32(settings.occColor);
    const ImU32 downedCol = ToU32(settings.downedColor);
    const ImU32 botCol = ToU32(settings.botColor);
    const ImU32 headCol = ToU32(settings.headColor);
    const ImU32 laserCol = ToU32(settings.laserColor);
    const ImU32 vehCol = ToU32(settings.vehicleColor);
    const float alertCos = std::cos(settings.lookingAtYouDeg * 3.14159265358979f / 180.0f);

    int characters = 0;
    int nearbyEnemies = 0;
    int aimingAtMeCount = 0;
    float closestEnemyDist = 1.0e9f;
    const ULONGLONG frameNowMs = GetTickCount64();

    for (const auto& e : entities.items) {
        // Riders were resolved before this function ran - co-location for a real
        // seated body, and a synthetic body for a vehicle whose driver was never
        // replicated. Both are characters, and both are visible to the aim.
        const bool character = IsCharacter(e, settings.localPlayerId);
        const bool vehicle = e.isVehicle && settings.drawVehicles;
        if (character)
            ++characters;
        if (character && e.friendly)
            ++friendCount;

        // Default view is characters only. Until the classifier has promoted
        // at least one entity there is nothing to filter on, so draw everything
        // rather than nothing - a blank screen at match start looks exactly
        // like a broken overlay. Vehicles ride along on their own switch: they
        // are worth seeing, but they are not players and never count as one.
        if (settings.showAll) {
            if (!character && !vehicle) {
                if (g_characterCount > 0)
                    continue;
                // Nothing has been classified yet, so the overlay draws
                // candidates rather than nothing. A candidate has to be shaped
                // like a person, though - otherwise the first seconds of every
                // match paint a box on every signpost in the map.
                if (e.isVehicle || e.isProp || !IsCharacterHeight(e.bodyHeight))
                    continue;
            }
        } else if (e.id != settings.localPlayerId && !vehicle) {
            continue;
        }
        // The hard vehicle switch. This sits after the classification and
        // before every draw call, so a hidden vehicle leaves no box and no
        // label behind - it is simply not in the frame.
        if (settings.hideVehicles && e.isVehicle)
            continue;
        if (settings.maxDistance > 0 &&
            e.distance > static_cast<float>(settings.maxDistance))
            continue;

        const bool isLocal = (settings.localPlayerId && e.id == settings.localPlayerId) ||
                             e.isLocalAvatar;
        // Your own box sits under the camera and tells you nothing you cannot
        // already see. Off by default, one setting away when it is wanted.
        if (isLocal && !settings.drawSelf)
            continue;
        // Team, dead, spectator, drop-plane, and optional bot filters (shared
        // with aimbot so teammates / spectators never draw box, skeleton, name,
        // snapline, or offscreen arrow when team filter is active).
        if (!isLocal && !vehicle) {
            if ((settings.teamFilter && e.isTeammate) || e.isDead || e.isObserver || e.inPlane)
                continue;
            if (settings.skipBots && e.isBot)
                continue;
        }
        // The nearest-entity and mount-radius skips exist to hide the rig you
        // are sitting on, not the player standing on top of you. Applied to
        // characters they deleted the single most important box on the screen:
        // an enemy at two metres. Both now apply to non-characters only.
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

        const bool isEnemyChar = character && !vehicle && !isLocal && !e.friendly && !e.isTeammate;

        // Evaluate enemy aim ray + "Looking At You" cone before screen clipping
        // so off-screen flankers aiming at you still trigger alerts & red arrows.
        float rayOrig[3]{}, rayDir[3]{};
        const bool haveAimRay = isEnemyChar && !e.isDowned &&
            (settings.drawEnemyLaser || settings.lookingAtYouAlert) &&
            GetEntityAimRay(e, settings, rayOrig, rayDir);
        bool aimingAtMe = false;
        if (haveAimRay && settings.lookingAtYouAlert && cam.valid && e.distance <= 1500.0f) {
            const float tx = cam.eye[0] - rayOrig[0];
            const float ty = cam.eye[1] - rayOrig[1];
            const float tz = cam.eye[2] - rayOrig[2];
            const float tlen = std::sqrt(tx * tx + ty * ty + tz * tz);
            if (tlen > 2.0f) {
                const float dot = (rayDir[0] * tx + rayDir[1] * ty + rayDir[2] * tz) / tlen;
                if (dot >= alertCos)
                    aimingAtMe = true;
            }
        }

        // Accumulate Threat / Proximity HUD counts across all live enemies (360 deg).
        if (isEnemyChar && !e.isDowned) {
            if (e.distance < closestEnemyDist)
                closestEnemyDist = e.distance;
            if (e.distance <= settings.threatRadius)
                ++nearbyEnemies;
            if (aimingAtMe)
                ++aimingAtMeCount;
        }

        // Helper for 360-degree off-screen arrows when an enemy is behind the camera.
        auto drawBehindOffscreen = [&]() {
            if (!settings.showOffscreen || !character || isLocal || !cam.valid)
                return;
            const float vx = e.pos[0] - cam.eye[0];
            const float vy = e.pos[1] - cam.eye[1];
            const float vz = e.pos[2] - cam.eye[2];
            float rx = vx * cam.basis[0] + vy * cam.basis[1] + vz * cam.basis[2];
            float ry = vx * cam.basis[3] + vy * cam.basis[4] + vz * cam.basis[5];
            if (std::fabs(rx) < 0.05f && std::fabs(ry) < 0.05f)
                ry = -1.0f;
            DrawOffscreenArrow(dl, static_cast<float>(width), static_cast<float>(height),
                               static_cast<float>(centreX) + rx * 1000.0f,
                               static_cast<float>(centreY) - ry * 1000.0f,
                               ToU32(settings.offscreenColor),
                               e.distance * 0.1f, settings.offscreenShowDist, aimingAtMe);
        };

        const float rawH = (e.bodyHeight > 0.0f) ? e.bodyHeight : settings.boxHeight;
        const bool isCrouched = character && !vehicle && !e.riding && !e.parachuting &&
                                rawH > 4.0f && rawH < 17.0f;

        // Visual-only DWM compositor latency compensation (~1 display frame)
        // strictly gated to high-speed movement (vehicles / fast diving > 55 u/s)
        // so standing and walking players have zero overshoot while fast vehicles
        // stay centered in their box & skeleton on screen.
        float visShift[3] = { 0.0f, 0.0f, 0.0f };
        {
            auto moIt = g_motion.find(e.id);
            if ((moIt == g_motion.end() || moIt->second.speed < 20.0f) && e.riding && e.vehicleEntId != 0)
                moIt = g_motion.find(e.vehicleEntId);
            if (moIt != g_motion.end()) {
                const MotionState& ms = moIt->second;
                const float hSpeed = std::hypot(ms.vel[0], ms.vel[2]);
                if (std::isfinite(hSpeed) && hSpeed > 55.0f && hSpeed < 700.0f) {
                    const bool liveBacked = e.poseFromRig || e.hasWorldMatrix;
                    const float leadSec = liveBacked ? 0.011f : 0.022f;
                    const float maxShift = liveBacked ? 5.5f : 11.0f;
                    float sx = ms.vel[0] * leadSec;
                    float sz = ms.vel[2] * leadSec;
                    const float mag = std::hypot(sx, sz);
                    if (mag > maxShift && mag > 1e-4f) {
                        const float sc = maxShift / mag;
                        sx *= sc;
                        sz *= sc;
                    }
                    visShift[0] = sx;
                    visShift[2] = sz;
                }
            }
        }
        const bool hasVisShift = (visShift[0] != 0.0f || visShift[2] != 0.0f);

        // Compute sub-pixel 2D bounding box directly from live bone/root coordinates.
        float fx0 = 0.0f, fx1 = 0.0f, fy0 = 0.0f, fy1 = 0.0f;
        bool haveBox = false;
        if (!vehicle && e.hasPose) {
            float minX = 1.0e9f, maxX = -1.0e9f;
            float minY = 1.0e9f, maxY = -1.0e9f;
            int validPts = 0;
            bool headOk = false;
            bool lowerOk = false;
            const float lowerYRef = e.pose.hasHead ? (e.pose.headPos[1] - 2.0f) : 1.0e9f;

            auto accumPoint = [&](const float w[3], bool isHeadPt, bool isLowerPt) {
                const float ws[3] = { w[0] + visShift[0], w[1] + visShift[1], w[2] + visShift[2] };
                const ScreenPoint sp = WorldToScreen(cam, ws);
                if (sp.behind)
                    return;
                const float px = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
                const float py = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
                if (!std::isfinite(px) || !std::isfinite(py))
                    return;
                if (px < minX) minX = px;
                if (px > maxX) maxX = px;
                if (py < minY) minY = py;
                if (py > maxY) maxY = py;
                ++validPts;
                if (isHeadPt)  headOk = true;
                if (isLowerPt || (e.pose.hasHead && w[1] < lowerYRef))
                    lowerOk = true;
            };

            if (e.pose.hasHead)    accumPoint(e.pose.headPos, true, false);
            if (e.pose.hasHeadTop) accumPoint(e.pose.headTop, true, false);
            if (e.pose.hasPelvis)  accumPoint(e.pose.pelvisPos, false, true);
            if (e.pose.hasFootL)   accumPoint(e.pose.footLPos, false, true);
            if (e.pose.hasFootR)   accumPoint(e.pose.footRPos, false, true);
            for (int si = 0; si < e.pose.segmentCount; ++si) {
                accumPoint(e.pose.segments[si].a, false, false);
                accumPoint(e.pose.segments[si].b, false, false);
            }

            if (headOk && lowerOk && validPts >= 4) {
                const float bh = maxY - minY;
                if (bh >= 2.0f && bh <= static_cast<float>(height) * 3.0f) {
                    const float padX = (std::max)(3.0f, bh * 0.08f);
                    const float padY = (std::max)(2.0f, bh * 0.03f);
                    fx0 = minX - padX;
                    fx1 = maxX + padX;
                    fy0 = minY - padY;
                    fy1 = maxY + padY;
                    haveBox = true;
                }
            }
        } else {
            const float bodyH = EffectiveBodyHeight(e, settings);
            const float pp[3] = { e.pos[0] + visShift[0], e.pos[1] + visShift[1], e.pos[2] + visShift[2] };
            const float baseY = pp[1] + bodyH * kOriginFraction + settings.boxOffset;
            const float base[3] = { pp[0], baseY, pp[2] };
            ScreenPoint feet = WorldToScreen(cam, base);
            if (!feet.behind) {
                const float head[3] = { pp[0], baseY + bodyH, pp[2] };
                ScreenPoint top = WorldToScreen(cam, head);
                if (!top.behind) {
                    const float sx = (feet.x * 0.5f + 0.5f) * static_cast<float>(width);
                    const float sy = (0.5f - feet.y * 0.5f) * static_cast<float>(height);
                    const float ty = (0.5f - top.y * 0.5f) * static_cast<float>(height);

                    const float boxHeightPx = sy - ty;
                    if (boxHeightPx >= 2.0f && boxHeightPx <= static_cast<float>(height) * 3.0f) {
                        const float halfWidth = boxHeightPx * (isCrouched ? 0.30f : 0.22f);
                        fx0 = sx - halfWidth;
                        fx1 = sx + halfWidth;
                        fy0 = ty;
                        fy1 = sy;
                        haveBox = true;
                    }
                }
            }
        }

        if (!haveBox) {
            drawBehindOffscreen();
            continue;
        }

        if (fx1 < 0.0f || fx0 > static_cast<float>(width) ||
            fy1 < 0.0f || fy0 > static_cast<float>(height)) {
            if (settings.showOffscreen && character && !isLocal)
                DrawOffscreenArrow(dl, static_cast<float>(width),
                                   static_cast<float>(height),
                                   (fx0 + fx1) * 0.5f,
                                   (fy0 + fy1) * 0.5f,
                                   ToU32(settings.offscreenColor),
                                   e.distance * 0.1f, settings.offscreenShowDist, aimingAtMe);
            continue;
        }

        // Smooth only box width/height around the live un-lagged center so
        // camera pans have zero delay while limb bone micro-jitter never strobes.
        if (!vehicle && character) {
            const float boxW = (std::max)(2.0f, fx1 - fx0);
            const float boxH = (std::max)(2.0f, fy1 - fy0);
            const float cx = (fx0 + fx1) * 0.5f;
            const float cy = (fy0 + fy1) * 0.5f;
            const double curSec = NowSeconds();
            BoxDimEntry& bd = g_boxDimCache[e.id];
            if (!bd.valid || frameNowMs - bd.lastSeenMs > 250 ||
                std::fabs(boxW - bd.w) > boxW * 0.40f ||
                std::fabs(boxH - bd.h) > boxH * 0.40f) {
                bd.w = boxW;
                bd.h = boxH;
                bd.valid = true;
            } else {
                const float dtDim = (std::max)(0.001f, (std::min)(0.05f, static_cast<float>(curSec - bd.lastSec)));
                const float alpha = 1.0f - std::pow(1.0f - 0.52f, dtDim * 60.0f);
                bd.w += (boxW - bd.w) * alpha;
                bd.h += (boxH - bd.h) * alpha;
            }
            bd.lastSeenMs = frameNowMs;
            bd.lastSec = curSec;
            fx0 = cx - bd.w * 0.5f;
            fx1 = cx + bd.w * 0.5f;
            fy0 = cy - bd.h * 0.5f;
            fy1 = cy + bd.h * 0.5f;
        }

        ++g_lastOnScreen;

        // Distance-based dynamic fade & clutter gates.
        float fade = 1.0f;
        if (settings.dynamicEspFade && !isLocal && e.distance > settings.fadeStartDist) {
            // The fade curve needs a finite span. When the range limit is 0
            // (unlimited) there is no cap to fade towards, so the curve is
            // stretched to the slider's own ceiling instead - otherwise a span
            // of 100 u would take every distant target down to 45% alpha the
            // moment the range limit was lifted.
            const float fadeCeil = (settings.maxDistance > 0)
                                 ? static_cast<float>(settings.maxDistance)
                                 : 10000.0f;
            const float span = (std::max)(100.0f, fadeCeil - settings.fadeStartDist);
            const float t = (std::max)(0.0f, (std::min)(1.0f, (e.distance - settings.fadeStartDist) / span));
            fade = 1.0f - 0.55f * t;
        }
        const bool allowSkelDist = !settings.dynamicEspFade ||
                                   e.distance <= static_cast<float>(settings.skeletonMaxDist);
        const bool allowDetailDist = !settings.dynamicEspFade ||
                                     e.distance <= static_cast<float>(settings.detailMaxDist);

        // Resolve unified entity color (priority: local > friend > vehicle > aiming > downed > squad > vis/occ > bot > default).
        const bool isVis = isEnemyChar && IsEntityRigVisible(e);
        ImU32 baseCol = boxCol;
        if (isLocal)
            baseCol = localCol;
        else if (e.friendly || e.isTeammate)
            baseCol = friendCol;
        else if (vehicle)
            baseCol = vehCol;
        else if (aimingAtMe)
            baseCol = IM_COL32(255, 58, 58, 255);
        else if (e.isDowned)
            baseCol = downedCol;
        else if (settings.teamColorMode && e.teamId > 0)
            baseCol = TeamIdColor(e.teamId);
        else if (settings.visColorSplit)
            baseCol = isVis ? visCol : occCol;
        else if (e.isBot)
            baseCol = botCol;

        const ImU32 colour = ScaleColLuma(baseCol, aimingAtMe ? 1.0f : fade);

        // 1. Skeleton (uses live streamed rig when available, seamlessly falling
        // back to a stance/gait 3D skeleton when NeoX culls distant bone LODs).
        LiveSkeletonPose fallbackSkelPose;
        bool haveFallbackSkel = false;
        if (settings.drawSkeleton && allowSkelDist && (character || g_characterCount == 0) &&
            !vehicle && !e.isProp) {
            ImU32 boneBase = skelCol;
            if (isLocal)
                boneBase = localCol;
            else if (e.friendly || e.isTeammate)
                boneBase = friendCol;
            else if (e.isDowned)
                boneBase = downedCol;
            else if (settings.visColorSplit)
                boneBase = isVis ? visCol : occCol;
            // Keep distant skeleton lines legible instead of dimming into terrain.
            const float skelFade = (std::max)(0.78f, fade);
            const float skelThick = (std::max)(1.25f, settings.skeletonThickness);
            const ImU32 boneDrawCol = ScaleColLuma(boneBase, skelFade);

            if (e.hasPose) {
                if (hasVisShift) {
                    LiveSkeletonPose shifted = e.pose;
                    auto addShift = [&](float p[3]) {
                        p[0] += visShift[0];
                        p[1] += visShift[1];
                        p[2] += visShift[2];
                    };
                    if (shifted.hasHead)         addShift(shifted.headPos);
                    if (shifted.hasHeadTop)      addShift(shifted.headTop);
                    if (shifted.hasPelvis)       addShift(shifted.pelvisPos);
                    if (shifted.hasFootL)        addShift(shifted.footLPos);
                    if (shifted.hasFootR)        addShift(shifted.footRPos);
                    if (shifted.hasWristR)       addShift(shifted.wristR);
                    if (shifted.hasWeaponGrip)   addShift(shifted.weaponGrip);
                    if (shifted.hasWeaponMuzzle) addShift(shifted.weaponMuzzle);
                    for (int si = 0; si < shifted.segmentCount; ++si) {
                        addShift(shifted.segments[si].a);
                        addShift(shifted.segments[si].b);
                    }
                    DrawEntitySkeleton(dl, cam, shifted, boneDrawCol, skelThick, width, height);
                } else {
                    DrawEntitySkeleton(dl, cam, e.pose, boneDrawCol, skelThick, width, height);
                }
            } else {
                const float bodyH = EffectiveBodyHeight(e, settings);
                BuildDistantFallbackSkeleton(e, bodyH, settings.boxOffset, visShift, fallbackSkelPose);
                haveFallbackSkel = true;
                DrawEntitySkeleton(dl, cam, fallbackSkelPose, boneDrawCol, skelThick, width, height);
            }
            ++g_lastSkelDrawn;
        }

        // 2. Box Styles: Full / Corner / 3D Oriented (+ dark outline + optional inner accent).
        if (settings.drawBox) {
            const float boxThick = aimingAtMe ? 2.1f : 1.5f;
            bool drew3D = false;
            if (settings.boxStyle == 2 && !vehicle) {
                drew3D = DrawOriented3DBox(dl, cam, e, settings, width, height,
                                           colour, boxThick, settings.boxOutline,
                                           hasVisShift ? visShift : nullptr);
            }
            if (!drew3D) {
                if (settings.boxStyle == 1) {
                    DrawCornerBox(dl, fx0, fy0, fx1, fy1, colour, boxThick, settings.boxOutline);
                } else {
                    if (settings.boxOutline) {
                        dl->AddRect(ImVec2(fx0 - 1.0f, fy0 - 1.0f), ImVec2(fx1 + 1.0f, fy1 + 1.0f),
                                    IM_COL32(16, 16, 16, 255), 0.0f, 0, boxThick + 1.5f);
                    }
                    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy1), colour, 0.0f, 0, boxThick);
                }
                if (settings.boxAccent && (fx1 - fx0) > 10.0f && (fy1 - fy0) > 14.0f) {
                    const ImU32 innerCol = ScaleColLuma(colour, 0.65f);
                    dl->AddRect(ImVec2(fx0 + 2.0f, fy0 + 2.0f), ImVec2(fx1 - 2.0f, fy1 - 2.0f),
                                innerCol, 0.0f, 0, 1.0f);
                }
            }
        }

        // 3. Head Dot / Distance-Scaled Hitbox Circle.
        if (settings.drawHeadDot && allowDetailDist && character && !vehicle && !isLocal) {
            float headW[3]{}, topW[3]{};
            bool haveHeadDot = false, haveHeadTopDot = false;
            if (e.hasPose && e.pose.hasHead) {
                headW[0] = e.pose.headPos[0] + visShift[0];
                headW[1] = e.pose.headPos[1] + visShift[1];
                headW[2] = e.pose.headPos[2] + visShift[2];
                haveHeadDot = true;
                if (e.pose.hasHeadTop) {
                    topW[0] = e.pose.headTop[0] + visShift[0];
                    topW[1] = e.pose.headTop[1] + visShift[1];
                    topW[2] = e.pose.headTop[2] + visShift[2];
                    haveHeadTopDot = true;
                }
            } else if (haveFallbackSkel && fallbackSkelPose.hasHead) {
                std::memcpy(headW, fallbackSkelPose.headPos, sizeof(headW));
                haveHeadDot = true;
                if (fallbackSkelPose.hasHeadTop) {
                    std::memcpy(topW, fallbackSkelPose.headTop, sizeof(topW));
                    haveHeadTopDot = true;
                }
            } else {
                const float bodyH = EffectiveBodyHeight(e, settings);
                const float baseY = e.pos[1] + bodyH * kOriginFraction + settings.boxOffset + visShift[1];
                headW[0] = e.pos[0] + visShift[0];
                headW[1] = baseY + bodyH * 0.92f;
                headW[2] = e.pos[2] + visShift[2];
                haveHeadDot = true;
            }
            ImVec2 headPx;
            if (haveHeadDot && WorldToScreenClipped(cam, headW, width, height, headPx)) {
                float headRad = (std::max)(2.5f, (std::min)(18.0f, (fy1 - fy0) * 0.085f));
                if (haveHeadTopDot) {
                    ImVec2 topPx;
                    if (WorldToScreenClipped(cam, topW, width, height, topPx)) {
                        const float dx = headPx.x - topPx.x;
                        const float dy = headPx.y - topPx.y;
                        const float d = std::sqrt(dx * dx + dy * dy);
                        if (d >= 1.5f && d <= 40.0f)
                            headRad = (std::max)(2.5f, (std::min)(22.0f, d * 0.92f));
                    }
                }
                const ImU32 hc = ScaleColLuma(headCol, fade);
                dl->AddCircle(headPx, headRad + 1.0f, IM_COL32(16, 16, 16, 255), 20, 1.5f);
                dl->AddCircle(headPx, headRad, hc, 20, 1.3f);
                dl->AddCircleFilled(headPx, 1.8f, hc, 12);
            }
        }

        // 4. Enemy Barrel / Aim Laser (projected world ray).
        if (settings.drawEnemyLaser && allowDetailDist && haveAimRay) {
            const float tipW[3] = {
                rayOrig[0] + rayDir[0] * settings.laserLength,
                rayOrig[1] + rayDir[1] * settings.laserLength,
                rayOrig[2] + rayDir[2] * settings.laserLength
            };
            ImVec2 p0, p1;
            if (WorldToScreenClipped(cam, rayOrig, width, height, p0) &&
                WorldToScreenClipped(cam, tipW, width, height, p1)) {
                const ImU32 lc = aimingAtMe
                    ? IM_COL32(255, 50, 50, 255)
                    : ScaleColLuma(laserCol, fade);
                dl->AddLine(p0, p1, IM_COL32(16, 16, 16, 255), aimingAtMe ? 3.2f : 2.4f);
                dl->AddLine(p0, p1, lc, aimingAtMe ? 1.8f : 1.2f);
                dl->AddCircleFilled(p1, aimingAtMe ? 3.0f : 2.2f, lc, 10);
            }
        }

        // 5. Armor & Live HP Bar (live shieldHp/inferred maxShield on armored enemies; live HP on self/teammates/downed/damaged).
        float bottomBarExtent = 0.0f;
        if (settings.drawHealthBar && (character || g_characterCount == 0) && !vehicle && !e.isProp) {
            DrawHealthAndShieldBar(
                dl, fx0, fy0, fx1, fy1, e, isLocal, settings.healthBarPos,
                settings.drawHealthText && allowDetailDist, fade, &bottomBarExtent);
        }

        // 6. Snaplines from bottom center to foot of box.
        if (settings.showSnaplines && (character || g_characterCount == 0) &&
            !vehicle && !e.isProp && !isLocal)
            dl->AddLine(ImVec2(static_cast<float>(width) * 0.5f,
                               static_cast<float>(height)),
                        ImVec2((fx0 + fx1) * 0.5f, fy1),
                        ScaleColLuma(aimingAtMe ? IM_COL32(255, 58, 58, 255)
                                                : ToU32(settings.snaplineColor), fade),
                        aimingAtMe ? 1.8f : 1.25f);

        // 7. Labels, Names, and State/Role Badges (DOWN, BOT, T#, AIMING, PARA, VEH).
        const float centerX = (fx0 + fx1) * 0.5f;
        if (settings.drawLabel || (settings.drawNames && !vehicle && !e.name.empty()) ||
            (settings.drawBadges && allowDetailDist && character && !vehicle) ||
            (settings.airTags && !vehicle && !isLocal && (e.parachuting || e.inPlane))) {
            const ImU32 labelCol = ScaleColLuma(
                isLocal ? localCol : ((e.friendly || e.isTeammate) ? friendCol : (vehicle ? vehCol : textCol)),
                fade);
            const bool showPlayerName = settings.drawNames && !vehicle && !e.name.empty();

            // Anchor name & distance directly on top of this entity's box (single
            // compact line, never stacked upward into the sky in crowded lobbies).
            char header[160]{};
            const char* stance = isCrouched ? " crouch" : "";
            const char* riderTag =
                (!settings.drawBadges && character && !vehicle && e.riding) ? " veh"
              : (!settings.drawBadges && character && !vehicle && e.parachuting) ? " para"
              : "";
            const char* mate = (!settings.drawBadges && (e.friendly || e.isTeammate)) ? " mate" : "";

            if (vehicle && settings.drawLabel) {
                if (!e.model.empty())
                    std::snprintf(header, sizeof(header), "%s [%.0fm]",
                                  e.model.c_str(), e.distance * 0.1f);
                else
                    std::snprintf(header, sizeof(header), "%u [%.0fm]",
                                  e.id, e.distance * 0.1f);
            } else if (showPlayerName && settings.drawLabel) {
                std::snprintf(header, sizeof(header), "%s [%.0fm]%s%s%s",
                              e.name.c_str(), e.distance * 0.1f, stance, riderTag, mate);
            } else if (showPlayerName) {
                std::snprintf(header, sizeof(header), "%s", e.name.c_str());
            } else if (settings.drawLabel) {
                std::snprintf(header, sizeof(header), "%.0fm%s%s%s",
                              e.distance * 0.1f, stance, riderTag, mate);
            }

            if (header[0] != '\0') {
                const ImVec2 hSz = ImGui::CalcTextSize(header);
                const float textY = (std::max)(2.0f, fy0 - hSz.y - 3.0f);
                DrawOutlinedText(dl, ImVec2(centerX - hSz.x * 0.5f, textY), labelCol, header);
            }

            // Standard badges need State badges on and the detail distance.
            // The airborne tags need neither - they are their own switch, so a
            // user who never turned badges on still gets PLANE / DIVE / CHUTE.
            const bool showStdBadges = settings.drawBadges && allowDetailDist &&
                                       character && !vehicle && !isLocal;
            const bool showAirBadges = settings.airTags && !vehicle && !isLocal &&
                                       (e.parachuting || e.inPlane);
            if (showStdBadges || showAirBadges) {
                struct BadgeItem { char text[20]; ImU32 col; };
                BadgeItem badges[7]{};
                int badgeCount = 0;
                auto pushBadge = [&](const char* txt, ImU32 c) {
                    if (badgeCount >= 7) return;
                    std::snprintf(badges[badgeCount].text, sizeof(badges[badgeCount].text), "%s", txt);
                    badges[badgeCount].col = c;
                    ++badgeCount;
                };

                if (showStdBadges) {
                    if (aimingAtMe)
                        pushBadge("AIMING", IM_COL32(255, 70, 70, 255));
                    if (e.isDowned)
                        pushBadge("DOWN", downedCol);
                    if (e.isHealing)
                        pushBadge("HEAL", IM_COL32(75, 235, 130, 255));
                    if (e.friendly || e.isTeammate)
                        pushBadge("MATE", friendCol);
                    if (e.isBot)
                        pushBadge("BOT", botCol);
                    if (e.teamId > 0 && !e.friendly && !e.isTeammate) {
                        char tb[16]{};
                        std::snprintf(tb, sizeof(tb), "T%d", e.teamId);
                        pushBadge(tb, TeamIdColor(e.teamId));
                    }
                }
                if (showAirBadges) {
                    // Named from the dict key each phase comes from - fallPhase
                    // is FALL, glidePhase / dtsParaglidingInUse is GLIDE - not
                    // from an inference about the game's own state machine. The
                    // first live run showed fallPhase covering a slow canopy
                    // descent as well as a fast one, so calling it DIVE would
                    // have been a claim the data does not support.
                    const char* phase = e.airPhase == 1 ? "PLANE"
                                      : e.airPhase == 2 ? "FALL"
                                      : "GLIDE";
                    pushBadge(phase, IM_COL32(95, 200, 255, 255));
                    const float mps = e.fallRate * 0.1f;
                    if (e.airPhase != 1 && mps >= settings.airMinFall && mps > 0.05f) {
                        char fb[20]{};
                        std::snprintf(fb, sizeof(fb), "%.1f m/s", mps);
                        pushBadge(fb, IM_COL32(165, 222, 255, 255));
                    }
                } else if (showStdBadges && e.parachuting) {
                    pushBadge("PARA", IM_COL32(95, 200, 255, 255));
                } else if (showStdBadges && e.riding) {
                    pushBadge("VEH", vehCol);
                }

                if (badgeCount > 0) {
                    float totalW = 0.0f;
                    for (int bi = 0; bi < badgeCount; ++bi) {
                        totalW += ImGui::CalcTextSize(badges[bi].text).x + 8.0f;
                        if (bi > 0) totalW += 3.0f;
                    }
                    float bx = centerX - totalW * 0.5f;
                    const float by = (bottomBarExtent > 0.0f)
                        ? (fy1 + bottomBarExtent + 2.0f)
                        : (fy1 + 3.0f);
                    for (int bi = 0; bi < badgeCount; ++bi) {
                        float bw = 0.0f;
                        DrawBadgePill(dl, bx, by, badges[bi].text,
                                      ScaleColLuma(badges[bi].col, aimingAtMe ? 1.0f : fade), bw);
                        bx += bw + 3.0f;
                    }
                }
            }
        }
    }

    // Top-center Threat / Proximity HUD banner (only shown when enemies are nearby or aiming at you).
    if (settings.showThreatHud && cam.valid &&
        (nearbyEnemies > 0 || aimingAtMeCount > 0)) {
        char banner[160]{};
        const float closeM = (closestEnemyDist < 1.0e8f) ? (closestEnemyDist * 0.1f) : 0.0f;
        const float radM = settings.threatRadius * 0.1f;
        if (aimingAtMeCount > 0 && nearbyEnemies > 0) {
            std::snprintf(banner, sizeof(banner),
                          "%d %s <%.0fm  |  CLOSEST %.0fm  |  %d AIMING AT YOU",
                          nearbyEnemies, nearbyEnemies == 1 ? "ENEMY" : "ENEMIES",
                          radM, closeM, aimingAtMeCount);
        } else if (aimingAtMeCount > 0) {
            std::snprintf(banner, sizeof(banner),
                          "WARNING: %d %s AIMING AT YOU  |  CLOSEST %.0fm",
                          aimingAtMeCount, aimingAtMeCount == 1 ? "ENEMY" : "ENEMIES", closeM);
        } else {
            std::snprintf(banner, sizeof(banner),
                          "%d %s <%.0fm  |  CLOSEST %.0fm",
                          nearbyEnemies, nearbyEnemies == 1 ? "ENEMY" : "ENEMIES",
                          radM, closeM);
        }

        const ImVec2 bsz = ImGui::CalcTextSize(banner);
        const float padX = 12.0f, padY = 5.0f;
        const ImVec2 bMin(static_cast<float>(centreX) - bsz.x * 0.5f - padX, 46.0f);
        const ImVec2 bMax(static_cast<float>(centreX) + bsz.x * 0.5f + padX, 46.0f + bsz.y + padY * 2.0f);
        const ImU32 accentCol = (aimingAtMeCount > 0)
            ? IM_COL32(255, 58, 76, 255)
            : ((closeM > 0.0f && closeM <= 25.0f) ? IM_COL32(255, 168, 52, 255)
                                                  : IM_COL32(239, 35, 60, 255));
        dl->AddRectFilled(bMin, bMax, IM_COL32(16, 11, 14, 255), 6.0f);
        dl->AddRect(bMin, bMax, accentCol, 6.0f, 0, 1.3f);
        dl->AddText(ImVec2(bMin.x + padX, bMin.y + padY),
                    aimingAtMeCount > 0 ? IM_COL32(255, 105, 118, 255) : IM_COL32(248, 242, 244, 255),
                    banner);
    }

    // Fast Drop meter. Your own descent, measured the same way the tags are and
    // drawn only while the toggle is on. It is a readout, not an assist: this
    // engine gives the client no writable descent, gravity or move-speed field,
    // so there is nothing here that could honestly change how fast you land.
    if (settings.fastDropMeter && haveLocalAt) {
        const char* phase = localAirPhase == 1 ? "DROP PLANE"
                          : localAirPhase == 2 ? "FALLING"
                          : localAirPhase == 3 ? "GLIDING"
                          : "ON GROUND";
        const ImU32 accent = localAirPhase == 0 ? IM_COL32(140, 148, 145, 255)
                           : localAirPhase == 1 ? IM_COL32(120, 180, 255, 255)
                           : localAirPhase == 2 ? IM_COL32(255, 168, 52, 255)
                           : IM_COL32(95, 200, 255, 255);

        char fd[96]{};
        if (localAirPhase == 0)
            std::snprintf(fd, sizeof(fd), "FAST DROP   %s", phase);
        else
            std::snprintf(fd, sizeof(fd), "FAST DROP   %s   %.1f m/s",
                          phase, localFallRate * 0.1f);

        const ImVec2 fsz = ImGui::CalcTextSize(fd);
        const float barW = 132.0f;
        const float boxW = (std::max)(fsz.x, barW) + 24.0f;
        const ImVec2 fMin(static_cast<float>(centreX) - boxW * 0.5f,
                          static_cast<float>(height) - 132.0f);
        const ImVec2 fMax(fMin.x + boxW, fMin.y + fsz.y + 18.0f);
        dl->AddRectFilled(fMin, fMax, IM_COL32(16, 11, 14, 235), 6.0f);
        dl->AddRectFilled(fMin, ImVec2(fMin.x + 3.0f, fMax.y), accent, 2.0f);
        dl->AddRect(fMin, fMax, IM_COL32(239, 35, 60, 110), 6.0f);
        dl->AddText(ImVec2(fMin.x + 12.0f, fMin.y + 5.0f), accent, fd);

        // Bar is the descent rate against 60 m/s, which is beyond anything this
        // game produces, so the bar reads full only if the sample is broken.
        float frac = localFallRate * 0.1f / 60.0f;
        frac = (std::max)(0.0f, (std::min)(1.0f, frac));
        const ImVec2 bMin(fMin.x + 12.0f, fMax.y - 8.0f);
        dl->AddRectFilled(bMin, ImVec2(bMin.x + barW, bMin.y + 3.0f),
                          IM_COL32(52, 40, 44, 255), 1.0f);
        if (frac > 0.0f)
            dl->AddRectFilled(bMin, ImVec2(bMin.x + barW * frac, bMin.y + 3.0f),
                              accent, 1.0f);
    }

    // The radar is drawn after the boxes so it sits on top, and before the menu
    // so the menu can cover it. Top-left, because the game's own scoreboard and
    // compass live along the top edge and the bottom-left corner is the minimap.
    DrawRadar(dl, settings, cam, entities, localAt, haveLocalAt, width, height);

    // Bottom-left, not top-left: the game draws its own scoreboard and compass
    // along the top edge and the two HUDs fight for the same pixels.
    if (settings.showHud) {
        char hud[192];
        std::snprintf(hud, sizeof(hud),
                      "AEGIS ESP   |   %d chars / %zu ents   |   FOV %.0f   |   [%s]",
                      characters, entities.items.size(),
                      2.0f * std::atan(1.0f / cam.proj[5]) * 57.29578f,
                      KeyName(settings.menuKey));
        const ImVec2 hsz = ImGui::CalcTextSize(hud);
        const ImVec2 hMin(10.0f, static_cast<float>(height) - hsz.y - 18.0f);
        const ImVec2 hMax(hMin.x + hsz.x + 22.0f, hMin.y + hsz.y + 10.0f);
        dl->AddRectFilled(hMin, hMax, IM_COL32(16, 11, 14, 255), 5.0f);
        dl->AddRectFilled(hMin, ImVec2(hMin.x + 3.0f, hMax.y), IM_COL32(239, 35, 60, 255), 2.0f);
        dl->AddRect(hMin, hMax, IM_COL32(239, 35, 60, 110), 5.0f);
        dl->AddText(ImVec2(hMin.x + 12.0f, hMin.y + 5.0f), textCol, hud);
    }

    if (!cam.valid)
        dl->AddText(ImVec2(static_cast<float>(centreX) - 60.0f, static_cast<float>(centreY)),
                    IM_COL32(255, 80, 80, 255), "camera unresolved");

    } else if (g_menuOpen) {
        for (const auto& e : entities.items) {
            if (IsCharacter(e, settings.localPlayerId) && e.friendly)
                ++friendCount;
        }
    } // end if (settings.enabled)

    // -----------------------------------------------------------------------
    // Aegis Watermark (independent of ESP master; toggled in Settings)
    // -----------------------------------------------------------------------
    float watermarkBottomY = 0.0f;
    if (settings.showWatermark) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char clockBuf[16]{};
        std::snprintf(clockBuf, sizeof(clockBuf), "%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);

        char tags[96]{};
        auto appendTag = [&](const char* tag) {
            if (tags[0] != '\0')
                std::strncat(tags, " ", sizeof(tags) - std::strlen(tags) - 1);
            std::strncat(tags, tag, sizeof(tags) - std::strlen(tags) - 1);
        };
        if (settings.aimbot)           appendTag("AIM");
        if (settings.silentAim)        appendTag("SILENT");
        if (settings.enabled)          appendTag("ESP");
        if (settings.fastDropArmed)    appendTag("DROP");
        if (settings.fastSpeedEnabled) appendTag("HEALER");

        watermarkBottomY = nl::DrawAegisWatermark(
            ImGui::GetBackgroundDrawList(), width, ROSESP_VERSION_STR,
            ImGui::GetIO().Framerate, clockBuf, tags);
    }

    // -----------------------------------------------------------------------
    // Menu
    // -----------------------------------------------------------------------
    static bool s_wasMenuOpen = false;
    if (!g_menuOpen) {
        s_wasMenuOpen = false;
        nl::g_state.openAnim = 0.0f;
    }
    if (g_menuOpen) {
        if (!s_wasMenuOpen) {
            s_wasMenuOpen = true;
            nl::g_state.openAnim = 0.0f;
            nl::g_state.anim = 0.0f;
            nl::g_state.tabRailPrimed = false;
            nl::g_state.subRailPrimed = false;
        }
        // A capture is copied at the end of this frame, before the open
        // animation has had a second frame to run. Snap it fully open so the
        // file gets the finished menu instead of a ghost of the fade-in.
        if (g_screenshotForcedMenu) {
            nl::g_state.openAnim = 1.0f;
            nl::g_state.anim = 1.0f;
        }
        nl::g_state.openAnim = nl::SmoothLerp(nl::g_state.openAnim, 1.0f, 0.14f);
        const float openEase = nl::EaseOutCubic(nl::g_state.openAnim);

        static ULONGLONG s_savedFlashUntilMs = 0;
        const ULONGLONG menuNowMs = GetTickCount64();

        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, (std::max)(0.12f, openEase));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(860.0f, 590.0f), ImGuiCond_Always);
        ImGui::Begin("AEGIS ESP", &g_menuOpen,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground);
        {
            ImGuiWindow* win = ImGui::GetCurrentWindow();
            ImDrawList* wdl = win->DrawList;
            const ImVec2 pos = win->Pos;
            const ImVec2 size = win->Size;

            nl::g_state.anim = nl::SmoothLerp(nl::g_state.anim, 1.0f, 0.11f);
            const float tabEase = nl::EaseOutCubic(nl::g_state.anim);

            char fpsBuf[96]{};
            std::snprintf(fpsBuf, sizeof(fpsBuf), "%s | %.0f fps",
                          g_attachStatus,
                          static_cast<double>(ImGui::GetIO().Framerate));
            nl::DrawWindowShell(wdl, pos, size, "AEGIS ESP", "", fpsBuf);

            // Sidebar navigation (grouped cleanly by category with live emerald activity dots)
            ImGui::SetCursorPos(ImVec2(12.0f, 68.0f));
            ImGui::BeginChild("##nl_sidebar", ImVec2(170.0f, size.y - 134.0f));
            {
                const bool combatTab = (nl::g_state.tab == 0 || nl::g_state.tab == 1);
                const bool visualTab = (nl::g_state.tab >= 2 && nl::g_state.tab <= 5);
                const bool moveTab   = (nl::g_state.tab == 7 || nl::g_state.tab == 8);
                const bool systemTab = (nl::g_state.tab == 6 || nl::g_state.tab == 9);

                nl::GroupTitle("COMBAT");
                if (nl::Tab(NL_ICON_CROSSHAIRS, "Aimbot", nl::g_state.tab == 0, settings.aimbot) && nl::g_state.tab != 0) {
                    nl::g_state.tab = 0;
                    nl::g_state.anim = 0.0f;
                    if (!combatTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_BULLSEYE, "Silent Aim", nl::g_state.tab == 1, settings.silentAim) && nl::g_state.tab != 1) {
                    nl::g_state.tab = 1;
                    nl::g_state.anim = 0.0f;
                    if (!combatTab) nl::g_state.subRailPrimed = false;
                }

                ImGui::Spacing();

                nl::GroupTitle("VISUALS");
                if (nl::Tab(NL_ICON_EYE, "Player ESP", nl::g_state.tab == 2, settings.enabled) && nl::g_state.tab != 2) {
                    nl::g_state.tab = 2;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                const bool hudActive = settings.showRadar || settings.showThreatHud ||
                                       settings.cameraFovOverride || settings.showSnaplines ||
                                       settings.showOffscreen || settings.drawEnemyLaser;
                if (nl::Tab(NL_ICON_COMPASS, "HUD & Radar", nl::g_state.tab == 3, hudActive) && nl::g_state.tab != 3) {
                    nl::g_state.tab = 3;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_USERS, "Players & Squad", nl::g_state.tab == 4, settings.teamFilter || friendCount > 0) && nl::g_state.tab != 4) {
                    nl::g_state.tab = 4;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_PALETTE, "Color Theme", nl::g_state.tab == 5) && nl::g_state.tab != 5) {
                    nl::g_state.tab = 5;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }

                ImGui::Spacing();

                nl::GroupTitle("MOVEMENT");
                if (nl::Tab(NL_ICON_BOLT, "Fast Drop", nl::g_state.tab == 7, settings.fastDropArmed) && nl::g_state.tab != 7) {
                    nl::g_state.tab = 7;
                    nl::g_state.anim = 0.0f;
                    if (!moveTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_SLIDERS_H, "Healer Speed", nl::g_state.tab == 8, settings.fastSpeedEnabled) && nl::g_state.tab != 8) {
                    nl::g_state.tab = 8;
                    nl::g_state.anim = 0.0f;
                    if (!moveTab) nl::g_state.subRailPrimed = false;
                }

                ImGui::Spacing();

                nl::GroupTitle("SYSTEM");
                if (nl::Tab(NL_ICON_COG, "Settings", nl::g_state.tab == 6,
                            settings.showWatermark || settings.streamProof) && nl::g_state.tab != 6) {
                    nl::g_state.tab = 6;
                    nl::g_state.anim = 0.0f;
                    if (!systemTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_SAVE, "Configs", nl::g_state.tab == 9,
                            settings.activeConfigPreset >= 0 && settings.activeConfigPreset <= 3) && nl::g_state.tab != 9) {
                    nl::g_state.tab = 9;
                    nl::g_state.anim = 0.0f;
                    if (!systemTab) nl::g_state.subRailPrimed = false;
                }

                nl::DrawSidebarTabRail();
            }
            ImGui::EndChild();

            // Top bar: quick Save button + contextual sliding subtabs + menu keycap + close
            const bool justSaved = (menuNowMs < s_savedFlashUntilMs);
            ImGui::SetCursorPos(ImVec2(212.0f, 17.0f));
            if (nl::Button(justSaved ? (NL_ICON_CHECK " Saved") : (NL_ICON_SAVE " Save"),
                           ImVec2(98.0f, 28.0f), justSaved)) {
                SaveConfig(settings);
                s_savedFlashUntilMs = menuNowMs + 1200;
            }

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            ImGui::SetCursorPos(ImVec2(322.0f, 17.0f));
            const float subBarW = (nl::g_state.tab >= 2 && nl::g_state.tab <= 5) ? 356.0f : 248.0f;
            ImGui::BeginChild("##nl_subtabs", ImVec2(subBarW, 28.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                ImDrawList* sdl = ImGui::GetWindowDrawList();
                sdl->AddRectFilled(ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize(),
                                   nl::g_state.button.to_u32(), 6.0f);
                sdl->AddRect(ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize(),
                             nl::g_state.border.to_u32(), 6.0f);

                if (nl::g_state.tab == 0 || nl::g_state.tab == 1) {
                    if (nl::Subtab("Aimbot", nl::g_state.tab == 0, 2, ImDrawFlags_RoundCornersLeft) && nl::g_state.tab != 0) {
                        nl::g_state.tab = 0;
                        nl::g_state.anim = 0.0f;
                    }
                    ImGui::SameLine();
                    if (nl::Subtab("Silent Aim", nl::g_state.tab == 1, 2, ImDrawFlags_RoundCornersRight) && nl::g_state.tab != 1) {
                        nl::g_state.tab = 1;
                        nl::g_state.anim = 0.0f;
                    }
                } else if (nl::g_state.tab >= 2 && nl::g_state.tab <= 5) {
                    const char* visNames[4] = { "Player ESP", "HUD & Radar", "Players", "Colors" };
                    for (int i = 0; i < 4; ++i) {
                        const int targetTab = 2 + i;
                        const ImDrawFlags rFlags = (i == 0) ? ImDrawFlags_RoundCornersLeft
                                                 : (i == 3) ? ImDrawFlags_RoundCornersRight
                                                            : ImDrawFlags_None;
                        if (nl::Subtab(visNames[i], nl::g_state.tab == targetTab, 4, rFlags) && nl::g_state.tab != targetTab) {
                            nl::g_state.tab = targetTab;
                            nl::g_state.anim = 0.0f;
                        }
                        if (i != 3)
                            ImGui::SameLine();
                    }
                } else if (nl::g_state.tab == 7 || nl::g_state.tab == 8) {
                    if (nl::Subtab("Fast Drop", nl::g_state.tab == 7, 2, ImDrawFlags_RoundCornersLeft) && nl::g_state.tab != 7) {
                        nl::g_state.tab = 7;
                        nl::g_state.anim = 0.0f;
                    }
                    ImGui::SameLine();
                    if (nl::Subtab("Healer Speed", nl::g_state.tab == 8, 2, ImDrawFlags_RoundCornersRight) && nl::g_state.tab != 8) {
                        nl::g_state.tab = 8;
                        nl::g_state.anim = 0.0f;
                    }
                } else {
                    if (nl::Subtab("Settings", nl::g_state.tab == 6, 2, ImDrawFlags_RoundCornersLeft) && nl::g_state.tab != 6) {
                        nl::g_state.tab = 6;
                        nl::g_state.anim = 0.0f;
                    }
                    ImGui::SameLine();
                    if (nl::Subtab("Configs", nl::g_state.tab == 9, 2, ImDrawFlags_RoundCornersRight) && nl::g_state.tab != 9) {
                        nl::g_state.tab = 9;
                        nl::g_state.anim = 0.0f;
                    }
                }
                nl::DrawSubtabRail();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();

            // Keybind pill badge next to Close button
            {
                char hintBuf[32]{};
                std::snprintf(hintBuf, sizeof(hintBuf), "%s", KeyName(settings.menuKey));
                const ImVec2 hsz = ImGui::CalcTextSize(hintBuf);
                const float pillW = hsz.x + 16.0f;
                const ImVec2 pMin(pos.x + size.x - 52.0f - pillW, pos.y + 18.0f);
                const ImVec2 pMax(pMin.x + pillW, pos.y + 44.0f);
                wdl->AddRectFilled(pMin, pMax, nl::g_state.frame_inactive.to_u32(), 6.0f);
                wdl->AddRect(pMin, pMax, nl::g_state.border.to_u32(), 6.0f);
                wdl->AddText(ImVec2(pMin.x + 8.0f, pMin.y + (26.0f - hsz.y) * 0.5f),
                             nl::g_state.text_disabled.to_u32(0.90f), hintBuf);
            }
            ImGui::SetCursorPos(ImVec2(size.x - 44.0f, 17.0f));
            if (nl::Button(NL_ICON_TIMES "##nl_close", ImVec2(28.0f, 28.0f)))
                g_menuOpen = false;

            // Main content area with cubic ease-out fade + vertical glide on tab switch & open
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, tabEase * openEase);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f, 8.0f));

            const float slideOffset = (1.0f - tabEase) * 12.0f + (1.0f - openEase) * 10.0f;
            ImGui::SetCursorPos(ImVec2(210.0f, 76.0f + slideOffset));
            ImGui::BeginChild("##nl_childs", ImVec2(size.x - 226.0f, size.y - 92.0f),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                const float colW = ImGui::GetWindowWidth() * 0.5f - ImGui::GetStyle().ItemSpacing.x * 0.5f;
                const float colH = ImGui::GetWindowHeight();

                switch (nl::g_state.tab) {

                // ===========================================================
                // Tab 0: COMBAT -> Aimbot
                // ===========================================================
                case 0: {
                    nl::GroupBox(NL_ICON_CROSSHAIRS " Aimbot", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Aimbot", &settings.aimbot)) {
                            if (!settings.aimbot) {
                                if (g_bindArmed && g_bindTarget == 0)
                                    g_bindArmed = false;
                                g_aimToggled = false;
                                g_aimKeyPrev = false;
                                ResetAimRuntimeState();
                            }
                            SaveConfig(settings);
                        }

                        const bool aimTogBindArmed = (g_bindArmed && g_bindTarget == 6);
                        const int aimTogKbAction = nl::KeyBindRow("Toggle hotkey", KeyName(settings.aimToggleKey), aimTogBindArmed, true);
                        if (aimTogKbAction == 1) {
                            if (aimTogBindArmed) g_bindArmed = false;
                            else                 ArmKeyBind(6);
                        } else if (aimTogKbAction == 2) {
                            if (aimTogBindArmed) g_bindArmed = false;
                            settings.aimToggleKey = 0;
                            SaveConfig(settings);
                        }
                        if (aimTogBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.aimbot);

                        nl::SectionHeader("Activation");
                        const bool aimBindArmed = (g_bindArmed && g_bindTarget == 0);
                        const int aimKbAction = nl::KeyBindRow("Aim key", KeyName(settings.aimKey), aimBindArmed, true);
                        if (aimKbAction == 1) {
                            if (aimBindArmed) g_bindArmed = false;
                            else              ArmKeyBind(0);
                        } else if (aimKbAction == 2) {
                            if (aimBindArmed) g_bindArmed = false;
                            settings.aimKey = 0;
                            SaveConfig(settings);
                        }
                        if (aimBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        if (nl::Checkbox("Also aim on Left Click", &settings.aimAlsoLmb))
                            SaveConfig(settings);

                        const char* actModes[] = { "Hold", "Toggle" };
                        nl::Combo("Activation mode", &settings.aimActivation, actModes, 2);

                        nl::Separator();
                        nl::SectionHeader("Target Selection");
                        const char* presetNames[] = { "Smooth", "Legit", "Snap", "Blatant", "Custom" };
                        int chosenPreset = settings.aimPreset;
                        if (nl::Combo("Aim preset", &chosenPreset, presetNames, 5) && chosenPreset != settings.aimPreset) {
                            if (chosenPreset < 4)
                                ApplyAimPreset(settings, chosenPreset);
                            else
                                settings.aimPreset = 4;
                            SaveConfig(settings);
                        }

                        const char* boneNames[] = { "Crown", "Head", "Neck", "Chest", "Pelvis" };
                        nl::Combo("Target bone", &settings.aimBone, boneNames, 5);

                        nl::Checkbox("Visibility check", &settings.aimVisCheck);
                        nl::Checkbox("Skip downed players", &settings.aimSkipDowned);
                        nl::Checkbox("Show FOV circle", &settings.showFov);
                        if (settings.showFov)
                            nl::ColorEdit4("FOV circle color", settings.fovColor);

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Precision & Recoil", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.aimbot);

                        nl::SectionHeader("Aim Tuning");
                        bool advEdited = false;
                        advEdited |= nl::SliderFloat("FOV cone", &settings.aimFovDeg, 1.0f, 45.0f, "%.1f deg");
                        advEdited |= nl::SliderFloat("Smoothness", &settings.aimSmoothFactor, 1.0f, 30.0f, "%.1f");
                        advEdited |= nl::SliderFloat("Mouse gain", &settings.aimGain, 0.10f, 3.0f, "%.2f");
                        if (advEdited)
                            settings.aimPreset = 4;
                        nl::SliderInt("Max range", &settings.aimMaxDistance, 0, 10000, "%d u");

                        nl::Separator();
                        nl::SectionHeader("Prediction & Recoil");
                        bool leadTargets = !settings.aimHitscan;
                        if (nl::Checkbox("Lead moving targets", &leadTargets))
                            settings.aimHitscan = !leadTargets;
                        if (!settings.aimHitscan)
                            nl::SliderFloat("Bullet speed", &settings.aimProjSpeed, 1000.0f, 25000.0f, "%.0f u/s");

                        nl::Checkbox("Recoil control (RCS)", &settings.aimRcs);
                        if (settings.aimRcs)
                            nl::SliderFloat("RCS strength", &settings.aimRcsStrength, 0.0f, 1.5f, "%.2f");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 1: COMBAT -> Silent Aim
                // ===========================================================
                case 1: {
                    nl::GroupBox(NL_ICON_BULLSEYE " Silent Aim", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Silent Aim", &settings.silentAim)) {
                            if (!settings.silentAim) {
                                if (g_bindArmed && g_bindTarget == 1)
                                    g_bindArmed = false;
                                DisarmSilentAim(settings);
                            }
                            SaveConfig(settings);
                        }

                        const bool silTogBindArmed = (g_bindArmed && g_bindTarget == 7);
                        const int silTogKbAction = nl::KeyBindRow("Toggle hotkey", KeyName(settings.silentToggleKey), silTogBindArmed, true);
                        if (silTogKbAction == 1) {
                            if (silTogBindArmed) g_bindArmed = false;
                            else                 ArmKeyBind(7);
                        } else if (silTogKbAction == 2) {
                            if (silTogBindArmed) g_bindArmed = false;
                            settings.silentToggleKey = 0;
                            SaveConfig(settings);
                        }
                        if (silTogBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.silentAim);

                        nl::SectionHeader("Activation & Hitbox");
                        const bool silKeyBindArmed = (g_bindArmed && g_bindTarget == 1);
                        const int silKbAction = nl::KeyBindRow("Silent key", KeyName(settings.silentAimKey), silKeyBindArmed, true);
                        if (silKbAction == 1) {
                            if (silKeyBindArmed) g_bindArmed = false;
                            else                 ArmKeyBind(1);
                        } else if (silKbAction == 2) {
                            if (silKeyBindArmed) g_bindArmed = false;
                            settings.silentAimKey = 0;
                            SaveConfig(settings);
                        }
                        if (silKeyBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        nl::Checkbox("Hold key to activate", &settings.silentAimLmbOnly);

                        const char* sBoneNames[] = { "Crown", "Head", "Neck", "Chest", "Pelvis" };
                        nl::Combo("Target bone", &settings.silentAimBone, sBoneNames, 5);

                        nl::SliderFloat("Silent FOV", &settings.silentAimFov, 1.0f, 45.0f, "%.1f deg");
                        nl::SliderInt("Hit chance", &settings.silentAimHitChance, 10, 100, "%d%%");
                        nl::SliderInt("Max range", &settings.silentAimMaxDist, 0, 10000, "%d u");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Behavior & Status", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.silentAim);

                        nl::SectionHeader("Targeting Options");
                        nl::Checkbox("Velocity lead", &settings.silentAimPredict);
                        nl::Checkbox("Sticky target lock", &settings.silentAimLockStick);
                        nl::Checkbox("Show silent FOV & lock", &settings.silentAimDrawFov);

                        nl::Separator();
                        nl::SectionHeader("Live Status");
                        const bool hookReady = (g_silentHookMask & kSilentSlotS2w) != 0;
                        ImGui::Text("State:");
                        ImGui::SameLine(80.0f);
                        ImGui::TextColored(
                            !settings.silentAim ? ImVec4(0.56f, 0.54f, 0.58f, 1.0f)
                            : hookReady         ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s", !settings.silentAim ? "OFF" : (g_silentArmed ? "ACTIVE" : (hookReady ? "READY" : "WAITING")));

                        ImGui::Text("Target:");
                        ImGui::SameLine(80.0f);
                        if (g_silentLockedValid) {
                            ImGui::Text("Locked (%.0fm | %.1f deg)",
                                        static_cast<double>(g_silentLockedDistM),
                                        static_cast<double>(g_silentLockedConeDeg));
                        } else {
                            ImGui::TextDisabled("None in FOV");
                        }

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 2: VISUALS -> Player ESP
                // ===========================================================
                case 2: {
                    nl::GroupBox(NL_ICON_EYE " Player Visuals", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Player ESP", &settings.enabled))
                            SaveConfig(settings);

                        {
                            const bool espBindArmed = (g_bindArmed && g_bindTarget == 9);
                            const int espKbAction = nl::KeyBindRow("Toggle hotkey",
                                                                   KeyName(settings.espToggleKey),
                                                                   espBindArmed, true);
                            if (espKbAction == 1) {
                                if (espBindArmed) g_bindArmed = false;
                                else              ArmKeyBind(9);
                            } else if (espKbAction == 2) {
                                if (espBindArmed) g_bindArmed = false;
                                settings.espToggleKey = VK_F1;
                                g_espToggleKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (espBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Box & Skeleton");
                        nl::Checkbox("Bounding box", &settings.drawBox);
                        if (settings.drawBox) {
                            const char* boxStyles[] = { "Full 2D", "Corner", "3D Oriented" };
                            nl::Combo("Box style", &settings.boxStyle, boxStyles, 3);
                            nl::Checkbox("Box outline", &settings.boxOutline);
                        }

                        nl::Checkbox("Skeleton bones", &settings.drawSkeleton);
                        if (settings.drawSkeleton)
                            nl::SliderFloat("Skeleton thickness", &settings.skeletonThickness, 1.0f, 5.0f, "%.1f px");

                        nl::Checkbox("Head marker", &settings.drawHeadDot);

                        nl::Separator();
                        nl::SectionHeader("Health & Armor");
                        nl::Checkbox("Health & armor bar", &settings.drawHealthBar);
                        if (settings.drawHealthBar) {
                            const char* barPos[] = { "Left side", "Bottom" };
                            nl::Combo("Bar position", &settings.healthBarPos, barPos, 2);
                            nl::Checkbox("Show numeric HP", &settings.drawHealthText);
                        }

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Labels & Filters", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Player Tags");
                        nl::Checkbox("Player names", &settings.drawNames);
                        nl::Checkbox("Distance & posture", &settings.drawLabel);
                        nl::Checkbox("State badges", &settings.drawBadges);

                        nl::Separator();
                        nl::SectionHeader("Color & World Filters");
                        nl::Checkbox("Visible / occluded colors", &settings.visColorSplit);
                        nl::Checkbox("Per-squad colors", &settings.teamColorMode);
                        if (nl::Checkbox("Show vehicles", &settings.drawVehicles)) {
                            settings.hideVehicles = !settings.drawVehicles;
                            SaveConfig(settings);
                        }

                        nl::Separator();
                        nl::SectionHeader("Range");
                        nl::Checkbox("Distance fade", &settings.dynamicEspFade);
                        nl::SliderInt("Max draw distance", &settings.maxDistance, 0, 10000, "%d u");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 3: VISUALS -> HUD & Radar
                // ===========================================================
                case 3: {
                    nl::GroupBox(NL_ICON_COMPASS " Radar & Camera", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("2D Minimap Radar");
                        nl::Checkbox("Enable 2D Radar", &settings.showRadar);
                        if (settings.showRadar) {
                            nl::Checkbox("Enemy facing cones", &settings.radarShowFacing);
                            nl::Checkbox("Distance rings", &settings.radarShowRings);
                            nl::SliderFloat("Radar range", &settings.radarRange, 100.0f, 3000.0f, "%.0f u");
                            nl::SliderFloat("Radar size", &settings.radarSize, 90.0f, 400.0f, "%.0f px");
                        }

                        ImGui::EndDisabled();

                        nl::Separator();
                        nl::SectionHeader("Camera FOV");
                        if (nl::Checkbox("Enable Camera FOV override", &settings.cameraFovOverride))
                            SaveConfig(settings);
                        if (settings.cameraFovOverride) {
                            nl::SliderFloat("Vertical FOV", &settings.cameraFovDeg, 40.0f, 110.0f, "%.0f deg");
                            nl::Checkbox("Pause while scoped", &settings.cameraFovSkipAds);
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_LOCATION_ARROW " Tactical Alerts", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Proximity & Guides");
                        nl::Checkbox("Threat proximity banner", &settings.showThreatHud);
                        if (settings.showThreatHud)
                            nl::SliderFloat("Threat radius", &settings.threatRadius, 100.0f, 1500.0f, "%.0f u");

                        nl::Checkbox("Snaplines", &settings.showSnaplines);
                        nl::Checkbox("Off-screen arrows", &settings.showOffscreen);
                        if (settings.showOffscreen)
                            nl::Checkbox("Show distance on arrows", &settings.offscreenShowDist);

                        nl::Separator();
                        nl::SectionHeader("Enemy Line-of-Sight");
                        nl::Checkbox("Enemy aim lasers", &settings.drawEnemyLaser);
                        if (settings.drawEnemyLaser)
                            nl::SliderFloat("Laser length", &settings.laserLength, 10.0f, 120.0f, "%.0f u");

                        nl::Checkbox("Looking-at-you alert", &settings.lookingAtYouAlert);
                        if (settings.lookingAtYouAlert)
                            nl::SliderFloat("Alert cone angle", &settings.lookingAtYouDeg, 3.0f, 30.0f, "%.0f deg");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 4: VISUALS -> Players & Squad
                // ===========================================================
                case 4: {
                    nl::GroupBox(NL_ICON_USER_FRIENDS " Squad & Friends", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Filters");
                        nl::Checkbox("Hide teammates", &settings.teamFilter);
                        nl::Checkbox("Exclude friends from aim", &settings.friendSkipAim);
                        nl::Checkbox("Skip AI bots", &settings.skipBots);

                        nl::Separator();
                        nl::SectionHeader("Friend Marking");
                        const bool mateBindArmed = (g_bindArmed && g_bindTarget == 3);
                        const int mateKbAction = nl::KeyBindRow("Mark friend hotkey", KeyName(settings.friendKey), mateBindArmed, true);
                        if (mateKbAction == 1) {
                            if (mateBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(3);
                        } else if (mateKbAction == 2) {
                            if (mateBindArmed) g_bindArmed = false;
                            settings.friendKey = 0;
                            SaveConfig(settings);
                        }
                        if (mateBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        if (nl::InputText("##friends", settings.friendSpec, sizeof(settings.friendSpec),
                                          "friend nicknames, comma separated"))
                            SetFriendSpec(settings.friendSpec);

                        if (ManualFriendCount() > 0) {
                            if (nl::Button(NL_ICON_TIMES " Clear manual marks", ImVec2(ImGui::GetContentRegionAvail().x, 25.0f)))
                                g_manualFriends.clear();
                        }
                        ImGui::TextDisabled("Friends: %d  |  Squad ID: %d", friendCount, g_localTeamId);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_USERS " Live Players", ImVec2(colW, colH));
                    {
                        int shownPlayers = 0;
                        for (const auto& e : entities.items) {
                            if (e.isVehicle || e.isProp || e.synthetic || e.name.empty())
                                continue;
                            ++shownPlayers;
                            if (e.id == settings.localPlayerId) {
                                ImGui::TextColored(ImVec4(settings.localColor[0], settings.localColor[1],
                                                          settings.localColor[2], 1.0f),
                                                   "%s  [self]", e.name.c_str());
                            } else if (e.friendly) {
                                ImGui::TextColored(ImVec4(settings.friendColor[0], settings.friendColor[1],
                                                          settings.friendColor[2], 1.0f),
                                                   "%s  %.0fm  [mate]", e.name.c_str(), e.distance * 0.1f);
                            } else {
                                ImGui::Text("%s  %.0fm", e.name.c_str(), e.distance * 0.1f);
                            }
                        }
                        if (!shownPlayers)
                            ImGui::TextDisabled("No named players in range");
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 5: VISUALS -> Color Theme
                // ===========================================================
                case 5: {
                    nl::GroupBox(NL_ICON_PALETTE " ESP & Combat Palette", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Player & Visibility");
                        nl::ColorEdit4("Bounding box", settings.boxColor);
                        nl::ColorEdit4("Visible enemy", settings.visColor);
                        nl::ColorEdit4("Occluded enemy", settings.occColor);
                        nl::Separator();
                        nl::SectionHeader("Skeleton, Text & Aim");
                        nl::ColorEdit4("Skeleton lines", settings.skeletonColor);
                        nl::ColorEdit4("Head marker", settings.headColor);
                        nl::ColorEdit4("Name & distance text", settings.textColor);
                        nl::ColorEdit4("Aimbot FOV circle", settings.fovColor);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_PAINT_BRUSH " Overlay & Entity Palette", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Tactical Indicators");
                        nl::ColorEdit4("Radar enemies", settings.radarColor);
                        nl::ColorEdit4("Snaplines", settings.snaplineColor);
                        nl::ColorEdit4("Off-screen arrows", settings.offscreenColor);
                        nl::ColorEdit4("Enemy aim lasers", settings.laserColor);
                        nl::Separator();
                        nl::SectionHeader("Entity States");
                        nl::ColorEdit4("Friends / teammates", settings.friendColor);
                        nl::ColorEdit4("Vehicles", settings.vehicleColor);
                        nl::ColorEdit4("Downed players", settings.downedColor);
                        nl::ColorEdit4("AI bots", settings.botColor);
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 7: MOVEMENT -> Fast Drop
                // ===========================================================
                case 7: {
                    nl::GroupBox(NL_ICON_BOLT " Fast Drop", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Fast Drop", &settings.fastDropArmed)) {
                            if (!settings.fastDropArmed) {
                                DisarmFastDropHook(settings);
                                FastDropReleaseInputs("disarmed");
                                g_fastDropActive = false;
                            }
                            SaveConfig(settings);
                        }
                        {
                            const char* fdActNames[] = { "Toggle", "Hold" };
                            int fdAct = settings.fastDropHoldMode ? 1 : 0;
                            if (nl::Combo("Activation", &fdAct, fdActNames, 2)) {
                                settings.fastDropHoldMode = (fdAct == 1);
                                SaveConfig(settings);
                            }
                        }
                        {
                            const bool dropBindArmed = (g_bindArmed && g_bindTarget == 10);
                            const int dropKbAction = nl::KeyBindRow(
                                settings.fastDropHoldMode ? "Hold key" : "Toggle key",
                                KeyName(settings.fastDropKey),
                                dropBindArmed, true);
                            if (dropKbAction == 1) {
                                if (dropBindArmed) g_bindArmed = false;
                                else               ArmKeyBind(10);
                            } else if (dropKbAction == 2) {
                                if (dropBindArmed) g_bindArmed = false;
                                settings.fastDropKey = VK_F7;
                                g_fastDropKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (dropBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.fastDropArmed);
                        {
                            if (nl::SliderFloat("Drop speed", &settings.fastDropSpeedMult,
                                                1.0f, 6.0f, "%.1fx"))
                                SaveConfig(settings);
                            if (nl::Checkbox("Boost under canopy", &settings.fastDropCanopy))
                                SaveConfig(settings);
                            if (nl::Checkbox("Dive input assist (mouse + W)", &settings.fastDropDiveAssist)) {
                                if (!settings.fastDropDiveAssist)
                                    FastDropReleaseInputs("assist off");
                                SaveConfig(settings);
                            }
                            if (settings.fastDropDiveAssist) {
                                if (nl::SliderFloat("Dive angle", &settings.fastDropPitchDeg,
                                                    20.0f, 85.0f, "%.0f deg"))
                                    SaveConfig(settings);
                                if (nl::Checkbox("Hold forward (W)", &settings.fastDropHoldW))
                                    SaveConfig(settings);
                            }
                        }
                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SHIELD_ALT " Airborne HUD & Status", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Airborne Indicators");
                        ImGui::BeginDisabled(!settings.enabled);
                        nl::Checkbox("Parachute & glider tags", &settings.airTags);
                        nl::Checkbox("Fast Drop HUD meter", &settings.fastDropMeter);
                        ImGui::EndDisabled();
                        if (!settings.enabled)
                            ImGui::TextDisabled("Requires Enable Player ESP");

                        nl::Separator();
                        nl::SectionHeader("Live Flight Status");
                        int   phase = 0;
                        float rate = 0.0f;
                        bool  haveSelf = false;
                        for (const auto& e : entities.items) {
                            if (e.id != settings.localPlayerId)
                                continue;
                            phase = e.airPhase;
                            rate = e.fallRate;
                            haveSelf = true;
                            break;
                        }
                        const char* phaseName = !haveSelf ? "Waiting for match"
                            : phase == 1 ? "Drop plane"
                            : phase == 2 ? "Freefall"
                            : phase == 3 ? "Under canopy"
                                         : "On the ground";
                        ImGui::Text("Phase:    %s", phaseName);
                        ImGui::Text("Descent:  %.1f m/s", static_cast<double>(rate * 0.1f));
                        ImGui::TextDisabled("%s", g_fastDropStatus);
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 8: MOVEMENT -> Healer Speed
                // ===========================================================
                case 8: {
                    nl::GroupBox(NL_ICON_SLIDERS_H " Healer Speed", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Healer Speed", &settings.fastSpeedEnabled)) {
                            if (!settings.fastSpeedEnabled)
                                DisarmFastSpeed(settings);
                            SaveConfig(settings);
                        }
                        {
                            const bool spdBindArmed = (g_bindArmed && g_bindTarget == 11);
                            const int spdKbAction = nl::KeyBindRow(
                                "Speed key",
                                KeyName(settings.fastSpeedKey),
                                spdBindArmed, true);
                            if (spdKbAction == 1) {
                                if (spdBindArmed) g_bindArmed = false;
                                else              ArmKeyBind(11);
                            } else if (spdKbAction == 2) {
                                if (spdBindArmed) g_bindArmed = false;
                                settings.fastSpeedKey = VK_F10;
                                g_fastSpeedKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (spdBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.fastSpeedEnabled);
                        {
                            if (nl::SliderFloat("Speed multiplier", &settings.fastSpeedMult,
                                                0.25f, 5.00f, "%.2fx"))
                                SaveConfig(settings);
                            if (nl::Checkbox("No fall damage", &settings.fastSpeedNoFall))
                                SaveConfig(settings);
                            ImGui::TextDisabled("Zeroes landing impact with normal jump/fall speed.");
                        }
                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_INFO_CIRCLE " Live Status", ImVec2(colW, colH));
                    {
                        ImGui::Text("Status:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            !settings.fastSpeedEnabled ? ImVec4(0.56f, 0.54f, 0.58f, 1.0f)
                            : g_fastSpeedActive        ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                       : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s", settings.fastSpeedEnabled ? (g_fastSpeedActive ? "ACTIVE" : "STANDBY") : "OFF");

                        ImGui::Text("Multiplier:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%.2fx", static_cast<double>(settings.fastSpeedMult));

                        ImGui::Text("No fall:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            g_fastSpeedNoFallActive ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                    : ImVec4(0.56f, 0.54f, 0.58f, 1.0f),
                            "%s", g_fastSpeedNoFallActive ? "PROTECTED" : (settings.fastSpeedNoFall ? "READY" : "OFF"));

                        ImGui::Text("Hotkey:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%s", KeyName(settings.fastSpeedKey));

                        nl::Separator();
                        ImGui::Text("Base speed:    %.1f m/s", static_cast<double>(g_fastSpeedOrigMps));
                        ImGui::Text("Scaled speed:  %.1f m/s", static_cast<double>(g_fastSpeedAppliedMps));
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 6: SYSTEM -> Settings
                // ===========================================================
                case 6: {
                    nl::GroupBox(NL_ICON_SHIELD_ALT " Interface & Privacy", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Display");
                        if (nl::Checkbox("Aegis Watermark", &settings.showWatermark))
                            SaveConfig(settings);

                        if (nl::Checkbox("Stream proof", &settings.streamProof)) {
                            SyncStreamProof(ov.hwnd, settings.streamProof, true);
                            SaveConfig(settings);
                        }
                        if (settings.streamProof) {
                            if (g_streamProofAffinity == WDA_EXCLUDEFROMCAPTURE) {
                                ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.48f, 1.0f),
                                                   "Hidden from capture & streams");
                            } else if (g_streamProofAffinity == WDA_MONITOR) {
                                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.25f, 1.0f),
                                                   "Protected (legacy mode)");
                            } else {
                                ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.30f, 1.0f),
                                                   "Capture exclusion failed");
                            }
                        }

                        if (nl::Checkbox("Low-end PC mode", &settings.lowEndMode))
                            SaveConfig(settings);

                        nl::Separator();
                        nl::SectionHeader("Screenshots");
                        const bool shotBindArmed = (g_bindArmed && g_bindTarget == 8);
                        const int shotKbAction = nl::KeyBindRow("Screenshot key",
                                                                KeyName(settings.screenshotKey),
                                                                shotBindArmed, true);
                        if (shotKbAction == 1) {
                            if (shotBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(8);
                        } else if (shotKbAction == 2) {
                            if (shotBindArmed) g_bindArmed = false;
                            settings.screenshotKey = VK_F6;
                            SaveConfig(settings);
                        }
                        if (nl::Checkbox("Include menu in capture", &settings.screenshotIncludeMenu))
                            SaveConfig(settings);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_COG " Hotkeys & Session", ImVec2(colW, colH));
                    {
                        const float fullW = ImGui::GetContentRegionAvail().x;

                        nl::SectionHeader("Global Hotkeys");
                        const bool menuBindArmed = (g_bindArmed && g_bindTarget == 4);
                        const int menuKbAction = nl::KeyBindRow("Menu key", KeyName(settings.menuKey), menuBindArmed, true);
                        if (menuKbAction == 1) {
                            if (menuBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(4);
                        } else if (menuKbAction == 2) {
                            if (menuBindArmed) g_bindArmed = false;
                            settings.menuKey = VK_INSERT;
                            SaveConfig(settings);
                        }

                        const bool exitBindArmed = (g_bindArmed && g_bindTarget == 5);
                        const int exitKbAction = nl::KeyBindRow("Unload key", KeyName(settings.exitKey), exitBindArmed, true);
                        if (exitKbAction == 1) {
                            if (exitBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(5);
                        } else if (exitKbAction == 2) {
                            if (exitBindArmed) g_bindArmed = false;
                            settings.exitKey = VK_END;
                            SaveConfig(settings);
                        }
                        if (menuBindArmed || exitBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        nl::Separator();
                        nl::SectionHeader("Status");
                        ImGui::Text("Version:    v%s", ROSESP_VERSION_STR);
                        ImGui::Text("Profile:    %s", ConfigPresetName(settings.activeConfigPreset));
                        ImGui::Text("Framerate:  %.0f fps", static_cast<double>(ImGui::GetIO().Framerate));
                        ImGui::Text("Entities:   %zu (%d on screen)",
                                    entities.items.size(), g_lastOnScreen);

                        nl::Separator();
                        if (nl::Button(NL_ICON_TIMES " Unload & Exit", ImVec2(fullW, 28.0f), true))
                            g_requestExit = true;
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 9: SYSTEM -> Configs (Best Config presets & custom slots)
                // ===========================================================
                case 9: {
                    static bool s_keepBindsOnPreset = true;
                    static ULONGLONG s_presetStatusUntilMs = 0;
                    static char s_presetStatusMsg[80] = "";

                    nl::GroupBox(NL_ICON_BOLT " Built-in Presets", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("One-Click Profiles",
                                          "New users start on Best Config automatically.");

                        const auto applyPresetFromCard = [&](int presetIdx) {
                            ApplyConfigPreset(settings, presetIdx, s_keepBindsOnPreset);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            SaveConfig(settings);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "%s applied & saved", ConfigPresetName(presetIdx));
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        };

                        if (nl::PresetCard("##preset_best",
                                           "Best Config", "RECOMMENDED",
                                           "Corner ESP + Skeleton + HP + Vis colors + Threat HUD. Crown Aimbot (6 deg) + Silent Aim (8 deg, 100%) + Fast Drop 2.5x.",
                                           settings.activeConfigPreset == 0, true)) {
                            applyPresetFromCard(0);
                        }
                        if (nl::PresetCard("##preset_legit",
                                           "Legit / Low-Profile", "STEALTH",
                                           "Clean Corner Box + HP + Vis colors only. Smooth Head Aimbot (4.5 deg) + 75% Silent Aim (5 deg) + gentle Drop.",
                                           settings.activeConfigPreset == 1, false)) {
                            applyPresetFromCard(1);
                        }
                        if (nl::PresetCard("##preset_aggr",
                                           "Aggressive", "MAX INTEL",
                                           "Full ESP + Radar + Snaplines + Lasers. Snappy Crown Aimbot (12 deg, LMB) + 15 deg Silent Aim + Fast Drop 4x & Speed 2x.",
                                           settings.activeConfigPreset == 2, false)) {
                            applyPresetFromCard(2);
                        }
                        if (nl::PresetCard("##preset_perf",
                                           "Performance", "LOW-END PC",
                                           "60 Hz budget mode + lightweight Box/HP/Names + Threat HUD. Full Crown Aimbot & Silent Aim with zero heavy overlays.",
                                           settings.activeConfigPreset == 3, false)) {
                            applyPresetFromCard(3);
                        }

                        nl::Separator();
                        nl::Checkbox("Keep hotkeys & friends on load", &s_keepBindsOnPreset);
                        if (menuNowMs < s_presetStatusUntilMs) {
                            ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.52f, 1.0f),
                                               NL_ICON_CHECK " %s", s_presetStatusMsg);
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SAVE " Active Config & Custom Slots", ImVec2(colW, colH));
                    {
                        const float fullW = ImGui::GetContentRegionAvail().x;
                        const float halfW = (fullW - 8.0f) * 0.5f;

                        nl::SectionHeader("Active Profile");
                        ImGui::Text("Profile:");
                        ImGui::SameLine();
                        ImGui::TextColored(
                            (settings.activeConfigPreset == 0)
                                ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s", ConfigPresetName(settings.activeConfigPreset));
                        ImGui::TextDisabled("ESP:      %s%s%s%s",
                                            settings.enabled ? "ON" : "OFF",
                                            (settings.enabled && settings.drawSkeleton) ? " + Skel" : "",
                                            (settings.enabled && settings.drawHealthBar) ? " + HP" : "",
                                            (settings.enabled && settings.visColorSplit) ? " + Vis" : "");
                        ImGui::TextDisabled("Aimbot:   %s (%.1f deg | %.1f sm)",
                                            settings.aimbot ? "ON" : "OFF",
                                            static_cast<double>(settings.aimFovDeg),
                                            static_cast<double>(settings.aimSmoothFactor));
                        ImGui::TextDisabled("Silent:   %s (%.1f deg | %d%%)",
                                            settings.silentAim ? "ON" : "OFF",
                                            static_cast<double>(settings.silentAimFov),
                                            settings.silentAimHitChance);
                        ImGui::TextDisabled("Movement: Drop %s (%.1fx) | Speed %s",
                                            settings.fastDropArmed ? "ON" : "OFF",
                                            static_cast<double>(settings.fastDropSpeedMult),
                                            settings.fastSpeedEnabled ? "ON" : "OFF");

                        nl::Separator();
                        nl::SectionHeader("Custom Slots",
                                          "Save your own tuned setups alongside built-in presets.");

                        for (int slot = 1; slot <= 3; ++slot) {
                            const bool exists = ConfigSlotExists(slot);
                            ImGui::PushID(slot);
                            ImGui::AlignTextToFramePadding();
                            ImGui::Text("Slot %d", slot);
                            ImGui::SameLine(62.0f);
                            ImGui::TextColored(
                                exists ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                       : ImVec4(0.56f, 0.54f, 0.58f, 1.0f),
                                "%s", exists ? "Saved" : "Empty");

                            const float btnW = 68.0f;
                            const float rightStart = fullW - (btnW * 2.0f + 6.0f);
                            ImGui::SameLine(rightStart > 118.0f ? rightStart : 118.0f);
                            if (nl::Button("Save", ImVec2(btnW, 24.0f))) {
                                Settings slotCopy = settings;
                                slotCopy.activeConfigPreset = 4;
                                if (SaveConfigToPath(slotCopy, ConfigSlotPath(slot))) {
                                    std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                                  "Saved to Slot %d", slot);
                                    s_presetStatusUntilMs = menuNowMs + 1800;
                                }
                            }
                            ImGui::SameLine(0.0f, 6.0f);
                            ImGui::BeginDisabled(!exists);
                            if (nl::Button("Load", ImVec2(btnW, 24.0f), exists)) {
                                if (LoadConfigFromPath(settings, ConfigSlotPath(slot), false)) {
                                    settings.activeConfigPreset = 4;
                                    SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                                    SaveConfig(settings);
                                    std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                                  "Loaded Slot %d", slot);
                                    s_presetStatusUntilMs = menuNowMs + 1800;
                                }
                            }
                            ImGui::EndDisabled();
                            ImGui::PopID();
                        }

                        nl::Separator();
                        if (nl::Button(NL_ICON_SYNC " Reload", ImVec2(halfW, 26.0f))) {
                            LoadConfig(settings);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "Reloaded rosesp.ini");
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        }
                        ImGui::SameLine();
                        if (nl::Button(NL_ICON_UNDO " Reset Best", ImVec2(halfW, 26.0f))) {
                            ApplyConfigPreset(settings, 0, false);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            SaveConfig(settings);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "Reset to Best Config");
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        }
                    }
                    nl::EndGroupBox();
                    break;
                }
                }
            }
            ImGui::EndChild();

            ImGui::PopStyleVar(2);
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    // Capture confirmation. Drawn into the frame so the toast lands in the file
    // it is describing, not on top of it.
    if (g_screenshotToastUntilMs != 0 && GetTickCount64() < g_screenshotToastUntilMs) {
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        const float padX = 12.0f;
        const float padY = 7.0f;
        const ImVec2 ts = ImGui::CalcTextSize(g_screenshotToast);
        const float boxW = ts.x + padX * 2.0f;
        const float boxH = ts.y + padY * 2.0f;
        const float toastTop = (watermarkBottomY > 0.0f) ? (watermarkBottomY + 8.0f) : 12.0f;
        const ImVec2 a(static_cast<float>(width) - boxW - 14.0f, toastTop);
        const ImVec2 b(a.x + boxW, a.y + boxH);
        fg->AddRectFilled(a, b, IM_COL32(10, 13, 18, 225), 6.0f);
        fg->AddRect(a, b, IM_COL32(90, 220, 140, 200), 6.0f);
        fg->AddText(ImVec2(a.x + padX, a.y + padY), IM_COL32(140, 235, 170, 255), g_screenshotToast);
    }

    ImGui::Render();

    // Clear with zero alpha so DWM per-pixel alpha composition keeps untouched
    // areas completely transparent on both Windows 10 and Windows 11.
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ov.ctx->OMSetRenderTargets(1, &ov.rtv, nullptr);
    ov.ctx->ClearRenderTargetView(ov.rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ov.swap->Present(0, 0);
}

// ---------------------------------------------------------------------------
// Session cache hygiene & SEH tick guard
// ---------------------------------------------------------------------------

// Clears every per-match cache cleanly on match end, lobby return, or map/id
// change so stale pointers and reused entity ids never leak across transitions.
void ClearAllMatchCaches()
{
    ShutdownSkeletonState();
    ClearNameCache();
    g_tracks.clear();
    g_motion.clear();
    g_vehRiders.clear();
    g_seatLatch.clear();
    g_poseHoldCache.clear();
    g_boxDimCache.clear();
    g_modelNames.clear();
    g_airTrack.clear();
    g_characterCount = 0;
}

// Periodic soak pruner (runs every 10 s): removes entries unseen for > 30 s
// and bounds auxiliary lookup tables so a 30+ minute session has flat memory.
void PruneStaleCaches(ULONGLONG nowMs)
{
    static ULONGLONG lastPruneMs = 0;
    if (lastPruneMs != 0 && nowMs - lastPruneMs < 10000)
        return;
    lastPruneMs = nowMs;

    for (auto it = g_vehRiders.begin(); it != g_vehRiders.end(); ) {
        if (nowMs - it->second.lastSeen > 30000)
            it = g_vehRiders.erase(it);
        else
            ++it;
    }
    for (auto it = g_seatLatch.begin(); it != g_seatLatch.end(); ) {
        if (it->second.seatMs == 0 || nowMs - it->second.seatMs > 30000)
            it = g_seatLatch.erase(it);
        else
            ++it;
    }
    for (auto it = g_vitalTrail.begin(); it != g_vitalTrail.end(); ) {
        if (nowMs - it->second.lastUpdateMs > 30000)
            it = g_vitalTrail.erase(it);
        else
            ++it;
    }
    for (auto it = g_poseHoldCache.begin(); it != g_poseHoldCache.end(); ) {
        if (nowMs - it->second.lastSeenMs > 5000)
            it = g_poseHoldCache.erase(it);
        else
            ++it;
    }
    for (auto it = g_boxDimCache.begin(); it != g_boxDimCache.end(); ) {
        if (nowMs - it->second.lastSeenMs > 5000)
            it = g_boxDimCache.erase(it);
        else
            ++it;
    }
    if (g_peakShield.size() > 512)
        g_peakShield.clear();
    if (g_nameProbe.size() > 512)
        g_nameProbe.clear();
    if (g_rigTopologyCache.size() > 256)
        g_rigTopologyCache.clear();
    if (g_weaponMuzzleCache.size() > 256)
        g_weaponMuzzleCache.clear();
}

// Isolated Camera FOV changer:
// Auto-discovers the engine's source vertical FOV scalar float inside
// cam.projectionObject (+0x00..+0x88) and cam.cameraObj (+0x00..+0x180)
// by matching the live engine projection's vFOV (degrees or radians).
// Never fakes local cam.proj, so ESP / aimbot always stay 100% locked to
// the engine's real rendered projection with zero glitching.
void ApplyCameraFov(Camera& cam, const EntityList& entities, const Settings& s, int width, int height)
{
    (void)width;
    (void)height;

    struct FovSlot {
        uint64_t addr = 0;
        uint32_t offset = 0;
        bool     fromProjObj = false;
        bool     isRadians = false;
        float    origVal = 0.0f;
    };

    static uint64_t s_boundProjObj = 0;
    static uint64_t s_boundCamObj  = 0;
    static std::vector<FovSlot> s_slots;
    static bool  s_scanned = false;
    static bool  s_wasActive = false;
    static float s_lastTargetDeg = 0.0f;
    static float s_lastWrittenDeg = 50.0f;
    static ULONGLONG s_vehPauseUntilMs = 0;
    static ULONGLONG s_engineFightPauseUntilMs = 0;
    static int   s_engineFightStreak = 0;

    if (!g_writeOk) {
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus), "read-only handle (write access needed)");
        return;
    }

    if (!cam.valid || !cam.projFromEngine || !cam.projectionObject) {
        if (!s.cameraFovOverride)
            s_wasActive = false;
        return;
    }

    // Re-discover if the game recreated its camera / projection object (match change).
    if (cam.projectionObject != s_boundProjObj || cam.cameraObj != s_boundCamObj) {
        s_boundProjObj = cam.projectionObject;
        s_boundCamObj  = cam.cameraObj;
        s_slots.clear();
        s_scanned = false;
        s_wasActive = false;
        s_engineFightStreak = 0;
        s_engineFightPauseUntilMs = 0;
    }

    const float curVfov = (cam.proj[5] > 0.05f)
        ? (2.0f * std::atan(1.0f / cam.proj[5]) * kRadToDeg)
        : kFovYDegrees;

    // Discover source FOV scalar(s) while un-scoped and un-overridden.
    if (!s_scanned && !s_wasActive && curVfov >= 42.0f && curVfov <= 75.0f) {
        const float liveDeg = curVfov;
        const float liveRad = curVfov * (3.14159265358979f / 180.0f);

        auto scanBlock = [&](uint64_t baseAddr, size_t byteLen, bool isProjObj) {
            if (!baseAddr) return;
            std::vector<float> buf(byteLen / sizeof(float), 0.0f);
            if (!ReadMem(baseAddr, buf.data(), buf.size() * sizeof(float)))
                return;
            for (size_t i = 0; i < buf.size(); ++i) {
                const float v = buf[i];
                if (!std::isfinite(v)) continue;
                bool matchDeg = std::fabs(v - liveDeg) < 0.08f;
                bool matchRad = std::fabs(v - liveRad) < 0.003f;
                if (!matchDeg && !matchRad) continue;

                FovSlot slot;
                slot.addr = baseAddr + static_cast<uint64_t>(i * sizeof(float));
                slot.offset = static_cast<uint32_t>(i * sizeof(float));
                slot.fromProjObj = isProjObj;
                slot.isRadians = matchRad;
                slot.origVal = v;
                s_slots.push_back(slot);
                if (s_slots.size() >= 8) return;
            }
        };

        scanBlock(cam.projectionObject, kProjectionMatrix, true);
        if (s_slots.empty() && cam.cameraObj)
            scanBlock(cam.cameraObj, 0x180, false);

        s_scanned = true;
    }

    auto restoreOriginal = [&]() {
        if (s_wasActive && !s_slots.empty()) {
            const bool prevAllow = g_allowWrites;
            g_allowWrites = true;
            for (const auto& sl : s_slots) {
                WriteMem(sl.addr, &sl.origVal, sizeof(sl.origVal));
            }
            g_allowWrites = prevAllow;
        }
        s_wasActive = false;
        s_engineFightStreak = 0;
    };

    if (!s.cameraFovOverride) {
        restoreOriginal();
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus), "off (live %.1f deg)", static_cast<double>(curVfov));
        return;
    }

    if (s_slots.empty()) {
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                      "no scalar FOV slot found (live %.1f deg)", static_cast<double>(curVfov));
        return;
    }

    // Detect if the local player is driving / riding a vehicle. The vehicle
    // camera controller updates FOV dynamically each tick; pausing cleanly
    // prevents the camera from fighting the engine and glitching while driving.
    const ULONGLONG nowMs = GetTickCount64();
    bool inVehicle = false;
    for (const auto& kv : g_tracks) {
        if (kv.second.mounted || kv.second.mountLock >= 3) {
            inVehicle = true;
            break;
        }
    }
    if (!inVehicle) {
        const Entity* localEnt = nullptr;
        for (const auto& e : entities.items) {
            if ((s.localPlayerId && e.id == s.localPlayerId) || e.isLocalAvatar) {
                localEnt = &e;
                break;
            }
        }
        if (localEnt) {
            if (localEnt->speed > 85.0f) {
                inVehicle = true;
            } else {
                for (const auto& e : entities.items) {
                    if (!e.isVehicle || e.id == localEnt->id)
                        continue;
                    const float dx = e.pos[0] - localEnt->pos[0];
                    const float dy = e.pos[1] - localEnt->pos[1];
                    const float dz = e.pos[2] - localEnt->pos[2];
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 < 100.0f || (d2 < 484.0f && e.speed > 3.0f)) {
                        inVehicle = true;
                        break;
                    }
                }
            }
        }
    }
    if (inVehicle) {
        s_vehPauseUntilMs = nowMs + 600;
    }
    if (inVehicle || nowMs < s_vehPauseUntilMs) {
        restoreOriginal();
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                      "paused (in vehicle | live %.1f deg)", static_cast<double>(curVfov));
        return;
    }

    // Auto-pause while ADS / scoped (when engine narrows vFOV below 42 deg),
    // but never mistake our own low slider value (e.g. 40 deg) for ADS zoom.
    const bool selfSetLow = (s_lastWrittenDeg < 44.0f && std::fabs(curVfov - s_lastWrittenDeg) < 2.5f);
    if (s.cameraFovSkipAds && curVfov < 42.0f && !selfSetLow) {
        s_wasActive = false;
        s_engineFightStreak = 0;
        s_engineFightPauseUntilMs = 0; // resume immediately as soon as unscope finishes
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                      "paused (ADS %.1f deg)", static_cast<double>(curVfov));
        return;
    }

    const float targetDeg = (std::max)(40.0f, (std::min)(110.0f, s.cameraFovDeg));
    const float targetRad = targetDeg * (3.14159265358979f / 180.0f);

    // Check if the engine dropped the primary slot for ADS or is actively
    // overwriting FOV (e.g. scope-in/out interpolation or vehicle boost).
    if (s_wasActive) {
        float curSlotVal = 0.0f;
        if (Read(s_slots[0].addr, curSlotVal) && std::isfinite(curSlotVal)) {
            const float curSlotDeg = s_slots[0].isRadians ? (curSlotVal * kRadToDeg) : curSlotVal;
            const bool slotSelfLow = (s_lastWrittenDeg < 44.0f && std::fabs(curSlotDeg - s_lastWrittenDeg) < 2.5f);
            if (s.cameraFovSkipAds && curSlotDeg < 42.0f && !slotSelfLow) {
                s_wasActive = false;
                s_engineFightStreak = 0;
                s_engineFightPauseUntilMs = 0;
                std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                              "paused (ADS %.1f deg)", static_cast<double>(curSlotDeg));
                return;
            }
            if (std::fabs(targetDeg - s_lastTargetDeg) < 0.1f &&
                std::fabs(curSlotDeg - s_lastTargetDeg) > 2.0f) {
                // Engine actively pulled FOV down (e.g. first frame of scoping in):
                // yield immediately for a brief 180ms window so scope zoom is instant.
                if (s.cameraFovSkipAds && curSlotDeg < s_lastTargetDeg - 2.0f) {
                    s_engineFightPauseUntilMs = nowMs + 180;
                    s_wasActive = false;
                    s_engineFightStreak = 0;
                    std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                                  "paused (ADS transition | %.1f deg)", static_cast<double>(curSlotDeg));
                    return;
                }
                ++s_engineFightStreak;
                if (s_engineFightStreak >= 2) {
                    s_engineFightPauseUntilMs = nowMs + 250;
                    s_wasActive = false;
                    s_engineFightStreak = 0;
                    std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                                  "paused (engine transition | %.1f deg)", static_cast<double>(curSlotDeg));
                    return;
                }
            } else {
                s_engineFightStreak = 0;
            }
        }
    }

    if (nowMs < s_engineFightPauseUntilMs) {
        // If unscope already returned cleanly to hipfire (~48..52 deg), resume immediately.
        if (std::fabs(curVfov - 50.0f) > 2.5f) {
            std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                          "paused (transition | %.1f deg)", static_cast<double>(curVfov));
            return;
        }
        s_engineFightPauseUntilMs = 0;
    }

    const bool prevAllow = g_allowWrites;
    g_allowWrites = true;
    int wroteCount = 0;
    for (const auto& sl : s_slots) {
        const float outVal = sl.isRadians ? targetRad : targetDeg;
        if (WriteMem(sl.addr, &outVal, sizeof(outVal)))
            ++wroteCount;
    }
    g_allowWrites = prevAllow;

    if (wroteCount > 0) {
        s_wasActive = true;
        s_lastTargetDeg = targetDeg;
        s_lastWrittenDeg = targetDeg;
        const auto& p0 = s_slots[0];
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                      "%s+0x%X (%s) | live %.1f deg",
                      p0.fromProjObj ? "proj" : "cam",
                      p0.offset,
                      p0.isRadians ? "rad" : "deg",
                      static_cast<double>(curVfov));
    }
}

// ---------------------------------------------------------------------------
// NeoX Python .data PyMethodDef ray-redirect implementation
// ---------------------------------------------------------------------------

// Defined with the entry-point helpers further down; the hook state machine
// writes its transitions there so a live session can be read back afterwards.
void WriteStatusLog(const char* fmt, ...);

struct SilentSharedData {
    uint64_t origS2w;        // +0x00  camera.screen_to_world
    uint64_t origHbr;        // +0x08  scene_col.hit_by_ray
    uint64_t origSwp;        // +0x10  scene_col.sweep_test
    uint64_t origMhbr;       // +0x18  world.model.hit_by_ray
    uint64_t origMray;       // +0x20  world.scene.hit_models_by_ray
    uint64_t origMrayEx;     // +0x28  world.scene.hit_models_by_ray_ex
    uint64_t origPick;       // +0x30  world.scene.pick_ray
    uint64_t hookPage;       // +0x38  this page's base; identifies a orphaned stub set
    uint32_t patchedMask;    // +0x40  cleared only by the game restart (informational)
    uint32_t reserved0;      // +0x44
    uint64_t vecType;        // +0x48  math3d.vector PyTypeObject*
    uint64_t reserved1;      // +0x50

    // Frame update block (+0x58 .. +0x83, 44 bytes)
    uint32_t armed;          // +0x58
    uint32_t enableRayHook;  // +0x5C
    float    target[3];      // +0x60
    float    minDotS2w;      // +0x6C
    float    camFwd[3];      // +0x70
    float    minDotHbr;      // +0x7C
    float    minRayLenSq;    // +0x80

    float    epsSq;          // +0x84
    uint64_t magic;          // +0x88

    // Telemetry block (+0x90 .. +0xFF, 112 bytes)
    uint32_t s2wCalls;       // +0x90
    uint32_t s2wRedirs;      // +0x94
    uint32_t hbrCalls;       // +0x98
    uint32_t hbrRedirs;      // +0x9C
    uint32_t hbrShortSkip;   // +0xA0
    uint32_t hbrDotSkip;     // +0xA4
    uint32_t swpCalls;       // +0xA8
    uint32_t swpRedirs;      // +0xAC
    uint32_t mhbrCalls;      // +0xB0
    uint32_t mhbrRedirs;     // +0xB4
    uint32_t mrayCalls;      // +0xB8
    uint32_t mrayRedirs;     // +0xBC
    uint32_t mrayExCalls;    // +0xC0
    uint32_t mrayExRedirs;   // +0xC4
    uint32_t pickCalls;      // +0xC8
    uint32_t pickRedirs;     // +0xCC
    float    lastS2wP0[3];   // +0xD0
    float    lastS2wDir[3];  // +0xDC
    float    lastHbrStart[3];// +0xE8
    float    lastHbrLen;     // +0xF4
};

static_assert(offsetof(SilentSharedData, hookPage) == 0x38, "");
static_assert(offsetof(SilentSharedData, patchedMask) == 0x40, "");
static_assert(offsetof(SilentSharedData, vecType) == 0x48, "");
static_assert(offsetof(SilentSharedData, armed) == 0x58, "");
static_assert(offsetof(SilentSharedData, minRayLenSq) == 0x80, "");
static_assert(offsetof(SilentSharedData, epsSq) == 0x84, "");
static_assert(offsetof(SilentSharedData, magic) == 0x88, "");
static_assert(offsetof(SilentSharedData, s2wCalls) == 0x90, "");
static_assert(offsetof(SilentSharedData, lastHbrLen) == 0xF4, "");

struct SilentFrameUpdate {
    uint32_t armed;
    uint32_t enableRayHook;
    float    target[3];
    float    minDotS2w;
    float    camFwd[3];
    float    minDotHbr;
    float    minRayLenSq;
};
static_assert(sizeof(SilentFrameUpdate) == 0x2C, "");

struct SilentTelemetry {
    uint32_t s2wCalls;
    uint32_t s2wRedirs;
    uint32_t hbrCalls;
    uint32_t hbrRedirs;
    uint32_t hbrShortSkip;
    uint32_t hbrDotSkip;
    uint32_t swpCalls;
    uint32_t swpRedirs;
    uint32_t mhbrCalls;
    uint32_t mhbrRedirs;
    uint32_t mrayCalls;
    uint32_t mrayRedirs;
    uint32_t mrayExCalls;
    uint32_t mrayExRedirs;
    uint32_t pickCalls;
    uint32_t pickRedirs;
    float    lastS2wP0[3];
    float    lastS2wDir[3];
    float    lastHbrStart[3];
    float    lastHbrLen;
};
static_assert(sizeof(SilentTelemetry) == 0x68, "");

// Stubs are emitted back to back from a known start offset and their real
// offsets are recorded as they are placed. Fixed slots meant a slot one byte
// too small silently emitted a truncated stub - unreadable as machine code,
// invisible at compile time. Sequential emission with a returned cursor makes
// an overflow a hard failure at install instead.
constexpr size_t   kSilentStubStartOff = 0x0100;
constexpr size_t   kSilentPageSize    = 0x1000;
// The first stub lands at kSilentStubStartOff; a header that grew past it
// would be overwritten by machine code at install time.
static_assert(sizeof(SilentSharedData) <= kSilentStubStartOff, "");
constexpr uint64_t kSilentPageMagic   = 0x524F5353494C454EULL;

struct SilentStubMap {
    uint32_t s2w = 0;
    uint32_t hbr = 0;
    uint32_t swp = 0;
    uint32_t mhbr = 0;
    uint32_t mray = 0;
    uint32_t mrayEx = 0;
    uint32_t pick = 0;
    uint32_t end = 0;
    bool     ok = false;
};

struct SilentX64Emit {
    uint8_t* base = nullptr;
    size_t   pos = 0;
    size_t   limit = 0;

    void u8(uint8_t b)
    {
        if (pos < limit)
            base[pos++] = b;
    }
    void i32(int32_t v)
    {
        if (pos + 4 <= limit) {
            std::memcpy(base + pos, &v, 4);
            pos += 4;
        }
    }
    void bytes(std::initializer_list<uint8_t> bs)
    {
        for (uint8_t b : bs)
            u8(b);
    }
    void modrmDisp(uint8_t regField, uint8_t baseReg, uint32_t disp)
    {
        if (disp < 0x80) {
            u8(static_cast<uint8_t>(0x40 | ((regField & 7) << 3) | (baseReg & 7)));
            u8(static_cast<uint8_t>(disp));
        } else {
            u8(static_cast<uint8_t>(0x80 | ((regField & 7) << 3) | (baseReg & 7)));
            i32(static_cast<int32_t>(disp));
        }
    }
    void leaR10Page0()
    {
        const int32_t disp = -static_cast<int32_t>(pos + 7);
        bytes({ 0x4C, 0x8D, 0x15 });
        i32(disp);
    }
    void lockIncR10(uint32_t off)
    {
        bytes({ 0xF0, 0x41, 0xFF });
        modrmDisp(0, 10, off);
    }
    void cmpDwordR10Zero(uint32_t off)
    {
        bytes({ 0x41, 0x83 });
        modrmDisp(7, 10, off);
        u8(0x00);
    }
    void callR10(uint32_t off)
    {
        bytes({ 0x41, 0xFF });
        modrmDisp(2, 10, off);
    }
    void jmpR10(uint32_t off)
    {
        bytes({ 0x41, 0xFF });
        modrmDisp(4, 10, off);
    }
    void movR64FromR10(uint8_t dstReg, uint32_t off)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((dstReg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x8B });
        modrmDisp(dstReg, 10, off);
    }
    void jcc(uint8_t cc, std::vector<size_t>& list)
    {
        bytes({ 0x0F, cc });
        list.push_back(pos);
        i32(0);
    }
    void jmp(std::vector<size_t>& list)
    {
        u8(0xE9);
        list.push_back(pos);
        i32(0);
    }
    void cmpR64MemR10(uint8_t reg, uint32_t off)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x3B });
        modrmDisp(reg, 10, off);
    }
    void movMemR10FromR64(uint32_t off, uint8_t reg)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(reg, 10, off);
    }
    void movMemR10FromR32(uint32_t off, uint8_t reg)
    {
        const uint8_t rex = static_cast<uint8_t>(0x41 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(reg, 10, off);
    }
    void movMemR10Imm32(uint32_t off, uint32_t imm)
    {
        bytes({ 0x41, 0xC7 });
        modrmDisp(0, 10, off);
        i32(static_cast<int32_t>(imm));
    }
    void movR64FromReg(uint8_t dstReg, uint8_t baseReg, uint32_t disp)
    {
        const uint8_t rex = static_cast<uint8_t>(
            0x48 | ((dstReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
        bytes({ rex, 0x8B });
        modrmDisp(dstReg, baseReg, disp);
    }
    void movR32FromReg(uint8_t dstReg, uint8_t baseReg, uint32_t disp)
    {
        if (dstReg >= 8 || baseReg >= 8) {
            const uint8_t rex = static_cast<uint8_t>(
                0x40 | ((dstReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
            u8(rex);
        }
        u8(0x8B);
        modrmDisp(dstReg, baseReg, disp);
    }
    void movRegFromR32(uint8_t baseReg, uint32_t disp, uint8_t srcReg)
    {
        if (srcReg >= 8 || baseReg >= 8) {
            const uint8_t rex = static_cast<uint8_t>(
                0x40 | ((srcReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
            u8(rex);
        }
        u8(0x89);
        modrmDisp(srcReg, baseReg, disp);
    }
    void movRegFromR64(uint8_t baseReg, uint32_t disp, uint8_t srcReg)
    {
        const uint8_t rex = static_cast<uint8_t>(
            0x48 | ((srcReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(srcReg, baseReg, disp);
    }
    void movzxEaxByteReg(uint8_t baseReg, uint32_t disp)
    {
        if (baseReg >= 8)
            u8(0x41);
        bytes({ 0x0F, 0xB6 });
        modrmDisp(0, baseReg, disp);
    }
    void cmpByteRegZero(uint8_t baseReg, uint32_t disp)
    {
        if (baseReg >= 8)
            u8(0x41);
        u8(0x80);
        modrmDisp(7, baseReg, disp);
        u8(0x00);
    }
    void bind(const std::vector<size_t>& list)
    {
        for (size_t f : list) {
            const int32_t rel = static_cast<int32_t>(pos - (f + 4));
            std::memcpy(base + f, &rel, 4);
        }
    }
    void sseMem(uint8_t prefix, uint8_t op2, uint8_t xmm, uint8_t baseReg, uint32_t disp)
    {
        if (prefix) u8(prefix);
        if (baseReg >= 8) u8(0x41);
        bytes({ 0x0F, op2 });
        modrmDisp(xmm, baseReg, disp);
    }
    void movssLoad(uint8_t xmm, uint8_t baseReg, uint32_t disp)  { sseMem(0xF3, 0x10, xmm, baseReg, disp); }
    void movssStore(uint8_t baseReg, uint32_t disp, uint8_t xmm) { sseMem(0xF3, 0x11, xmm, baseReg, disp); }
    void subssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x5C, xmm, baseReg, disp); }
    void addssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x58, xmm, baseReg, disp); }
    void mulssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x59, xmm, baseReg, disp); }
    void comissMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)  { sseMem(0x00, 0x2F, xmm, baseReg, disp); }

    void sseReg(uint8_t prefix, uint8_t op2, uint8_t dst, uint8_t src)
    {
        if (prefix) u8(prefix);
        bytes({ 0x0F, op2, static_cast<uint8_t>(0xC0 | ((dst & 7) << 3) | (src & 7)) });
    }
    void movaps(uint8_t d, uint8_t s) { sseReg(0x00, 0x28, d, s); }
    void mulss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x59, d, s); }
    void addss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x58, d, s); }
    void divss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x5E, d, s); }
    void sqrtss(uint8_t d, uint8_t s) { sseReg(0xF3, 0x51, d, s); }
    void comiss(uint8_t d, uint8_t s) { sseReg(0x00, 0x2F, d, s); }
};

size_t EmitRayArgStub(uint8_t* page, size_t startOff, size_t limitOff,
                      uint32_t origFnOff, uint32_t callCntOff, uint32_t redirCntOff,
                      uint8_t minTupleSize, uint8_t arg0TupleOff, uint8_t arg1TupleOff,
                      bool isDirArg, bool logHbrDiag)
{
    SilentX64Emit e{ page, startOff, limitOff };
    std::vector<size_t> callOrigJumps;
    std::vector<size_t> shortJumps;
    std::vector<size_t> dotJumps;
    std::vector<size_t> doneJumps;

    e.u8(0x53);                                          // push rbx
    e.bytes({ 0x48, 0x83, 0xEC, 0x30 });                 // sub rsp, 0x30
    e.bytes({ 0x31, 0xDB });                             // xor ebx, ebx
    e.leaR10Page0();
    e.lockIncR10(callCntOff);
    e.cmpDwordR10Zero(offsetof(SilentSharedData, armed));
    e.jcc(0x84, callOrigJumps);
    e.cmpDwordR10Zero(offsetof(SilentSharedData, enableRayHook));
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x48, 0x85, 0xD2 });                       // test rdx, rdx
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x48, 0x83, 0x7A, 0x10, minTupleSize });   // cmp qword [rdx+0x10], minTupleSize
    e.jcc(0x82, callOrigJumps);
    e.bytes({ 0x4C, 0x8B, 0x42, arg0TupleOff });         // mov r8, [rdx+arg0]
    e.bytes({ 0x4C, 0x8B, 0x4A, arg1TupleOff });         // mov r9, [rdx+arg1]
    e.bytes({ 0x4D, 0x85, 0xC0 });                       // test r8, r8
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x4D, 0x85, 0xC9 });                       // test r9, r9
    e.jcc(0x84, callOrigJumps);
    e.movR64FromR10(11, offsetof(SilentSharedData, vecType));
    e.bytes({ 0x4D, 0x39, 0x58, 0x08 });                 // cmp [r8+0x08], r11
    e.jcc(0x85, callOrigJumps);
    e.bytes({ 0x4D, 0x39, 0x59, 0x08 });                 // cmp [r9+0x08], r11
    e.jcc(0x85, callOrigJumps);

    e.movssLoad(0, 9, 0x10);
    e.movssLoad(1, 9, 0x14);
    e.movssLoad(2, 9, 0x18);
    if (!isDirArg) {
        e.subssMem(0, 8, 0x10);
        e.subssMem(1, 8, 0x14);
        e.subssMem(2, 8, 0x18);
    }
    e.movaps(3, 0); e.mulss(3, 3);
    e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
    e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
    e.comissMem(3, 10, offsetof(SilentSharedData, minRayLenSq));
    if (logHbrDiag) {
        e.jcc(0x82, shortJumps);
        e.jcc(0x8A, callOrigJumps);
    } else {
        e.jcc(0x82, callOrigJumps);
        e.jcc(0x8A, callOrigJumps);
    }
    e.sqrtss(4, 3);

    e.mulssMem(0, 10, offsetof(SilentSharedData, camFwd) + 0);
    e.mulssMem(1, 10, offsetof(SilentSharedData, camFwd) + 4);
    e.mulssMem(2, 10, offsetof(SilentSharedData, camFwd) + 8);
    e.addss(0, 1); e.addss(0, 2);
    e.movssLoad(1, 10, offsetof(SilentSharedData, minDotHbr));
    e.mulss(1, 4);
    e.comiss(0, 1);
    if (logHbrDiag) {
        e.jcc(0x82, dotJumps);
        e.jcc(0x8A, callOrigJumps);
    } else {
        e.jcc(0x82, callOrigJumps);
        e.jcc(0x8A, callOrigJumps);
    }

    if (logHbrDiag) {
        e.movssLoad(0, 8, 0x10); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 0, 0);
        e.movssLoad(0, 8, 0x14); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 4, 0);
        e.movssLoad(0, 8, 0x18); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 8, 0);
        e.movssStore(10, offsetof(SilentSharedData, lastHbrLen), 4);
    }

    e.movssLoad(0, 10, offsetof(SilentSharedData, target) + 0); e.subssMem(0, 8, 0x10);
    e.movssLoad(1, 10, offsetof(SilentSharedData, target) + 4); e.subssMem(1, 8, 0x14);
    e.movssLoad(2, 10, offsetof(SilentSharedData, target) + 8); e.subssMem(2, 8, 0x18);
    e.movaps(3, 0); e.mulss(3, 3);
    e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
    e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
    e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
    e.jcc(0x86, callOrigJumps);
    e.jcc(0x8A, callOrigJumps);
    e.sqrtss(3, 3);
    e.divss(4, 3);

    e.mulss(0, 4);
    e.mulss(1, 4);
    e.mulss(2, 4);
    if (!isDirArg) {
        e.addssMem(0, 8, 0x10);
        e.addssMem(1, 8, 0x14);
        e.addssMem(2, 8, 0x18);
    }

    e.bytes({ 0x41, 0x8B, 0x41, 0x10, 0x89, 0x44, 0x24, 0x20 });
    e.bytes({ 0x41, 0x8B, 0x41, 0x14, 0x89, 0x44, 0x24, 0x24 });
    e.bytes({ 0x41, 0x8B, 0x41, 0x18, 0x89, 0x44, 0x24, 0x28 });

    e.movssStore(9, 0x10, 0);
    e.movssStore(9, 0x14, 1);
    e.movssStore(9, 0x18, 2);
    e.bytes({ 0x4C, 0x89, 0xCB });                       // mov rbx, r9
    e.lockIncR10(redirCntOff);

    if (logHbrDiag) {
        e.bytes({ 0xEB, 0x00 });
        const size_t jmpPos = e.pos - 1;
        e.bind(shortJumps);
        e.lockIncR10(offsetof(SilentSharedData, hbrShortSkip));
        const size_t jmpShortPos = e.pos;
        e.bytes({ 0xEB, 0x00 });
        e.bind(dotJumps);
        e.lockIncR10(offsetof(SilentSharedData, hbrDotSkip));
        page[jmpPos] = static_cast<uint8_t>(e.pos - (jmpPos + 1));
        page[jmpShortPos + 1] = static_cast<uint8_t>(e.pos - (jmpShortPos + 2));
    }

    e.bind(callOrigJumps);
    e.callR10(origFnOff);
    e.bytes({ 0x48, 0x85, 0xDB });                       // test rbx, rbx
    e.jcc(0x84, doneJumps);
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x20, 0x44, 0x89, 0x43, 0x10 });
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x24, 0x44, 0x89, 0x43, 0x14 });
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x28, 0x44, 0x89, 0x43, 0x18 });

    e.bind(doneJumps);
    e.bytes({ 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 });     // add rsp, 0x30; pop rbx; ret
    return e.pos;
}

SilentStubMap EmitSilentStubs(uint8_t* page, size_t pageSize)
{
    SilentStubMap m{};
    size_t cursor = kSilentStubStartOff;

    // Stub 0: camera.screen_to_world(self [rcx], args [rdx]).
    // Return value is the (p0, dir) tuple. The stub calls the engine first so
    // p0 and the tuple lifetime are real, then only rewrites dir when the
    // engine's own direction is within the cone of the camera forward - that
    // gate is what keeps the redirect off every ray the game casts for
    // anything other than the local view.
    {
        m.s2w = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;

        e.bytes({ 0x48, 0x83, 0xEC, 0x28 });
        e.leaR10Page0();
        e.lockIncR10(offsetof(SilentSharedData, s2wCalls));
        e.callR10(offsetof(SilentSharedData, origS2w));
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xC0 });                   // test rax, rax
        e.jcc(0x84, doneJumps);
        e.cmpDwordR10Zero(offsetof(SilentSharedData, armed));
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x83, 0x78, 0x10, 0x02 });       // cmp qword [rax+0x10], 2
        e.jcc(0x82, doneJumps);
        e.bytes({ 0x48, 0x8B, 0x48, 0x18 });             // mov rcx, [rax+0x18]
        e.bytes({ 0x48, 0x8B, 0x50, 0x20 });             // mov rdx, [rax+0x20]
        e.bytes({ 0x48, 0x85, 0xC9 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xD2 });
        e.jcc(0x84, doneJumps);
        e.movR64FromR10(8, offsetof(SilentSharedData, vecType));
        e.bytes({ 0x4C, 0x39, 0x41, 0x08 });             // cmp [rcx+0x08], r8
        e.jcc(0x85, doneJumps);
        e.bytes({ 0x4C, 0x39, 0x42, 0x08 });             // cmp [rdx+0x08], r8
        e.jcc(0x85, doneJumps);

        e.movssLoad(0, 2, 0x10);
        e.movssLoad(1, 2, 0x14);
        e.movssLoad(2, 2, 0x18);
        e.movaps(3, 0); e.mulss(3, 3);
        e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
        e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
        e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
        e.jcc(0x86, doneJumps);                          // je  (zero direction)
        e.jcc(0x8A, doneJumps);                          // jp  (NaN)
        e.sqrtss(4, 3);

        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 0, 0);
        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 4, 1);
        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 8, 2);
        e.movssLoad(5, 1, 0x10); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 0, 5);
        e.movssLoad(5, 1, 0x14); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 4, 5);
        e.movssLoad(5, 1, 0x18); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 8, 5);

        e.mulssMem(0, 10, offsetof(SilentSharedData, camFwd) + 0);
        e.mulssMem(1, 10, offsetof(SilentSharedData, camFwd) + 4);
        e.mulssMem(2, 10, offsetof(SilentSharedData, camFwd) + 8);
        e.addss(0, 1); e.addss(0, 2);
        e.movssLoad(1, 10, offsetof(SilentSharedData, minDotS2w));
        e.mulss(1, 4);
        e.comiss(0, 1);
        e.jcc(0x82, doneJumps);                          // dot < min*len
        e.jcc(0x8A, doneJumps);

        e.movssLoad(0, 10, offsetof(SilentSharedData, target) + 0); e.subssMem(0, 1, 0x10);
        e.movssLoad(1, 10, offsetof(SilentSharedData, target) + 4); e.subssMem(1, 1, 0x14);
        e.movssLoad(2, 10, offsetof(SilentSharedData, target) + 8); e.subssMem(2, 1, 0x18);
        e.movaps(3, 0); e.mulss(3, 3);
        e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
        e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
        e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
        e.jcc(0x86, doneJumps);
        e.jcc(0x8A, doneJumps);
        e.sqrtss(3, 3);
        e.divss(4, 3);

        e.mulss(0, 4); e.movssStore(2, 0x10, 0);
        e.mulss(1, 4); e.movssStore(2, 0x14, 1);
        e.mulss(2, 4); e.movssStore(2, 0x18, 2);
        e.lockIncR10(offsetof(SilentSharedData, s2wRedirs));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x83, 0xC4, 0x28, 0xC3 });       // add rsp, 0x28; ret
        cursor = e.pos;
    }

    // Every remaining stub shares one body: validate the two math3d.vector
    // arguments, gate on length and on the angle between the ray and the
    // camera forward, then rebuild the endpoint along the camera-to-target
    // line and hand it to the original function. The original result object
    // owns the collision record; the stub restores the caller's endpoint into
    // the argument tuples afterwards so the engine keeps its own state.
    {
        m.hbr = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origHbr),
                                offsetof(SilentSharedData, hbrCalls),
                                offsetof(SilentSharedData, hbrRedirs),
                                2, 0x18, 0x20, false, true);

        m.swp = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origSwp),
                                offsetof(SilentSharedData, swpCalls),
                                offsetof(SilentSharedData, swpRedirs),
                                3, 0x20, 0x28, false, false);

        m.mhbr = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMhbr),
                                offsetof(SilentSharedData, mhbrCalls),
                                offsetof(SilentSharedData, mhbrRedirs),
                                2, 0x18, 0x20, true, false);

        m.mray = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMray),
                                offsetof(SilentSharedData, mrayCalls),
                                offsetof(SilentSharedData, mrayRedirs),
                                2, 0x18, 0x20, true, false);

        m.mrayEx = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMrayEx),
                                offsetof(SilentSharedData, mrayExCalls),
                                offsetof(SilentSharedData, mrayExRedirs),
                                2, 0x18, 0x20, true, false);

        m.pick = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origPick),
                                offsetof(SilentSharedData, pickCalls),
                                offsetof(SilentSharedData, pickRedirs),
                                2, 0x18, 0x20, true, false);
    }

    m.end = static_cast<uint32_t>(cursor);
    m.ok  = (cursor < pageSize) && (m.end > m.pick) && (m.s2w == kSilentStubStartOff);
    return m;
}

struct SilentHookState {
    bool        installed = false;
    uint32_t    patchedMask = 0;
    uint64_t    remotePage = 0;
    uint64_t    boundBase = 0;
    ULONGLONG   lastRetryMs = 0;
    ULONGLONG   lastVerifyMs = 0;
    uint32_t    rngState = 0x9E3779B9u;
    bool        shotRollPass = true;
    bool        prevLmb = false;
    ULONGLONG   lastRollMs = 0;
    ULONGLONG   lastDiagMs = 0;
    bool        prevArmed = false;
    uint32_t    mirroredMask = 0;
    uint32_t    lastS2wCalls = 0;
    SilentStubMap stubs{};
};


SilentHookState g_silentHook{};

bool SilentWriteRaw(uint64_t va, const void* src, size_t len)
{
    if (!g_proc || !g_writeOk || !va)
        return false;
    SIZE_T put = 0;
    if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), src, len, &put))
        return false;
    return put == len;
}

uint32_t SilentNextRand(uint32_t& state)
{
    uint32_t x = state ? state : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

void ResetSilentAimTrack();

void ResetSilentTelemetry()
{
    ResetSilentAimTrack();
    g_silentAimSrc = 0;
    g_silentAimLeadM = 0.0f;
    g_silentLockedValid = false;
    g_silentArmed = false;
    g_silentLockedId = 0;
    g_silentLockedPos[0] = g_silentLockedPos[1] = g_silentLockedPos[2] = 0.0f;
    g_silentLockedConeDeg = 0.0f;
    g_silentLockedDistM = 0.0f;
    g_silentS2wCalls = 0;
    g_silentS2wRedirs = 0;
    g_silentHbrCalls = 0;
    g_silentHbrRedirs = 0;
    g_silentHbrShortSkip = 0;
    g_silentHbrDotSkip = 0;
    g_silentSwpCalls = 0;
    g_silentSwpRedirs = 0;
    g_silentMhbrCalls = 0;
    g_silentMhbrRedirs = 0;
    g_silentMrayCalls = 0;
    g_silentMrayRedirs = 0;
    g_silentMrayExCalls = 0;
    g_silentMrayExRedirs = 0;
    g_silentPickCalls = 0;
    g_silentPickRedirs = 0;
    g_silentLastS2wP0[0] = g_silentLastS2wP0[1] = g_silentLastS2wP0[2] = 0.0f;
    g_silentLastS2wDir[0] = g_silentLastS2wDir[1] = g_silentLastS2wDir[2] = 0.0f;
    g_silentLastHbrStart[0] = g_silentLastHbrStart[1] = g_silentLastHbrStart[2] = 0.0f;
    g_silentLastHbrLen = 0.0f;
}

// Every slot the redirect can own, in the order the emitter lays the stubs
// down. `rva` is the PyMethodDef function cell, `bit` its patch bit, and the
// original RVAs run parallel so a restore never has to guess where a slot
// pointed before we touched it.
struct SilentSlotDesc {
    uint32_t    rva;
    uint32_t    bit;
    const char* name;
};

SilentSlotDesc kSilentSlots[] = {
    { static_cast<uint32_t>(kRvaScreenToWorldMeth), kSilentSlotS2w,    "s2w"    },
    { static_cast<uint32_t>(kRvaHitByRayMeth),      kSilentSlotHbr,    "hbr"    },
    { static_cast<uint32_t>(kRvaSweepTestMeth),     kSilentSlotSwp,    "swp"    },
    { static_cast<uint32_t>(kRvaModelHitByRayMeth), kSilentSlotMhbr,   "mhbr"   },
    { static_cast<uint32_t>(kRvaHitModelsMeth),     kSilentSlotMray,   "mray"   },
    { static_cast<uint32_t>(kRvaHitModelsExMeth),   kSilentSlotMrayEx, "mrayEx" },
    { static_cast<uint32_t>(kRvaPickRayMeth),       kSilentSlotPick,   "pick"   },
};
constexpr int kSilentSlotCount = static_cast<int>(sizeof(kSilentSlots) / sizeof(kSilentSlots[0]));

uint64_t kSilentOrigRvas[kSilentSlotCount] = {
    kRvaScreenToWorldFn,
    kRvaHitByRayFn,
    kRvaSweepTestFn,
    kRvaModelHitByRayFn,
    kRvaHitModelsFn,
    kRvaHitModelsExFn,
    kRvaPickRayFn,
};

uint32_t SilentStubOffsetForBit(uint32_t bit)
{
    switch (bit) {
    case kSilentSlotS2w:    return g_silentHook.stubs.s2w;
    case kSilentSlotHbr:    return g_silentHook.stubs.hbr;
    case kSilentSlotSwp:    return g_silentHook.stubs.swp;
    case kSilentSlotMhbr:   return g_silentHook.stubs.mhbr;
    case kSilentSlotMray:   return g_silentHook.stubs.mray;
    case kSilentSlotMrayEx: return g_silentHook.stubs.mrayEx;
    case kSilentSlotPick:   return g_silentHook.stubs.pick;
    default:                return 0;
    }
}

int SilentPatchedRayCount()
{
    int n = 0;
    for (uint32_t bit = kSilentSlotHbr; bit <= kSilentSlotPick; bit <<= 1)
        if (g_silentHook.patchedMask & bit)
            ++n;
    return n;
}

void SilentFormatHookedStatus(const char* state)
{
    const int rays = SilentPatchedRayCount();
    if (rays == 0)
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w) | %s", state);
    else if (rays == 6)
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w+ray) | %s", state);
    else
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w+%dray) | %s", rays, state);
}

// A stub page is ours when the header carries the magic AND points at itself.
// The self pointer is what separates a live page from a recycled allocation at
// the same address - a magic alone would survive a free/reuse cycle.
bool SilentPageLooksOurs(uint64_t page)
{
    if (!page)
        return false;
    uint64_t magic = 0;
    uint64_t self = 0;
    return Read(page + offsetof(SilentSharedData, magic), magic) &&
           magic == kSilentPageMagic &&
           Read(page + offsetof(SilentSharedData, hookPage), self) &&
           self == page;
}

// A killed overlay leaves its stubs patched into a page nobody owns any more.
// Disarm the page, restore every slot that points inside it, then free it so
// the fresh install has somewhere to live.
bool SilentRestoreStalePage(uint64_t& pageOut)
{
    pageOut = 0;
    if (!g_base || !g_writeOk)
        return false;

    uint64_t cur = 0;
    if (!Read(g_base + kRvaScreenToWorldMeth, cur))
        return false;
    if (cur == g_base + kRvaScreenToWorldFn)
        return false;

    const uint64_t foundPage = cur & ~0xFFFULL;
    if (!SilentPageLooksOurs(foundPage))
        return false;

    const uint32_t zeros[2] = { 0u, 0u };
    SilentWriteRaw(foundPage + offsetof(SilentSharedData, armed), zeros, sizeof(zeros));

    for (int i = 0; i < kSilentSlotCount; ++i) {
        const uint64_t slotVa = g_base + kSilentSlots[i].rva;
        uint64_t v = 0;
        if (!Read(slotVa, v))
            continue;
        if (v < foundPage || v >= foundPage + kSilentPageSize)
            continue;
        const uint64_t orig = g_base + kSilentOrigRvas[i];
        SilentWriteRaw(slotVa, &orig, sizeof(orig));
    }

    Sleep(25);
    VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(foundPage), 0, MEM_RELEASE);
    pageOut = foundPage;
    return true;
}

void UninstallSilentHook()
{
    if (!g_silentHook.installed) {
        ResetSilentTelemetry();
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "idle");
        return;
    }

    const bool targetAlive = g_proc && (WaitForSingleObject(g_proc, 0) != WAIT_OBJECT_0);
    if (targetAlive && g_writeOk && g_silentHook.boundBase && g_silentHook.remotePage) {
        const uint32_t zeros[2] = { 0u, 0u };
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, armed),
                       zeros, sizeof(zeros));

        for (int i = 0; i < kSilentSlotCount; ++i) {
            const uint32_t bit = kSilentSlots[i].bit;
            if (!(g_silentHook.patchedMask & bit))
                continue;
            const uint64_t slotVa = g_silentHook.boundBase + kSilentSlots[i].rva;
            uint64_t cur = 0;
            if (!Read(slotVa, cur))
                continue;
            // Only restore what we still own. A slot the game rewrote after us
            // belongs to the game now, and putting a stale pointer back is how
            // a clean exit turns into a crash on the next cast.
            if (cur != g_silentHook.remotePage + SilentStubOffsetForBit(bit))
                continue;
            const uint64_t orig = g_silentHook.boundBase + kSilentOrigRvas[i];
            SilentWriteRaw(slotVa, &orig, sizeof(orig));
        }

        Sleep(25);
        VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(g_silentHook.remotePage), 0, MEM_RELEASE);
    }

    g_silentHook.installed = false;
    g_silentHook.patchedMask = 0;
    g_silentHook.mirroredMask = 0;
    g_silentHook.remotePage = 0;
    g_silentHook.boundBase = 0;
    g_silentHook.stubs = SilentStubMap{};
    ResetSilentTelemetry();
    std::snprintf(g_silentStatus, sizeof(g_silentStatus), "idle");
}

// Re-asserts or withdraws the ray stubs against the current method table.
// Returns false only when the screen_to_world slot no longer carries our stub:
// the table was rebuilt and the whole page is dead, which needs a reinstall.
// A single ray slot that drifted is not fatal - it is dropped from the mask and
// retried on the next pass, because the engine rebuilds those cells per match.
bool RefreshSilentRayPatches(bool wantRayHook, bool verbose)
{
    bool s2wAlive = false;

    for (int i = 0; i < kSilentSlotCount; ++i) {
        const SilentSlotDesc& d = kSilentSlots[i];
        const bool isFirst = (d.bit == kSilentSlotS2w);
        const bool wantThis = isFirst || wantRayHook;

        uint64_t cur = 0;
        if (!Read(g_base + d.rva, cur))
            continue;

        const uint64_t orig = g_base + kSilentOrigRvas[i];
        const uint64_t stub = g_silentHook.remotePage + SilentStubOffsetForBit(d.bit);

        if (!wantThis) {
            if (cur == stub) {
                if (SilentWriteRaw(g_base + d.rva, &orig, sizeof(orig))) {
                    g_silentHook.patchedMask &= ~d.bit;
                    if (verbose)
                        WriteStatusLog("silent: withdrew %s stub", d.name);
                }
            } else if (g_silentHook.patchedMask & d.bit) {
                g_silentHook.patchedMask &= ~d.bit;
            }
            continue;
        }

        if (cur == stub) {
            g_silentHook.patchedMask |= d.bit;
            if (isFirst)
                s2wAlive = true;
            continue;
        }

        g_silentHook.patchedMask &= ~d.bit;

        if (cur != orig) {
            if (verbose)
                WriteStatusLog("silent: %s slot drift -> 0x%llX", d.name,
                               static_cast<unsigned long long>(cur));
            continue;
        }

        if (SilentWriteRaw(g_base + d.rva, &stub, sizeof(stub))) {
            g_silentHook.patchedMask |= d.bit;
            if (isFirst)
                s2wAlive = true;
            if (verbose)
                WriteStatusLog("silent: repatched %s", d.name);
        }
    }

    // Keep the page's own copy of the mask in step with the host so a stale
    // page read back after a kill still describes what it had patched.
    if (g_silentHook.remotePage && g_silentHook.mirroredMask != g_silentHook.patchedMask) {
        g_silentHook.mirroredMask = g_silentHook.patchedMask;
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, patchedMask),
                       &g_silentHook.mirroredMask, sizeof(g_silentHook.mirroredMask));
    }

    return s2wAlive;
}

bool EnsureSilentHookInstalled(bool wantRayHook)
{
    if (!g_proc || !g_base) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "waiting for process");
        return false;
    }
    if (!g_writeOk) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "no write handle (run elevated)");
        return false;
    }

    if (g_silentHook.installed) {
        if (g_silentHook.boundBase != g_base) {
            UninstallSilentHook();
        } else {
            const ULONGLONG t = GetTickCount64();
            const bool full = (t - g_silentHook.lastVerifyMs >= 2000);
            if (full)
                g_silentHook.lastVerifyMs = t;
            if (RefreshSilentRayPatches(wantRayHook, full))
                return true;
            WriteStatusLog("silent: s2w stub lost (table rebuilt) - reinstalling");
            UninstallSilentHook();
            g_silentHook.lastRetryMs = 0;
        }
    }

    const ULONGLONG nowMs = GetTickCount64();
    if (g_silentHook.lastRetryMs && (nowMs - g_silentHook.lastRetryMs) < 1000)
        return false;
    g_silentHook.lastRetryMs = nowMs;

    const uint64_t base = g_base;
    uint64_t curS2w = 0;
    if (!Read(base + kRvaScreenToWorldMeth, curS2w)) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "slot read failed");
        return false;
    }

    if (curS2w != base + kRvaScreenToWorldFn) {
        uint64_t stalePage = 0;
        if (SilentRestoreStalePage(stalePage)) {
            WriteStatusLog("silent: reclaimed orphaned stub page 0x%llX",
                           static_cast<unsigned long long>(stalePage));
            if (!Read(base + kRvaScreenToWorldMeth, curS2w)) {
                std::snprintf(g_silentStatus, sizeof(g_silentStatus), "slot re-read failed");
                return false;
            }
        }
    }

    if (curS2w != base + kRvaScreenToWorldFn) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus),
                      "s2w slot mismatch (+0x%llX)",
                      static_cast<unsigned long long>(curS2w - base));
        return false;
    }

    // Count the ray cells that still carry the shipped function before
    // touching anything. A mismatch here is a game update; the install goes
    // ahead on s2w and simply skips the cells it does not recognise.
    int rayReady = 0;
    for (int i = 1; i < kSilentSlotCount; ++i) {
        uint64_t v = 0;
        if (Read(base + kSilentSlots[i].rva, v) && v == base + kSilentOrigRvas[i])
            ++rayReady;
    }

    void* remote = VirtualAllocEx(g_proc, nullptr, kSilentPageSize,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "alloc failed (%lu)", GetLastError());
        return false;
    }

    uint8_t page[kSilentPageSize];
    std::memset(page, 0xCC, sizeof(page));

    const uint64_t remoteVa = reinterpret_cast<uint64_t>(remote);

    SilentSharedData sh{};
    sh.origS2w       = base + kRvaScreenToWorldFn;
    sh.origHbr       = base + kRvaHitByRayFn;
    sh.origSwp       = base + kRvaSweepTestFn;
    sh.origMhbr      = base + kRvaModelHitByRayFn;
    sh.origMray      = base + kRvaHitModelsFn;
    sh.origMrayEx    = base + kRvaHitModelsExFn;
    sh.origPick      = base + kRvaPickRayFn;
    sh.hookPage      = remoteVa;
    sh.patchedMask   = 0;
    sh.vecType       = base + kRvaMath3dVecType;
    sh.armed         = 0;
    sh.enableRayHook = wantRayHook ? 1u : 0u;
    sh.minDotS2w     = 0.85f;
    sh.camFwd[2]     = 1.0f;
    // Placeholders only: UpdateSilentAim writes the live gates before the
    // first publish, and armed stays 0 until then. Kept in step with the
    // frame-update values so the page never carries a gate the code dropped.
    sh.minDotHbr     = 0.93f;
    sh.minRayLenSq   = 225.0f;
    sh.epsSq         = 1.0e-4f;
    sh.magic         = kSilentPageMagic;
    std::memcpy(page, &sh, sizeof(sh));

    g_silentHook.stubs = EmitSilentStubs(page, sizeof(page));
    if (!g_silentHook.stubs.ok) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "stub overflow (%u/%u)",
                      g_silentHook.stubs.end, static_cast<unsigned>(kSilentPageSize));
        WriteStatusLog("silent: stub emit overflow end=%u page=%u",
                       g_silentHook.stubs.end, static_cast<unsigned>(kSilentPageSize));
        return false;
    }

    if (!SilentWriteRaw(remoteVa, page, sizeof(page))) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "stub write failed");
        return false;
    }
    FlushInstructionCache(g_proc, remote, sizeof(page));

    g_silentHook.remotePage   = remoteVa;
    g_silentHook.boundBase    = base;
    g_silentHook.patchedMask  = 0;
    g_silentHook.mirroredMask = 0;
    g_silentHook.installed    = false;

    const uint64_t stubS2w = remoteVa + g_silentHook.stubs.s2w;
    if (!SilentWriteRaw(base + kRvaScreenToWorldMeth, &stubS2w, sizeof(stubS2w))) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        g_silentHook.remotePage = 0;
        g_silentHook.boundBase = 0;
        g_silentHook.stubs = SilentStubMap{};
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "s2w patch failed");
        return false;
    }
    g_silentHook.patchedMask = kSilentSlotS2w;
    g_silentHook.installed   = true;
    g_silentHook.lastVerifyMs = GetTickCount64();
    g_silentHook.lastS2wCalls = 0;

    RefreshSilentRayPatches(wantRayHook, false);

    WriteStatusLog("silent: installed page=0x%llX stubs=0x%X..0x%X mask=0x%X rayReady=%d",
                   static_cast<unsigned long long>(remoteVa),
                   g_silentHook.stubs.s2w, g_silentHook.stubs.end,
                   g_silentHook.patchedMask, rayReady);
    SilentFormatHookedStatus("standby");
    return true;
}

void DisarmSilentAim(const Settings& s)
{
    if (!s.silentAim) {
        UninstallSilentHook();
        return;
    }
    g_silentLockedValid = false;
    g_silentArmed = false;
    if (g_silentHook.installed && g_silentHook.remotePage) {
        const uint32_t zero = 0u;
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, armed),
                       &zero, sizeof(zero));
        SilentFormatHookedStatus("standby");
    }
}

void ShutdownSilentAim()
{
    UninstallSilentHook();
}

// ---------------------------------------------------------------------------
// Silent-aim target resolution and tracking
//
// Selection used to borrow the aimbot's resolver, and that resolver has one
// road for a body whose rig was not bound this frame: FindEntitySkeleton(),
// which returns the nearest rig in the scene and never asks which entity it
// belongs to. Inside a group of players, or on any frame where one rig dropped
// and the 100 ms pose hold took over, the published point could land on a
// neighbour's head while the lock id still named the chosen enemy. The same
// resolver also discarded the entity's own held pose, which the rig pass
// translates by live pawn displacement and is therefore the freshest data that
// exists for that body on that frame.
//
// The resolver below only ever reads a rig it was handed: this entity's bound
// rig, else this entity's own pose, else a posture point on its own pawn. The
// target identity cannot move to a neighbour.
// ---------------------------------------------------------------------------

enum class SilentAimSrc : uint8_t { Body = 0, Pose = 1, Rig = 2 };

bool ResolveSilentAimPoint(const Entity& e, const Settings& s,
                           float out[3], SilentAimSrc& src)
{
    // 1. The exact rig this entity was bound to this frame, read from the live
    //    animation palette rather than from the frame-bound pose snapshot.
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        bool collapsed = false;
        if (ReadAimBoneWorldPos(g_frameSkeletons[static_cast<size_t>(e.skelIndex)],
                                s.aimBone, s.aimCrownOffset, out, collapsed,
                                s.aimSkipDowned)) {
            src = SilentAimSrc::Rig;
            return true;
        }
        // A collapsed corpse is not a target. Any other failed bone read falls
        // through to the pose, which is the same body one step less exact.
        if (collapsed)
            return false;
    }

    // 2. This entity's own pose: a held rig translated by live pawn movement,
    //    or the seated placeholder. Never another entity's bones.
    if (e.hasPose && e.pose.hasHead) {
        const LiveSkeletonPose& p = e.pose;
        if (s.aimBone == 4 && p.hasPelvis) {
            std::memcpy(out, p.pelvisPos, sizeof(p.pelvisPos));
        } else if (s.aimBone == 3 && p.hasPelvis) {
            out[0] = (p.headPos[0] + p.pelvisPos[0]) * 0.5f;
            out[1] = (p.headPos[1] + p.pelvisPos[1]) * 0.5f;
            out[2] = (p.headPos[2] + p.pelvisPos[2]) * 0.5f;
        } else if (s.aimBone == 0 && p.hasHeadTop) {
            out[0] = (p.headPos[0] + p.headTop[0]) * 0.5f;
            out[1] = (p.headPos[1] + p.headTop[1]) * 0.5f;
            out[2] = (p.headPos[2] + p.headTop[2]) * 0.5f;
        } else {
            std::memcpy(out, p.headPos, sizeof(p.headPos));
        }
        src = SilentAimSrc::Pose;
        return true;
    }

    // 3. Beyond rig streaming: posture-scaled point on the pawn itself. Same
    //    fractions the aimbot uses, so switching between the two features never
    //    moves the point by more than the rig it did not have.
    const float h = EffectiveBodyHeight(e, s);
    float frac = 0.96f;
    if (s.aimBone == 0)      frac = (std::max)(0.94f, s.aimHead);
    else if (s.aimBone == 1) frac = 0.91f;
    else if (s.aimBone == 2) frac = 0.83f;
    else if (s.aimBone == 3) frac = 0.70f;
    else if (s.aimBone == 4) frac = 0.52f;
    if (e.bodyHeight > 0.5f && e.bodyHeight < 10.0f)
        frac = (std::min)(frac, 0.75f);
    out[0] = e.pos[0];
    out[1] = e.pos[1] + s.boxOffset + h * frac;
    out[2] = e.pos[2];
    src = SilentAimSrc::Body;
    return true;
}

// One-entry tracker for the target that actually gets published. The ESP gait
// tracker smooths velocity with k = 0.35 because a box that snaps on every
// direction change looks wrong; silent aim needs the opposite. Three frames of
// EMA on a 6 m/s run is a lead pointing where the enemy was heading, and at
// 300 m with an 800 m/s round the flight lead alone is 2.25 m - a body width of
// miss every time he plants and turns.
struct SilentAimTrack {
    uint32_t id = 0;
    float    pos[3]{};
    double   sec = 0.0;
    bool     primed = false;
};
SilentAimTrack g_silentAimTrack;

void ResetSilentAimTrack()
{
    g_silentAimTrack = SilentAimTrack{};
}

bool SilentAimVelocity(uint32_t id, const float pos[3], float vel[3], float& dtOut)
{
    vel[0] = vel[1] = vel[2] = 0.0f;
    dtOut = 0.0f;
    if (id == 0)
        return false;

    const double now = NowSeconds();
    if (g_silentAimTrack.id != id || !g_silentAimTrack.primed) {
        g_silentAimTrack.id = id;
        std::memcpy(g_silentAimTrack.pos, pos, sizeof(g_silentAimTrack.pos));
        g_silentAimTrack.sec = now;
        g_silentAimTrack.primed = true;
        return false;
    }

    const double dt = now - g_silentAimTrack.sec;
    const float dx = pos[0] - g_silentAimTrack.pos[0];
    const float dy = pos[1] - g_silentAimTrack.pos[1];
    const float dz = pos[2] - g_silentAimTrack.pos[2];
    if (dt < 0.0005 || dt > 0.25) {
        std::memcpy(g_silentAimTrack.pos, pos, sizeof(g_silentAimTrack.pos));
        g_silentAimTrack.sec = now;
        return false;
    }
    std::memcpy(g_silentAimTrack.pos, pos, sizeof(g_silentAimTrack.pos));
    g_silentAimTrack.sec = now;

    // Respawn, a rig rebind and a streaming settle all arrive as a jump no
    // player can run. Reading one as velocity throws the lead off the map.
    if (dx * dx + dy * dy + dz * dz > 160000.0f)   // 400 units = 40 m
        return false;

    const float inv = static_cast<float>(1.0 / dt);
    vel[0] = dx * inv;
    vel[1] = dy * inv;
    vel[2] = dz * inv;
    dtOut = static_cast<float>(dt);
    return true;
}

// Lead the published point by the target's own exact velocity. Two terms, both
// measured rather than configured:
//
//   publish gap  the point was sampled from the game's last tick; the engine
//                casts the redirected ray inside its next one. Extrapolate that
//                interval, capped at 30 ms, so the ray meets the body where it
//                is at cast time instead of where it was at sample time.
//   flight time  the same two-step intercept the shared predictor uses, but on
//                an unsmoothed velocity so a direction change leads correctly.
//
// Horizontal only. A vertical lead on a slope, a ladder or a jump reads a real
// vertical velocity, and the shared predictor already refuses that term for the
// same reason - the live bone matrices carry vertical motion on their own.
void ApplySilentAimLead(const Camera& cam, const Settings& s,
                        const Entity& e, float pos[3])
{
    float vel[3]{};
    float dt = 0.0f;
    if (!SilentAimVelocity(e.id, e.pos, vel, dt))
        return;

    const float horizSpeed = std::hypot(vel[0], vel[2]);
    // Idle jitter is not travel: below 1.5 units/s the point stays put, which
    // is what keeps a stationary target rock steady under the crosshair.
    if (horizSpeed < 1.5f || horizSpeed > 500.0f)
        return;

    const float gap = (std::min)(0.030f, dt);
    pos[0] += vel[0] * gap;
    pos[2] += vel[2] * gap;

    if (!s.silentAimPredict || s.aimProjSpeed <= 1.0f)
        return;

    const float dx = pos[0] - cam.eye[0];
    const float dy = pos[1] - cam.eye[1];
    const float dz = pos[2] - cam.eye[2];
    float travel = (std::min)(0.50f, std::sqrt(dx * dx + dy * dy + dz * dz) / s.aimProjSpeed);
    const float px1 = dx + vel[0] * travel;
    const float pz1 = dz + vel[2] * travel;
    travel = (std::min)(0.50f, std::sqrt(px1 * px1 + dy * dy + pz1 * pz1) / s.aimProjSpeed);
    pos[0] += vel[0] * travel;
    pos[2] += vel[2] * travel;
}

void UpdateSilentAim(const Camera& cam, const EntityList& entities, const Settings& s)
{
    if (!s.silentAim) {
        UninstallSilentHook();
        g_silentHookMask = 0;
        g_silentDotS2w = -1.0f;
        if (g_silentAimTrack.primed)
            ResetSilentAimTrack();
        return;
    }

    if (g_silentReinstallRequest) {
        g_silentReinstallRequest = false;
        WriteStatusLog("silent: reinstall requested from panel");
        UninstallSilentHook();
        g_silentHook.lastRetryMs = 0;
    }

    if (!EnsureSilentHookInstalled(s.silentAimRayHook)) {
        g_silentHookMask = 0;
        g_silentLockedValid = false;
        g_silentArmed = false;
        return;
    }
    g_silentHookMask = g_silentHook.patchedMask;

    // Telemetry: one read of the whole counter block so the panel and the
    // status log show real numbers even when the hook is installed but has
    // never fired. A failed read leaves the last good snapshot in place - a
    // transient RPM miss is not evidence the hook died.
    SilentTelemetry tel{};
    if (ReadMem(g_silentHook.remotePage + offsetof(SilentSharedData, s2wCalls),
                &tel, sizeof(tel))) {
        g_silentS2wCalls     = tel.s2wCalls;
        g_silentS2wRedirs    = tel.s2wRedirs;
        g_silentHbrCalls     = tel.hbrCalls;
        g_silentHbrRedirs    = tel.hbrRedirs;
        g_silentHbrShortSkip = tel.hbrShortSkip;
        g_silentHbrDotSkip   = tel.hbrDotSkip;
        g_silentSwpCalls     = tel.swpCalls;
        g_silentSwpRedirs    = tel.swpRedirs;
        g_silentMhbrCalls    = tel.mhbrCalls;
        g_silentMhbrRedirs   = tel.mhbrRedirs;
        g_silentMrayCalls    = tel.mrayCalls;
        g_silentMrayRedirs   = tel.mrayRedirs;
        g_silentMrayExCalls  = tel.mrayExCalls;
        g_silentMrayExRedirs = tel.mrayExRedirs;
        g_silentPickCalls    = tel.pickCalls;
        g_silentPickRedirs   = tel.pickRedirs;
        std::memcpy(g_silentLastS2wP0, tel.lastS2wP0, sizeof(g_silentLastS2wP0));
        std::memcpy(g_silentLastS2wDir, tel.lastS2wDir, sizeof(g_silentLastS2wDir));
        std::memcpy(g_silentLastHbrStart, tel.lastHbrStart, sizeof(g_silentLastHbrStart));
        g_silentLastHbrLen   = tel.lastHbrLen;
    }

    if (!cam.valid || g_menuOpen) {
        DisarmSilentAim(s);
        return;
    }

    const float fLen = std::sqrt(cam.basis[6] * cam.basis[6] +
                                 cam.basis[7] * cam.basis[7] +
                                 cam.basis[8] * cam.basis[8]);
    if (fLen < 1.0e-5f) {
        DisarmSilentAim(s);
        return;
    }
    const float fx = cam.basis[6] / fLen;
    const float fy = cam.basis[7] / fLen;
    const float fz = cam.basis[8] / fLen;

    // Angle between the engine's last screen ray and the camera forward. This
    // is the number that decides whether the redirect gate can ever open: the
    // stub only rewrites a direction that already points where the camera
    // looks, so a dot well below `minDotS2w` means every call is passing the
    // game's own geometry and nothing of ours.
    {
        const float dl = std::sqrt(g_silentLastS2wDir[0] * g_silentLastS2wDir[0] +
                                   g_silentLastS2wDir[1] * g_silentLastS2wDir[1] +
                                   g_silentLastS2wDir[2] * g_silentLastS2wDir[2]);
        g_silentDotS2w = (dl > 1.0e-6f)
            ? (g_silentLastS2wDir[0] * fx +
               g_silentLastS2wDir[1] * fy +
               g_silentLastS2wDir[2] * fz) / dl
            : -1.0f;
    }

    Settings probeSet = s;
    probeSet.aimBone = s.silentAimBone;
    probeSet.aimHitscan = !s.silentAimPredict;
    // Silent aim selects purely by geometry: the target has to be inside the
    // cone, nothing else. Inheriting the aimbot's visibility check meant a
    // target behind smoke, a fence line, or an unstreamed rig was dropped from
    // the candidate set even though the shot would have landed, so the
    // occlusion gate is switched off for this path only. The aimbot keeps its
    // own setting untouched.
    probeSet.aimVisCheck = false;
    // Silent aim gets its own range budget. Using the aimbot's slider meant a
    // silent FOV that looked wider than the aimbot could ever reach, and moving
    // the aimbot range silently changed this feature's behaviour.
    probeSet.aimMaxDistance = s.silentAimMaxDist;

    const float fovLimitDeg = EffectiveSilentFovDeg(cam, s);
    constexpr float kAngleTieDeg    = 0.15f;
    constexpr float kStickMarginDeg = 0.75f;

    bool     found = false;
    uint32_t bestId = 0;
    float    bestConeDeg = fovLimitDeg;
    float    bestDist = 1.0e9f;
    float    bestPos[3]{};
    const Entity* bestEnt = nullptr;
    SilentAimSrc  bestSrc = SilentAimSrc::Body;

    const uint32_t prevLockId = g_silentLockedId;
    bool     stickyFound = false;
    float    stickyConeDeg = 0.0f;
    float    stickyDist = 1.0e9f;
    float    stickyPos[3]{};
    const Entity* stickyEnt = nullptr;
    SilentAimSrc  stickySrc = SilentAimSrc::Body;

    for (const auto& e : entities.items) {
        if (!IsAimCandidate(e, probeSet))
            continue;

        // Cheap rejection before the bone resolve. The full path costs a rig
        // lookup and a prediction step per candidate, and a body that cannot
        // touch the cone cannot become the target whatever bone is picked. The
        // body is approximated by a sphere at its centre with three quarters of
        // its height as radius, which covers the capsule plus the crown
        // overshoot, so a candidate the exact test would keep is never dropped.
        {
            const float preBodyH = EffectiveBodyHeight(e, probeSet);
            const float ctr[3] = { e.pos[0],
                                   e.pos[1] + s.boxOffset + preBodyH * 0.5f,
                                   e.pos[2] };
            float preYaw = 0.0f, prePitch = 0.0f, preCone = 0.0f;
            if (ComputeAimAngleDelta(cam, ctr, preYaw, prePitch, preCone)) {
                const float ddx = e.pos[0] - cam.eye[0];
                const float ddy = e.pos[1] - cam.eye[1];
                const float ddz = e.pos[2] - cam.eye[2];
                const float dLen = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
                const float halfDeg = std::atan2(preBodyH * 0.75f + 0.5f,
                                                 (std::max)(1.0f, dLen)) * kRadToDeg;
                if (preCone - halfDeg > fovLimitDeg)
                    continue;
            }
        }

        // Identity-locked resolve: this entity's bound rig, else this entity's
        // own pose, else the posture point on this entity's own pawn. The shared
        // resolver's nearest-rig fallback is what let the published point slide
        // onto a neighbour's body on a frame where one rig dropped, so silent
        // aim does not use that resolver at all.
        float aimPt[3]{};
        SilentAimSrc aimSrc = SilentAimSrc::Body;
        if (!ResolveSilentAimPoint(e, probeSet, aimPt, aimSrc))
            continue;

        float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
        bool haveCone = ComputeAimAngleDelta(cam, aimPt, dYaw, dPitch, coneDeg);

        // Body-in-FOV acceptance. The aim bone can sit outside the cone while
        // the body is still inside it - crown lock on a crouched target, pelvis
        // lock on someone standing at the edge of the ring. Test the feet and
        // the head as well and keep the smallest angle, so any part of the body
        // inside the cone is enough to detect. The redirect itself still aims
        // at the selected bone.
        if (s.silentAimBodyCone) {
            const float bodyH = EffectiveBodyHeight(e, probeSet);
            const float probes[2][3] = {
                { e.pos[0], e.pos[1] + s.boxOffset,           e.pos[2] },
                { e.pos[0], e.pos[1] + s.boxOffset + bodyH,   e.pos[2] }
            };
            for (int pi = 0; pi < 2; ++pi) {
                float pYaw = 0.0f, pPitch = 0.0f, pCone = 0.0f;
                if (!ComputeAimAngleDelta(cam, probes[pi], pYaw, pPitch, pCone))
                    continue;
                if (haveCone && pCone >= coneDeg)
                    continue;
                coneDeg = pCone;
                dYaw = pYaw;
                dPitch = pPitch;
                haveCone = true;
            }
        }
        if (!haveCone || coneDeg > fovLimitDeg)
            continue;

        if (s.silentAimLockStick && prevLockId && e.id == prevLockId) {
            stickyFound = true;
            stickyConeDeg = coneDeg;
            stickyDist = e.distance;
            stickyPos[0] = aimPt[0];
            stickyPos[1] = aimPt[1];
            stickyPos[2] = aimPt[2];
            stickyEnt = &e;
            stickySrc = aimSrc;
        }

        bool better = !found;
        if (found) {
            if (coneDeg + kAngleTieDeg < bestConeDeg)
                better = true;
            else if (std::fabs(coneDeg - bestConeDeg) <= kAngleTieDeg && e.distance < bestDist)
                better = true;
        }
        if (better) {
            found = true;
            bestId = e.id;
            bestConeDeg = coneDeg;
            bestDist = e.distance;
            bestPos[0] = aimPt[0];
            bestPos[1] = aimPt[1];
            bestPos[2] = aimPt[2];
            bestEnt = &e;
            bestSrc = aimSrc;
        }
    }

    // Sticky lock: the nearest-to-crosshair target wins by default, which
    // flip-flops between two people standing shoulder to shoulder while the
    // crosshair sits between them. Keep the current target unless a challenger
    // is better by a clear margin.
    if (found && stickyFound && bestId != prevLockId &&
        stickyConeDeg <= bestConeDeg + kStickMarginDeg) {
        bestId = prevLockId;
        bestConeDeg = stickyConeDeg;
        bestDist = stickyDist;
        bestPos[0] = stickyPos[0];
        bestPos[1] = stickyPos[1];
        bestPos[2] = stickyPos[2];
        bestEnt = stickyEnt;
        bestSrc = stickySrc;
    }

    g_silentLockedValid = found;
    if (found) {
        // Lead applied once, after selection. Ranking stays on measured
        // positions; only the published point - the one the stub rewrites rays
        // onto, and the one the on-screen marker draws - is extrapolated. That
        // is why the marker and the redirect can never disagree.
        if (bestEnt) {
            const float preX = bestPos[0];
            const float preZ = bestPos[2];
            ApplySilentAimLead(cam, s, *bestEnt, bestPos);
            const float lx = bestPos[0] - preX;
            const float lz = bestPos[2] - preZ;
            g_silentAimLeadM = std::sqrt(lx * lx + lz * lz) * 0.1f;
            // The cone is reported and gated on the point that is actually
            // published, not on the pre-lead sample.
            float lYaw = 0.0f, lPitch = 0.0f, lCone = 0.0f;
            if (ComputeAimAngleDelta(cam, bestPos, lYaw, lPitch, lCone))
                bestConeDeg = lCone;
        } else {
            g_silentAimLeadM = 0.0f;
        }
        g_silentAimSrc = static_cast<uint8_t>(bestSrc);
        g_silentLockedId = bestId;
        g_silentLockedPos[0] = bestPos[0];
        g_silentLockedPos[1] = bestPos[1];
        g_silentLockedPos[2] = bestPos[2];
        g_silentLockedConeDeg = bestConeDeg;
        const float dx = bestPos[0] - cam.eye[0];
        const float dy = bestPos[1] - cam.eye[1];
        const float dz = bestPos[2] - cam.eye[2];
        g_silentLockedDistM = std::sqrt(dx * dx + dy * dy + dz * dz) * 0.1f;
    } else {
        g_silentLockedId = 0;
        g_silentLockedConeDeg = 0.0f;
        g_silentLockedDistM = 0.0f;
        g_silentAimSrc = 0;
        g_silentAimLeadM = 0.0f;
    }

    const bool hasSilentBind = (s.silentAimKey != 0);
    const int silentVk = hasSilentBind ? s.silentAimKey : VK_LBUTTON;
    const bool lmbDown = (GetAsyncKeyState(silentVk) & 0x8000) != 0;
    const bool lmbEdge = lmbDown && !g_silentHook.prevLmb;
    g_silentHook.prevLmb = lmbDown;

    const ULONGLONG nowMs = GetTickCount64();
    const bool s2wTicked = (g_silentS2wCalls != g_silentHook.lastS2wCalls);
    g_silentHook.lastS2wCalls = g_silentS2wCalls;

    const int chance = (std::max)(10, (std::min)(100, s.silentAimHitChance));
    if (chance >= 100) {
        g_silentHook.shotRollPass = true;
    } else if (lmbEdge || (lmbDown && (s2wTicked || (nowMs - g_silentHook.lastRollMs >= 100)))) {
        g_silentHook.lastRollMs = nowMs;
        g_silentHook.shotRollPass = (SilentNextRand(g_silentHook.rngState) % 100u) < static_cast<uint32_t>(chance);
    }

    const bool requireSilentKey = s.silentAimLmbOnly && hasSilentBind;
    const bool wantArmed = found && (!requireSilentKey || lmbDown) && g_silentHook.shotRollPass;
    g_silentArmed = wantArmed;

    if (wantArmed != g_silentHook.prevArmed) {
        g_silentHook.prevArmed = wantArmed;
        WriteStatusLog("silent: %s lock=#%u cone=%.2fdeg dist=%.1fm",
                       wantArmed ? "ARM" : "disarm", g_silentLockedId,
                       static_cast<double>(g_silentLockedConeDeg),
                       static_cast<double>(g_silentLockedDistM));
    }

    SilentFrameUpdate upd{};
    upd.armed         = 0u;                  // published on its own, after the fields land
    upd.enableRayHook = (s.silentAimRayHook && SilentPatchedRayCount() > 0) ? 1u : 0u;
    upd.target[0]     = bestPos[0];
    upd.target[1]     = bestPos[1];
    upd.target[2]     = bestPos[2];
    upd.minDotS2w     = (std::max)(0.20f, (std::min)(0.995f, s.silentAimMinDot));
    upd.camFwd[0]     = fx;
    upd.camFwd[1]     = fy;
    upd.camFwd[2]     = fz;
    // Ray-hook angle gate. A fixed 0.55 meant anything up to 56 deg off the
    // view axis was fair game, so engine rays that are not the player's shot -
    // line-of-sight checks, physics probes, other actors' casts - were being
    // bent onto the target whenever one happened to be locked. Tie the gate to
    // the cone that actually selected the target, plus room for muzzle
    // parallax, so only rays along the aim line are rewritten.
    {
        const float gateDeg = (std::max)(10.0f, bestConeDeg) + 14.0f;
        const float gateCos = std::cos(gateDeg * kDegToRad);
        upd.minDotHbr = (std::max)(0.82f, (std::min)(0.97f, gateCos));
    }
    // Short-ray floor. The old value was 10000 (100 units, ten metres) and it
    // refused every ray shorter than that, which is every point-blank shot: the
    // shot ray itself never reached the redirect and silent aim did nothing at
    // close range. 225 is 15 units (1.5 m) - shorter than the weapon's own
    // reach, so nothing that could be a bullet is discarded. Rays that are
    // short and also off the aim axis still die on the angle gate above.
    upd.minRayLenSq   = 225.0f;
    // Two writes, armed last. The first lands the whole frame block with
    // armed == 0, so a stub that samples between the two writes redirects
    // nothing for one call instead of reading half of this frame and half of
    // the last.
    const uint64_t page = g_silentHook.remotePage;
    SilentWriteRaw(page + offsetof(SilentSharedData, armed), &upd, sizeof(upd));
    if (wantArmed) {
        const uint32_t one = 1u;
        SilentWriteRaw(page + offsetof(SilentSharedData, armed), &one, sizeof(one));
    }

    // 1 Hz diagnostic line. The s2w dot is the measured angle between the
    // engine's own screen ray and the camera forward: near 1.0 means the
    // length gate and the cone gate both pass, and a redirect counter that
    // stays at zero with a dot near 1.0 is the sign the target itself is
    // behind the near plane.
    if (nowMs - g_silentHook.lastDiagMs >= 1000) {
        g_silentHook.lastDiagMs = nowMs;
        WriteStatusLog("silent: mask=0x%X s2w=%u/%u hbr=%u/%u skip(s=%u d=%u) mdl=%u/%u dotS2w=%.3f arm=%d lock=#%u %.2fdeg %.1fm src=%c lead=%.2fm",
                       g_silentHook.patchedMask,
                       g_silentS2wCalls, g_silentS2wRedirs,
                       g_silentHbrCalls, g_silentHbrRedirs,
                       g_silentHbrShortSkip, g_silentHbrDotSkip,
                       g_silentMhbrCalls + g_silentMrayCalls + g_silentMrayExCalls + g_silentPickCalls,
                       g_silentMhbrRedirs + g_silentMrayRedirs + g_silentMrayExRedirs + g_silentPickRedirs,
                       static_cast<double>(g_silentDotS2w), wantArmed ? 1 : 0,
                       g_silentLockedId,
                       static_cast<double>(g_silentLockedConeDeg),
                       static_cast<double>(g_silentLockedDistM),
                       g_silentAimSrc > 2 ? '?' : "BPR"[g_silentAimSrc],
                       static_cast<double>(g_silentAimLeadM));
    }

    SilentFormatHookedStatus(wantArmed ? "armed" : (found ? "locked" : "standby"));
}

void RunPendingScreenshot(Overlay& ov, bool restoreMenu);

// ---------------------------------------------------------------------------
// Force down
//
// A dive in this engine is an input, not a field. v1 proved it: writing +0x48 /
// +0x88 and the camera basis moved the view for one look tick, because the
// engine's mouse controller owns those floats and rewrites them from its own
// input state every frame - and the movement code that decides fall rate reads
// what that controller produced, not what landed in memory behind its back. So
// this build writes nothing. It injects the counts a real dive is made of,
// reads the resulting pitch back off the camera basis, and closes the loop.
//
// Sensitivity is never assumed. A wrong gain only slows the approach - the step
// is capped at 90% of the remaining error, the aim path's zero-overshoot rule -
// and a fully inverted Y is caught on evidence: three consecutive frames that
// moved the wrong way flip the sign once, log it, and carry on. It never sits
// there diving at the sky.
//
// W goes down with it. Descent rate on this jump is the look axis plus forward,
// and a dive with no forward is half the input. Under canopy (phase 3) the
// glide owns descent and neither input does anything, so it is reported instead
// of sent. Every exit - disarm, phase change, focus loss, teardown - releases W
// before it stops.
// ---------------------------------------------------------------------------
constexpr int kFastDropForwardVk   = 0x57;  // W
constexpr int kFastDropForwardScan = 0x11;  // same key, set-1 scancode
constexpr float kFastDropDeadZoneDeg = 1.0f;

// ---------------------------------------------------------------------------
// Character physics controller dispatch (NeoX collision.character)
// ---------------------------------------------------------------------------

struct FastDropSharedData {
    uint64_t origSetWalkDir;      // +0x00
    uint64_t origSetFallSpeed;    // +0x08
    uint64_t origSetGravity;      // +0x10
    uint64_t origSetVertVel;      // +0x18
    uint64_t hookPage;            // +0x20
    uint64_t magic;               // +0x28
    uint64_t charTypePtrAddr;     // +0x30
    uint32_t patchedMask;         // +0x38
    uint32_t reserved0;           // +0x3C

    // Frame update block (+0x40 .. +0x67, 40 bytes)
    uint32_t armed;               // +0x40
    uint32_t allowLocalPosCheck;  // +0x44
    float    speedMult;           // +0x48
    float    minBoostFall;        // +0x4C
    float    localPos[3];         // +0x50
    float    localMaxDistSq;      // +0x5C
    float    minNegVel;           // +0x60
    float    minPosFall;          // +0x64

    // Tracked character state (+0x68 .. +0x87, 32 bytes)
    uint64_t trackedChar;         // +0x68
    uint32_t overrideApplied;     // +0x70
    uint32_t hasSavedFall;        // +0x74
    uint32_t hasSavedGrav;        // +0x78
    float    savedFallSpeed;      // +0x7C
    float    savedGravity;        // +0x80
    uint32_t reserved1;           // +0x84

    // Telemetry block (+0x88 .. +0xDF, 88 bytes)
    uint32_t walkCalls;           // +0x88
    uint32_t walkMods;            // +0x8C
    uint32_t fallCalls;           // +0x90
    uint32_t fallMods;            // +0x94
    uint32_t gravCalls;           // +0x98
    uint32_t gravMods;            // +0x9C
    uint32_t vvelCalls;           // +0xA0
    uint32_t vvelMods;            // +0xA4
    uint32_t restores;            // +0xA8
    uint32_t lastOnGround;        // +0xAC
    float    lastOrigWalkY;       // +0xB0
    float    lastOrigFall;        // +0xB4
    float    lastOrigGrav;        // +0xB8
    float    lastOrigVVel;        // +0xBC
    float    lastAppliedFall;     // +0xC0
    float    lastAppliedGrav;     // +0xC4
    float    lastAppliedVVel;     // +0xC8
    float    lastAppliedWalkY;    // +0xCC
    float    lastCharPos[3];      // +0xD0
    uint32_t distSkips;           // +0xDC

    // Independent Fast Speed extension (+0xE0 .. +0x1B7)
    uint64_t origSetVelInt;       // +0xE0  Character.setVelocityForTimeInterval
    uint32_t moveSpeedArmed;      // +0xE8  1 = scale horizontal X/Z, 0 = passthrough
    float    moveSpeedMult;       // +0xEC  horizontal speed multiplier (0.25 .. 5.0)
    float    moveSpeedMinSq;      // +0xF0  1e-4f idle threshold
    uint32_t moveSpeedNoFall;     // +0xF4  1 = suppress fall callback & zero landing impact
    uint32_t moveSpeedApplied;    // +0xF8  1 if trackedChar currently holds scaled walk X/Z
    uint32_t hasSavedWalk;        // +0xFC  1 if savedWalkX/Z valid
    float    savedWalkX;          // +0x100 unscaled Character+0x13C
    float    savedWalkZ;          // +0x104 unscaled Character+0x144
    float    lastAppliedWalkX;    // +0x108
    float    lastAppliedWalkZ;    // +0x10C
    uint32_t moveSpeedCalls;      // +0x110
    uint32_t moveSpeedMods;       // +0x114
    uint32_t velIntCalls;         // +0x118
    uint32_t moveSpeedRestores;   // +0x11C
    float    lastOrigWalkX;       // +0x120
    float    lastOrigWalkZ;       // +0x124
    float    lastAppliedSpdX;     // +0x128
    float    lastAppliedSpdZ;     // +0x12C
    // Zero-slowdown No-Fall landing callback proxy (+0x130 .. +0x1B7)
    uint64_t pyObjectCallAddr;    // +0x130 PyObject_Call (base + 0x11F84B0)
    uint64_t savedTouchGroundCb;  // +0x138 real PyObject* from Character+0xD8
    float    savedFallThreshold;  // +0x140 original float from Character+0xA8
    float    noFallThresholdVal;  // +0x144 -99999.0f (prevents m_onFallCallback firing)
    uint32_t hasSavedFallThresh;  // +0x148
    uint32_t noFallThreshApp;     // +0x14C 1 if Character+0xA8 currently suppressed
    uint32_t touchGroundHooked;   // +0x150 1 if Character+0xD8 currently holds proxy
    uint32_t moveSpeedNoFallHits; // +0x154 telemetry counter of neutralized landings
    uint64_t touchGroundProxyObj; // +0x158 remote VA of touchGroundPyObj below
    uint64_t touchGroundPyObj[5]; // +0x160 CPython 2.7 PyCFunctionObject (0x28 bytes)
    uint64_t touchGroundMl[4];    // +0x188 CPython 2.7 PyMethodDef (0x20 bytes)
    char     touchGroundName[16]; // +0x1A8 "aegis_tg\0"
};

static_assert(offsetof(FastDropSharedData, hookPage) == 0x20, "");
static_assert(offsetof(FastDropSharedData, armed) == 0x40, "");
static_assert(offsetof(FastDropSharedData, trackedChar) == 0x68, "");
static_assert(offsetof(FastDropSharedData, walkCalls) == 0x88, "");
static_assert(offsetof(FastDropSharedData, distSkips) == 0xDC, "");
static_assert(offsetof(FastDropSharedData, origSetVelInt) == 0xE0, "");
static_assert(offsetof(FastDropSharedData, moveSpeedArmed) == 0xE8, "");
static_assert(offsetof(FastDropSharedData, moveSpeedCalls) == 0x110, "");
static_assert(offsetof(FastDropSharedData, pyObjectCallAddr) == 0x130, "");
static_assert(offsetof(FastDropSharedData, touchGroundPyObj) == 0x160, "");
static_assert(sizeof(FastDropSharedData) == 0x1B8, "");

struct FastSpeedFrameUpdate {
    uint32_t moveSpeedArmed;
    float    moveSpeedMult;
    float    moveSpeedMinSq;
    uint32_t moveSpeedNoFall;
};
static_assert(sizeof(FastSpeedFrameUpdate) == 0x10, "");

struct FastSpeedTelemetry {
    uint32_t moveSpeedCalls;
    uint32_t moveSpeedMods;
    uint32_t velIntCalls;
    uint32_t moveSpeedRestores;
    float    lastOrigWalkX;
    float    lastOrigWalkZ;
    float    lastAppliedSpdX;
    float    lastAppliedSpdZ;
};
static_assert(sizeof(FastSpeedTelemetry) == 0x20, "");

struct FastDropFrameUpdate {
    uint32_t armed;
    uint32_t allowLocalPosCheck;
    float    speedMult;
    float    minBoostFall;
    float    localPos[3];
    float    localMaxDistSq;
    float    minNegVel;
    float    minPosFall;
};
static_assert(sizeof(FastDropFrameUpdate) == 0x28, "");

struct FastDropTelemetry {
    uint32_t walkCalls;
    uint32_t walkMods;
    uint32_t fallCalls;
    uint32_t fallMods;
    uint32_t gravCalls;
    uint32_t gravMods;
    uint32_t vvelCalls;
    uint32_t vvelMods;
    uint32_t restores;
    uint32_t lastOnGround;
    float    lastOrigWalkY;
    float    lastOrigFall;
    float    lastOrigGrav;
    float    lastOrigVVel;
    float    lastAppliedFall;
    float    lastAppliedGrav;
    float    lastAppliedVVel;
    float    lastAppliedWalkY;
    float    lastCharPos[3];
    uint32_t distSkips;
};
static_assert(sizeof(FastDropTelemetry) == 0x58, "");

constexpr size_t   kFastDropStubStartOff = 0x0200;
constexpr size_t   kFastDropPageSize     = 0x1000;
constexpr uint64_t kFastDropPageMagicV1  = 0x524F534644524F50ULL; // legacy 4-slot page
constexpr uint64_t kFastDropPageMagicV2  = 0x524F534644525032ULL; // 5-slot Drop+Speed page
constexpr uint64_t kFastDropPageMagicV3  = 0x524F534644525033ULL; // legacy slow-fall page
constexpr uint64_t kFastDropPageMagic    = 0x524F534644525034ULL; // Drop+Speed+LandingProxy page
static_assert(sizeof(FastDropSharedData) <= kFastDropStubStartOff, "");

struct FastDropStubMap {
    uint32_t walk             = 0;
    uint32_t fall             = 0;
    uint32_t grav             = 0;
    uint32_t vvel             = 0;
    uint32_t velInt           = 0;
    uint32_t touchGroundProxy = 0;
    uint32_t end              = 0;
    bool     ok               = false;
};

struct FastDropSlotDesc {
    uint64_t    methRva;
    uint64_t    origRva;
    uint32_t    bit;
    const char* name;
};

FastDropSlotDesc kFastDropSlots[] = {
    { kRvaCharSetWalkDirMeth,   kRvaCharSetWalkDirFn,   kFastDropSlotWalk,   "walk"   },
    { kRvaCharSetFallSpeedMeth, kRvaCharSetFallSpeedFn, kFastDropSlotFall,   "fall"   },
    { kRvaCharSetGravityMeth,   kRvaCharSetGravityFn,   kFastDropSlotGrav,   "grav"   },
    { kRvaCharSetVertVelSet,    kRvaCharSetVertVelFn,   kFastDropSlotVVel,   "vvel"   },
    { kRvaCharSetVelIntMeth,    kRvaCharSetVelIntFn,    kFastDropSlotVelInt, "velInt" },
};
constexpr int kFastDropSlotCount = static_cast<int>(sizeof(kFastDropSlots) / sizeof(kFastDropSlots[0]));

void SyncBuildProfileHookTables()
{
    kSilentSlots[0].rva = static_cast<uint32_t>(kRvaScreenToWorldMeth);
    kSilentSlots[1].rva = static_cast<uint32_t>(kRvaHitByRayMeth);
    kSilentSlots[2].rva = static_cast<uint32_t>(kRvaSweepTestMeth);
    kSilentSlots[3].rva = static_cast<uint32_t>(kRvaModelHitByRayMeth);
    kSilentSlots[4].rva = static_cast<uint32_t>(kRvaHitModelsMeth);
    kSilentSlots[5].rva = static_cast<uint32_t>(kRvaHitModelsExMeth);
    kSilentSlots[6].rva = static_cast<uint32_t>(kRvaPickRayMeth);

    kSilentOrigRvas[0] = kRvaScreenToWorldFn;
    kSilentOrigRvas[1] = kRvaHitByRayFn;
    kSilentOrigRvas[2] = kRvaSweepTestFn;
    kSilentOrigRvas[3] = kRvaModelHitByRayFn;
    kSilentOrigRvas[4] = kRvaHitModelsFn;
    kSilentOrigRvas[5] = kRvaHitModelsExFn;
    kSilentOrigRvas[6] = kRvaPickRayFn;

    kFastDropSlots[0].methRva = kRvaCharSetWalkDirMeth;
    kFastDropSlots[0].origRva = kRvaCharSetWalkDirFn;
    kFastDropSlots[1].methRva = kRvaCharSetFallSpeedMeth;
    kFastDropSlots[1].origRva = kRvaCharSetFallSpeedFn;
    kFastDropSlots[2].methRva = kRvaCharSetGravityMeth;
    kFastDropSlots[2].origRva = kRvaCharSetGravityFn;
    kFastDropSlots[3].methRva = kRvaCharSetVertVelSet;
    kFastDropSlots[3].origRva = kRvaCharSetVertVelFn;
    kFastDropSlots[4].methRva = kRvaCharSetVelIntMeth;
    kFastDropSlots[4].origRva = kRvaCharSetVelIntFn;
}

void ApplyBuildProfile(const BuildProfile& p)
{
    g_buildProfileName       = p.name;
    kMainAppRva              = p.mainAppRva;
    kRegistryRva             = p.registryRva;
    kRvaScreenToWorldMeth    = p.screenToWorldMeth;
    kRvaScreenToWorldFn      = p.screenToWorldFn;
    kRvaHitByRayMeth         = p.hitByRayMeth;
    kRvaHitByRayFn           = p.hitByRayFn;
    kRvaSweepTestMeth        = p.sweepTestMeth;
    kRvaSweepTestFn          = p.sweepTestFn;
    kRvaModelHitByRayMeth    = p.modelHitByRayMeth;
    kRvaModelHitByRayFn      = p.modelHitByRayFn;
    kRvaHitModelsMeth        = p.hitModelsMeth;
    kRvaHitModelsFn          = p.hitModelsFn;
    kRvaHitModelsExMeth      = p.hitModelsExMeth;
    kRvaHitModelsExFn        = p.hitModelsExFn;
    kRvaPickRayMeth          = p.pickRayMeth;
    kRvaPickRayFn            = p.pickRayFn;
    kRvaCamWorldRotGet       = p.camWorldRotGet;
    kRvaCamWorldRotFn        = p.camWorldRotFn;
    kRvaCamWorldXfGet        = p.camWorldXfGet;
    kRvaCamWorldXfFn         = p.camWorldXfFn;
    kRvaMath3dVecType        = p.math3dVecType;
    kRvaWorldCamType         = p.worldCamType;
    kRvaCharSetWalkDirMeth   = p.charSetWalkDirMeth;
    kRvaCharSetWalkDirFn     = p.charSetWalkDirFn;
    kRvaCharSetVelIntMeth    = p.charSetVelIntMeth;
    kRvaCharSetVelIntFn      = p.charSetVelIntFn;
    kRvaCharSetFallSpeedMeth = p.charSetFallSpeedMeth;
    kRvaCharSetFallSpeedFn   = p.charSetFallSpeedFn;
    kRvaCharSetGravityMeth   = p.charSetGravityMeth;
    kRvaCharSetGravityFn     = p.charSetGravityFn;
    kRvaCharSetVertVelSet    = p.charSetVertVelSet;
    kRvaCharSetVertVelFn     = p.charSetVertVelFn;
    kRvaCharPyTypePtr        = p.charPyTypePtr;
    kRvaPyObjectCall         = p.pyObjectCall;
    kRvaPyCFunctionType      = p.pyCFunctionType;
    SyncBuildProfileHookTables();
}

void DetectAndApplyBuildProfile(uint64_t base, uint64_t imageSize)
{
    uint32_t ts = 0;
    uint32_t e_lfanew = 0;
    if (Read(base + 0x3C, e_lfanew) && e_lfanew >= 0x40 && e_lfanew <= 0x1000) {
        Read(base + e_lfanew + 8, ts);
    }

    // 1) Exact PE TimeDateStamp match.
    for (const auto& p : kBuildProfiles) {
        if (ts && ts == p.timeDateStamp) {
            ApplyBuildProfile(p);
            return;
        }
    }

    // 2) Exact SizeOfImage match.
    for (const auto& p : kBuildProfiles) {
        if (imageSize && imageSize == p.sizeOfImage) {
            ApplyBuildProfile(p);
            return;
        }
    }

    // 3) Live .data PyMethodDef slot verification (screen_to_world + hit_by_ray).
    for (const auto& p : kBuildProfiles) {
        uint64_t s2w = 0, hbr = 0;
        if (Read(base + p.screenToWorldMeth, s2w) && s2w == base + p.screenToWorldFn &&
            Read(base + p.hitByRayMeth, hbr) && hbr == base + p.hitByRayFn) {
            ApplyBuildProfile(p);
            return;
        }
    }

    // Default to ROS Legacy if unrecognized.
    ApplyBuildProfile(kBuildProfiles[0]);
}

// Emits the common local-position distance filter on C++ Character* in rbx,
// with page base in r10. Jumps to skipJumps if out of range (and increments distSkips).
void EmitFastDropPosFilter(SilentX64Emit& e, std::vector<size_t>& skipJumps)
{
    std::vector<size_t> passJumps;
    std::vector<size_t> outOfRangeJumps;

    e.movssLoad(0, 3, kCharPosOff + 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastCharPos) + 0, 0);
    e.movssLoad(1, 3, kCharPosOff + 4);
    e.movssStore(10, offsetof(FastDropSharedData, lastCharPos) + 4, 1);
    e.movssLoad(2, 3, kCharPosOff + 8);
    e.movssStore(10, offsetof(FastDropSharedData, lastCharPos) + 8, 2);

    e.cmpDwordR10Zero(offsetof(FastDropSharedData, allowLocalPosCheck));
    e.jcc(0x84, passJumps);

    e.subssMem(0, 10, offsetof(FastDropSharedData, localPos) + 0);
    e.subssMem(1, 10, offsetof(FastDropSharedData, localPos) + 4);
    e.subssMem(2, 10, offsetof(FastDropSharedData, localPos) + 8);
    e.mulss(0, 0);
    e.mulss(1, 1);
    e.mulss(2, 2);
    e.addss(0, 1);
    e.addss(0, 2);
    e.comissMem(0, 10, offsetof(FastDropSharedData, localMaxDistSq));
    e.jcc(0x87, outOfRangeJumps); // ja
    e.jcc(0x8A, outOfRangeJumps); // jp (NaN)
    e.jmp(passJumps);

    e.bind(outOfRangeJumps);
    e.lockIncR10(offsetof(FastDropSharedData, distSkips));
    e.jmp(skipJumps);

    e.bind(passJumps);
}

// Decodes a ProtectedFloat (valOff, keyOff) on Character* in rbx into xmm0,
// leaving the 32-bit XOR key in ecx. Jumps to failJumps if keyPtr is null.
void EmitFastDropDecodeProtected(SilentX64Emit& e, uint32_t valOff, uint32_t keyOff,
                                 std::vector<size_t>& failJumps)
{
    e.movR64FromReg(8, 3, keyOff);            // mov r8, [rbx + keyOff]
    e.bytes({ 0x4D, 0x85, 0xC0 });            // test r8, r8
    e.jcc(0x84, failJumps);
    e.bytes({ 0x41, 0x8B, 0x08 });            // mov ecx, [r8]
    e.movR32FromReg(0, 3, valOff);            // mov eax, [rbx + valOff]
    e.bytes({ 0x31, 0xC8 });                  // xor eax, ecx
    e.bytes({ 0x66, 0x0F, 0x6E, 0xC0 });      // movd xmm0, eax
}

// Encodes xmm0 using ecx (key32) and stores into [rbx + valOff].
void EmitFastDropEncodeStore(SilentX64Emit& e, uint32_t valOff)
{
    e.bytes({ 0x66, 0x0F, 0x7E, 0xC0 });      // movd eax, xmm0
    e.bytes({ 0x31, 0xC8 });                  // xor eax, ecx
    e.movRegFromR32(3, valOff, 0);            // mov [rbx + valOff], eax
}

// Emits independent horizontal speed scaling on Character* in rbx, page in r10.
// Reads unscaled walkDirection X (+0x13C) and Z (+0x144), snapshots them for
// instant host-side updates/restores, and scales X/Z uniformly by moveSpeedMult
// when moveSpeedArmed != 0 and horizontal speed^2 > moveSpeedMinSq.
// Leaves Y (+0x140), fallSpeed, gravity, and verticalVelocity completely untouched.
void EmitFastSpeedHorizBlock(SilentX64Emit& e)
{
    std::vector<size_t> skipScale;
    std::vector<size_t> doneScale;

    e.lockIncR10(offsetof(FastDropSharedData, moveSpeedCalls));

    e.movssLoad(0, 3, kCharWalkDirXOff);
    e.movssLoad(1, 3, kCharWalkDirZOff);
    e.movssStore(10, offsetof(FastDropSharedData, savedWalkX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, savedWalkZ), 1);
    e.movssStore(10, offsetof(FastDropSharedData, lastOrigWalkX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastOrigWalkZ), 1);
    e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalk), 1u);

    e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedArmed));
    e.jcc(0x84, skipScale);

    // Check horizSq = x*x + z*z > moveSpeedMinSq (skip idle zero vector)
    e.movaps(2, 0); e.mulss(2, 2);
    e.movaps(3, 1); e.mulss(3, 3);
    e.addss(2, 3);
    e.comissMem(2, 10, offsetof(FastDropSharedData, moveSpeedMinSq));
    e.jcc(0x86, skipScale); // jbe
    e.jcc(0x8A, skipScale); // jp (NaN)

    e.mulssMem(0, 10, offsetof(FastDropSharedData, moveSpeedMult));
    e.mulssMem(1, 10, offsetof(FastDropSharedData, moveSpeedMult));
    e.movssStore(3, kCharWalkDirXOff, 0);
    e.movssStore(3, kCharWalkDirZOff, 1);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkZ), 1);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdZ), 1);
    e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 1u);
    e.lockIncR10(offsetof(FastDropSharedData, moveSpeedMods));
    e.jmp(doneScale);

    e.bind(skipScale);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkZ), 1);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdZ), 1);
    e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 0u);

    e.bind(doneScale);
}

// Zero-slowdown No-Fall protection on Character* in rbx, page in r10.
// Leaves fallSpeed (+0x70), gravity (+0xB0), verticalVelocity (+0x118), and
// walkDir.y (+0x140) completely untouched so jumping and falling stay 100%
// full normal speed. Instead:
//   1. Raises m_onFallThreshold (+0xA8) to -99999.0f so m_onFallCallback never
//      triggers the heavy-fall state on slopes/ledges/roofs.
//   2. Wraps m_onTouchGroundCallback (+0xD8) with our immortal PyCFunctionObject
//      proxy which zeroes impactSpeed (args[0]->ob_fval = 0.0) before calling
//      the real Python landing handler, keeping animations normal with 0 impact.
// Restores both fields immediately when disabled or when Fast Drop arms.
void EmitFastSpeedNoFallBlock(SilentX64Emit& e)
{
    std::vector<size_t> doneNoFall;
    std::vector<size_t> restoreNoFall;

    // When Fast Drop is armed OR No-Fall is off, restore original threshold + callback.
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
    e.jcc(0x85, restoreNoFall);
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedNoFall));
    e.jcc(0x84, restoreNoFall);

    // 1. Suppress m_onFallThreshold (+0xA8) -> -99999.0f (snapshot original once)
    {
        std::vector<size_t> skipSnap;
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFallThresh));
        e.jcc(0x85, skipSnap);
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, noFallThreshApp));
        e.jcc(0x85, skipSnap);
        e.movssLoad(0, 3, kCharOnFallThreshOff);
        e.movssStore(10, offsetof(FastDropSharedData, savedFallThreshold), 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFallThresh), 1u);
        e.bind(skipSnap);

        e.movssLoad(0, 10, offsetof(FastDropSharedData, noFallThresholdVal));
        e.movssStore(3, kCharOnFallThreshOff, 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 1u);
    }

    // 2. Wrap m_onTouchGroundCallback (+0xD8) with touchGroundProxyObj
    {
        std::vector<size_t> skipWrap;
        e.movR64FromReg(0, 3, kCharOnTouchGroundCbOff); // mov rax, [rbx + 0xD8]
        e.bytes({ 0x48, 0x85, 0xC0 });                  // test rax, rax
        e.jcc(0x84, skipWrap);
        e.cmpR64MemR10(0, offsetof(FastDropSharedData, touchGroundProxyObj));
        e.jcc(0x84, skipWrap);                          // already wrapped
        e.movMemR10FromR64(offsetof(FastDropSharedData, savedTouchGroundCb), 0);
        e.movR64FromR10(8, offsetof(FastDropSharedData, touchGroundProxyObj));
        e.movRegFromR64(3, kCharOnTouchGroundCbOff, 8); // mov [rbx + 0xD8], r8
        e.movMemR10Imm32(offsetof(FastDropSharedData, touchGroundHooked), 1u);
        e.bind(skipWrap);
    }

    // 3. Zero any pending impact vertical velocity (+0x114) defensively
    e.bytes({ 0x31, 0xC0 }); // xor eax, eax
    e.movRegFromR32(3, kCharImpactVVelOff, 0);
    e.jmp(doneNoFall);

    // Restore branch
    e.bind(restoreNoFall);
    {
        std::vector<size_t> skipThreshRest;
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, noFallThreshApp));
        e.jcc(0x84, skipThreshRest);
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFallThresh));
        e.jcc(0x84, skipThreshRest);
        e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallThreshold));
        e.movssStore(3, kCharOnFallThreshOff, 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 0u);
        e.bind(skipThreshRest);
    }
    {
        std::vector<size_t> skipCbRest;
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, touchGroundHooked));
        e.jcc(0x84, skipCbRest);
        e.movR64FromReg(0, 3, kCharOnTouchGroundCbOff);
        e.cmpR64MemR10(0, offsetof(FastDropSharedData, touchGroundProxyObj));
        e.jcc(0x85, skipCbRest); // game replaced callback itself
        e.movR64FromR10(8, offsetof(FastDropSharedData, savedTouchGroundCb));
        e.bytes({ 0x4D, 0x85, 0xC0 }); // test r8, r8
        e.jcc(0x84, skipCbRest);
        e.movRegFromR64(3, kCharOnTouchGroundCbOff, 8);
        e.bind(skipCbRest);
        e.movMemR10Imm32(offsetof(FastDropSharedData, touchGroundHooked), 0u);
    }

    e.bind(doneNoFall);
}

FastDropStubMap EmitFastDropStubs(uint8_t* page, size_t pageSize)
{
    FastDropStubMap m{};
    size_t cursor = kFastDropStubStartOff;

    // Stub 0: Character.setFallSpeed(self [rcx], args [rdx])
    {
        m.fall = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;

        e.bytes({ 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 }); // push rbx; push rsi; sub rsp, 0x28
        e.bytes({ 0x48, 0x89, 0xCB });                   // mov rbx, rcx (self)
        e.leaR10Page0();
        e.lockIncR10(offsetof(FastDropSharedData, fallCalls));
        e.callR10(offsetof(FastDropSharedData, origSetFallSpeed));
        e.bytes({ 0x48, 0x89, 0xC6 });                   // mov rsi, rax
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xF6 });                   // test rsi, rsi
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xDB });                   // test rbx, rbx
        e.jcc(0x84, doneJumps);
        e.movR64FromReg(3, 3, kCharPyCppPtrOff);         // mov rbx, [rbx + 0x10]
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);

        EmitFastDropPosFilter(e, doneJumps);
        EmitFastDropDecodeProtected(e, kCharFallSpeedValOff, kCharFallSpeedKeyOff, doneJumps);
        e.movssStore(10, offsetof(FastDropSharedData, lastOrigFall), 0);
        e.movssStore(10, offsetof(FastDropSharedData, savedFallSpeed), 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFall), 1u);
        e.movMemR10FromR64(offsetof(FastDropSharedData, trackedChar), 3);

        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x84, doneJumps);
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x85, doneJumps);
        e.comissMem(0, 10, offsetof(FastDropSharedData, minPosFall));
        e.jcc(0x86, doneJumps);                          // jbe
        e.jcc(0x8A, doneJumps);                          // jp
        e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
        e.movssStore(10, offsetof(FastDropSharedData, lastAppliedFall), 0);
        EmitFastDropEncodeStore(e, kCharFallSpeedValOff);
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
        e.lockIncR10(offsetof(FastDropSharedData, fallMods));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3 });
        cursor = e.pos;
    }

    // Stub 1: Character.setGravity(self [rcx], args [rdx])
    {
        m.grav = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;

        e.bytes({ 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 });
        e.bytes({ 0x48, 0x89, 0xCB });
        e.leaR10Page0();
        e.lockIncR10(offsetof(FastDropSharedData, gravCalls));
        e.callR10(offsetof(FastDropSharedData, origSetGravity));
        e.bytes({ 0x48, 0x89, 0xC6 });
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xF6 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);
        e.movR64FromReg(3, 3, kCharPyCppPtrOff);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);

        EmitFastDropPosFilter(e, doneJumps);
        EmitFastDropDecodeProtected(e, kCharGravityValOff, kCharGravityKeyOff, doneJumps);
        e.movssStore(10, offsetof(FastDropSharedData, lastOrigGrav), 0);
        e.movssStore(10, offsetof(FastDropSharedData, savedGravity), 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedGrav), 1u);
        e.movMemR10FromR64(offsetof(FastDropSharedData, trackedChar), 3);

        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x84, doneJumps);
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x85, doneJumps);
        e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
        e.jcc(0x83, doneJumps);                          // jae (>= -0.5f)
        e.jcc(0x8A, doneJumps);                          // jp
        e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
        e.movssStore(10, offsetof(FastDropSharedData, lastAppliedGrav), 0);
        EmitFastDropEncodeStore(e, kCharGravityValOff);
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
        e.lockIncR10(offsetof(FastDropSharedData, gravMods));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3 });
        cursor = e.pos;
    }

    // Stub 2: Character.verticalVelocity setter(self [rcx], val [rdx], closure [r8])
    {
        m.vvel = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;

        e.bytes({ 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 });
        e.bytes({ 0x48, 0x89, 0xCB });
        e.leaR10Page0();
        e.lockIncR10(offsetof(FastDropSharedData, vvelCalls));
        e.callR10(offsetof(FastDropSharedData, origSetVertVel));
        e.bytes({ 0x48, 0x89, 0xC6 });                   // mov rsi, rax (int 0 on success)
        e.leaR10Page0();
        e.bytes({ 0x85, 0xF6 });                         // test esi, esi
        e.jcc(0x85, doneJumps);                          // jnz (setter failed)
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);
        e.movR64FromReg(3, 3, kCharPyCppPtrOff);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);

        EmitFastDropPosFilter(e, doneJumps);
        e.movssLoad(0, 3, kCharVertVelOff);
        e.movssStore(10, offsetof(FastDropSharedData, lastOrigVVel), 0);

        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x84, doneJumps);
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x85, doneJumps);
        e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
        e.jcc(0x83, doneJumps);                          // jae (>= -0.5f)
        e.jcc(0x8A, doneJumps);                          // jp
        e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
        e.movssStore(3, kCharVertVelOff, 0);
        e.movssStore(10, offsetof(FastDropSharedData, lastAppliedVVel), 0);
        e.lockIncR10(offsetof(FastDropSharedData, vvelMods));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3 });
        cursor = e.pos;
    }

    // Stub 3: Character.setWalkDirection(self [rcx], args [rdx])
    // Frame heartbeat: snapshots original fallSpeed/gravity on first active frame,
    // applies speedMult without compounding, scales negative walkDir.y, and
    // immediately restores original fallSpeed/gravity on disarm or touchdown.
    {
        m.walk = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;
        std::vector<size_t> sameCharJumps;
        std::vector<size_t> restoreJumps;

        e.bytes({ 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 });
        e.bytes({ 0x48, 0x89, 0xCB });
        e.leaR10Page0();
        e.lockIncR10(offsetof(FastDropSharedData, walkCalls));
        e.callR10(offsetof(FastDropSharedData, origSetWalkDir));
        e.bytes({ 0x48, 0x89, 0xC6 });
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xF6 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);
        e.movR64FromReg(3, 3, kCharPyCppPtrOff);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);

        EmitFastDropPosFilter(e, doneJumps);

        // Record onGround and raw walkDir.y
        e.movzxEaxByteReg(3, kCharOnGroundOff);
        e.movMemR10FromR32(offsetof(FastDropSharedData, lastOnGround), 0);
        e.movssLoad(0, 3, kCharWalkDirYOff);
        e.movssStore(10, offsetof(FastDropSharedData, lastOrigWalkY), 0);

        // Reset saved state if C++ Character* changed (new match / respawn)
        e.cmpR64MemR10(3, offsetof(FastDropSharedData, trackedChar));
        e.jcc(0x84, sameCharJumps);
        e.movMemR10FromR64(offsetof(FastDropSharedData, trackedChar), 3);
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFall), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedGrav), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalk), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFallThresh), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, touchGroundHooked), 0u);
        e.bind(sameCharJumps);

        // Fast Speed: horizontal X/Z scaling + zero-slowdown landing proxy.
        EmitFastSpeedHorizBlock(e);
        EmitFastSpeedNoFallBlock(e);

        // Active only when armed != 0 AND airborne (onGround == 0)
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x84, restoreJumps);
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x85, restoreJumps);

        // Snapshot unboosted fallSpeed / gravity if not yet saved
        {
            std::vector<size_t> skipSnapJumps;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, overrideApplied));
            e.jcc(0x85, skipSnapJumps);

            {
                std::vector<size_t> hasFallJumps;
                e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
                e.jcc(0x85, hasFallJumps);
                EmitFastDropDecodeProtected(e, kCharFallSpeedValOff, kCharFallSpeedKeyOff, hasFallJumps);
                e.movssStore(10, offsetof(FastDropSharedData, savedFallSpeed), 0);
                e.movssStore(10, offsetof(FastDropSharedData, lastOrigFall), 0);
                e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFall), 1u);
                e.bind(hasFallJumps);
            }
            {
                std::vector<size_t> hasGravJumps;
                e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedGrav));
                e.jcc(0x85, hasGravJumps);
                EmitFastDropDecodeProtected(e, kCharGravityValOff, kCharGravityKeyOff, hasGravJumps);
                e.movssStore(10, offsetof(FastDropSharedData, savedGravity), 0);
                e.movssStore(10, offsetof(FastDropSharedData, lastOrigGrav), 0);
                e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedGrav), 1u);
                e.bind(hasGravJumps);
            }
            e.bind(skipSnapJumps);
        }

        // Apply boosted fallSpeed = savedFallSpeed * speedMult
        {
            std::vector<size_t> skipFallApply;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, skipFallApply);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.comissMem(0, 10, offsetof(FastDropSharedData, minPosFall));
            e.jcc(0x86, skipFallApply);
            e.jcc(0x8A, skipFallApply);
            e.movR64FromReg(8, 3, kCharFallSpeedKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipFallApply);
            e.bytes({ 0x41, 0x8B, 0x08 });
            e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedFall), 0);
            EmitFastDropEncodeStore(e, kCharFallSpeedValOff);
            e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
            e.bind(skipFallApply);
        }

        // Apply boosted gravity = savedGravity * speedMult
        {
            std::vector<size_t> skipGravApply;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedGrav));
            e.jcc(0x84, skipGravApply);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedGravity));
            e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
            e.jcc(0x83, skipGravApply);
            e.jcc(0x8A, skipGravApply);
            e.movR64FromReg(8, 3, kCharGravityKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipGravApply);
            e.bytes({ 0x41, 0x8B, 0x08 });
            e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedGrav), 0);
            EmitFastDropEncodeStore(e, kCharGravityValOff);
            e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
            e.bind(skipGravApply);
        }

        // Scale downward walkDir.y (< -0.5f)
        {
            std::vector<size_t> skipWalkY;
            e.movssLoad(0, 3, kCharWalkDirYOff);
            e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
            e.jcc(0x83, skipWalkY);
            e.jcc(0x8A, skipWalkY);
            e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
            e.movssStore(3, kCharWalkDirYOff, 0);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkY), 0);
            e.bind(skipWalkY);
        }

        e.lockIncR10(offsetof(FastDropSharedData, walkMods));
        e.jmp(doneJumps);

        // Restore branch (disarmed or onGround)
        e.bind(restoreJumps);
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, overrideApplied));
        e.jcc(0x84, doneJumps);

        {
            std::vector<size_t> skipFallRest;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, skipFallRest);
            e.movR64FromReg(8, 3, kCharFallSpeedKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipFallRest);
            e.bytes({ 0x41, 0x8B, 0x08 });
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedFall), 0);
            EmitFastDropEncodeStore(e, kCharFallSpeedValOff);
            e.bind(skipFallRest);
        }
        {
            std::vector<size_t> skipGravRest;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedGrav));
            e.jcc(0x84, skipGravRest);
            e.movR64FromReg(8, 3, kCharGravityKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipGravRest);
            e.bytes({ 0x41, 0x8B, 0x08 });
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedGravity));
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedGrav), 0);
            EmitFastDropEncodeStore(e, kCharGravityValOff);
            e.bind(skipGravRest);
        }
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 0u);
        e.lockIncR10(offsetof(FastDropSharedData, restores));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3 });
        cursor = e.pos;
    }

    // Stub 4: Character.setVelocityForTimeInterval(self [rcx], args [rdx])
    // Scales horizontal walkDirection X/Z independently for Fast Speed when active.
    {
        m.velInt = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;
        std::vector<size_t> sameCharJumps;

        e.bytes({ 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 });
        e.bytes({ 0x48, 0x89, 0xCB });
        e.leaR10Page0();
        e.lockIncR10(offsetof(FastDropSharedData, velIntCalls));
        e.callR10(offsetof(FastDropSharedData, origSetVelInt));
        e.bytes({ 0x48, 0x89, 0xC6 });
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xF6 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);
        e.movR64FromReg(3, 3, kCharPyCppPtrOff);
        e.bytes({ 0x48, 0x85, 0xDB });
        e.jcc(0x84, doneJumps);

        EmitFastDropPosFilter(e, doneJumps);

        e.cmpR64MemR10(3, offsetof(FastDropSharedData, trackedChar));
        e.jcc(0x84, sameCharJumps);
        e.movMemR10FromR64(offsetof(FastDropSharedData, trackedChar), 3);
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFall), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedGrav), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalk), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFallThresh), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, touchGroundHooked), 0u);
        e.bind(sameCharJumps);

        EmitFastSpeedHorizBlock(e);
        EmitFastSpeedNoFallBlock(e);

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3 });
        cursor = e.pos;
    }

    // Stub 5: PyCFunction proxy for Character.m_onTouchGroundCallback(impactSpeed, hitPos, hitNormal)
    // Invoked by PyCFunction_Call(rcx=m_self, rdx=args PyTupleObject*).
    // When moveSpeedNoFall != 0 && armed == 0, overwrites args[0]->ob_fval = 0.0
    // (IEEE-754 double zero at PyFloatObject+0x10) so the real Python landing handler
    // finishes animations cleanly while seeing zero impact velocity, then tail-calls
    // PyObject_Call(savedTouchGroundCb, args, NULL).
    {
        m.touchGroundProxy = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> fwdJumps;
        std::vector<size_t> nullCbJumps;

        e.leaR10Page0();
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x85, fwdJumps);
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedNoFall));
        e.jcc(0x84, fwdJumps);
        e.bytes({ 0x48, 0x85, 0xD2 });                   // test rdx, rdx (args tuple)
        e.jcc(0x84, fwdJumps);
        e.movR64FromReg(0, 2, 0x10u);                    // mov rax, [rdx + 0x10] (ob_size)
        e.bytes({ 0x48, 0x85, 0xC0 });                   // test rax, rax
        e.jcc(0x84, fwdJumps);
        e.movR64FromReg(0, 2, 0x18u);                    // mov rax, [rdx + 0x18] (args[0] PyFloatObject*)
        e.bytes({ 0x48, 0x85, 0xC0 });                   // test rax, rax
        e.jcc(0x84, fwdJumps);
        e.bytes({ 0x45, 0x31, 0xC0 });                   // xor r8d, r8d (0.0 double bits)
        e.movRegFromR64(0, 0x10u, 8);                    // mov [rax + 0x10], r8 (ob_fval = 0.0)
        e.lockIncR10(offsetof(FastDropSharedData, moveSpeedNoFallHits));

        e.bind(fwdJumps);
        e.movR64FromR10(1, offsetof(FastDropSharedData, savedTouchGroundCb)); // mov rcx, savedCb
        e.bytes({ 0x48, 0x85, 0xC9 });                   // test rcx, rcx
        e.jcc(0x84, nullCbJumps);
        e.bytes({ 0x45, 0x31, 0xC0 });                   // xor r8d, r8d (kw = NULL)
        e.jmpR10(offsetof(FastDropSharedData, pyObjectCallAddr)); // tail-call PyObject_Call

        e.bind(nullCbJumps);
        e.bytes({ 0x31, 0xC0, 0xC3 });                   // xor eax, eax; ret
        cursor = e.pos;
    }

    m.end = static_cast<uint32_t>(cursor);
    m.ok  = (cursor < pageSize) && (m.end > m.touchGroundProxy) && (m.fall == kFastDropStubStartOff);
    return m;
}

struct FastDropHookState {
    bool            installed = false;
    uint32_t        patchedMask = 0;
    uint32_t        mirroredMask = 0;
    uint64_t        remotePage = 0;
    uint64_t        boundBase = 0;
    ULONGLONG       lastRetryMs = 0;
    ULONGLONG       lastVerifyMs = 0;
    FastDropStubMap stubs{};
};

FastDropHookState g_fastDropHook{};

void ResetFastDropTelemetry()
{
    g_fastDropHookMask = 0;
    g_fastDropWalkCalls = 0;
    g_fastDropWalkMods = 0;
    g_fastDropFallCalls = 0;
    g_fastDropFallMods = 0;
    g_fastDropGravCalls = 0;
    g_fastDropGravMods = 0;
    g_fastDropVVelCalls = 0;
    g_fastDropVVelMods = 0;
    g_fastDropRestores = 0;
    g_fastDropDistSkips = 0;
    g_fastDropLastOrigFall = 0.0f;
    g_fastDropLastAppliedFall = 0.0f;
    g_fastDropLastOrigGrav = 0.0f;
    g_fastDropLastOrigWalkY = 0.0f;
    g_fastDropLastOrigVVel = 0.0f;
    g_fastSpeedCalls = 0;
    g_fastSpeedMods = 0;
    g_fastSpeedVelIntCalls = 0;
    g_fastSpeedRestores = 0;
    g_fastSpeedNoFallClamps = 0;
    g_fastSpeedNoFallActive = false;
    g_fastSpeedOrigMps = 0.0f;
    g_fastSpeedAppliedMps = 0.0f;
    g_fastSpeedActive = false;
    g_fastSpeedPrevActive = false;
}

uint32_t FastDropStubOffsetForBit(uint32_t bit)
{
    switch (bit) {
    case kFastDropSlotWalk:   return g_fastDropHook.stubs.walk;
    case kFastDropSlotFall:   return g_fastDropHook.stubs.fall;
    case kFastDropSlotGrav:   return g_fastDropHook.stubs.grav;
    case kFastDropSlotVVel:   return g_fastDropHook.stubs.vvel;
    case kFastDropSlotVelInt: return g_fastDropHook.stubs.velInt;
    default:                  return 0;
    }
}

bool FastDropPageLooksOurs(uint64_t page, bool* outIsV2 = nullptr, bool* outIsV4 = nullptr)
{
    if (outIsV2)
        *outIsV2 = false;
    if (outIsV4)
        *outIsV4 = false;
    if (!page)
        return false;
    uint64_t magic = 0;
    uint64_t self = 0;
    if (!Read(page + offsetof(FastDropSharedData, magic), magic))
        return false;
    const bool isV4 = (magic == kFastDropPageMagic);
    const bool isV2 = isV4 || (magic == kFastDropPageMagicV3) || (magic == kFastDropPageMagicV2);
    if (!isV2 && magic != kFastDropPageMagicV1)
        return false;
    if (!Read(page + offsetof(FastDropSharedData, hookPage), self) || self != page)
        return false;
    if (outIsV2)
        *outIsV2 = isV2;
    if (outIsV4)
        *outIsV4 = isV4;
    return true;
}

void RestoreFastDropCharFromHost(uint64_t page)
{
    if (!page || !g_proc || !g_writeOk)
        return;
    uint64_t ch = 0;
    uint32_t applied = 0;
    if (!Read(page + offsetof(FastDropSharedData, trackedChar), ch) || !ch)
        return;
    if (!Read(page + offsetof(FastDropSharedData, overrideApplied), applied) || !applied)
        return;

    uint32_t hasFall = 0;
    uint32_t hasGrav = 0;
    float savedFall = 0.0f;
    float savedGrav = 0.0f;
    Read(page + offsetof(FastDropSharedData, hasSavedFall), hasFall);
    Read(page + offsetof(FastDropSharedData, hasSavedGrav), hasGrav);
    Read(page + offsetof(FastDropSharedData, savedFallSpeed), savedFall);
    Read(page + offsetof(FastDropSharedData, savedGravity), savedGrav);

    if (hasFall && std::isfinite(savedFall)) {
        uint64_t keyPtr = 0;
        uint32_t key32 = 0;
        if (Read(ch + kCharFallSpeedKeyOff, keyPtr) && keyPtr && Read(keyPtr, key32)) {
            uint32_t bits = 0;
            std::memcpy(&bits, &savedFall, sizeof(bits));
            bits ^= key32;
            SilentWriteRaw(ch + kCharFallSpeedValOff, &bits, sizeof(bits));
        }
    }
    if (hasGrav && std::isfinite(savedGrav)) {
        uint64_t keyPtr = 0;
        uint32_t key32 = 0;
        if (Read(ch + kCharGravityKeyOff, keyPtr) && keyPtr && Read(keyPtr, key32)) {
            uint32_t bits = 0;
            std::memcpy(&bits, &savedGrav, sizeof(bits));
            bits ^= key32;
            SilentWriteRaw(ch + kCharGravityValOff, &bits, sizeof(bits));
        }
    }
    const uint32_t zero = 0u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, overrideApplied), &zero, sizeof(zero));
}

void RestoreFastSpeedNoFallFromHost(uint64_t page)
{
    if (!page || !g_proc || !g_writeOk)
        return;
    uint64_t ch = 0;
    if (!Read(page + offsetof(FastDropSharedData, trackedChar), ch) || !ch)
        return;

    const uint32_t zero = 0u;
    uint32_t threshApp = 0;
    uint32_t hasThresh = 0;
    if (Read(page + offsetof(FastDropSharedData, noFallThreshApp), threshApp) && threshApp &&
        Read(page + offsetof(FastDropSharedData, hasSavedFallThresh), hasThresh) && hasThresh) {
        float savedThresh = 0.0f;
        if (Read(page + offsetof(FastDropSharedData, savedFallThreshold), savedThresh) &&
            std::isfinite(savedThresh)) {
            SilentWriteRaw(ch + kCharOnFallThreshOff, &savedThresh, sizeof(savedThresh));
        }
        SilentWriteRaw(page + offsetof(FastDropSharedData, noFallThreshApp), &zero, sizeof(zero));
    }

    uint32_t hooked = 0;
    uint64_t savedCb = 0;
    uint64_t proxyObj = 0;
    if (Read(page + offsetof(FastDropSharedData, touchGroundHooked), hooked) && hooked &&
        Read(page + offsetof(FastDropSharedData, savedTouchGroundCb), savedCb) && savedCb &&
        Read(page + offsetof(FastDropSharedData, touchGroundProxyObj), proxyObj) && proxyObj) {
        uint64_t curCb = 0;
        if (Read(ch + kCharOnTouchGroundCbOff, curCb) && curCb == proxyObj) {
            SilentWriteRaw(ch + kCharOnTouchGroundCbOff, &savedCb, sizeof(savedCb));
        }
        SilentWriteRaw(page + offsetof(FastDropSharedData, touchGroundHooked), &zero, sizeof(zero));
    }
}

void RestoreFastSpeedWalkFromHost(uint64_t page)
{
    if (!page || !g_proc || !g_writeOk)
        return;
    uint64_t ch = 0;
    uint32_t applied = 0;
    uint32_t hasWalk = 0;
    if (!Read(page + offsetof(FastDropSharedData, trackedChar), ch) || !ch)
        return;
    if (!Read(page + offsetof(FastDropSharedData, moveSpeedApplied), applied) || !applied)
        return;
    if (!Read(page + offsetof(FastDropSharedData, hasSavedWalk), hasWalk) || !hasWalk)
        return;

    float savedX = 0.0f, savedZ = 0.0f;
    float lastAppX = 0.0f, lastAppZ = 0.0f;
    float curX = 0.0f, curZ = 0.0f;
    Read(page + offsetof(FastDropSharedData, savedWalkX), savedX);
    Read(page + offsetof(FastDropSharedData, savedWalkZ), savedZ);
    Read(page + offsetof(FastDropSharedData, lastAppliedWalkX), lastAppX);
    Read(page + offsetof(FastDropSharedData, lastAppliedWalkZ), lastAppZ);

    if (std::isfinite(savedX) && std::isfinite(savedZ) &&
        Read(ch + kCharWalkDirXOff, curX) && Read(ch + kCharWalkDirZOff, curZ)) {
        // Restore only if the character still holds the scaled vector we wrote.
        if (std::fabs(curX - lastAppX) < 0.25f && std::fabs(curZ - lastAppZ) < 0.25f) {
            SilentWriteRaw(ch + kCharWalkDirXOff, &savedX, sizeof(savedX));
            SilentWriteRaw(ch + kCharWalkDirZOff, &savedZ, sizeof(savedZ));
            SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkX), &savedX, sizeof(savedX));
            SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkZ), &savedZ, sizeof(savedZ));
            uint32_t rst = 0;
            if (Read(page + offsetof(FastDropSharedData, moveSpeedRestores), rst)) {
                ++rst;
                SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedRestores), &rst, sizeof(rst));
            }
        }
    }
    const uint32_t zero = 0u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedApplied), &zero, sizeof(zero));
}

// Immediately updates the live Character's horizontal walkDir X/Z when the user
// changes the Fast Speed multiplier or toggles Fast Speed mid-run without releasing W.
void SyncFastSpeedLiveWalk(uint64_t page, bool active, float mult)
{
    if (!page || !g_proc || !g_writeOk)
        return;
    if (!active) {
        RestoreFastSpeedWalkFromHost(page);
        return;
    }
    uint64_t ch = 0;
    uint32_t hasWalk = 0;
    if (!Read(page + offsetof(FastDropSharedData, trackedChar), ch) || !ch)
        return;
    if (!Read(page + offsetof(FastDropSharedData, hasSavedWalk), hasWalk) || !hasWalk)
        return;

    float savedX = 0.0f, savedZ = 0.0f;
    float lastAppX = 0.0f, lastAppZ = 0.0f;
    float curX = 0.0f, curZ = 0.0f;
    Read(page + offsetof(FastDropSharedData, savedWalkX), savedX);
    Read(page + offsetof(FastDropSharedData, savedWalkZ), savedZ);
    Read(page + offsetof(FastDropSharedData, lastAppliedWalkX), lastAppX);
    Read(page + offsetof(FastDropSharedData, lastAppliedWalkZ), lastAppZ);

    const float sq = savedX * savedX + savedZ * savedZ;
    if (!std::isfinite(sq) || sq <= 1.0e-4f)
        return;
    if (!Read(ch + kCharWalkDirXOff, curX) || !Read(ch + kCharWalkDirZOff, curZ))
        return;
    if (std::fabs(curX - lastAppX) >= 0.25f || std::fabs(curZ - lastAppZ) >= 0.25f)
        return;

    const float newX = savedX * mult;
    const float newZ = savedZ * mult;
    SilentWriteRaw(ch + kCharWalkDirXOff, &newX, sizeof(newX));
    SilentWriteRaw(ch + kCharWalkDirZOff, &newZ, sizeof(newZ));
    SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkX), &newX, sizeof(newX));
    SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkZ), &newZ, sizeof(newZ));
    SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedSpdX), &newX, sizeof(newX));
    SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedSpdZ), &newZ, sizeof(newZ));
    const uint32_t one = 1u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedApplied), &one, sizeof(one));
}

bool FastDropRestoreStalePage(uint64_t& pageOut, uint64_t ignorePage = 0)
{
    pageOut = 0;
    if (!g_base || !g_writeOk)
        return false;

    uint64_t foundPage = 0;
    bool isV2 = false;
    bool isV3 = false;
    for (int i = 0; i < kFastDropSlotCount; ++i) {
        uint64_t cur = 0;
        if (!Read(g_base + kFastDropSlots[i].methRva, cur))
            continue;
        if (cur == g_base + kFastDropSlots[i].origRva)
            continue;
        const uint64_t cand = cur & ~0xFFFULL;
        if (ignorePage && cand == ignorePage)
            continue;
        if (FastDropPageLooksOurs(cand, &isV2, &isV3)) {
            foundPage = cand;
            break;
        }
    }
    if (!foundPage)
        return false;

    const uint32_t zero = 0u;
    SilentWriteRaw(foundPage + offsetof(FastDropSharedData, armed), &zero, sizeof(zero));
    RestoreFastDropCharFromHost(foundPage);
    if (isV2) {
        SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedArmed), &zero, sizeof(zero));
        RestoreFastSpeedWalkFromHost(foundPage);
    }
    if (isV3) {
        SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedNoFall), &zero, sizeof(zero));
        RestoreFastSpeedNoFallFromHost(foundPage);
    } else if (isV2) {
        // Legacy V3 slow-fall page cleanup: restore savedFallSpeed if capped.
        uint64_t staleMagic = 0;
        if (Read(foundPage + offsetof(FastDropSharedData, magic), staleMagic) &&
            staleMagic == kFastDropPageMagicV3) {
            SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedNoFall), &zero, sizeof(zero));
            uint64_t ch = 0;
            uint32_t hasFall = 0;
            float savedFall = 0.0f;
            if (Read(foundPage + offsetof(FastDropSharedData, trackedChar), ch) && ch &&
                Read(foundPage + offsetof(FastDropSharedData, hasSavedFall), hasFall) && hasFall &&
                Read(foundPage + offsetof(FastDropSharedData, savedFallSpeed), savedFall) &&
                std::isfinite(savedFall)) {
                uint64_t keyPtr = 0;
                uint32_t key32 = 0;
                if (Read(ch + kCharFallSpeedKeyOff, keyPtr) && keyPtr && Read(keyPtr, key32)) {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &savedFall, sizeof(bits));
                    bits ^= key32;
                    SilentWriteRaw(ch + kCharFallSpeedValOff, &bits, sizeof(bits));
                }
            }
        }
    }

    for (int i = 0; i < kFastDropSlotCount; ++i) {
        const uint64_t slotVa = g_base + kFastDropSlots[i].methRva;
        uint64_t v = 0;
        if (!Read(slotVa, v))
            continue;
        if (v < foundPage || v >= foundPage + kFastDropPageSize)
            continue;
        const uint64_t orig = g_base + kFastDropSlots[i].origRva;
        SilentWriteRaw(slotVa, &orig, sizeof(orig));
    }

    Sleep(25);
    VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(foundPage), 0, MEM_RELEASE);
    pageOut = foundPage;
    return true;
}

void UninstallFastDropHook()
{
    if (!g_fastDropHook.installed) {
        ResetFastDropTelemetry();
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "idle");
        return;
    }

    const bool targetAlive = g_proc && (WaitForSingleObject(g_proc, 0) != WAIT_OBJECT_0);
    if (targetAlive && g_writeOk && g_fastDropHook.boundBase && g_fastDropHook.remotePage) {
        const uint32_t zero = 0u;
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, armed),
                       &zero, sizeof(zero));
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, moveSpeedArmed),
                       &zero, sizeof(zero));
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, moveSpeedNoFall),
                       &zero, sizeof(zero));
        RestoreFastDropCharFromHost(g_fastDropHook.remotePage);
        RestoreFastSpeedWalkFromHost(g_fastDropHook.remotePage);
        RestoreFastSpeedNoFallFromHost(g_fastDropHook.remotePage);

        for (int i = 0; i < kFastDropSlotCount; ++i) {
            const uint32_t bit = kFastDropSlots[i].bit;
            if (!(g_fastDropHook.patchedMask & bit))
                continue;
            const uint64_t slotVa = g_fastDropHook.boundBase + kFastDropSlots[i].methRva;
            uint64_t cur = 0;
            if (!Read(slotVa, cur))
                continue;
            if (cur != g_fastDropHook.remotePage + FastDropStubOffsetForBit(bit))
                continue;
            const uint64_t orig = g_fastDropHook.boundBase + kFastDropSlots[i].origRva;
            SilentWriteRaw(slotVa, &orig, sizeof(orig));
        }

        Sleep(25);
        VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(g_fastDropHook.remotePage), 0, MEM_RELEASE);
    }

    g_fastDropHook.installed = false;
    g_fastDropHook.patchedMask = 0;
    g_fastDropHook.mirroredMask = 0;
    g_fastDropHook.remotePage = 0;
    g_fastDropHook.boundBase = 0;
    g_fastDropHook.stubs = FastDropStubMap{};
    ResetFastDropTelemetry();
    std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "idle");
}

bool RefreshFastDropPatches(bool verbose)
{
    uint32_t aliveMask = 0;
    for (int i = 0; i < kFastDropSlotCount; ++i) {
        const FastDropSlotDesc& d = kFastDropSlots[i];
        uint64_t cur = 0;
        if (!Read(g_base + d.methRva, cur))
            continue;
        const uint64_t orig = g_base + d.origRva;
        const uint64_t stub = g_fastDropHook.remotePage + FastDropStubOffsetForBit(d.bit);
        if (cur == stub) {
            aliveMask |= d.bit;
            continue;
        }
        if (cur != orig) {
            uint64_t stalePage = 0;
            if (FastDropRestoreStalePage(stalePage, g_fastDropHook.remotePage)) {
                WriteStatusLog("drop-hook: reclaimed orphaned page 0x%llX during refresh",
                               static_cast<unsigned long long>(stalePage));
                if (!Read(g_base + d.methRva, cur) || cur != orig)
                    continue;
            } else {
                if (verbose)
                    WriteStatusLog("drop-hook: %s slot drift -> 0x%llX", d.name,
                                   static_cast<unsigned long long>(cur));
                continue;
            }
        }
        if (SilentWriteRaw(g_base + d.methRva, &stub, sizeof(stub))) {
            aliveMask |= d.bit;
            if (verbose)
                WriteStatusLog("drop-hook: repatched %s", d.name);
        }
    }

    g_fastDropHook.patchedMask = aliveMask;
    g_fastDropHookMask = aliveMask;
    if (g_fastDropHook.remotePage && g_fastDropHook.mirroredMask != aliveMask) {
        g_fastDropHook.mirroredMask = aliveMask;
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, patchedMask),
                       &g_fastDropHook.mirroredMask, sizeof(g_fastDropHook.mirroredMask));
    }
    return aliveMask != 0;
}

bool EnsureFastDropHookInstalled()
{
    if (!g_proc || !g_base) {
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "waiting for process");
        return false;
    }
    if (!g_writeOk) {
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "no write handle (run elevated)");
        return false;
    }

    if (g_fastDropHook.installed) {
        if (g_fastDropHook.boundBase != g_base) {
            UninstallFastDropHook();
        } else {
            const ULONGLONG t = GetTickCount64();
            const bool full = (t - g_fastDropHook.lastVerifyMs >= 2000);
            if (full)
                g_fastDropHook.lastVerifyMs = t;
            if (RefreshFastDropPatches(full))
                return true;
            WriteStatusLog("drop-hook: all slots lost - reinstalling");
            UninstallFastDropHook();
            g_fastDropHook.lastRetryMs = 0;
        }
    }

    const ULONGLONG nowMs = GetTickCount64();
    if (g_fastDropHook.lastRetryMs && (nowMs - g_fastDropHook.lastRetryMs) < 1000)
        return false;
    g_fastDropHook.lastRetryMs = nowMs;

    const uint64_t base = g_base;
    auto countReady = [&]() -> int {
        int n = 0;
        for (int i = 0; i < kFastDropSlotCount; ++i) {
            uint64_t cur = 0;
            if (Read(base + kFastDropSlots[i].methRva, cur) && cur == base + kFastDropSlots[i].origRva)
                ++n;
        }
        return n;
    };

    int readyCount = countReady();
    // Reclaim any orphaned stub pages (v1 or v2) whenever ANY slot is non-original,
    // not only when zero slots match: an older 4-slot build leaves slot 5 original
    // while holding slots 0..3 on its dead page.
    for (int pass = 0; pass < kFastDropSlotCount && readyCount < kFastDropSlotCount; ++pass) {
        uint64_t stalePage = 0;
        if (!FastDropRestoreStalePage(stalePage))
            break;
        WriteStatusLog("drop-hook: reclaimed orphaned page 0x%llX",
                       static_cast<unsigned long long>(stalePage));
        readyCount = countReady();
    }

    if (readyCount == 0) {
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "character slots mismatch");
        return false;
    }

    void* remote = VirtualAllocEx(g_proc, nullptr, kFastDropPageSize,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                      "alloc failed (%lu)", GetLastError());
        return false;
    }

    uint8_t page[kFastDropPageSize];
    std::memset(page, 0xCC, sizeof(page));
    const uint64_t remoteVa = reinterpret_cast<uint64_t>(remote);

    FastDropSharedData sh{};
    sh.origSetWalkDir     = base + kRvaCharSetWalkDirFn;
    sh.origSetFallSpeed   = base + kRvaCharSetFallSpeedFn;
    sh.origSetGravity     = base + kRvaCharSetGravityFn;
    sh.origSetVertVel     = base + kRvaCharSetVertVelFn;
    sh.origSetVelInt      = base + kRvaCharSetVelIntFn;
    sh.hookPage           = remoteVa;
    sh.magic              = kFastDropPageMagic;
    sh.charTypePtrAddr    = base + kRvaCharPyTypePtr;
    sh.patchedMask        = 0;
    sh.armed              = 0;
    sh.allowLocalPosCheck = 1;
    sh.speedMult          = 1.0f;
    sh.minBoostFall       = 0.0f;
    sh.localMaxDistSq     = 10000.0f; // 100 world units (10 m) radius
    sh.minNegVel          = -0.5f;
    sh.minPosFall         = 0.5f;
    sh.moveSpeedArmed      = 0;
    sh.moveSpeedMult       = 1.0f;
    sh.moveSpeedMinSq      = 1.0e-4f;
    sh.moveSpeedNoFall     = 0;
    sh.pyObjectCallAddr    = base + kRvaPyObjectCall;
    sh.savedTouchGroundCb  = 0;
    sh.savedFallThreshold  = 0.0f;
    sh.noFallThresholdVal  = -99999.0f;
    sh.hasSavedFallThresh  = 0;
    sh.noFallThreshApp     = 0;
    sh.touchGroundHooked   = 0;
    sh.moveSpeedNoFallHits = 0;
    sh.touchGroundProxyObj = remoteVa + offsetof(FastDropSharedData, touchGroundPyObj);
    // Immortal CPython 2.7 PyCFunctionObject (basicsize 0x28):
    //   ob_refcnt = 0x40000000, ob_type = PyCFunction_Type, m_ml = &touchGroundMl
    sh.touchGroundPyObj[0] = 0x40000000ULL;
    sh.touchGroundPyObj[1] = base + kRvaPyCFunctionType;
    sh.touchGroundPyObj[2] = remoteVa + offsetof(FastDropSharedData, touchGroundMl);
    sh.touchGroundPyObj[3] = 0;
    sh.touchGroundPyObj[4] = 0;
    // PyMethodDef: { ml_name, ml_meth (patched below), METH_VARARGS (1), ml_doc }
    sh.touchGroundMl[0]    = remoteVa + offsetof(FastDropSharedData, touchGroundName);
    sh.touchGroundMl[1]    = 0;
    sh.touchGroundMl[2]    = 1ULL;
    sh.touchGroundMl[3]    = 0;
    std::snprintf(sh.touchGroundName, sizeof(sh.touchGroundName), "aegis_tg");
    std::memcpy(page, &sh, sizeof(sh));

    g_fastDropHook.stubs = EmitFastDropStubs(page, sizeof(page));
    if (!g_fastDropHook.stubs.ok) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "stub overflow (%u/%u)",
                      g_fastDropHook.stubs.end, static_cast<unsigned>(kFastDropPageSize));
        WriteStatusLog("drop-hook: stub emit overflow end=%u page=%u",
                       g_fastDropHook.stubs.end, static_cast<unsigned>(kFastDropPageSize));
        return false;
    }

    // Bind PyMethodDef.ml_meth to our emitted Stub 5 landing callback proxy.
    const uint64_t proxyFnVa = remoteVa + g_fastDropHook.stubs.touchGroundProxy;
    std::memcpy(page + offsetof(FastDropSharedData, touchGroundMl) + 8, &proxyFnVa, sizeof(proxyFnVa));

    if (!SilentWriteRaw(remoteVa, page, sizeof(page))) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "stub write failed");
        return false;
    }
    FlushInstructionCache(g_proc, remote, sizeof(page));

    g_fastDropHook.remotePage   = remoteVa;
    g_fastDropHook.boundBase    = base;
    g_fastDropHook.patchedMask  = 0;
    g_fastDropHook.mirroredMask = 0;
    g_fastDropHook.installed    = false;

    if (!RefreshFastDropPatches(false)) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        g_fastDropHook.remotePage = 0;
        g_fastDropHook.boundBase = 0;
        g_fastDropHook.stubs = FastDropStubMap{};
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus), "slot patch failed");
        return false;
    }

    g_fastDropHook.installed    = true;
    g_fastDropHook.lastVerifyMs = GetTickCount64();
    WriteStatusLog("drop-hook: installed page=0x%llX stubs=0x%X..0x%X mask=0x%X ready=%d",
                   static_cast<unsigned long long>(remoteVa),
                   g_fastDropHook.stubs.fall, g_fastDropHook.stubs.end,
                   g_fastDropHook.patchedMask, readyCount);
    std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                  "hooked (0x%X) | standby", g_fastDropHook.patchedMask);
    return true;
}

void DisarmFastDropHook(const Settings& s)
{
    if (!s.fastDropArmed && !s.fastSpeedEnabled) {
        UninstallFastDropHook();
        return;
    }
    if (g_fastDropHook.installed && g_fastDropHook.remotePage) {
        const uint32_t zero = 0u;
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, armed),
                       &zero, sizeof(zero));
        if (!s.fastDropArmed)
            RestoreFastDropCharFromHost(g_fastDropHook.remotePage);
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                      "hooked (0x%X) | standby", g_fastDropHook.patchedMask);
    }
}

void DisarmFastSpeed(const Settings& s)
{
    g_fastSpeedActive = false;
    g_fastSpeedPrevActive = false;
    g_fastSpeedNoFallActive = false;
    if (g_fastDropHook.installed && g_fastDropHook.remotePage) {
        const uint32_t zero = 0u;
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, moveSpeedArmed),
                       &zero, sizeof(zero));
        SilentWriteRaw(g_fastDropHook.remotePage + offsetof(FastDropSharedData, moveSpeedNoFall),
                       &zero, sizeof(zero));
        RestoreFastSpeedWalkFromHost(g_fastDropHook.remotePage);
        RestoreFastSpeedNoFallFromHost(g_fastDropHook.remotePage);
    }
    if (!s.fastDropArmed && !s.fastSpeedEnabled)
        UninstallFastDropHook();
    std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                  "OFF - %s toggles in game", KeyName(s.fastSpeedKey));
}

void ShutdownFastDropHook()
{
    UninstallFastDropHook();
}

void FastDropReleaseInputs(const char* why)
{
    if (!g_fastDropWCtrl)
        return;
    g_fastDropWCtrl = false;

    // If the player is physically holding W himself, his own key-up is the one
    // the game should see. Ours would cancel a key he never let go of.
    if ((GetAsyncKeyState(kFastDropForwardVk) & 0x8000) != 0)
        return;

    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = static_cast<WORD>(kFastDropForwardVk);
    in.ki.wScan = static_cast<WORD>(kFastDropForwardScan);
    in.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
    if (why)
        WriteStatusLog("drop: W up (%s)", why);
}

void FastDropHoldForward()
{
    if (g_fastDropWCtrl)
        return;
    // Scancode form, with the VK filled in: raw input and DirectInput both read
    // the scan code, while anything polling GetAsyncKeyState still sees 0x57
    // because the system derives it from the scan code it was handed.
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = static_cast<WORD>(kFastDropForwardVk);
    in.ki.wScan = static_cast<WORD>(kFastDropForwardScan);
    in.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (SendInput(1, &in, sizeof(INPUT)) == 1) {
        g_fastDropWCtrl = true;
        WriteStatusLog("drop: W down (freefall dive)");
    }
}

void ApplyForceDrop(Camera& cam, EntityList& entities, Settings& s, int height)
{
    const Entity* self = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) { self = &e; break; }
    }

    const bool aimOwnsView = s.aimbot &&
        ((s.aimKey != 0 && (GetAsyncKeyState(s.aimKey) & 0x8000) != 0) ||
         (s.aimAlsoLmb && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0));

    const ULONGLONG now = GetTickCount64();

    if (!s.fastDropArmed) {
        DisarmFastDropHook(s);
        FastDropReleaseInputs("disarmed");
        g_fastDropActive = false;
        if (g_fastDropLastPhase != -1)
            WriteStatusLog("drop: off");
        g_fastDropLastPhase = -1;
        std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                      "off - %s %s it in game",
                      KeyName(s.fastDropKey),
                      s.fastDropHoldMode ? "holds" : "toggles");
        return;
    }

    const bool hookOk = EnsureFastDropHookInstalled();
    if (hookOk && g_fastDropHook.remotePage) {
        FastDropTelemetry tel{};
        if (ReadMem(g_fastDropHook.remotePage + offsetof(FastDropSharedData, walkCalls),
                    &tel, sizeof(tel))) {
            g_fastDropWalkCalls       = tel.walkCalls;
            g_fastDropWalkMods        = tel.walkMods;
            g_fastDropFallCalls       = tel.fallCalls;
            g_fastDropFallMods        = tel.fallMods;
            g_fastDropGravCalls       = tel.gravCalls;
            g_fastDropGravMods        = tel.gravMods;
            g_fastDropVVelCalls       = tel.vvelCalls;
            g_fastDropVVelMods        = tel.vvelMods;
            g_fastDropRestores        = tel.restores;
            g_fastDropDistSkips       = tel.distSkips;
            g_fastDropLastOrigFall    = tel.lastOrigFall;
            g_fastDropLastAppliedFall = tel.lastAppliedFall;
            g_fastDropLastOrigGrav    = tel.lastOrigGrav;
            g_fastDropLastOrigWalkY   = tel.lastOrigWalkY;
            g_fastDropLastOrigVVel    = tel.lastOrigVVel;
        }
    }

    auto publishHook = [&](bool wantArmed, const float* localPos, float speedMult) {
        if (!hookOk || !g_fastDropHook.remotePage)
            return;
        FastDropFrameUpdate upd{};
        upd.armed              = 0u;
        upd.allowLocalPosCheck = localPos ? 1u : 0u;
        upd.speedMult          = (std::max)(1.0f, (std::min)(6.0f, speedMult));
        upd.minBoostFall       = 0.0f;
        if (localPos) {
            upd.localPos[0] = localPos[0];
            upd.localPos[1] = localPos[1];
            upd.localPos[2] = localPos[2];
        }
        upd.localMaxDistSq     = 10000.0f;
        upd.minNegVel          = -0.5f;
        upd.minPosFall         = 0.5f;
        const uint64_t page = g_fastDropHook.remotePage;
        SilentWriteRaw(page + offsetof(FastDropSharedData, armed), &upd, sizeof(upd));
        if (wantArmed) {
            const uint32_t one = 1u;
            SilentWriteRaw(page + offsetof(FastDropSharedData, armed), &one, sizeof(one));
        }
    };

    if (!self || !self->address) {
        publishHook(false, nullptr, s.fastDropSpeedMult);
        FastDropReleaseInputs("no avatar");
        g_fastDropActive = false;
        if (hookOk)
            std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                          "hooked (0x%X) | standby", g_fastDropHook.patchedMask);
        if (g_fastDropLastPhase != -2)
            WriteStatusLog("drop: armed, no local avatar yet (lobby or menu)");
        g_fastDropLastPhase = -2;
        std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                      "armed - waiting for your avatar");
        return;
    }

    // fallRate is world units per second; 10 units = 1 m.
    const float rateMps = self->fallRate * 0.1f;
    const int prevPhase = g_fastDropLastPhase;
    g_fastDropLastPhase = self->airPhase;
    if (prevPhase != self->airPhase)
        WriteStatusLog("drop: phase %d -> %d (fall %.1f m/s)",
                       prevPhase, self->airPhase, static_cast<double>(rateMps));

    const bool inFreefall = (self->airPhase == 2);
    const bool inCanopy   = (self->airPhase == 3 && s.fastDropCanopy);
    const bool inAirBoost = inFreefall || inCanopy;

    if (!inAirBoost) {
        publishHook(false, self->pos, s.fastDropSpeedMult);
        FastDropReleaseInputs(self->airPhase == 3 ? "canopy" : "not airborne");
        g_fastDropActive = false;
        if (hookOk)
            std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                          "hooked (0x%X) | standby", g_fastDropHook.patchedMask);
        if (self->airPhase == 3)
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "canopy open - canopy boost off (peak %.1f m/s)",
                          static_cast<double>(g_fastDropPeakRate));
        else if (self->airPhase == 1)
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "armed (%.1fx) - still on the drop plane",
                          static_cast<double>(s.fastDropSpeedMult));
        else
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "armed (%.1fx) - airborne only (jump first)",
                          static_cast<double>(s.fastDropSpeedMult));
        return;
    }

    const bool keyHeld = (s.fastDropKey != 0 &&
                          ((GetAsyncKeyState(s.fastDropKey) & 0x8000) != 0));
    const bool keyActive = !s.fastDropHoldMode || keyHeld;

    if (!keyActive) {
        publishHook(false, self->pos, s.fastDropSpeedMult);
        FastDropReleaseInputs("hold key up");
        g_fastDropActive = false;
        if (hookOk)
            std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                          "hooked (0x%X) | hold %s",
                          g_fastDropHook.patchedMask, KeyName(s.fastDropKey));
        std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                      "airborne (%.1f m/s) - hold %s for %.1fx drop",
                      static_cast<double>(rateMps), KeyName(s.fastDropKey),
                      static_cast<double>(s.fastDropSpeedMult));
        return;
    }

    if (g_menuOpen) {
        publishHook(false, self->pos, s.fastDropSpeedMult);
        FastDropReleaseInputs("menu open");
        g_fastDropActive = false;
        if (hookOk)
            std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                          "hooked (0x%X) | paused (menu)", g_fastDropHook.patchedMask);
        std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                      "AIRBORNE - menu has focus (%.1f m/s)",
                      static_cast<double>(rateMps));
        return;
    }

    const bool prevAirBoost = (prevPhase == 2) || (prevPhase == 3 && s.fastDropCanopy);
    if (!prevAirBoost) {
        g_fastDropBaseRate = rateMps;
        g_fastDropPeakRate = rateMps;
        g_fastDropWrites = 0;
        g_fastDropHavePrevPitch = false;
        g_fastDropLastStepDeg = 0.0f;
        g_fastDropWrongWay = 0;
        WriteStatusLog("drop: engaged phase=%d fall=%.1f m/s mult=%.2fx canopy=%d assist=%d",
                       self->airPhase, static_cast<double>(rateMps),
                       static_cast<double>(s.fastDropSpeedMult),
                       s.fastDropCanopy ? 1 : 0, s.fastDropDiveAssist ? 1 : 0);
    }

    const float mult = (std::max)(1.0f, (std::min)(6.0f, s.fastDropSpeedMult));
    const bool wantPhys = hookOk && (mult > 1.01f);
    publishHook(wantPhys, self->pos, mult);

    // Optional SendInput dive assist (freefall only)
    int dy = 0;
    float curPitchDeg = 0.0f;
    bool haveCurPitch = false;
    if (s.fastDropDiveAssist && inFreefall) {
        if (cam.valid && std::isfinite(cam.basis[7])) {
            const float fwdY = (std::max)(-1.0f, (std::min)(1.0f, cam.basis[7]));
            curPitchDeg = -std::asin(fwdY) * kRadToDeg;
            haveCurPitch = std::isfinite(curPitchDeg);
        }

        const float diveDeg = (std::max)(20.0f, (std::min)(85.0f, s.fastDropPitchDeg));
        if (haveCurPitch && g_fastDropHavePrevPitch && g_fastDropLastStepDeg != 0.0f) {
            const float movedDeg = curPitchDeg - g_fastDropPrevPitchDeg;
            const float askedDeg = g_fastDropLastStepDeg * static_cast<float>(g_fastDropSign);
            if (movedDeg * askedDeg < -0.20f) {
                if (++g_fastDropWrongWay >= 3) {
                    g_fastDropSign = -g_fastDropSign;
                    g_fastDropWrongWay = 0;
                    if (!g_fastDropSignLogged) {
                        g_fastDropSignLogged = true;
                        WriteStatusLog("drop: mouse dy is inverted here, sign -> %d",
                                       g_fastDropSign);
                    }
                }
            } else {
                g_fastDropWrongWay = 0;
            }
        }

        float stepDeg = 0.0f;
        constexpr int kFastDropMaxPushes = 600;
        if (haveCurPitch && !aimOwnsView && g_fastDropWrites < kFastDropMaxPushes) {
            const float errDeg = diveDeg - curPitchDeg;
            if (std::fabs(errDeg) > kFastDropDeadZoneDeg) {
                stepDeg = errDeg * 0.5f;
                stepDeg = (std::max)(-12.0f, (std::min)(12.0f, stepDeg));
                const float cap = std::fabs(errDeg) * 0.90f;
                if (std::fabs(stepDeg) > cap)
                    stepDeg = (stepDeg > 0.0f) ? cap : -cap;

                const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
                const float pxPerDegY = (projY * static_cast<float>(height) * 0.5f) * kDegToRad;
                const float gain = (std::max)(0.25f, (std::min)(4.0f, s.aimGain));
                const float px = stepDeg * pxPerDegY * gain;
                if (std::isfinite(px)) {
                    const float capped = (std::max)(-240.0f, (std::min)(240.0f, px));
                    if (std::fabs(capped) >= 0.65f)
                        dy = static_cast<int>(std::lround(capped)) * g_fastDropSign;
                }
            }
        }

        if (dy != 0) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = 0;
            in.mi.dy = static_cast<LONG>(dy);
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            if (SendInput(1, &in, sizeof(INPUT)) == 1) {
                ++g_fastDropWrites;
                g_fastDropLastStepDeg = stepDeg;
                g_fastDropPrevPitchDeg = curPitchDeg;
                g_fastDropHavePrevPitch = true;
            }
        }

        if (s.fastDropHoldW)
            FastDropHoldForward();
        else
            FastDropReleaseInputs("hold W off");
    } else {
        FastDropReleaseInputs("assist inactive");
    }

    g_fastDropActive = wantPhys || (dy != 0) || g_fastDropWCtrl;
    if (g_fastDropActive)
        g_fastDropAnyWrite = true;
    if (rateMps > g_fastDropPeakRate)
        g_fastDropPeakRate = rateMps;

    if (hookOk) {
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                      "hooked (0x%X) | %s %.1fx",
                      g_fastDropHook.patchedMask,
                      wantPhys ? "ACTIVE" : "standby",
                      static_cast<double>(mult));
    }

    std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                  "%s %.1fx - %.1f m/s (engaged %.1f, peak %.1f)%s",
                  inCanopy ? "CANOPY" : "FREEFALL",
                  static_cast<double>(mult),
                  static_cast<double>(rateMps),
                  static_cast<double>(g_fastDropBaseRate),
                  static_cast<double>(g_fastDropPeakRate),
                  g_fastDropWCtrl ? " +W" : "");

    if (now - g_fastDropLogMs >= 1000) {
        g_fastDropLogMs = now;
        WriteStatusLog("drop: phase=%d rate=%.1f peak=%.1f mult=%.2fx mask=0x%X w=%u/%u f=%u/%u g=%u/%u v=%u/%u rst=%u skip=%u fall=%.1f->%.1f grav=%.1f wy=%.1f vv=%.1f",
                       self->airPhase,
                       static_cast<double>(rateMps),
                       static_cast<double>(g_fastDropPeakRate),
                       static_cast<double>(mult),
                       g_fastDropHook.patchedMask,
                       g_fastDropWalkCalls, g_fastDropWalkMods,
                       g_fastDropFallCalls, g_fastDropFallMods,
                       g_fastDropGravCalls, g_fastDropGravMods,
                       g_fastDropVVelCalls, g_fastDropVVelMods,
                       g_fastDropRestores, g_fastDropDistSkips,
                       static_cast<double>(g_fastDropLastOrigFall),
                       static_cast<double>(g_fastDropLastAppliedFall),
                       static_cast<double>(g_fastDropLastOrigGrav),
                       static_cast<double>(g_fastDropLastOrigWalkY),
                       static_cast<double>(g_fastDropLastOrigVVel));
    }
}

void UpdateFastSpeed(EntityList& entities, Settings& s)
{
    if (!s.fastSpeedEnabled) {
        if (g_fastSpeedPrevActive || g_fastSpeedActive)
            DisarmFastSpeed(s);
        else if (!s.fastDropArmed && g_fastDropHook.installed)
            UninstallFastDropHook();
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "OFF - %s toggles in game", KeyName(s.fastSpeedKey));
        return;
    }

    const bool hookOk = EnsureFastDropHookInstalled();
    if (!hookOk || !g_fastDropHook.remotePage) {
        g_fastSpeedActive = false;
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ON (%.2fx) - waiting (%s)",
                      static_cast<double>(s.fastSpeedMult), g_fastDropHookStatus);
        return;
    }

    const Entity* self = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) { self = &e; break; }
    }

    const uint64_t page = g_fastDropHook.remotePage;

    // When Fast Drop is off, Fast Speed keeps localPos updated so the shared
    // Character distance filter stays locked onto the local player.
    if (!s.fastDropArmed) {
        const uint32_t hasPos = (self && self->address) ? 1u : 0u;
        SilentWriteRaw(page + offsetof(FastDropSharedData, allowLocalPosCheck),
                       &hasPos, sizeof(hasPos));
        if (hasPos) {
            SilentWriteRaw(page + offsetof(FastDropSharedData, localPos),
                           self->pos, sizeof(self->pos));
        }
    }

    const float mult = (std::max)(0.25f, (std::min)(5.00f, s.fastSpeedMult));
    const bool wantActive = (self && self->address) && (std::fabs(mult - 1.0f) > 0.005f);
    // Engage No-Fall protection while on foot (airPhase == 0) and Fast Drop is not
    // actively boosting a freefall/canopy descent.
    const bool wantNoFall = s.fastSpeedNoFall && (self && self->address) &&
                            (self->airPhase == 0) && !g_fastDropActive;

    // Two-step publish on Fast Speed's own block (+0xE8..+0xF7): never touches
    // Fast Drop's armed flag or dive boost parameters.
    FastSpeedFrameUpdate upd{};
    upd.moveSpeedArmed  = 0u;
    upd.moveSpeedMult   = mult;
    upd.moveSpeedMinSq  = 1.0e-4f;
    upd.moveSpeedNoFall = wantNoFall ? 1u : 0u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedArmed), &upd, sizeof(upd));
    if (wantActive) {
        const uint32_t one = 1u;
        SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedArmed), &one, sizeof(one));
    }

    if (!wantNoFall && g_fastSpeedNoFallActive)
        RestoreFastSpeedNoFallFromHost(page);
    g_fastSpeedNoFallActive = wantNoFall;

    // Immediate mid-run response when toggling or adjusting the speed slider.
    if (wantActive != g_fastSpeedPrevActive || std::fabs(mult - g_fastSpeedPrevMult) > 0.001f) {
        SyncFastSpeedLiveWalk(page, wantActive, mult);
        g_fastSpeedPrevActive = wantActive;
        g_fastSpeedPrevMult   = mult;
    }
    g_fastSpeedActive = wantActive;

    FastSpeedTelemetry tel{};
    if (ReadMem(page + offsetof(FastDropSharedData, moveSpeedCalls), &tel, sizeof(tel))) {
        g_fastSpeedCalls       = tel.moveSpeedCalls;
        g_fastSpeedMods        = tel.moveSpeedMods;
        g_fastSpeedVelIntCalls = tel.velIntCalls;
        g_fastSpeedRestores    = tel.moveSpeedRestores;
        g_fastSpeedOrigMps     = std::sqrt(tel.lastOrigWalkX * tel.lastOrigWalkX +
                                           tel.lastOrigWalkZ * tel.lastOrigWalkZ) * 0.1f;
        g_fastSpeedAppliedMps  = std::sqrt(tel.lastAppliedSpdX * tel.lastAppliedSpdX +
                                           tel.lastAppliedSpdZ * tel.lastAppliedSpdZ) * 0.1f;
    }
    Read(page + offsetof(FastDropSharedData, moveSpeedNoFallHits), g_fastSpeedNoFallClamps);

    if (!self || !self->address) {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ON (%.2fx) - waiting for your avatar", static_cast<double>(mult));
    } else if (!wantActive && !wantNoFall) {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ON (1.00x normal) - %s toggles", KeyName(s.fastSpeedKey));
    } else if (!wantActive && wantNoFall) {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ON (1.00x) | NO-FALL ACTIVE (%u clamps)", g_fastSpeedNoFallClamps);
    } else {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ACTIVE %.2fx%s - %.1f -> %.1f m/s (%s)",
                      static_cast<double>(mult),
                      wantNoFall ? " +NO-FALL" : "",
                      static_cast<double>(g_fastSpeedOrigMps),
                      static_cast<double>(g_fastSpeedAppliedMps),
                      KeyName(s.fastSpeedKey));
    }

    const ULONGLONG now = GetTickCount64();
    if (wantActive && now - g_fastSpeedLogMs >= 1000) {
        g_fastSpeedLogMs = now;
        uint64_t ch = 0;
        uint8_t rm = 0;
        if (Read(page + offsetof(FastDropSharedData, trackedChar), ch) && ch)
            Read(ch + 0x258u, rm);
        WriteStatusLog("speed: active mult=%.2fx mask=0x%X calls=%u mods=%u vi=%u rst=%u rm=%u mps=%.1f->%.1f",
                       static_cast<double>(mult),
                       g_fastDropHook.patchedMask,
                       g_fastSpeedCalls, g_fastSpeedMods,
                       g_fastSpeedVelIntCalls, g_fastSpeedRestores,
                       static_cast<unsigned>(rm),
                       static_cast<double>(g_fastSpeedOrigMps),
                       static_cast<double>(g_fastSpeedAppliedMps));
    }
}

// Direct zero-walk transform refresh executed right alongside the final camera
// sample inside ExecuteGameFrame. Updates live SpaceNode world matrices, bone
// poses, vehicle roots, and un-rigged entity positions in a single microsecond
// burst so moving vehicles and sprinting players stay locked to the exact same
// instant as the camera view/projection matrix.
void RefreshLiveTransformsBeforeRender(EntityList& entities, const Camera& cam)
{
    if (!cam.valid || entities.items.empty())
        return;

    auto updateDist = [&](Entity& e) {
        const float dx = e.pos[0] - cam.eye[0];
        const float dy = e.pos[1] - cam.eye[1];
        const float dz = e.pos[2] - cam.eye[2];
        e.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    // 1. Refresh every active vehicle's live SpaceNode worldMatrix (or +0x1C fallback).
    std::unordered_map<uint32_t, const Entity*> freshVeh;
    for (auto& e : entities.items) {
        if (!e.isVehicle)
            continue;
        if (e.spaceNode) {
            float newMat[16]{};
            if (ReadMem(e.spaceNode + kSpaceNodeWorldMatrix, newMat, sizeof(newMat))) {
                bool ok = true;
                for (int i = 0; i < 16; ++i) {
                    if (!std::isfinite(newMat[i])) { ok = false; break; }
                }
                if (ok) {
                    std::memcpy(e.worldMatrix, newMat, sizeof(e.worldMatrix));
                    e.pos[0] = newMat[12];
                    e.pos[1] = newMat[13];
                    e.pos[2] = newMat[14];
                    e.hasWorldMatrix = true;
                    const float fwdLen = std::hypot(newMat[8], newMat[10]);
                    if (fwdLen > 0.25f)
                        e.yaw = std::atan2(newMat[8], newMat[10]);
                    updateDist(e);
                }
            }
        } else if (e.address) {
            float np[3]{};
            if (ReadMem(e.address + kEntityPosition, np, sizeof(np)) &&
                std::isfinite(np[0]) && std::isfinite(np[1]) && std::isfinite(np[2])) {
                std::memcpy(e.pos, np, sizeof(e.pos));
                float ny = e.yaw;
                if (Read(e.address + kEntityYaw, ny) && std::isfinite(ny))
                    e.yaw = ny;
                updateDist(e);
            }
        }
        freshVeh[e.id] = &e;
    }

    // 2. Refresh every active character directly from its SpaceNode / parent vehicle / entity root.
    for (auto& e : entities.items) {
        if (e.isVehicle || e.isProp || e.isDead || e.isObserver || e.inPlane)
            continue;

        if (e.poseFromRig && e.skelIndex >= 0 &&
            static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
            FrameSkeleton& fs = g_frameSkeletons[static_cast<size_t>(e.skelIndex)];
            if (fs.spaceNode) {
                float newMat[16]{};
                if (ReadMem(fs.spaceNode + kSpaceNodeWorldMatrix, newMat, sizeof(newMat))) {
                    bool ok = true;
                    for (int i = 0; i < 16; ++i) {
                        if (!std::isfinite(newMat[i])) { ok = false; break; }
                    }
                    if (ok) {
                        const float dx = newMat[12] - fs.worldMatrix[12];
                        const float dy = newMat[13] - fs.worldMatrix[13];
                        const float dz = newMat[14] - fs.worldMatrix[14];
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        const float rotDiff = std::fabs(newMat[0] - fs.worldMatrix[0]) +
                                              std::fabs(newMat[8] - fs.worldMatrix[8]) +
                                              std::fabs(newMat[10] - fs.worldMatrix[10]);
                        if (d2 < 250.0f * 250.0f && (d2 > 1e-4f || rotDiff > 1e-3f || e.riding)) {
                            const bool hadGrip = e.pose.hasWeaponGrip;
                            const bool hadMuz  = e.pose.hasWeaponMuzzle;
                            float oldGrip[3]{}, oldMuz[3]{};
                            if (hadGrip) std::memcpy(oldGrip, e.pose.weaponGrip, sizeof(oldGrip));
                            if (hadMuz)  std::memcpy(oldMuz,  e.pose.weaponMuzzle, sizeof(oldMuz));

                            std::memcpy(fs.worldMatrix, newMat, sizeof(fs.worldMatrix));
                            fs.origin[0] = newMat[12];
                            fs.origin[1] = newMat[13];
                            fs.origin[2] = newMat[14];
                            std::memcpy(e.worldMatrix, newMat, sizeof(e.worldMatrix));
                            std::memcpy(e.pos, fs.origin, sizeof(e.pos));
                            updateDist(e);

                            LiveSkeletonPose freshPose;
                            if (ReadLiveSkeletonPose(fs, freshPose, false)) {
                                if (hadGrip) {
                                    freshPose.hasWeaponGrip = true;
                                    freshPose.weaponGrip[0] = oldGrip[0] + dx;
                                    freshPose.weaponGrip[1] = oldGrip[1] + dy;
                                    freshPose.weaponGrip[2] = oldGrip[2] + dz;
                                }
                                if (hadMuz) {
                                    freshPose.hasWeaponMuzzle = true;
                                    freshPose.weaponMuzzle[0] = oldMuz[0] + dx;
                                    freshPose.weaponMuzzle[1] = oldMuz[1] + dy;
                                    freshPose.weaponMuzzle[2] = oldMuz[2] + dz;
                                }
                                e.pose = freshPose;
                            } else if (e.hasPose) {
                                auto shiftPt = [&](float p[3]) { p[0] += dx; p[1] += dy; p[2] += dz; };
                                if (e.pose.hasHead)         shiftPt(e.pose.headPos);
                                if (e.pose.hasHeadTop)      shiftPt(e.pose.headTop);
                                if (e.pose.hasPelvis)       shiftPt(e.pose.pelvisPos);
                                if (e.pose.hasFootL)        shiftPt(e.pose.footLPos);
                                if (e.pose.hasFootR)        shiftPt(e.pose.footRPos);
                                if (e.pose.hasWristR)       shiftPt(e.pose.wristR);
                                if (e.pose.hasWeaponGrip)   shiftPt(e.pose.weaponGrip);
                                if (e.pose.hasWeaponMuzzle) shiftPt(e.pose.weaponMuzzle);
                                for (int si = 0; si < e.pose.segmentCount; ++si) {
                                    shiftPt(e.pose.segments[si].a);
                                    shiftPt(e.pose.segments[si].b);
                                }
                            }
                        }
                    }
                }
            }
            continue;
        }

        if (e.riding && e.vehicleEntId != 0) {
            auto vit = freshVeh.find(e.vehicleEntId);
            if (vit != freshVeh.end()) {
                const Entity& v = *vit->second;
                const float oldPos[3] = { e.pos[0], e.pos[1], e.pos[2] };
                ComputeVehicleSeatPos(v, e.seatIndex, e.pos);
                e.yaw = v.yaw;
                e.hasWorldMatrix = v.hasWorldMatrix;
                if (v.hasWorldMatrix)
                    std::memcpy(e.worldMatrix, v.worldMatrix, sizeof(e.worldMatrix));
                updateDist(e);
                if (e.hasPose) {
                    const float dx = e.pos[0] - oldPos[0];
                    const float dy = e.pos[1] - oldPos[1];
                    const float dz = e.pos[2] - oldPos[2];
                    if (dx * dx + dy * dy + dz * dz < 120.0f * 120.0f) {
                        BuildSeatedPlaceholderSkeleton(e.pos, e.yaw, e.pose);
                    }
                }
            }
            continue;
        }

        if (!e.synthetic && e.address) {
            float np[3]{};
            if (ReadMem(e.address + kEntityPosition, np, sizeof(np)) &&
                std::isfinite(np[0]) && std::isfinite(np[1]) && std::isfinite(np[2])) {
                const float dx = np[0] - e.pos[0];
                const float dy = np[1] - e.pos[1];
                const float dz = np[2] - e.pos[2];
                if (dx * dx + dy * dy + dz * dz < 120.0f * 120.0f) {
                    std::memcpy(e.pos, np, sizeof(e.pos));
                    updateDist(e);
                    if (e.hasPose) {
                        auto shiftPt = [&](float p[3]) { p[0] += dx; p[1] += dy; p[2] += dz; };
                        if (e.pose.hasHead)         shiftPt(e.pose.headPos);
                        if (e.pose.hasHeadTop)      shiftPt(e.pose.headTop);
                        if (e.pose.hasPelvis)       shiftPt(e.pose.pelvisPos);
                        if (e.pose.hasFootL)        shiftPt(e.pose.footLPos);
                        if (e.pose.hasFootR)        shiftPt(e.pose.footRPos);
                        if (e.pose.hasWristR)       shiftPt(e.pose.wristR);
                        if (e.pose.hasWeaponGrip)   shiftPt(e.pose.weaponGrip);
                        if (e.pose.hasWeaponMuzzle) shiftPt(e.pose.weaponMuzzle);
                        for (int si = 0; si < e.pose.segmentCount; ++si) {
                            shiftPt(e.pose.segments[si].a);
                            shiftPt(e.pose.segments[si].b);
                        }
                    }
                }
            }
        }
    }
}

void ExecuteGameFrame(Overlay& ov, Settings& settings, Camera& live,
                      EntityList& entities, int width, int height)
{
    g_allowWrites = (settings.aimbot && settings.aimMode == 1);

    // Refresh live vehicle/character SpaceNode world matrices & poses together
    // with the camera right before aim & render so entity/skeleton walk time
    // never desynchronizes fast vehicles or mouse turns.
    if (live.valid) {
        RefreshLiveTransformsBeforeRender(entities, live);
        Camera freshCam = live;
        if (ResolveCamera(freshCam)) {
            freshCam.projFromEngine = ReadEngineProjection(freshCam, freshCam.proj);
            if (!freshCam.projFromEngine)
                BuildProjection(freshCam, width, height);
            ApplyCameraFov(freshCam, entities, settings, width, height);
            live = freshCam;
        }
    }

    UpdateSilentAim(live, entities, settings);
    UpdateAimbot(live, entities, settings, width, height);
    // After the aim, so a held aim key always wins the view: force down only
    // ever writes pitch on frames where nothing else is steering.
    ApplyForceDrop(live, entities, settings, height);
    UpdateFastSpeed(entities, settings);

    // Final microsecond camera snap right before projection/draw so mouse
    // movement during targeting never shears the rendered frame.
    if (live.valid) {
        Camera drawCam = live;
        if (ResolveCamera(drawCam)) {
            drawCam.projFromEngine = ReadEngineProjection(drawCam, drawCam.proj);
            if (!drawCam.projFromEngine)
                BuildProjection(drawCam, width, height);
            live = drawCam;
        }
    }

    // A requested screenshot has to contain the menu, so when the menu is closed
    // it is opened for exactly this frame: drawn, presented, copied, closed.
    const bool forceMenu = g_screenshotPending && settings.screenshotIncludeMenu && !g_menuOpen;
    if (forceMenu) {
        g_menuOpen = true;
        g_screenshotForcedMenu = true;
        LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE,
                          ex & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));
    }

    RenderFrame(ov, settings, live, entities, width, height);

    if (g_screenshotPending)
        RunPendingScreenshot(ov, forceMenu);
}

// Pure SEH trampoline (no C++ unwind objects in scope) so a single bad frame
// or transient fault logs once and skips instead of terminating the overlay.
bool ExecuteGameFrameGuarded(Overlay* ov, Settings* settings, Camera* live,
                             EntityList* entities, int width, int height,
                             DWORD* outExceptionCode)
{
    __try {
        ExecuteGameFrame(*ov, *settings, *live, *entities, width, height);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outExceptionCode)
            *outExceptionCode = GetExceptionCode();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Entry
// ---------------------------------------------------------------------------

void WriteStatusLog(const char* fmt, ...)
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos) p.resize(slash + 1);
    p += "rosesp_status.log";
    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "a") != 0 || !f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::fprintf(f, "[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}

void TerminateOtherRosEspInstances()
{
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

// ---------------------------------------------------------------------------
// Screenshots
//
// The game paints its own frame and the overlay is a separate layered window on
// top of it, so copying the desktop region is the only way to get both into one
// image. Three things decide whether that actually works:
//
//   CAPTUREBLT  BitBlt skips layered windows without it. That is the difference
//               between a screenshot of the game and a screenshot of the cheat.
//   affinity    Stream proof sets WDA_EXCLUDEFROMCAPTURE, which hides the window
//               from every capture path, GDI included. The window only has to be
//               capturable for the microseconds the blit takes, so it is dropped
//               to WDA_NONE for the grab and put straight back - a screenshot of
//               the menu still works on a stream-proof build.
//   flush       the blit reads the composed desktop, which lags the Present by a
//               frame. DwmFlush before the grab makes the captured frame the one
//               that was just drawn.
//
// A black result means exclusive fullscreen: DWM does not own the swap chain
// there, so there is nothing on the desktop to copy. Borderless works.
// ---------------------------------------------------------------------------

std::string ScreenshotDir()
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    p += "screenshots";
    CreateDirectoryA(p.c_str(), nullptr);
    return p;
}

// WIC keeps a PNG encoder behind COM. The overlay thread never initialised it,
// so this does it once, on first use, and tolerates a mode that is already set.
bool EnsureComForWic()
{
    static const bool ready = [] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }();
    return ready;
}

bool WritePng(const wchar_t* path, const uint8_t* bgra, UINT width, UINT height, UINT stride)
{
    if (!EnsureComForWic())
        return false;

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    bool ok = false;

    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) &&
        SUCCEEDED(frame->Initialize(props)) &&
        SUCCEEDED(frame->SetSize(width, height))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) && fmt == GUID_WICPixelFormat32bppBGRA)
            ok = SUCCEEDED(frame->WritePixels(height, stride, stride * height,
                                              const_cast<BYTE*>(bgra))) &&
                 SUCCEEDED(frame->Commit()) &&
                 SUCCEEDED(encoder->Commit());
    }

    if (props)   props->Release();
    if (frame)   frame->Release();
    if (encoder) encoder->Release();
    if (stream)  stream->Release();
    if (factory) factory->Release();
    return ok;
}

struct ShotResult {
    bool ok = false;
    bool black = false;
    std::string name;   // file name, for the confirmation toast
    std::string error;
};

// One timestamped file per capture, numbered on collision so two shots inside
// the same second both survive.
std::wstring NextScreenshotPath(std::string& nameOut)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const std::string dir = ScreenshotDir();

    for (int n = 1; n <= 99; ++n) {
        char name[64]{};
        if (n == 1)
            std::snprintf(name, sizeof(name), "rosesp_%04u%02u%02u_%02u%02u%02u.png",
                          static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                          static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                          static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond));
        else
            std::snprintf(name, sizeof(name), "rosesp_%04u%02u%02u_%02u%02u%02u_%d.png",
                          static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                          static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                          static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond), n);

        const std::string full = dir + "\\" + name;
        if (GetFileAttributesA(full.c_str()) == INVALID_FILE_ATTRIBUTES) {
            nameOut = name;
            wchar_t wide[MAX_PATH * 2]{};
            MultiByteToWideChar(CP_UTF8, 0, full.c_str(), -1, wide, MAX_PATH * 2);
            return std::wstring(wide);
        }
    }
    return std::wstring();
}

ShotResult CaptureOverlayRegion(const RECT& rect, HWND overlay)
{
    ShotResult r;
    const int x = rect.left;
    const int y = rect.top;
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        r.error = "bad capture rect";
        return r;
    }

    // Stream proof hides this window from every capture path. Drop the affinity
    // for the blit, restore it after, whatever happens in between.
    DWORD affinity = WDA_NONE;
    bool haveAffinity = false;
    bool dropped = false;
    if (overlay && GetWindowDisplayAffinity(overlay, &affinity)) {
        haveAffinity = true;
        if (affinity != WDA_NONE &&
            SetWindowDisplayAffinity(overlay, WDA_NONE)) {
            dropped = true;
        }
    }

    HDC screen = GetDC(nullptr);
    HDC mem = screen ? CreateCompatibleDC(screen) : nullptr;
    void* bits = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old = nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;   // top-down, matching PNG row order
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    if (mem)
        dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib) {
        old = SelectObject(mem, dib);

        // A window minimized or on a locked session yields nothing; the blit
        // reports failure rather than writing a lie into the file.
        DwmFlush();   // a failed flush must not block the grab
        const bool copied = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) != FALSE;

        if (copied && bits) {
            // GDI leaves the alpha byte undefined; a PNG written with it zeroed
            // is fully transparent, so force it opaque.
            const UINT stride = static_cast<UINT>(w) * 4u;
            uint8_t* px = static_cast<uint8_t*>(bits);
            size_t dark = 0;
            size_t sampled = 0;
            for (UINT row = 0; row < static_cast<UINT>(h); ++row) {
                uint8_t* line = px + static_cast<size_t>(row) * stride;
                for (int col = 0; col < w; ++col) {
                    uint8_t* p = line + static_cast<size_t>(col) * 4u;
                    if (((col | static_cast<int>(row)) & 15) == 0) {
                        ++sampled;
                        if ((p[0] | p[1] | p[2]) == 0)
                            ++dark;
                    }
                    p[3] = 0xFF;
                }
            }
            r.black = sampled > 0 && dark * 100 >= sampled * 98;

            std::string name;
            const std::wstring path = NextScreenshotPath(name);
            if (path.empty()) {
                r.error = "no free file name";
            } else if (WritePng(path.c_str(), px, static_cast<UINT>(w), static_cast<UINT>(h), stride)) {
                r.ok = true;
                r.name = name;
            } else {
                r.error = "png encode failed";
            }
        } else {
            r.error = "screen copy failed";
        }
    } else {
        r.error = "could not allocate the capture surface";
    }

    if (old) SelectObject(mem, old);
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);

    if (dropped && haveAffinity) {
        SetWindowDisplayAffinity(overlay, affinity);
        DWORD restored = WDA_NONE;
        if (GetWindowDisplayAffinity(overlay, &restored))
            g_streamProofAffinity = restored;
    }
    return r;
}

// Runs after the frame that carries the menu has been presented. The overlay
// window is exactly the game's client rect, so its screen rect is the capture
// rect: game pixels, ESP, and menu in one image.
void RunPendingScreenshot(Overlay& ov, bool restoreMenu)
{
    g_screenshotPending = false;

    ShotResult r;
    RECT rect{};
    if (ov.hwnd && GetWindowRect(ov.hwnd, &rect))
        r = CaptureOverlayRegion(rect, ov.hwnd);
    else
        r.error = "no overlay window";

    // The menu was opened only for this frame. Close it and hand the window back
    // its click-through styles so play resumes exactly as it was.
    if (restoreMenu) {
        g_menuOpen = false;
        g_screenshotForcedMenu = false;
        LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE,
                          ex | static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));
    }

    if (r.ok) {
        if (r.black) {
            std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                          "Saved %s - frame is black, run the game borderless", r.name.c_str());
        } else {
            std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                          "Screenshot saved: %s", r.name.c_str());
        }
        WriteStatusLog("shot: %s", r.name.c_str());
    } else {
        std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                      "Screenshot failed: %s", r.error.c_str());
        WriteStatusLog("shot: failed (%s)", r.error.c_str());
    }
    g_screenshotToastUntilMs = GetTickCount64() + 3200;
}

struct HighResTimerGuard {
    using FnTimePeriod = UINT(WINAPI*)(UINT);
    HMODULE hWinmm = nullptr;
    FnTimePeriod pEnd = nullptr;
    bool active = false;

    HighResTimerGuard() {
        hWinmm = LoadLibraryW(L"winmm.dll");
        if (hWinmm) {
            auto pBegin = reinterpret_cast<FnTimePeriod>(GetProcAddress(hWinmm, "timeBeginPeriod"));
            pEnd = reinterpret_cast<FnTimePeriod>(GetProcAddress(hWinmm, "timeEndPeriod"));
            if (pBegin && pEnd && pBegin(1) == 0)
                active = true;
        }
    }
    ~HighResTimerGuard() {
        if (active && pEnd) pEnd(1);
        if (hWinmm) FreeLibrary(hWinmm);
    }
};

// ---------------------------------------------------------------------------
// Frame pacer
// ---------------------------------------------------------------------------
// The old loop slept in whole milliseconds and then spun on SwitchToThread
// until the target QPC time. On a 120 Hz target that spin was most of a frame's
// idle time burning a core, which is exactly the wrong thing on a café box.
// A high-resolution waitable timer (Win10 1803+) sleeps the whole wait and
// leaves only a 300 us spin to land precisely.
struct FramePacer
{
    HANDLE timer = nullptr;
    bool   hiRes = false;

    ~FramePacer()
    {
        if (timer)
            CloseHandle(timer);
    }

    void ensure()
    {
        if (timer)
            return;
        timer = CreateWaitableTimerExW(nullptr, nullptr,
                                       CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);
        if (timer) {
            hiRes = true;
        } else {
            // Older Windows: a plain timer still beats spinning, at the cost of
            // the 1 ms system tick floor.
            timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }

    void waitUntil(double targetSec)
    {
        ensure();
        for (;;) {
            const double rem = targetSec - QpcSec();
            if (rem <= 0.0)
                return;
            if (rem <= 0.0003) {
                SwitchToThread();
                continue;
            }
            if (!timer) {
                Sleep(rem > 0.002 ? static_cast<DWORD>(rem * 1000.0) - 1 : 1);
                continue;
            }
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(rem * 10000000.0);
            if (due.QuadPart >= 0)
                due.QuadPart = -1;
            if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                Sleep(1);
                continue;
            }
            WaitForSingleObject(timer, static_cast<DWORD>(rem * 1000.0) + 3);
        }
    }
};

int Run(const wchar_t* processName)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TerminateOtherRosEspInstances();
    HighResTimerGuard highResTimer;

    bool privOk = EnableDebugPrivilege();
    WriteStatusLog("Start target=%ls privOk=%d force=%d pin=%d menu=%d",
                   processName, privOk ? 1 : 0, g_forceStart ? 1 : 0,
                   g_pinOverlay ? 1 : 0, g_menuOpen ? 1 : 0);
    if (!privOk && !g_forceStart) {
        std::printf("SeDebugPrivilege could not be enabled - run elevated\n");
        return 1;
    }

    Settings settings;
    LoadConfig(settings);
    // One line that proves which budget the run is on. Without it the ini value
    // and the overlay's actual cadence can disagree and nothing says so.
    std::printf("config: low_end=%d  esp=%d  aimbot=%d  silent=%d  esp_key=0x%02X  no_fall=%d  drop_key=0x%02X  drop_spd=%.1fx  drop_canopy=%d  drop_hold=%d  spd=%d  spd_mult=%.2fx  spd_key=0x%02X\n",
                settings.lowEndMode ? 1 : 0, settings.enabled ? 1 : 0,
                settings.aimbot ? 1 : 0, settings.silentAim ? 1 : 0,
                settings.espToggleKey, settings.noFallDamage ? 1 : 0,
                settings.fastDropKey, static_cast<double>(settings.fastDropSpeedMult),
                settings.fastDropCanopy ? 1 : 0, settings.fastDropHoldMode ? 1 : 0,
                settings.fastSpeedEnabled ? 1 : 0, static_cast<double>(settings.fastSpeedMult),
                settings.fastSpeedKey);

    Overlay ov{};
    bool ovCreated = false;
    auto ensureStandbyOverlay = [&](int& w, int& h) -> bool {
        if (!ovCreated) {
            if (!CreateOverlay(ov, GetModuleHandleW(nullptr))) return false;
            ovCreated = true;
        }
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
        // No show, no activate here: this runs at startup while the user may be
        // in any other application, and visibility is owned by the standby
        // loop below, which only paints while the menu is open AND the overlay
        // itself owns the foreground. Showing topmost + SetForegroundWindow
        // here is what put a full-screen window over the desktop before attach.
        SetWindowPos(ov.hwnd, HWND_TOPMOST, 0, 0, w, h, SWP_NOACTIVATE);
        LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
        if (g_menuOpen) ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        else            ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
        SyncStreamProof(ov.hwnd, settings.streamProof, true);
        return true;
    };

    DWORD pid = 0;
    Camera cam{};
    EntityList standbyEntities;
    int standbyW = 0, standbyH = 0;
    ULONGLONG lastProbeMs = 0;
    bool everSawGame = false;
    ULONGLONG gameGoneSinceMs = 0;
    // The run window applies to standby as well. Without this a task launched
    // with --seconds N before the game existed never exited on its own, so every
    // later trigger hit a still-running instance and was silently refused.
    const ULONGLONG standbyDeadlineMs = g_runSeconds
        ? GetTickCount64() + static_cast<ULONGLONG>(g_runSeconds) * 1000ull
        : 0ull;

    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (standbyDeadlineMs && now >= standbyDeadlineMs) {
            std::printf("standby window elapsed without a match - exiting\n");
            return 0;
        }
        if (now - lastProbeMs >= 500) {
            lastProbeMs = now;
            if (!privOk) privOk = EnableDebugPrivilege();
            auto candidatePids = FindProcessIds(processName);
            bool attachedNow = false;
            if (!candidatePids.empty()) {
                everSawGame = true;
                gameGoneSinceMs = 0;
                for (DWORD candPid : candidatePids) {
                    DWORD access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION |
                                   PROCESS_VM_WRITE | PROCESS_VM_OPERATION | SYNCHRONIZE;
                    g_proc = OpenProcess(access, FALSE, candPid);
                    if (!g_proc) {
                        access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | SYNCHRONIZE;
                        g_proc = OpenProcess(access, FALSE, candPid);
                    }
                    if (!g_proc) {
                        access = PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
                        g_proc = OpenProcess(access, FALSE, candPid);
                    }
                    if (!g_proc) {
                        const DWORD openErr = GetLastError();
                        std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ACCESS DENIED (%lu)", openErr);
                        WriteStatusLog("OpenProcess failed pid=%lu err=%lu privOk=%d", candPid, openErr, privOk ? 1 : 0);
                        continue;
                    }
                    // Skip zombie / already-exited ghost processes so we never stick on a dead PID.
                    if (WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
                        CloseHandle(g_proc);
                        g_proc = nullptr;
                        continue;
                    }
                    pid = candPid;
                    g_writeOk = (access & PROCESS_VM_WRITE) != 0;
                    uint64_t imageSize = 0;
                    g_base = ModuleBase(pid, processName, &imageSize);
                    if (g_base) {
                        g_imageLo = g_base;
                        g_imageHi = g_base + imageSize;
                        DetectAndApplyBuildProfile(g_base, imageSize);
                        if (ResolveCamera(cam)) {
                            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ATTACHED (%s)", g_buildProfileName);
                            WriteStatusLog("Attached [%s] pid=%lu base=0x%llX size=0x%llX writeOk=%d",
                                           g_buildProfileName, pid, static_cast<unsigned long long>(g_base),
                                           static_cast<unsigned long long>(imageSize), g_writeOk ? 1 : 0);
                            std::printf("build %s  pid %lu  base 0x%llX  size 0x%llX\n",
                                        g_buildProfileName, pid,
                                        static_cast<unsigned long long>(g_base),
                                        static_cast<unsigned long long>(imageSize));
                            attachedNow = true;
                            break;
                        } else {
                            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "LOBBY (%s)", g_buildProfileName);
                            static uint64_t s_lastLobbyLogBase = 0;
                            if (s_lastLobbyLogBase != g_base) {
                                s_lastLobbyLogBase = g_base;
                                WriteStatusLog("Standby [%s] pid=%lu base=0x%llX size=0x%llX writeOk=%d (waiting match/camera)",
                                               g_buildProfileName, pid, static_cast<unsigned long long>(g_base),
                                               static_cast<unsigned long long>(imageSize), g_writeOk ? 1 : 0);
                            }
                        }
                    } else {
                        std::snprintf(g_attachStatus, sizeof(g_attachStatus), "MODULE WAIT (PID %lu)", pid);
                        static DWORD s_lastModFailPid = 0;
                        if (s_lastModFailPid != pid) {
                            s_lastModFailPid = pid;
                            WriteStatusLog("ModuleBase failed pid=%lu writeOk=%d [%s]", pid, g_writeOk ? 1 : 0, g_modBaseDiag);
                        }
                    }
                    CloseHandle(g_proc);
                    g_proc = nullptr;
                    g_base = 0;
                }
                if (attachedNow)
                    break;
            } else {
                pid = 0;
                std::snprintf(g_attachStatus, sizeof(g_attachStatus), "WAITING FOR GAME");
                if (everSawGame) {
                    if (!gameGoneSinceMs) gameGoneSinceMs = now;
                    else if (now - gameGoneSinceMs >= 2500) {
                        WriteStatusLog("Game process closed during standby - exiting cleanly");
                        return 0;
                    }
                }
            }
            if (!g_forceStart) {
                std::printf("%ls is not running or match not loaded\n", processName);
                return 1;
            }
            if (!ovCreated && !ensureStandbyOverlay(standbyW, standbyH)) {
                return 1;
            }
        }

        if (ovCreated) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) return 0;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            const int bound = PollAimKeyBind();
            if (bound) {
                if (g_bindTarget == 7) { settings.silentToggleKey = bound; g_silentToggleKeyHeld = true; }
                else if (g_bindTarget == 6) { settings.aimToggleKey = bound; g_aimToggleKeyHeld = true; }
                else if (g_bindTarget == 5) { settings.exitKey = bound; g_exitKeyHeld = true; }
                else if (g_bindTarget == 4) { settings.menuKey = bound; g_menuKeyHeld = true; }
                else if (g_bindTarget == 3) { settings.friendKey = bound; }
                else if (g_bindTarget == 1) { settings.silentAimKey = bound; settings.silentAimLmbOnly = true; }
                else if (g_bindTarget == 9) { settings.espToggleKey = bound; g_espToggleKeyHeld = true; }
                else if (g_bindTarget == 10) { settings.fastDropKey = bound; g_fastDropKeyHeld = true; }
                else if (g_bindTarget == 11) {
                    const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                       bound == settings.aimToggleKey ||
                                       bound == settings.silentToggleKey ||
                                       bound == settings.screenshotKey ||
                                       bound == settings.friendKey ||
                                       bound == settings.aimKey ||
                                       bound == settings.silentAimKey ||
                                       bound == settings.espToggleKey ||
                                       bound == settings.fastDropKey;
                    if (!taken) {
                        settings.fastSpeedKey = bound;
                        g_fastSpeedKeyHeld = true;
                    }
                }
                else { settings.aimKey = bound; }
                SaveConfig(settings);
            }
            const bool aimTogDown = !g_bindArmed && settings.aimToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.aimToggleKey) & 0x8000) != 0);
            if (aimTogDown && !g_aimToggleKeyHeld) {
                settings.aimbot = !settings.aimbot;
                if (!settings.aimbot) {
                    g_aimToggled = false;
                    g_aimKeyPrev = false;
                    ResetAimRuntimeState();
                }
                SaveConfig(settings);
            }
            g_aimToggleKeyHeld = aimTogDown || g_bindArmed;

            const bool silTogDown = !g_bindArmed && settings.silentToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.silentToggleKey) & 0x8000) != 0);
            if (silTogDown && !g_silentToggleKeyHeld) {
                settings.silentAim = !settings.silentAim;
                if (!settings.silentAim)
                    DisarmSilentAim(settings);
                SaveConfig(settings);
            }
            g_silentToggleKeyHeld = silTogDown || g_bindArmed;
            const bool menuKeyDown = !g_bindArmed && (
                (settings.menuKey && ((GetAsyncKeyState(settings.menuKey) & 0x8000) != 0)) ||
                (settings.menuKey == VK_INSERT && ((GetAsyncKeyState(VK_F4) & 0x8000) != 0)));
            if (menuKeyDown && !g_menuKeyHeld) {
                g_menuOpen = !g_menuOpen;
                LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
                if (g_menuOpen) ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
                else            ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
                SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
                // Standby has no game window to hang the menu on, so opening it
                // must take the foreground itself. That is also what the paint
                // gate below keys on: alt-tab away and the menu hides instead
                // of floating over the browser.
                if (g_menuOpen) {
                    // SetForegroundWindow alone is denied here: this process
                    // is not foreground and never received the keypress
                    // (polled via GetAsyncKeyState), so the foreground lock
                    // refuses it and the gate below hides the menu it just
                    // opened. A synthetic Alt tap from this thread satisfies
                    // the lock - verified live before this change.
                    INPUT altIn{};
                    altIn.type = INPUT_KEYBOARD;
                    altIn.ki.wVk = VK_MENU;
                    SendInput(1, &altIn, sizeof(INPUT));
                    altIn.ki.dwFlags = KEYEVENTF_KEYUP;
                    SendInput(1, &altIn, sizeof(INPUT));
                    Sleep(20);
                    SetForegroundWindow(ov.hwnd);
                }
            }
            g_menuKeyHeld = menuKeyDown || g_bindArmed;

            const bool exitKeyDown = !g_bindArmed && (
                (settings.exitKey && ((GetAsyncKeyState(settings.exitKey) & 0x8000) != 0)) ||
                (settings.exitKey == VK_END && ((GetAsyncKeyState(VK_F12) & 0x8000) != 0)));
            if ((exitKeyDown && !g_exitKeyHeld) || g_requestExit) return 0;
            g_exitKeyHeld = exitKeyDown || g_bindArmed;

            // Same foreground gate as the main loop. The previous form only
            // accepted the overlay itself as foreground, so clicking back into
            // the game hid the menu outright — and with the window hidden
            // there was no way to click it back. Accept the game process too
            // (any of its windows), keep the overlay's own foreground for
            // menu interaction, and hide over every other application.
            DWORD fgPidStandby = 0;
            const HWND fgStandby = GetForegroundWindow();
            if (fgStandby)
                GetWindowThreadProcessId(fgStandby, &fgPidStandby);
            if (g_menuOpen && (g_pinOverlay || fgStandby == ov.hwnd ||
                               (pid != 0 && fgPidStandby == pid))) {
                ShowWindow(ov.hwnd, SW_SHOW);
                RenderFrame(ov, settings, cam, standbyEntities, standbyW, standbyH);
            } else {
                ShowWindow(ov.hwnd, SW_HIDE);
            }
            // No match frame to copy in standby: drop the request instead of
            // firing it at whatever the player loads into later.
            g_screenshotPending = false;
            Sleep(16);
        } else {
            Sleep(50);
        }
    }

    if (!ovCreated && !CreateOverlay(ov, GetModuleHandleW(nullptr))) {
        std::printf("cannot create the overlay window\n");
        return 1;
    }

    WindowSearch ws;
    ws.pid = pid;
    // Hide before the wait below: standby may have shown the menu, and this
    // loop runs no message pump for up to 90 s, so a shown window would sit
    // frozen over whatever owns the desktop. The main loop re-shows it.
    ShowWindow(ov.hwnd, SW_HIDE);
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
    SyncStreamProof(ov.hwnd, settings.streamProof, true);
    // Start hidden: the loop below is the only place allowed to show the
    // window, and only once the game (or the open menu) owns the foreground.
    ShowWindow(ov.hwnd, SW_HIDE);

    EntityList entities;
    Camera live = cam;
    int width = 0, height = 0;
    const ULONGLONG deadlineMs = g_runSeconds
        ? GetTickCount64() + static_cast<ULONGLONG>(g_runSeconds) * 1000ull
        : 0ull;

    bool prevMenuOpen = false;
    double frameNextTargetSec = NowSeconds();
    constexpr double kTargetFrameSec = 1.0 / 144.0;   // default cadence (144 Hz waitable timer)
    constexpr double kTargetFrameSlow = 1.0 / 60.0;   // low-end PC mode
    FramePacer pacer;
    g_perfWinStart = QpcSec();
    g_perfCpuStart = ProcessCpuSeconds();
    for (;;) {
        const double frameStartSec = NowSeconds();
        const double tFrame = QpcSec();
        double tStage = tFrame;
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // Configurable menu toggle/close key (default INSERT, plus F4 fallback
        // when INSERT is active). Ignored while a keybind capture is armed so
        // binding a new menu key never toggles the menu on the same press.
        const bool menuKeyDown = !g_bindArmed && (
            (settings.menuKey && ((GetAsyncKeyState(settings.menuKey) & 0x8000) != 0)) ||
            (settings.menuKey == VK_INSERT && ((GetAsyncKeyState(VK_F4) & 0x8000) != 0)));
        if (menuKeyDown && !g_menuKeyHeld)
            g_menuOpen = !g_menuOpen;
        g_menuKeyHeld = menuKeyDown || g_bindArmed;

        if (g_menuOpen != prevMenuOpen) {
            prevMenuOpen = g_menuOpen;
            std::printf("menu %s\n", g_menuOpen ? "open" : "closed");
            std::fflush(stdout);
            LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
            if (g_menuOpen)
                ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
            else
                ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
            SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
            SyncStreamProof(ov.hwnd, settings.streamProof, true);
            if (!g_menuOpen && ws.best)
                SetForegroundWindow(ws.best);
        }

        // ESP master toggle. This used to be a hardcoded F1 poll with a 200 ms
        // Sleep that stalled the whole frame every press; it is now an
        // ini-backed key with edge detection, so holding it toggles exactly
        // once, config changes pick it up, and nothing blocks the loop.
        {
            const bool espKeyDown = !g_bindArmed && settings.espToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.espToggleKey) & 0x8000) != 0);
            if (espKeyDown && !g_espToggleKeyHeld) {
                settings.enabled = !settings.enabled;
                SaveConfig(settings);
                std::printf("esp %s (%s)\n", settings.enabled ? "ON" : "OFF",
                            KeyName(settings.espToggleKey));
            }
            g_espToggleKeyHeld = espKeyDown || g_bindArmed;
        }
        // Fast Drop toggle (default F7). Active only in Toggle mode; in Hold
        // mode the key drives ApplyForceDrop while physically held down.
        {
            const bool dropKeyDown = !g_bindArmed && !settings.fastDropHoldMode &&
                                     settings.fastDropKey != 0 &&
                                     ((GetAsyncKeyState(settings.fastDropKey) & 0x8000) != 0);
            if (dropKeyDown && !g_fastDropKeyHeld) {
                settings.fastDropArmed = !settings.fastDropArmed;
                if (!settings.fastDropArmed) {
                    DisarmFastDropHook(settings);
                    FastDropReleaseInputs("disarmed");
                    g_fastDropActive = false;
                }
                SaveConfig(settings);
                std::printf("fast drop %s (%s)\n",
                            settings.fastDropArmed ? "ON" : "OFF",
                            KeyName(settings.fastDropKey));
            }
            g_fastDropKeyHeld = dropKeyDown || g_bindArmed;
        }
        // Fast Speed toggle hotkey (default F10). Edge-detected; ignored while binding.
        {
            const bool spdKeyDown = !g_bindArmed && settings.fastSpeedKey != 0 &&
                                    ((GetAsyncKeyState(settings.fastSpeedKey) & 0x8000) != 0);
            if (spdKeyDown && !g_fastSpeedKeyHeld) {
                settings.fastSpeedEnabled = !settings.fastSpeedEnabled;
                if (!settings.fastSpeedEnabled)
                    DisarmFastSpeed(settings);
                SaveConfig(settings);
                std::printf("healer speed %s (%s, %.2fx)\n",
                            settings.fastSpeedEnabled ? "ON" : "OFF",
                            KeyName(settings.fastSpeedKey),
                            static_cast<double>(settings.fastSpeedMult));
            }
            g_fastSpeedKeyHeld = spdKeyDown || g_bindArmed;
        }
        if (GetAsyncKeyState(VK_F3) & 0x8000) {
            settings.showHud = !settings.showHud;
            Sleep(200);
        }
        // Screenshot hotkey (default F6). Ignored while a bind capture is armed
        // so binding this key cannot fire a capture with the same press.
        {
            const bool shotKeyDown = !g_bindArmed && settings.screenshotKey != 0 &&
                                     ((GetAsyncKeyState(settings.screenshotKey) & 0x8000) != 0);
            if (shotKeyDown && !g_screenshotKeyHeld)
                g_screenshotPending = true;
            g_screenshotKeyHeld = shotKeyDown || g_bindArmed;
        }
        // Aimbot toggle hotkey (default F8) and Silent Aim toggle hotkey (default F9).
        {
            const bool aimTogDown = !g_bindArmed && settings.aimToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.aimToggleKey) & 0x8000) != 0);
            if (aimTogDown && !g_aimToggleKeyHeld) {
                settings.aimbot = !settings.aimbot;
                if (!settings.aimbot) {
                    if (g_bindArmed && g_bindTarget == 0)
                        g_bindArmed = false;
                    g_aimToggled = false;
                    g_aimKeyPrev = false;
                    ResetAimRuntimeState();
                }
                SaveConfig(settings);
                std::printf("aimbot %s (%s)\n", settings.aimbot ? "ON" : "OFF", KeyName(settings.aimToggleKey));
            }
            g_aimToggleKeyHeld = aimTogDown || g_bindArmed;

            const bool silTogDown = !g_bindArmed && settings.silentToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.silentToggleKey) & 0x8000) != 0);
            if (silTogDown && !g_silentToggleKeyHeld) {
                settings.silentAim = !settings.silentAim;
                if (!settings.silentAim) {
                    if (g_bindArmed && g_bindTarget == 1)
                        g_bindArmed = false;
                    DisarmSilentAim(settings);
                }
                SaveConfig(settings);
                std::printf("silent aim %s (%s)\n", settings.silentAim ? "ON" : "OFF", KeyName(settings.silentToggleKey));
            }
            g_silentToggleKeyHeld = silTogDown || g_bindArmed;
        }
        // Configurable close-cheat hotkey (default END; also F12 fallback when END is active).
        const bool exitKeyDown = !g_bindArmed && (
            (settings.exitKey && ((GetAsyncKeyState(settings.exitKey) & 0x8000) != 0)) ||
            (settings.exitKey == VK_END && ((GetAsyncKeyState(VK_F12) & 0x8000) != 0)));
        if ((exitKeyDown && !g_exitKeyHeld) || g_requestExit) {
            std::printf("exit requested\n");
            break;
        }
        g_exitKeyHeld = exitKeyDown || g_bindArmed;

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
        if (!IsWindow(ws.best) || !GetClientRect(ws.best, &client) ||
            (client.right - client.left) <= 0 || (client.bottom - client.top) <= 0) {
            ws.area = 0;
            ws.best = nullptr;
            EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&ws));
            if (!ws.best || !GetClientRect(ws.best, &client)) {
                // A minimised or destroyed game window leaves nothing to draw
                // on. The window used to be left exactly as it was here, which
                // is how a last frame of boxes survived an alt-tab out of an
                // exclusive-fullscreen game and stayed on top of the desktop.
                DisarmSilentAim(settings);
                DisarmFastDropHook(settings);
                DisarmFastSpeed(settings);
                FastDropReleaseInputs("window lost");
                ShowWindow(ov.hwnd, SW_HIDE);
                Sleep(50);
                continue;
            }
        }

        const ULONGLONG now2 = GetTickCount64();

        // A topmost overlay paints over every window on the desktop, not just
        // the game, so goal one is deciding whether it is allowed to paint at
        // all this iteration - before any geometry write can put it back on
        // screen. GetForegroundWindow plus two GetWindowThreadProcessId calls
        // is a few microseconds, cheap enough to run at frame rate and far more
        // responsive than a foreground-event hook that can be missed while the
        // window is mid-transition.
        //
        // Three accepted states: the game (or any window of its process) owns
        // the foreground; the menu is open and the overlay itself owns it, so
        // the menu does not vanish the moment it is clicked; or --pin was asked
        // for by someone who wants boxes on top of everything on purpose.
        const bool focused = g_pinOverlay || IsGameForeground(ws.best) ||
                             (g_menuOpen && GetForegroundWindow() == ov.hwnd);
        static int s_focusLogged = -1;
        if (!focused) {
            DisarmSilentAim(settings);
            DisarmFastDropHook(settings);
            DisarmFastSpeed(settings);
            FastDropReleaseInputs("focus lost");
            ShowWindow(ov.hwnd, SW_HIDE);
            // A screenshot key pressed in another app must not fire later,
            // when the game happens to regain focus (same rule as standby).
            g_screenshotPending = false;
            if (s_focusLogged != 0) {
                s_focusLogged = 0;
                WriteStatusLog("overlay: hidden (foreground is not the game)");
            }
            if (now2 - g_lastReport >= 5000) {
                g_lastReport = now2;
                std::printf("idle: game not in foreground\n");
            }
            Sleep(60);
            continue;
        }

        POINT origin{ 0, 0 };
        ClientToScreen(ws.best, &origin);
        const int cw = client.right - client.left;
        const int ch = client.bottom - client.top;

        // Only a real move or resize needs the window-manager round trip. At
        // 120 Hz the old unconditional SetWindowPos re-composited the whole
        // layered surface every frame; topmost is re-asserted twice a second in
        // case another topmost window climbed over the band.
        static int lastX = INT_MIN, lastY = INT_MIN, lastW = 0, lastH = 0;
        static ULONGLONG lastTopmostMs = 0;
        const bool geometryChanged = (origin.x != lastX || origin.y != lastY ||
                                      cw != lastW || ch != lastH);
        if (geometryChanged || now2 - lastTopmostMs >= 500) {
            lastX = origin.x;
            lastY = origin.y;
            lastW = cw;
            lastH = ch;
            lastTopmostMs = now2;
            width = cw;
            height = ch;
            SetWindowPos(ov.hwnd, HWND_TOPMOST, origin.x, origin.y, width, height,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }

        ShowWindow(ov.hwnd, SW_SHOWNOACTIVATE);
        SyncStreamProof(ov.hwnd, settings.streamProof);
        if (s_focusLogged != 1) {
            s_focusLogged = 1;
            WriteStatusLog("overlay: shown (game has focus)");
        }

        if (!ResolveCamera(live)) {
            DisarmSilentAim(settings);
            live.valid = false;
            entities.items.clear();
            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "LOBBY / LOADING");
            if (now2 - g_lastDiag >= 1000) {
                g_lastDiag = now2;
                std::printf("diag: camera chain does not resolve\n");
            }
            RenderFrame(ov, settings, live, entities, width, height);
            Sleep(16);
            continue;
        }
        // Prefer the engine's own matrix. Rebuilding it only when the camera
        // object is unreachable keeps the overlay usable in a menu without ever
        // overriding a live, scoped projection with a guess.
        live.projFromEngine = ReadEngineProjection(live, live.proj);
        if (!live.projFromEngine)
            BuildProjection(live, width, height);

        if (!CollectEntities(entities, live)) {
            DisarmSilentAim(settings);
            entities.items.clear();
            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ATTACHED (0 ENT)");
            if (now2 - g_lastDiag >= 1000) {
                g_lastDiag = now2;
                std::printf("diag: entity collection failed\n");
            }
            RenderFrame(ov, settings, live, entities, width, height);
            Sleep(16);
            continue;
        }
        std::snprintf(g_attachStatus, sizeof(g_attachStatus), "IN-GAME (%zu ENT)", entities.items.size());
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_ENT, n - tStage);
            tStage = n;
        }

        // Authoritatively identify the local player from PlayerBattleGroundAvatar
        // whenever present so vehicle riding or parachuting never mis-picks self.
        for (const auto& e : entities.items) {
            if (e.isLocalAvatar) {
                settings.localPlayerId = e.id;
                break;
            }
        }

        // Feed the classifier before anything reads it.
        UpdateClassifier(entities, settings.localPlayerId);

        // Airborne: measurement plus telemetry, in one gated block. With both
        // airborne views off there is no map traffic and no entity scan - the
        // only cost left is the boolean that decides.
        if (settings.airTags || settings.fastDropMeter) {
            UpdateAirTracking(entities, settings.airSmooth);

            // One line per phase change on the local player, then one line a
            // second while he is off the ground - the same cadence the
            // silent-aim block already uses, so a jump leaves a readable trace
            // in rosesp_status.log instead of a number that only existed on
            // screen.
            static const char* const kPhase[4] = { "ground", "plane", "fall", "glide" };
            static int lastSelfPhase = -1;
            static ULONGLONG lastSelfAir = 0;
            int selfPhase = 0;
            float selfFall = 0.0f;
            for (const auto& e : entities.items) {
                if (e.id && e.id == settings.localPlayerId) {
                    selfPhase = e.airPhase;
                    selfFall = e.fallRate;
                    break;
                }
            }
            if (selfPhase < 0 || selfPhase > 3)
                selfPhase = 0;
            if (selfPhase != lastSelfPhase) {
                WriteStatusLog("air: local phase=%s fall=%.1f m/s",
                               kPhase[selfPhase], selfFall * 0.1f);
                lastSelfPhase = selfPhase;
                lastSelfAir = now2;
            } else if (selfPhase != 0 && now2 - lastSelfAir >= 1000) {
                lastSelfAir = now2;
                WriteStatusLog("air: local %s fall=%.1f m/s",
                               kPhase[selfPhase], selfFall * 0.1f);
            }

            // Aggregate proof for everyone else. Rate limited to one line per
            // five seconds and silent unless somebody is actually in the air,
            // so a lobby leaves no trace in the log.
            static ULONGLONG lastAirAgg = 0;
            if (settings.airTags && now2 - lastAirAgg >= 5000) {
                int nPlane = 0, nFall = 0, nGlide = 0;
                float maxFall = 0.0f, maxGlide = 0.0f;
                for (const auto& e : entities.items) {
                    if (e.airPhase == 1)      ++nPlane;
                    else if (e.airPhase == 2) { ++nFall;  if (e.fallRate > maxFall)  maxFall  = e.fallRate; }
                    else if (e.airPhase == 3) { ++nGlide; if (e.fallRate > maxGlide) maxGlide = e.fallRate; }
                }
                if (nPlane + nFall + nGlide > 0) {
                    lastAirAgg = now2;
                    WriteStatusLog("air: plane=%d fall=%d glide=%d maxfall=%.1f maxglide=%.1f m/s",
                                   nPlane, nFall, nGlide, maxFall * 0.1f, maxGlide * 0.1f);
                }
            }
        }

        // Collect fresh live skeletal rigs BEFORE ResolveRiders so every entity
        // (on foot, in a vehicle, or parachuting) binds to ONE live transform
        // shared identically by box, skeleton, name, aimbot, triggerbot, and silent aim.
        const bool wantRigScan = live.valid &&
            ((settings.enabled && (settings.drawSkeleton || settings.drawBox || settings.drawNames)) ||
             settings.aimbot || settings.silentAim);
        if (wantRigScan) {
            // Low-end mode refreshes the rig list every other frame. The list is
            // a model->transform map; the bone poses the box and the aim read are
            // sampled per entity later, so half rate costs at most one frame of
            // staleness on the pairing and halves the deepest pointer walk.
            static unsigned rigScanParity = 0;
            ++rigScanParity;
            if (!settings.lowEndMode || (rigScanParity & 1u) == 0)
                CollectSceneSkeletons(g_frameSkeletons);
        } else {
            g_frameSkeletons.clear();
        }
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_SKEL, n - tStage);
            tStage = n;
        }

        const bool needMuzzle = settings.enabled && (settings.drawEnemyLaser || settings.lookingAtYouAlert);
        ResolveRiders(entities, live, settings.localPlayerId, needMuzzle);
        UpdateLandingWatch(entities, settings);
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_RIDE, n - tStage);
            tStage = n;
        }

        // Clear cached bone topology, names, tracks & local id when leaving a match
        // so stale pointers and reused entity ids never survive across transitions.
        {
            static bool hadEntities = false;
            if (!entities.items.empty()) {
                hadEntities = true;
            } else if (hadEntities) {
                hadEntities = false;
                settings.localPlayerId = 0;
                ClearAllMatchCaches();
            }
        }

        // Entity ids are reissued every match, so friend marks and cached
        // state are cleared whenever a new local player id appears.
        {
            static uint32_t matchLocalId = 0;
            if (settings.localPlayerId && settings.localPlayerId != matchLocalId) {
                matchLocalId = settings.localPlayerId;
                if (!g_manualFriends.empty()) {
                    std::printf("new match - %zu friend marks cleared\n",
                                g_manualFriends.size());
                    g_manualFriends.clear();
                }
                ClearAllMatchCaches();
            }
        }

        PruneStaleCaches(now2);

        // The local player is the nearest character to the eye: a third-person
        // camera parks 30-40 units behind the body and nothing else is that
        // close. Picking the nearest *entity* was wrong - a dropped item or a
        // map marker can sit closer than the player.
        //
        // The pick must also never re-run once it has landed, and that cost a
        // whole capture: the classifier briefly stopped vouching for the real
        // player, the pick moved to the vehicle he was riding - nearer the
        // camera, and it passes every character test - and the overlay then
        // drew a box on the player because he was no longer "self". The id is
        // held while that entity is still in the list, whatever the classifier
        // currently thinks of it.
        bool localPresent = false;
        if (settings.localPlayerId) {
            for (const auto& e : entities.items) {
                if (e.id == settings.localPlayerId) {
                    localPresent = true;
                    break;
                }
            }
        }
        if (entities.items.size() > 1 && !localPresent) {
            float best = 1e9f;
            uint32_t bestId = 0;
            for (const auto& e : entities.items) {
                if (e.distance >= best || e.distance > 120.0f)
                    continue;
                // A synthetic rider carries its vehicle's id, so it must never
                // win the local pick - that would make the car "self".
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
        }

        // Poll the bind capture before the aimbot runs, so a key picked this
        // frame is already the key being held this frame.
        const int bound = PollAimKeyBind();
        if (bound) {
            if (g_bindTarget == 7) {
                settings.silentToggleKey = bound;
                g_silentToggleKeyHeld = true;
                std::printf("silent toggle key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 6) {
                settings.aimToggleKey = bound;
                g_aimToggleKeyHeld = true;
                std::printf("aimbot toggle key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 5) {
                settings.exitKey = bound;
                g_exitKeyHeld = true;
                std::printf("exit cheat key bound to %s (0x%02X) [session]\n",
                            KeyName(bound), bound);
            } else if (g_bindTarget == 4) {
                settings.menuKey = bound;
                g_menuKeyHeld = true;
                std::printf("menu key bound to %s (0x%02X) [session]\n",
                            KeyName(bound), bound);
            } else if (g_bindTarget == 3) {
                settings.friendKey = bound;
                std::printf("friend key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 1) {
                settings.silentAimKey = bound;
                settings.silentAimLmbOnly = true;
                std::printf("silent key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 8) {
                settings.screenshotKey = bound;
                g_screenshotKeyHeld = true;
                std::printf("screenshot key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 9) {
                // One key, one job. A key already driving another hotkey is
                // refused rather than quietly producing two actions on one
                // press, which is the only way "no conflicts" can be true.
                const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                   bound == settings.aimToggleKey ||
                                   bound == settings.silentToggleKey ||
                                   bound == settings.screenshotKey ||
                                   bound == settings.friendKey ||
                                   bound == settings.aimKey ||
                                   bound == settings.silentAimKey ||
                                   bound == settings.fastDropKey ||
                                   bound == settings.fastSpeedKey;
                if (taken) {
                    std::printf("esp toggle key %s already drives another action - kept %s\n",
                                KeyName(bound), KeyName(settings.espToggleKey));
                } else {
                    settings.espToggleKey = bound;
                    g_espToggleKeyHeld = true;
                    std::printf("esp toggle key bound to %s (0x%02X)\n",
                                KeyName(bound), bound);
                    SaveConfig(settings);
                }
            } else if (g_bindTarget == 10) {
                // Same conflict rule as the ESP key. Also refuses the ESP key
                // itself, so F1 cannot mean two switches at once.
                const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                   bound == settings.aimToggleKey ||
                                   bound == settings.silentToggleKey ||
                                   bound == settings.screenshotKey ||
                                   bound == settings.friendKey ||
                                   bound == settings.aimKey ||
                                   bound == settings.silentAimKey ||
                                   bound == settings.espToggleKey ||
                                   bound == settings.fastSpeedKey;
                if (taken) {
                    std::printf("force down key %s already drives another action - kept %s\n",
                                KeyName(bound), KeyName(settings.fastDropKey));
                } else {
                    settings.fastDropKey = bound;
                    g_fastDropKeyHeld = true;
                    std::printf("force down key bound to %s (0x%02X)\n",
                                KeyName(bound), bound);
                    SaveConfig(settings);
                }
            } else if (g_bindTarget == 11) {
                const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                   bound == settings.aimToggleKey ||
                                   bound == settings.silentToggleKey ||
                                   bound == settings.screenshotKey ||
                                   bound == settings.friendKey ||
                                   bound == settings.aimKey ||
                                   bound == settings.silentAimKey ||
                                   bound == settings.espToggleKey ||
                                   bound == settings.fastDropKey;
                if (taken) {
                    std::printf("healer speed key %s already drives another action - kept %s\n",
                                KeyName(bound), KeyName(settings.fastSpeedKey));
                } else {
                    settings.fastSpeedKey = bound;
                    g_fastSpeedKeyHeld = true;
                    std::printf("healer speed key bound to %s (0x%02X)\n",
                                KeyName(bound), bound);
                    SaveConfig(settings);
                }
            } else {
                settings.aimKey = bound;
                std::printf("aim key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            }
        }

        // Manual friend marking. The nearest character to the crosshair inside
        // the aim fov is the one you are pointing at, which is the same rule the
        // aimbot uses - so "who gets marked" and "who the aim would have taken"
        // are the same answer.
        if (settings.friendKey && !g_menuOpen && live.valid) {
            static bool friendHeld = false;
            const bool down = (GetAsyncKeyState(settings.friendKey) & 0x8000) != 0;
            if (down && !friendHeld) {
                const float cx = width * 0.5f;
                const float cy = height * 0.5f;
                const float fovR = FovConeRadiusPx(live, settings.aimFovDeg, height);
                float best = fovR * fovR;
                uint32_t pick = 0;
                for (const auto& e : entities.items) {
                    if (e.id == settings.localPlayerId)
                        continue;
                    if (!IsCharacter(e, settings.localPlayerId))
                        continue;
                    float head[3] = { 0.0f, 0.0f, 0.0f };
                    AimPoint(e, settings, head);
                    const ScreenPoint sp = WorldToScreen(live, head);
                    if (sp.behind)
                        continue;
                    const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
                    const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
                    const float d2 = (sx - cx) * (sx - cx) + (sy - cy) * (sy - cy);
                    if (d2 < best) {
                        best = d2;
                        pick = e.id;
                    }
                }
                if (pick)
                    ToggleManualFriend(pick);
            }
            friendHeld = down;
        }

        // SEH-guarded frame tick (calibration, targeting, fire, render).
        {
            DWORD sehCode = 0;
            if (!ExecuteGameFrameGuarded(&ov, &settings, &live, &entities, width, height, &sehCode)) {
                static ULONGLONG lastSehLogMs = 0;
                if (now2 - lastSehLogMs >= 2000) {
                    lastSehLogMs = now2;
                    std::printf("tick guard caught SEH 0x%08lX - frame skipped\n",
                                static_cast<unsigned long>(sehCode));
                }
                ResetAimRuntimeState();
                Sleep(16);
                continue;
            }
        }
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_TICK, n - tStage);
            tStage = n;
        }

        // A heartbeat the launcher can read back. Without it a working run and
        // a run that resolved the camera but drew nothing look identical from
        // the outside, which is exactly the bug that hides for hours.
        const ULONGLONG now = GetTickCount64();
        if (now - g_lastReport >= 1000) {
            g_lastReport = now;
            // fovY is the number that has to move when the player scopes, and
            // the only one that proves the live projection read is doing its
            // job. Without it a correct box and a lucky one look identical in
            // a screenshot taken at range.
            const float fovY = live.proj[5] > 1e-6f
                ? 2.0f * std::atan(1.0f / live.proj[5]) * 57.29577951f
                : 0.0f;
            std::printf("frame %dx%d  entities %zu  onscreen %d  local %u  proj %s  "
                        "fovY %.2f  skel nodes %d models %d rigs %zu drawn %d\n",
                        width, height, entities.items.size(), g_lastOnScreen,
                        settings.localPlayerId,
                        live.projFromEngine ? "engine" : "built",
                        static_cast<double>(fovY),
                        g_lastSkelNodes, g_lastSkelModels,
                        g_frameSkeletons.size(), g_lastSkelDrawn);

            // Measured, not claimed: average and worst cost of each stage over
            // the last second, plus this process's share of one core. A café
            // box shows the truth here faster than any benchmark harness.
            {
                const double cpuSec = ProcessCpuSeconds() - g_perfCpuStart;
                const double wallSec = QpcSec() - g_perfWinStart;
                const int n = g_perfFrames > 0 ? g_perfFrames : 1;
                const double invN = 1.0 / static_cast<double>(n);
                std::printf("perf: fps %.0f  frame avg %.2fms max %.2f  "
                            "ent %.2f  skel %.2f  ride %.2f  tick %.2f  cpu %.1f%%\n",
                            wallSec > 1e-6 ? static_cast<double>(n) / wallSec : 0.0,
                            g_perfAcc[PERF_TOTAL] * 1000.0 * invN,
                            g_perfMax[PERF_TOTAL] * 1000.0,
                            g_perfAcc[PERF_ENT]  * 1000.0 * invN,
                            g_perfAcc[PERF_SKEL] * 1000.0 * invN,
                            g_perfAcc[PERF_RIDE] * 1000.0 * invN,
                            g_perfAcc[PERF_TICK] * 1000.0 * invN,
                            wallSec > 1e-6 ? cpuSec * 100.0 / wallSec : 0.0);
                g_perfCpuStart = ProcessCpuSeconds();
                g_perfWinStart = QpcSec();
                g_perfFrames = 0;
                for (int i = 0; i < PERF_SLOT_COUNT; ++i) {
                    g_perfAcc[i] = 0.0;
                    g_perfMax[i] = 0.0;
                }
            }

            // One line per second on the aimbot's own state. Without it "the
            // aimbot does nothing" is indistinguishable from "the key is not
            // held" and from "there was never a target in the fov".
            if (settings.aimbot) {
                const char* modeStr = (settings.aimMode == 0) ? "mouse"
                    : (g_aimMemStage == 0 ? "mem:holder"
                    : (g_aimMemStage == 1 ? "mem:pawn" : "mem->mouse"));
                std::printf("aim key 0x%02X (%s%s) mode %s bone %d held %d  cand %d  hit %d  err %.2fdeg  "
                            "sent %d  fails %d  trim %.2f/%.2f  vis %d/%zu\n",
                            settings.aimKey, KeyName(settings.aimKey),
                            settings.aimAlsoLmb ? "+lmb" : "", modeStr,
                            settings.aimBone,
                            g_aimHeld, g_aimCand, g_aimHit, static_cast<double>(g_aimErr),
                            g_aimSent, g_aimFails, g_aimTrimYaw, g_aimTrimPitch,
                            g_lastSkelVisPass, g_frameSkeletons.size());
                WriteStatusLog("aim: mode %s bone %d held %d cand %d hit %d err %.2fdeg sent %d fails %d trim %.2f/%.2f",
                               modeStr, settings.aimBone, g_aimHeld, g_aimCand, g_aimHit,
                               static_cast<double>(g_aimErr), g_aimSent, g_aimFails,
                               static_cast<double>(g_aimTrimYaw), static_cast<double>(g_aimTrimPitch));
                g_aimSent = 0;
                g_aimFails = 0;
            }
            if (settings.silentAim) {
                std::printf("ray-redirect status=[%s]  lock #%u (%.2fdeg %.0fm)  armed %d  "
                            "s2w %u/%u  hbr %u/%u\n",
                            g_silentStatus, g_silentLockedId,
                            static_cast<double>(g_silentLockedConeDeg),
                            static_cast<double>(g_silentLockedDistM),
                            g_silentArmed ? 1 : 0,
                            g_silentS2wCalls, g_silentS2wRedirs,
                            g_silentHbrCalls, g_silentHbrRedirs);
            }

            // Team snap. Two rounds, eight seconds apart, so a field that is
            // stable per player can be told from one that merely happens to
            // match this instant. Written only on request.
            if (g_teamSnap) {
                static int snapRound = 0;
                static ULONGLONG snapNext = 0;
                if (snapRound < 2 && (snapNext == 0 || now >= snapNext)) {
                    if (settings.localPlayerId && g_characterCount >= 3) {
                        WriteTeamSnap(entities, settings.localPlayerId, snapRound);
                        std::printf("teamsnap round %d written\n", snapRound);
                        ++snapRound;
                        snapNext = now + 8000;
                    }
                }
            }

            // Full entity dump, twice a second, to a file next to the config.
            // A screenshot cannot answer "is the rider in the list, and where
            // does his record say he is" - and that is the whole of the mounted
            // character question. Reading the answer beats guessing at it.
            //
            // Written only when the list is non-empty. The dump used to be
            // overwritten unconditionally, so walking back to the lobby after a
            // match replaced the only snapshot worth reading with "n=0".
            {
                static ULONGLONG lastDump = 0;
                if (now - lastDump >= 500) {
                    lastDump = now;
                    if (!entities.items.empty()) {
                        if (FILE* f = std::fopen(DumpPath().c_str(), "w")) {
                            std::fprintf(f, "n=%zu local=%u\n",
                                         entities.items.size(), settings.localPlayerId);
                            for (const auto& e : entities.items) {
                                auto it = g_tracks.find(e.id);
                                const bool moved = it != g_tracks.end() && it->second.moved;
                                const bool mounted = it != g_tracks.end() && it->second.mounted;
                                std::fprintf(f,
                                    "%u  pos %10.2f %10.2f %10.2f  yaw %+.4f  h %5.2f  "
                                    "d %7.1f  char %d  moved %d  mounted %d  "
                                    "veh %d  prop %d  mate %d  hp %d/%d  sh %d/%d  hv %d/%d  "
                                    "model %s  name %s\n",
                                    e.id, static_cast<double>(e.pos[0]),
                                    static_cast<double>(e.pos[1]),
                                    static_cast<double>(e.pos[2]),
                                    static_cast<double>(e.yaw),
                                    static_cast<double>(e.bodyHeight),
                                    static_cast<double>(e.distance),
                                    LooksLikeCharacter(e) ? 1 : 0, moved ? 1 : 0,
                                    mounted ? 1 : 0, e.isVehicle ? 1 : 0,
                                    e.isProp ? 1 : 0, e.friendly ? 1 : 0,
                                    e.hp, e.maxHp, e.shieldHp, e.maxShieldHp,
                                    e.dtsHelmet, e.dtsVest,
                                    e.model.empty() ? "-" : e.model.c_str(),
                                    e.name.empty() ? "-" : e.name.c_str());
                            }
                            std::fclose(f);
                        }
                    }

                    // Every distinct archetype the game has spawned this session,
                    // appended as it is first seen. This is the list that says
                    // what loot looks like - a single snapshot cannot, because a
                    // pickup is only on the ground for as long as nobody took it.
                    static std::vector<std::string> seen;
                    std::string fresh;
                    for (const auto& e : entities.items) {
                        if (e.model.empty())
                            continue;
                        bool known = false;
                        for (const auto& s2 : seen) {
                            if (s2 == e.model) { known = true; break; }
                        }
                        if (!known) {
                            seen.push_back(e.model);
                            fresh += e.model;
                            fresh += '\n';
                        }
                    }
                    if (!fresh.empty()) {
                        std::string mp = DumpPath();
                        const size_t slash = mp.find_last_of("\\/");
                        if (slash != std::string::npos)
                            mp.resize(slash + 1);
                        mp += "rosesp_models.txt";
                        if (FILE* f = std::fopen(mp.c_str(), "a"))
                            std::fwrite(fresh.data(), 1, fresh.size(), f),
                            std::fclose(f);
                    }
                }
            }

            // The classifier is the gate in front of both the aimbot and the
            // player-only box filter. Zero characters here means every entity is
            // being rejected before either one ever sees it, and the box list is
            // only populated by the draw-everything fallback.
            {
                int yawNz = 0, movedN = 0, mountedN = 0, vehN = 0, propN = 0;
                int rideN = 0, synthN = 0, friendN = 0;
                int hpLiveN = 0, shActiveN = 0, shInferredN = 0;
                float nearestChar = -1.0f;
                for (const auto& e : entities.items) {
                    if (std::fabs(e.yaw) > 1e-4f) ++yawNz;
                    if (e.isVehicle) ++vehN;
                    if (e.isProp) ++propN;
                    if (e.riding) ++rideN;
                    if (e.synthetic) ++synthN;
                    if (e.friendly) ++friendN;
                    if (e.hasHpField) ++hpLiveN;
                    if (e.shieldHp > 0 || e.maxShieldHp > 0) ++shActiveN;
                    if (e.shieldHp > 0 && e.maxShieldHp == 0) ++shInferredN;
                    auto it = g_tracks.find(e.id);
                    if (it != g_tracks.end()) {
                        if (it->second.moved) ++movedN;
                        if (it->second.mounted) ++mountedN;
                    }
                    // How far the closest real character is. This is the number
                    // that decides whether "cand 0" means the filters are wrong
                    // or the aim range is simply shorter than the map.
                    if (e.id != settings.localPlayerId && IsCharacter(e, settings.localPlayerId)) {
                        if (nearestChar < 0.0f || e.distance < nearestChar)
                            nearestChar = e.distance;
                    }
                }
                std::printf("class chars %d  yawNonZero %d  moved %d  mounted %d  "
                            "veh %d  prop %d  riding %d  synthetic %d  tracked %zu  "
                            "names %zu  friends %d  vitals hp %d sh %d inf %d  "
                            "nearestChar %.1fu (%.0fm)  range %d  esp %d\n",
                            g_characterCount, yawNz, movedN, mountedN, vehN, propN,
                            rideN, synthN,
                            g_tracks.size(), NameCount(), friendN,
                            hpLiveN, shActiveN, shInferredN,
                            static_cast<double>(nearestChar),
                            static_cast<double>(nearestChar * 0.1f),
                            settings.aimMaxDistance, settings.maxDistance);

                // Whether the figure is actually animating cannot be read from
                // a screenshot at range, so it gets numbers: the nearest
                // character's measured speed, gait amplitude and phase. If amp
                // stays at zero while he runs, the gait never started; if phase
                // stands still, the clock is not advancing; if both move, the
                // figure is animating and the problem is proportion, not state.
                {
                    // `near` is a Windows macro. It has bitten this file before.
                    const Entity* closest = nullptr;
                    for (const auto& e : entities.items) {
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
                                        closest->id,
                                        static_cast<double>(closest->distance),
                                        static_cast<double>(it->second.speed),
                                        static_cast<double>(it->second.amp),
                                        static_cast<double>(it->second.phase),
                                        static_cast<double>(closest->yaw));
                        }
                    }
                }
            }

            // One line per entity that the classifier would draw. Without it a
            // wrong box and a right box look the same from the outside: the
            // screenshot says "a box on that tree" and the log cannot say which
            // id put it there or why it qualified.
            if (g_debugEntities) {
                for (const auto& e : entities.items) {
                    auto it = g_tracks.find(e.id);
                    const bool chr = IsCharacter(e, settings.localPlayerId);
                    std::printf("  ent %u  tag 0x%X  type %u  f5C 0x%X  f60 0x%X  "
                                "%.0fm  yaw %+.4f  pitch %+.4f  spd %.1f  travel %.1f  "
                                "%s%s%s\n",
                                e.id, e.tag, e.type, e.flagA, e.flagB,
                                e.distance * 0.1f, e.yaw, e.pitch, e.speed,
                                it != g_tracks.end() ? it->second.travel : 0.0f,
                                chr ? "CHAR" : "    ",
                                (it != g_tracks.end() && it->second.moved) ? " MOVED" : "",
                                (it != g_tracks.end() && it->second.mounted) ? " MOUNTED" : "");
                }
            }
        }

        // Frame pacing: waitable timer, not a spin. The interval follows the
        // low-end switch, so a café box halves every per-frame cost at runtime.
        PerfAddSlot(PERF_TOTAL, QpcSec() - tFrame);
        ++g_perfFrames;
        frameNextTargetSec = (std::max)(
            frameNextTargetSec + (settings.lowEndMode ? kTargetFrameSlow : kTargetFrameSec),
            frameStartSec);
        pacer.waitUntil(frameNextTargetSec);
    }

done:
    ShutdownFastDropHook();
    ShutdownSilentAim();
    DestroySurface(ov);
    if (ov.hwnd)
        DestroyWindow(ov.hwnd);
    FastDropReleaseInputs("overlay exit");
    if (g_proc)
        CloseHandle(g_proc);
    return 0;
}

void Usage()
{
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

int main(int argc, char** argv)
{
    // Enable Per-Monitor V2 DPI awareness (with Win10/Vista fallback) so
    // GetClientRect, ClientToScreen, ESP projection, and SendInput aimbot stay
    // pixel-accurate on Windows 10 systems using 125% / 150% display scaling.
    {
        using FnSetDpiContext = BOOL(WINAPI*)(HANDLE);
        bool dpiSet = false;
        if (HMODULE hUser32 = GetModuleHandleW(L"user32.dll")) {
            auto pSetDpi = reinterpret_cast<FnSetDpiContext>(GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
            if (pSetDpi) {
                dpiSet = pSetDpi(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))) != FALSE;
            }
        }
        if (!dpiSet) {
            SetProcessDPIAware();
        }
    }

    if (argc > 1 && (std::strcmp(argv[1], "-h") == 0 || std::strcmp(argv[1], "--help") == 0)) {
        Usage();
        return 0;
    }

    // Mandatory cryptographic launch ticket & anti-debug gate.
    // Blocks standalone execution outside Aegis.exe and verifies server ECDSA P-256 signature.
    if (!aegis_guard::InitializeAndAuthorize()) {
        return 0xA3;
    }

    // Obelisk license + auto-update. Returns true when a newer build was
    // spawned; this process must exit so the child owns the tty and offsets.
    if (rosesp::updater::boot(argc, argv, ROSESP_VERSION_STR)) {
        aegis_guard::Shutdown();
        return 0;
    }

    wchar_t name[64] = L"ros64.exe";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            g_runSeconds = std::atoi(argv[++i]);
            continue;
        }
        if (std::strcmp(argv[i], "--no-update") == 0 || std::strcmp(argv[i], "--skip-update") == 0) {
            continue;
        }
        if (std::strcmp(argv[i], "--force") == 0) {
            g_forceStart = true;
            continue;
        }
        if (std::strcmp(argv[i], "--pin") == 0) {
            g_pinOverlay = true;
            continue;
        }
        if (std::strcmp(argv[i], "--menu") == 0) {
            g_menuOpen = true;
            continue;
        }
        if (std::strcmp(argv[i], "--debug") == 0) {
            g_debugEntities = true;
            continue;
        }
        if (std::strcmp(argv[i], "--teamsnap") == 0) {
            g_teamSnap = true;
            continue;
        }
        MultiByteToWideChar(CP_ACP, 0, argv[i], -1, name, 64);
    }
    aegis_guard::StartWatchdog(&g_requestExit);
    const int rc = Run(name);
    aegis_guard::Shutdown();
    return rc;
}