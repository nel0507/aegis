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
// Lock hold. A single frame where the rig is not streamed (or the entity list
// blinks during a vehicle swap) used to wipe the lock, the world filter and the
// angular filter, so the pull restarted from zero every time the skeleton
// flickered - which reads as a dead aimbot on a strafing target. The lock now
// survives that for a quarter second before it is really dropped.
double g_aimLockHoldUntilSec = 0.0;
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
float  g_aimLastStepYawDeg = 0.0f;     // angular step asked for on that same tick
float  g_aimLastStepPitchDeg = 0.0f;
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
    g_aimLockHoldUntilSec = 0.0;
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
    g_aimLastStepYawDeg = 0.0f;
    g_aimLastStepPitchDeg = 0.0f;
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
                std::printf("fallback: head bone missing on rig (boneCount=%u) -> using"
                             " neck + lift\n",
                            rig->boneCount);
            }
            const float lift =
                (aimBoneChoice == 0) ? (crownOffset + 0.65f) : (crownOffset * 0.60f + 0.65f);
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
