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
constexpr uint32_t kCharSyncDirtyOff        = 0x248u; // uint8_t Character::syncTransform dirty flag
uint64_t kRvaPyObjectCall         = 0x11F84B0ULL;
uint64_t kRvaPyCFunctionType      = 0x2E667A0ULL;

// Solis-verified CPython 2.7 interpreter & Globals.player -> MoveUnit.character chain
constexpr uint64_t kPyInterpHeadRva     = 0x3ACCB28ULL;
constexpr uint64_t kPyInterpModulesOff  = 0x10;
constexpr uint64_t kPyModuleDictOff     = 0x10;
constexpr uint64_t kPyListTypeRva       = 0x2E58280ULL;
constexpr uint64_t kPyDictTypeRva       = 0x2E650F0ULL;
constexpr uint64_t kMetaCObjectDict     = 0x68;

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
