// ---------------------------------------------------------------------------
// Character physics controller dispatch (NeoX collision.character)
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Shared page layouts - host and injected stub agree on every offset here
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
    // Canopy boost control & walkDir.y restore (+0x1B8 .. +0x1D7)
    uint32_t allowCanopy;         // +0x1B8 1 = allow & boost parachute canopy descent
    uint32_t hasSavedWalkY;       // +0x1BC 1 = savedWalkY holds raw Character+0x140
    uint32_t walkYApplied;        // +0x1C0 1 = Character+0x140 currently overridden
    float    savedWalkY;          // +0x1C4 unscaled Character+0x140
    float    canopyThresh;        // +0x1C8 220.0f (< 220 -> parachute canopy physics)
    float    canopyGravFloor;     // +0x1CC -650.0f (canopy gravity floor before speedMult)
    float    canopyVVelFrac;      // +0x1D0 0.75f (instant verticalVelocity floor fraction)
    uint32_t reserved2;           // +0x1D4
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
static_assert(offsetof(FastDropSharedData, allowCanopy) == 0x1B8, "");
static_assert(sizeof(FastDropSharedData) == 0x1D8, "");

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
// One page of room for every stub the controller emits. It was 0x2000 when the
// page held four slots; the walk stub alone now carries Fast Speed base
// ownership, the landing clamp and the canopy path, so the ceiling is doubled
// rather than left close enough to the edge that a future slot silently drops
// bytes at the emitter's bounds check. VirtualAllocEx rounds to 64 kB anyway,
// so this costs nothing at runtime and the stale-page masks still resolve.
constexpr size_t   kFastDropPageSize     = 0x4000;
constexpr uint64_t kFastDropPageMagicV1  = 0x524F534644524F50ULL; // legacy 4-slot page
constexpr uint64_t kFastDropPageMagicV2  = 0x524F534644525032ULL; // 5-slot Drop+Speed page
constexpr uint64_t kFastDropPageMagicV3  = 0x524F534644525033ULL; // legacy slow-fall page
constexpr uint64_t kFastDropPageMagicV4  = 0x524F534644525034ULL; // Drop+Speed+LandingProxy page
constexpr uint64_t kFastDropPageMagic    = 0x524F534644525035ULL; // Drop+CanopyFix+Speed+LandingProxy page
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
constexpr int kFastDropSlotCount =
    static_cast<int>(sizeof(kFastDropSlots) / sizeof(kFastDropSlots[0]));

// ---------------------------------------------------------------------------
// Build profile detection
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// Stub emitters - x64 byte builders for the injected page
// ---------------------------------------------------------------------------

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
// Reads walkDirection X (+0x13C) and Z (+0x144), keeps the engine's own unscaled
// vector as the base, and scales X/Z uniformly by moveSpeedMult when
// moveSpeedArmed != 0 and base speed^2 > moveSpeedMinSq.
// Leaves Y (+0x140), fallSpeed, gravity, and verticalVelocity completely untouched.
//
// Base ownership. walkDirection is a persistent field: the controller writes it
// and the physics step reads it, and it is not rewritten every tick while the
// player holds still. Snapshotting whatever sits in the field on every call made
// the stored base drift onto our own scaled output, which is what made Healer
// Speed misbehave at a standstill: the multiplier stacked when the engine
// re-issued the same vector, and the last scaled vector stayed in the field when
// the player stopped because nothing rewrote it. The base is therefore only
// rebased when the field no longer holds the exact vector we wrote, and a
// standstill hands the engine's own value back before clearing the applied flag.
void EmitFastSpeedHorizBlock(SilentX64Emit& e)
{
    std::vector<size_t> rebaseJumps;
    std::vector<size_t> keepBaseJumps;
    std::vector<size_t> idleJumps;
    std::vector<size_t> idleDoneJumps;
    std::vector<size_t> doneJumps;

    e.lockIncR10(offsetof(FastDropSharedData, moveSpeedCalls));

    // xmm4/xmm5 = what the engine currently holds, xmm0/xmm1 = working copies.
    e.movssLoad(4, 3, kCharWalkDirXOff);
    e.movssLoad(5, 3, kCharWalkDirZOff);
    e.movaps(0, 4);
    e.movaps(1, 5);

    // Rebase only on a value we do not own: applied flag clear, or the field
    // differs from the vector written last tick.
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedApplied));
    e.jcc(0x84, rebaseJumps);
    e.comissMem(4, 10, offsetof(FastDropSharedData, lastAppliedWalkX));
    e.jcc(0x85, rebaseJumps);
    e.jcc(0x8A, rebaseJumps);
    e.comissMem(5, 10, offsetof(FastDropSharedData, lastAppliedWalkZ));
    e.jcc(0x85, rebaseJumps);
    e.jcc(0x8A, rebaseJumps);
    e.jmp(keepBaseJumps);

    e.bind(rebaseJumps);
    e.movssStore(10, offsetof(FastDropSharedData, savedWalkX), 4);
    e.movssStore(10, offsetof(FastDropSharedData, savedWalkZ), 5);
    e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalk), 1u);
    e.bind(keepBaseJumps);

    e.movssStore(10, offsetof(FastDropSharedData, lastOrigWalkX), 4);
    e.movssStore(10, offsetof(FastDropSharedData, lastOrigWalkZ), 5);

    e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedArmed));
    e.jcc(0x84, idleJumps);

    // Idle test/scale run off the stored base, not the field.
    e.movssLoad(0, 10, offsetof(FastDropSharedData, savedWalkX));
    e.movssLoad(1, 10, offsetof(FastDropSharedData, savedWalkZ));
    e.movaps(2, 0); e.mulss(2, 2);
    e.movaps(3, 1); e.mulss(3, 3);
    e.addss(2, 3);
    e.comissMem(2, 10, offsetof(FastDropSharedData, moveSpeedMinSq));
    e.jcc(0x86, idleJumps); // jbe
    e.jcc(0x8A, idleJumps); // jp (NaN)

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
    e.jmp(doneJumps);

    e.bind(idleJumps);
    // Release a scaled vector the engine never rewrote (stop / standstill).
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, moveSpeedApplied));
    e.jcc(0x84, idleDoneJumps);
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedWalk));
    e.jcc(0x84, idleDoneJumps);
    e.comissMem(4, 10, offsetof(FastDropSharedData, lastAppliedWalkX));
    e.jcc(0x85, idleDoneJumps);
    e.jcc(0x8A, idleDoneJumps);
    e.comissMem(5, 10, offsetof(FastDropSharedData, lastAppliedWalkZ));
    e.jcc(0x85, idleDoneJumps);
    e.jcc(0x8A, idleDoneJumps);
    e.movssLoad(0, 10, offsetof(FastDropSharedData, savedWalkX));
    e.movssLoad(1, 10, offsetof(FastDropSharedData, savedWalkZ));
    e.movssStore(3, kCharWalkDirXOff, 0);
    e.movssStore(3, kCharWalkDirZOff, 1);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkX), 0);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkZ), 1);
    e.lockIncR10(offsetof(FastDropSharedData, moveSpeedRestores));

    e.bind(idleDoneJumps);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdX), 4);
    e.movssStore(10, offsetof(FastDropSharedData, lastAppliedSpdZ), 5);
    e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 0u);

    e.bind(doneJumps);
}

// Zero-slowdown No-Fall protection on Character* in rbx, page in r10.
// Leaves fallSpeed (+0x70), gravity (+0xB0), verticalVelocity (+0x118),
// walkDir.y (+0x140) and m_onFallThreshold (+0xA8) completely untouched so
// jumping, falling and the engine's ground snap stay 100% normal speed and
// normal behaviour. Instead:
//   1. Never writes the fall threshold. The sentinel that used to live there
//      (-99999.0f, gated on the onGround byte at +0x10A) is exactly what made
//      Healer Speed hover: setWalkDirection is called from script before the
//      physics step refreshes that byte, so the sentinel was still in the field
//      while the player stood on the ground, and the fall state machine held the
//      character above its own threshold for as long as he stayed there. Any
//      sentinel left behind by an older page is handed back instead.
//   2. Wraps m_onTouchGroundCallback (+0xD8) with our immortal PyCFunctionObject
//      proxy which zeroes impactSpeed (args[0]->ob_fval = 0.0) before calling
//      the real Python landing handler, keeping animations normal with 0 impact.
//   3. Clears a pending negative impact velocity (+0x114) once grounded.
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

    // 1. m_onFallThreshold (+0xA8) belongs to the engine. Suppressing it parked
    //    the fall state machine in its falling branch at a standstill, which is
    //    the hover; the onGround byte this used to be gated on is refreshed by
    //    the physics step, after script has already called setWalkDirection, so
    //    the gate could not keep the sentinel out of a standing character. Heal
    //    any value an older page wrote and leave the field alone from then on.
    //    Fall damage is handled by the landing proxy and the impact clear below,
    //    neither of which touches the state machine.
    {
        std::vector<size_t> noThreshApp;
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, noFallThreshApp));
        e.jcc(0x84, noThreshApp);
        {
            std::vector<size_t> noSaved;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFallThresh));
            e.jcc(0x84, noSaved);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallThreshold));
            e.movssStore(3, kCharOnFallThreshOff, 0);
            e.bind(noSaved);
        }
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFallThresh), 0u);
        e.bind(noThreshApp);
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

    // 3. Zero the pending landing impact velocity (+0x114) once the character
    // is grounded AND the field actually holds a downward impact. Zeroing it on
    // every grounded tick regardless of sign also stomped values the controller
    // had already moved on from.
    {
        std::vector<size_t> skipImpact;
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x84, skipImpact);                    // airborne (onGround == 0)
        e.xorps(1, 1);                              // xmm1 = 0.0
        e.movssLoad(0, 3, kCharImpactVVelOff);
        e.comiss(0, 1);
        e.jcc(0x83, skipImpact);                    // jae: >= 0, nothing pending
        e.jcc(0x8A, skipImpact);                    // jp: NaN, leave it alone
        e.bytes({ 0x31, 0xC0 });                    // xor eax, eax
        e.movRegFromR32(3, kCharImpactVVelOff, 0);
        e.bind(skipImpact);
    }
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

// Computes boosted fallSpeed in xmm0 (raw positive fallSpeed input, r10 = page0).
// Jumps to skipJumps if <= minPosFall or (canopy && !allowCanopy).
// Under canopy (0.5 < fall < canopyThresh), floors to minBoostFall before scaling.
void EmitFastDropComputeFall(SilentX64Emit& e, std::vector<size_t>& skipJumps)
{
    std::vector<size_t> notCanopyJumps;
    e.comissMem(0, 10, offsetof(FastDropSharedData, minPosFall));
    e.jcc(0x86, skipJumps);                              // jbe
    e.jcc(0x8A, skipJumps);                              // jp

    e.comissMem(0, 10, offsetof(FastDropSharedData, canopyThresh));
    e.jcc(0x83, notCanopyJumps);                         // jae (>= 220.0f: freefall)
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, allowCanopy));
    e.jcc(0x84, skipJumps);
    e.maxssMem(0, 10, offsetof(FastDropSharedData, minBoostFall));

    e.bind(notCanopyJumps);
    e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
}

// Computes boosted gravity in xmm0 (raw negative gravity input, r10 = page0).
// Jumps to skipJumps if >= minNegVel or (canopy && !allowCanopy).
// Under canopy, floors negative gravity to canopyGravFloor before scaling.
void EmitFastDropComputeGrav(SilentX64Emit& e, std::vector<size_t>& skipJumps)
{
    std::vector<size_t> freefallJumps;
    e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
    e.jcc(0x83, skipJumps);                              // jae (>= -0.5f)
    e.jcc(0x8A, skipJumps);                              // jp

    e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
    e.jcc(0x84, freefallJumps);
    e.movssLoad(1, 10, offsetof(FastDropSharedData, savedFallSpeed));
    e.comissMem(1, 10, offsetof(FastDropSharedData, canopyThresh));
    e.jcc(0x83, freefallJumps);                          // jae (>= 220.0f: freefall)
    e.cmpDwordR10Zero(offsetof(FastDropSharedData, allowCanopy));
    e.jcc(0x84, skipJumps);
    e.minssMem(0, 10, offsetof(FastDropSharedData, canopyGravFloor));

    e.bind(freefallJumps);
    e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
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
        EmitFastDropComputeFall(e, doneJumps);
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
        e.movR64FromReg(8, 3, kCharGravityKeyOff);
        e.bytes({ 0x4D, 0x85, 0xC0 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x41, 0x8B, 0x08 });
        EmitFastDropComputeGrav(e, doneJumps);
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
        e.movssStore(10, offsetof(FastDropSharedData, savedWalkY), 0);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalkY), 1u);

        // Reset saved state if C++ Character* changed (new match / respawn)
        e.cmpR64MemR10(3, offsetof(FastDropSharedData, trackedChar));
        e.jcc(0x84, sameCharJumps);
        e.movMemR10FromR64(offsetof(FastDropSharedData, trackedChar), 3);
        e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFall), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedGrav), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, walkYApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalkY), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, moveSpeedApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalk), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedFallThresh), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, noFallThreshApp), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, touchGroundHooked), 0u);
        e.bind(sameCharJumps);

        // Fast Speed: horizontal X/Z scaling + zero-slowdown landing proxy.
        EmitFastSpeedHorizBlock(e);
        EmitFastSpeedNoFallBlock(e);

        // Active only when armed != 0 AND airborne (onGround == 0) AND
        // (not under canopy OR allowCanopy != 0)
        e.cmpDwordR10Zero(offsetof(FastDropSharedData, armed));
        e.jcc(0x84, restoreJumps);
        e.cmpByteRegZero(3, kCharOnGroundOff);
        e.jcc(0x85, restoreJumps);
        {
            std::vector<size_t> activeContinueJumps;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, activeContinueJumps);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.comissMem(0, 10, offsetof(FastDropSharedData, canopyThresh));
            e.jcc(0x83, activeContinueJumps);              // jae (>= 220: freefall)
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, allowCanopy));
            e.jcc(0x84, restoreJumps);
            e.bind(activeContinueJumps);
        }

        // Snapshot unboosted fallSpeed / gravity if not yet saved
        {
            std::vector<size_t> skipSnapJumps;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, overrideApplied));
            e.jcc(0x85, skipSnapJumps);

            {
                std::vector<size_t> hasFallJumps;
                e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
                e.jcc(0x85, hasFallJumps);
                EmitFastDropDecodeProtected(e, kCharFallSpeedValOff, kCharFallSpeedKeyOff,
                                            hasFallJumps);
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

        // Apply boosted fallSpeed = max(savedFallSpeed, canopy?minBoostFall:0) * speedMult
        {
            std::vector<size_t> skipFallApply;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, skipFallApply);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.movR64FromReg(8, 3, kCharFallSpeedKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipFallApply);
            e.bytes({ 0x41, 0x8B, 0x08 });
            EmitFastDropComputeFall(e, skipFallApply);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedFall), 0);
            EmitFastDropEncodeStore(e, kCharFallSpeedValOff);
            e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
            e.bind(skipFallApply);
        }

        // Apply boosted gravity = min(savedGravity, canopy?canopyGravFloor:0) * speedMult
        {
            std::vector<size_t> skipGravApply;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedGrav));
            e.jcc(0x84, skipGravApply);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedGravity));
            e.movR64FromReg(8, 3, kCharGravityKeyOff);
            e.bytes({ 0x4D, 0x85, 0xC0 });
            e.jcc(0x84, skipGravApply);
            e.bytes({ 0x41, 0x8B, 0x08 });
            EmitFastDropComputeGrav(e, skipGravApply);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedGrav), 0);
            EmitFastDropEncodeStore(e, kCharGravityValOff);
            e.movMemR10Imm32(offsetof(FastDropSharedData, overrideApplied), 1u);
            e.bind(skipGravApply);
        }

        // WalkDir.y & verticalVelocity control:
        // Under canopy (savedFallSpeed < canopyThresh), positive walkDir.y (+19.4)
        // cancels gravity and caps descent to ~5.5 m/s. Override walkDir.y down
        // to -effFall and kick verticalVelocity past the hover cap.
        // In freefall (>= canopyThresh), scale downward walkDir.y (< -0.5f).
        {
            std::vector<size_t> doneWalkY;
            std::vector<size_t> freefallWalkY;

            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, freefallWalkY);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.comissMem(0, 10, offsetof(FastDropSharedData, minPosFall));
            e.jcc(0x86, freefallWalkY);
            e.jcc(0x8A, freefallWalkY);
            e.comissMem(0, 10, offsetof(FastDropSharedData, canopyThresh));
            e.jcc(0x83, freefallWalkY);                  // jae (>= 220: freefall)

            // Canopy walkDir.y = min(-effFall, (origWalkY < -0.5 ? origWalkY * mult : -effFall))
            e.maxssMem(0, 10, offsetof(FastDropSharedData, minBoostFall));
            e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
            e.xorps(1, 1);
            e.subss(1, 0);                               // xmm1 = -effFall
            e.movssLoad(0, 3, kCharWalkDirYOff);
            e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
            {
                std::vector<size_t> skipScaleOrigWy;
                e.jcc(0x83, skipScaleOrigWy);
                e.jcc(0x8A, skipScaleOrigWy);
                e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
                e.minss(1, 0);
                e.bind(skipScaleOrigWy);
            }
            e.movssStore(3, kCharWalkDirYOff, 1);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkY), 1);
            e.movMemR10Imm32(offsetof(FastDropSharedData, walkYApplied), 1u);

            // Push verticalVelocity (+0x118) downward if still > -effFall * canopyVVelFrac
            e.mulssMem(1, 10, offsetof(FastDropSharedData, canopyVVelFrac));
            e.movssLoad(0, 3, kCharVertVelOff);
            e.movssStore(10, offsetof(FastDropSharedData, lastOrigVVel), 0);
            e.comiss(0, 1);
            e.jcc(0x86, doneWalkY);                      // jbe (already faster)
            e.jcc(0x8A, doneWalkY);                      // jp
            e.movssStore(3, kCharVertVelOff, 1);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedVVel), 1);
            e.lockIncR10(offsetof(FastDropSharedData, vvelMods));
            e.jmp(doneWalkY);

            e.bind(freefallWalkY);
            e.movssLoad(0, 3, kCharWalkDirYOff);
            e.comissMem(0, 10, offsetof(FastDropSharedData, minNegVel));
            e.jcc(0x83, doneWalkY);
            e.jcc(0x8A, doneWalkY);
            e.mulssMem(0, 10, offsetof(FastDropSharedData, speedMult));
            e.movssStore(3, kCharWalkDirYOff, 0);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkY), 0);
            e.movMemR10Imm32(offsetof(FastDropSharedData, walkYApplied), 1u);
            e.bind(doneWalkY);
        }

        e.lockIncR10(offsetof(FastDropSharedData, walkMods));
        e.jmp(doneJumps);

        // Restore branch (disarmed, onGround, or canopy open with canopy boost off)
        e.bind(restoreJumps);
        {
            std::vector<size_t> needRestoreJumps;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, overrideApplied));
            e.jcc(0x85, needRestoreJumps);
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, walkYApplied));
            e.jcc(0x84, doneJumps);
            e.bind(needRestoreJumps);
        }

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
        {
            std::vector<size_t> skipWalkYRest;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, walkYApplied));
            e.jcc(0x84, skipWalkYRest);
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedWalkY));
            e.jcc(0x84, skipWalkYRest);
            e.movssLoad(0, 10, offsetof(FastDropSharedData, savedWalkY));
            e.movssStore(3, kCharWalkDirYOff, 0);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedWalkY), 0);
            e.bind(skipWalkYRest);
            e.movMemR10Imm32(offsetof(FastDropSharedData, walkYApplied), 0u);
        }
        {
            // Clamp verticalVelocity back to [-savedFallSpeed, +inf) so releasing
            // Fast Drop under canopy immediately resumes normal slow descent.
            std::vector<size_t> skipVVelRest;
            e.cmpDwordR10Zero(offsetof(FastDropSharedData, hasSavedFall));
            e.jcc(0x84, skipVVelRest);
            e.xorps(0, 0);
            e.subssMem(0, 10, offsetof(FastDropSharedData, savedFallSpeed));
            e.movssLoad(1, 3, kCharVertVelOff);
            e.comiss(1, 0);
            e.jcc(0x83, skipVVelRest);                   // jae (>= -savedFallSpeed)
            e.jcc(0x8A, skipVVelRest);                   // jp
            e.movssStore(3, kCharVertVelOff, 0);
            e.movssStore(10, offsetof(FastDropSharedData, lastAppliedVVel), 0);
            e.bind(skipVVelRest);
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
        e.movMemR10Imm32(offsetof(FastDropSharedData, walkYApplied), 0u);
        e.movMemR10Imm32(offsetof(FastDropSharedData, hasSavedWalkY), 0u);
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

    // Stub 5: PyCFunction proxy for
    // Character.m_onTouchGroundCallback(impactSpeed, hitPos, hitNormal)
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

        // mov rax, [rdx + 0x18] (args[0] PyFloatObject*)
        e.movR64FromReg(0, 2, 0x18u);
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
    m.ok  =
        (cursor < pageSize) && (m.end > m.touchGroundProxy) && (m.fall == kFastDropStubStartOff);
    return m;
}

// ---------------------------------------------------------------------------
// Hook lifecycle - install, restore, disarm
// ---------------------------------------------------------------------------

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
    const bool isV4 = (magic == kFastDropPageMagic) || (magic == kFastDropPageMagicV4);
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
    if (!Read(page + offsetof(FastDropSharedData, trackedChar), ch) || !ch)
        return;

    uint32_t applied = 0;
    uint32_t wyApplied = 0;
    Read(page + offsetof(FastDropSharedData, overrideApplied), applied);
    Read(page + offsetof(FastDropSharedData, walkYApplied), wyApplied);
    if (!applied && !wyApplied)
        return;

    uint32_t hasFall = 0;
    uint32_t hasGrav = 0;
    uint32_t hasWalkY = 0;
    float savedFall = 0.0f;
    float savedGrav = 0.0f;
    float savedWalkY = 0.0f;
    Read(page + offsetof(FastDropSharedData, hasSavedFall), hasFall);
    Read(page + offsetof(FastDropSharedData, hasSavedGrav), hasGrav);
    Read(page + offsetof(FastDropSharedData, hasSavedWalkY), hasWalkY);
    Read(page + offsetof(FastDropSharedData, savedFallSpeed), savedFall);
    Read(page + offsetof(FastDropSharedData, savedGravity), savedGrav);
    Read(page + offsetof(FastDropSharedData, savedWalkY), savedWalkY);

    if (applied && hasFall && std::isfinite(savedFall)) {
        uint64_t keyPtr = 0;
        uint32_t key32 = 0;
        if (Read(ch + kCharFallSpeedKeyOff, keyPtr) && keyPtr && Read(keyPtr, key32)) {
            uint32_t bits = 0;
            std::memcpy(&bits, &savedFall, sizeof(bits));
            bits ^= key32;
            SilentWriteRaw(ch + kCharFallSpeedValOff, &bits, sizeof(bits));
        }
    }
    if (applied && hasGrav && std::isfinite(savedGrav)) {
        uint64_t keyPtr = 0;
        uint32_t key32 = 0;
        if (Read(ch + kCharGravityKeyOff, keyPtr) && keyPtr && Read(keyPtr, key32)) {
            uint32_t bits = 0;
            std::memcpy(&bits, &savedGrav, sizeof(bits));
            bits ^= key32;
            SilentWriteRaw(ch + kCharGravityValOff, &bits, sizeof(bits));
        }
    }
    if (wyApplied && hasWalkY && std::isfinite(savedWalkY))
        SilentWriteRaw(ch + kCharWalkDirYOff, &savedWalkY, sizeof(savedWalkY));

    // Clamp verticalVelocity back to [-savedFallSpeed, +inf) so canopy stops immediately.
    if (hasFall && std::isfinite(savedFall) && savedFall > 0.5f) {
        float curVv = 0.0f;
        if (Read(ch + kCharVertVelOff, curVv) && std::isfinite(curVv) && curVv < -savedFall) {
            const float clampedVv = -savedFall;
            SilentWriteRaw(ch + kCharVertVelOff, &clampedVv, sizeof(clampedVv));
        }
    }

    const uint32_t zero = 0u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, walkYApplied), &zero, sizeof(zero));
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
            SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkX), &savedX,
                           sizeof(savedX));
            SilentWriteRaw(page + offsetof(FastDropSharedData, lastAppliedWalkZ), &savedZ,
                           sizeof(savedZ));
            uint32_t rst = 0;
            if (Read(page + offsetof(FastDropSharedData, moveSpeedRestores), rst)) {
                ++rst;
                SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedRestores), &rst,
                               sizeof(rst));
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
        const uint64_t cands[2] = { cur & ~0xFFFULL, cur & ~0x1FFFULL };
        for (int ci = 0; ci < 2 && !foundPage; ++ci) {
            const uint64_t cand = cands[ci];
            if (ignorePage && cand == ignorePage)
                continue;
            if (FastDropPageLooksOurs(cand, &isV2, &isV3)) {
                foundPage = cand;
                break;
            }
        }
        if (foundPage)
            break;
    }
    if (!foundPage)
        return false;

    const uint32_t zero = 0u;
    SilentWriteRaw(foundPage + offsetof(FastDropSharedData, armed), &zero, sizeof(zero));
    RestoreFastDropCharFromHost(foundPage);
    if (isV2) {
        SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedArmed), &zero,
                       sizeof(zero));
        RestoreFastSpeedWalkFromHost(foundPage);
    }
    if (isV3) {
        SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedNoFall), &zero,
                       sizeof(zero));
        RestoreFastSpeedNoFallFromHost(foundPage);
    } else if (isV2) {
        // Legacy V3 slow-fall page cleanup: restore savedFallSpeed if capped.
        uint64_t staleMagic = 0;
        if (Read(foundPage + offsetof(FastDropSharedData, magic), staleMagic) &&
            staleMagic == kFastDropPageMagicV3) {
            SilentWriteRaw(foundPage + offsetof(FastDropSharedData, moveSpeedNoFall), &zero,
                           sizeof(zero));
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
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                      "no write handle (run elevated)");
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
            if (Read(base + kFastDropSlots[i].methRva, cur)
                && cur == base + kFastDropSlots[i].origRva)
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
        std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                      "character slots mismatch");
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
    sh.minBoostFall       = 260.0f;
    sh.localMaxDistSq     = 160000.0f; // 400 world units (40 m) radius
    sh.minNegVel          = -0.5f;
    sh.minPosFall         = 0.5f;
    sh.allowCanopy        = 1u;
    sh.canopyThresh       = 220.0f;
    sh.canopyGravFloor    = -650.0f;
    sh.canopyVVelFrac     = 0.75f;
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
    std::memcpy(page + offsetof(FastDropSharedData, touchGroundMl) + 8, &proxyFnVa,
                sizeof(proxyFnVa));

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
                  "OFF - %s %s in game", KeyName(s.fastSpeedKey),
                  s.fastSpeedHoldMode ? "holds" : "toggles");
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

// ---------------------------------------------------------------------------
// Dive control - steering input and the freefall descent
// ---------------------------------------------------------------------------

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

    if (!FeatureAllowed(kFeatFastDrop))
        s.fastDropArmed = false;

    if (!s.fastDropArmed || !FeatureAllowed(kFeatFastDrop)) {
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
        upd.armed              = wantArmed ? 1u : 0u;
        upd.allowLocalPosCheck = localPos ? 1u : 0u;
        upd.speedMult          = (std::max)(1.0f, (std::min)(6.0f, speedMult));
        upd.minBoostFall       = 260.0f;
        if (localPos) {
            upd.localPos[0] = localPos[0];
            upd.localPos[1] = localPos[1];
            upd.localPos[2] = localPos[2];
        }
        upd.localMaxDistSq     = 160000.0f;
        upd.minNegVel          = -0.5f;
        upd.minPosFall         = 0.5f;
        const uint32_t allowCanopyVal = s.fastDropCanopy ? 1u : 0u;
        const uint64_t page = g_fastDropHook.remotePage;
        SilentWriteRaw(page + offsetof(FastDropSharedData, allowCanopy),
                       &allowCanopyVal, sizeof(allowCanopyVal));
        SilentWriteRaw(page + offsetof(FastDropSharedData, allowLocalPosCheck),
                       &upd.allowLocalPosCheck,
                       sizeof(upd) - offsetof(FastDropFrameUpdate, allowLocalPosCheck));
        SilentWriteRaw(page + offsetof(FastDropSharedData, armed),
                       &upd.armed, sizeof(upd.armed));
        if (!wantArmed)
            RestoreFastDropCharFromHost(page);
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

    if (self->airPhase <= 1 && g_fastDropLastPhase != self->airPhase) {
        g_fastDropLastOrigFall    = 0.0f;
        g_fastDropLastAppliedFall = 0.0f;
        g_fastDropLastOrigGrav    = 0.0f;
        g_fastDropLastOrigWalkY   = 0.0f;
        g_fastDropLastOrigVVel    = 0.0f;
    }

    // fallRate is world units per second; 10 units = 1 m.
    const float rateMps = self->fallRate * 0.1f;
    const int effPhase = EffectiveFastDropAirPhase(self->airPhase);
    const int prevPhase = g_fastDropLastPhase;
    g_fastDropLastPhase = effPhase;
    if (prevPhase != effPhase)
        WriteStatusLog("drop: phase %d -> %d (fall %.1f m/s)",
                       prevPhase, effPhase, static_cast<double>(rateMps));

    const bool isCanopy   = (effPhase == 3);
    const bool inFreefall = (effPhase == 2);
    const bool inCanopy   = isCanopy && s.fastDropCanopy;
    const bool inAirBoost = inFreefall || inCanopy;

    if (!inAirBoost) {
        publishHook(false, self->pos, s.fastDropSpeedMult);
        FastDropReleaseInputs(isCanopy ? "canopy" : "not airborne");
        g_fastDropActive = false;
        if (hookOk)
            std::snprintf(g_fastDropHookStatus, sizeof(g_fastDropHookStatus),
                          "hooked (0x%X) | standby", g_fastDropHook.patchedMask);
        if (isCanopy)
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "canopy open - canopy boost off (peak %.1f m/s)",
                          static_cast<double>(g_fastDropPeakRate));
        else if (effPhase == 1)
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "armed (%.1fx) - still on the drop plane",
                          static_cast<double>(s.fastDropSpeedMult));
        else
            std::snprintf(g_fastDropStatus, sizeof(g_fastDropStatus),
                          "armed (%.1fx) - airborne only (jump first)",
                          static_cast<double>(s.fastDropSpeedMult));
        return;
    }

    const bool keyHeld = (s.fastDropKey != 0 && IsBindKeyDown(s.fastDropKey));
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
                       effPhase, static_cast<double>(rateMps),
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
        WriteStatusLog("drop: phase=%d rate=%.1f peak=%.1f mult=%.2fx mask=0x%X w=%u/%u"
                        " f=%u/%u g=%u/%u v=%u/%u rst=%u skip=%u fall=%.1f->%.1f"
                         " grav=%.1f wy=%.1f vv=%.1f",
                       effPhase,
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

void UpdateFastSpeed(EntityList& entities, Settings& s, bool forceNoFall = false)
{
    if (!s.fastSpeedEnabled && !forceNoFall) {
        if (g_fastSpeedPrevActive || g_fastSpeedActive || g_fastSpeedNoFallActive)
            DisarmFastSpeed(s);
        else if (!s.fastDropArmed && !s.telekillEnabled && g_fastDropHook.installed)
            UninstallFastDropHook();
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "OFF - %s %s in game", KeyName(s.fastSpeedKey),
                      s.fastSpeedHoldMode ? "holds" : "toggles");
        return;
    }

    const bool hookOk = EnsureFastDropHookInstalled();
    if (!hookOk || !g_fastDropHook.remotePage) {
        g_fastSpeedActive = false;
        if (s.fastSpeedEnabled) {
            std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                          "ON (%.2fx) - waiting (%s)",
                          static_cast<double>(s.fastSpeedMult), g_fastDropHookStatus);
        }
        return;
    }

    const Entity* self = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) { self = &e; break; }
    }

    const uint64_t page = g_fastDropHook.remotePage;

    // When Fast Drop is off, Fast Speed / Telekill no-fall keeps localPos updated so
    // the shared Character distance filter stays locked onto the local player.
    if (!s.fastDropArmed) {
        const uint32_t hasPos = (self && self->address) ? 1u : 0u;
        SilentWriteRaw(page + offsetof(FastDropSharedData, allowLocalPosCheck),
                       &hasPos, sizeof(hasPos));
        if (hasPos) {
            SilentWriteRaw(page + offsetof(FastDropSharedData, localPos),
                           self->pos, sizeof(self->pos));
        }
    }

    const bool keyHeld = (!s.fastSpeedHoldMode || s.fastSpeedKey == 0 ||
                          IsBindKeyDown(s.fastSpeedKey));
    const float mult = s.fastSpeedEnabled
        ? (std::max)(0.25f, (std::min)(5.00f, s.fastSpeedMult))
        : 1.0f;
    const bool wantActive = s.fastSpeedEnabled && keyHeld && (self && self->address) &&
                            (std::fabs(mult - 1.0f) > 0.005f);

    // Engage No-Fall protection while on foot (airPhase == 0) for Healer Speed
    // or while Telekill / post-TP grace requests no-fall protection.
    const bool wantNoFall = (self && self->address) && !g_fastDropActive &&
                            (forceNoFall || (s.fastSpeedEnabled && s.fastSpeedNoFall && self->airPhase == 0));

    // Update parameters (+0xEC..+0xF7) before arming so stubs never read
    // stale speed/flag fields and active speed never flickers off for one frame.
    FastSpeedFrameUpdate upd{};
    upd.moveSpeedArmed  = wantActive ? 1u : 0u;
    upd.moveSpeedMult   = mult;
    upd.moveSpeedMinSq  = 1.0e-4f;
    upd.moveSpeedNoFall = wantNoFall ? 1u : 0u;
    SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedMult),
                   &upd.moveSpeedMult,
                   sizeof(upd) - offsetof(FastSpeedFrameUpdate, moveSpeedMult));
    SilentWriteRaw(page + offsetof(FastDropSharedData, moveSpeedArmed),
                   &upd.moveSpeedArmed, sizeof(upd.moveSpeedArmed));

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
    } else if (s.fastSpeedHoldMode && !keyHeld) {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "STANDBY - hold %s for %.2fx",
                      KeyName(s.fastSpeedKey), static_cast<double>(mult));
    } else if (!wantActive && !wantNoFall) {
        std::snprintf(g_fastSpeedStatus, sizeof(g_fastSpeedStatus),
                      "ON (1.00x normal) - %s %s", KeyName(s.fastSpeedKey),
                      s.fastSpeedHoldMode ? "holds" : "toggles");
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
        WriteStatusLog("speed: active mult=%.2fx mask=0x%X calls=%u mods=%u vi=%u rst=%u"
                        " rm=%u mps=%.1f->%.1f",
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
                                auto shiftPt =
                                    [&](float p[3]) { p[0] += dx; p[1] += dy; p[2] += dz; };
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

// ---------------------------------------------------------------------------
// Telekill Character::syncTransform controller (reused from Solis, VIP only)
// ---------------------------------------------------------------------------

bool TkReadPyDictLookupLarge(uint64_t dictVa, const char* targetKey, uint64_t& outVal)
{
    outVal = 0;
    if (!PlausiblePointer(dictVa))
        return false;
    uint64_t hdr[10]{};
    if (!ReadMem(dictVa, hdr, sizeof(hdr)))
        return false;
    const bool typeOk = (hdr[1] == g_base + kPyDictTypeRva) ||
                        (ReadPyTypeNameFromPtr(hdr[1]) == "dict");
    if (!typeOk)
        return false;
    const uint32_t fill     = static_cast<uint32_t>(hdr[2] & 0xFFFFFFFFull);
    const uint32_t used     = static_cast<uint32_t>(hdr[3] & 0xFFFFFFFFull);
    const uint32_t mask     = static_cast<uint32_t>(hdr[4] & 0xFFFFFFFFull);
    const uint64_t tblVa    = hdr[5];
    const uint32_t entryCap = static_cast<uint32_t>(hdr[9] & 0xFFFFFFFFull);
    if (used == 0 || mask > 65536 || fill > mask + 1 || !PlausiblePointer(tblVa))
        return false;
    const bool isCompact =
        PlausiblePointer(hdr[7]) && entryCap >= fill && entryCap <= mask + 1;
    const uint32_t cnt = (std::min)(isCompact ? fill : (mask + 1), 32768u);
    if (cnt == 0)
        return false;

    std::vector<PyDictEntry> tbl(cnt);
    uint8_t* dst = reinterpret_cast<uint8_t*>(tbl.data());
    const size_t totalBytes = tbl.size() * sizeof(PyDictEntry);
    size_t readBytes = 0;
    for (size_t off = 0; off < totalBytes; ) {
        const size_t pageLeft =
            0x1000 - static_cast<size_t>((tblVa + off) & 0xFFFull);
        const size_t chunk = (std::min)(pageLeft, totalBytes - off);
        SIZE_T got = 0;
        if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(tblVa + off),
                               dst + off, chunk, &got) || got == 0)
            break;
        readBytes += got;
        off += got;
    }
    const size_t n = readBytes / sizeof(PyDictEntry);
    for (size_t i = 0; i < n; ++i) {
        if (!tbl[i].key || !tbl[i].val)
            continue;
        if (ReadPyStringObject(tbl[i].key) == targetKey) {
            outVal = tbl[i].val;
            return true;
        }
    }
    return false;
}

uint64_t TkFindPyObjectDict(uint64_t objVa)
{
    if (!PlausiblePointer(objVa))
        return 0;
    uint64_t fastDict = 0;
    if (Read(objVa + kMetaCObjectDict, fastDict) && PlausiblePointer(fastDict)) {
        uint64_t dh[2]{};
        if (ReadMem(fastDict, dh, sizeof(dh)) &&
            (dh[1] == g_base + kPyDictTypeRva || ReadPyTypeNameFromPtr(dh[1]) == "dict"))
            return fastDict;
    }
    for (int i = 2; i < 32; ++i) {
        uint64_t cand = 0;
        if (!Read(objVa + static_cast<uint64_t>(i) * 8ULL, cand) || !PlausiblePointer(cand))
            continue;
        uint64_t dh[2]{};
        if (ReadMem(cand, dh, sizeof(dh)) &&
            (dh[1] == g_base + kPyDictTypeRva || ReadPyTypeNameFromPtr(dh[1]) == "dict"))
            return cand;
    }
    return 0;
}

struct TelekillCharBinding {
    uint64_t  globalsModVa = 0;
    uint64_t  cachedGoVa   = 0;
    uint64_t  moveDictVa   = 0;
    uint64_t  cppCharVa    = 0;
    int       currentPose  = -1;
    bool      bound        = false;
    bool      fromHookFallback = false;
    ULONGLONG lastResolveMs = 0;

    void ResetMatch() {
        cachedGoVa = 0;
        moveDictVa = 0;
        cppCharVa = 0;
        currentPose = -1;
        bound = false;
        fromHookFallback = false;
        g_telekillBound = false;
    }

    bool ReadCharPos(float outPos[3]) const {
        if (!cppCharVa || !g_proc)
            return false;
        return ReadMem(cppCharVa + kCharPosOff, outPos, sizeof(float) * 3) &&
               std::isfinite(outPos[0]) && std::isfinite(outPos[1]) &&
               std::isfinite(outPos[2]);
    }

    // Triggers native Character::syncTransform via cppChar +0x30 and dirty flag
    // +0x248 = 1 while zeroing vertical velocity (+0x118). Strictly VIP-gated.
    bool TeleportTo(float x, float y, float z) const {
        if (!aegis_guard::IsVipPlan())
            return false;
        if (!cppCharVa || !g_proc || !g_writeOk ||
            !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return false;
        const float pos[3] = { x, y, z };
        const float zeroVy = 0.0f;
        const uint8_t dirty = 1;
        const bool okPos = SilentWriteRaw(cppCharVa + kCharPosOff, pos, sizeof(pos));
        SilentWriteRaw(cppCharVa + kCharVertVelOff, &zeroVy, sizeof(zeroVy));
        const bool okDirty = SilentWriteRaw(cppCharVa + kCharSyncDirtyOff, &dirty, sizeof(dirty));
        return okPos && okDirty;
    }

    void Refresh(ULONGLONG nowMs, const EntityList& entities, uint32_t localPlayerId) {
        if (!g_proc || !g_base) {
            ResetMatch();
            return;
        }

        // The local pawn's own position this frame, when it is in the list. It
        // is what tells a live binding from one left over from a previous life:
        // a respawn keeps the same GameObject and hands the MoveUnit a brand new
        // Character, so a cached C++ pointer can outlive the body it points at
        // and every teleport then writes into a corpse. Bound characters sit
        // exactly on the local pawn, so any comfortable distance means stale.
        constexpr float kBindMaxSkewSq = 60.0f * 60.0f;   // world units (6 m)
        float localPos[3]{};
        bool haveLocalPos = false;
        if (localPlayerId) {
            for (const auto& e : entities.items) {
                if (e.id != localPlayerId)
                    continue;
                std::memcpy(localPos, e.pos, sizeof(localPos));
                haveLocalPos = std::isfinite(localPos[0]) && std::isfinite(localPos[1]) &&
                               std::isfinite(localPos[2]) &&
                               (localPos[0] != 0.0f || localPos[1] != 0.0f ||
                                localPos[2] != 0.0f);
                break;
            }
        }
        auto charMatchesLocal = [&](uint64_t charVa) -> bool {
            if (!charVa)
                return false;
            if (!haveLocalPos)
                return true;   // nothing to contradict it this frame
            float cp[3]{};
            if (!ReadMem(charVa + kCharPosOff, cp, sizeof(cp)))
                return false;
            const float dx = cp[0] - localPos[0];
            const float dy = cp[1] - localPos[1];
            const float dz = cp[2] - localPos[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            return std::isfinite(d2) && d2 <= kBindMaxSkewSq;
        };

        // Primary Solis chain: *(base + kPyInterpHeadRva) -> sys.modules["Globals"]
        // -> player (GameObject) -> ____components__ -> MoveUnit -> character (+0x10)
        if (!PlausiblePointer(globalsModVa)) {
            uint64_t interp = 0, modsVa = 0;
            if (Read(g_base + kPyInterpHeadRva, interp) && PlausiblePointer(interp) &&
                Read(interp + kPyInterpModulesOff, modsVa) && PlausiblePointer(modsVa)) {
                TkReadPyDictLookupLarge(modsVa, "Globals", globalsModVa);
            }
        }

        bool pyOk = false;
        if (PlausiblePointer(globalsModVa)) {
            uint64_t gDict = 0, goVa = 0;
            if (Read(globalsModVa + kPyModuleDictOff, gDict) && PlausiblePointer(gDict) &&
                TkReadPyDictLookupLarge(gDict, "player", goVa) && PlausiblePointer(goVa) &&
                ReadPyTypeName(goVa) == "GameObject") {
                if (goVa == cachedGoVa && PlausiblePointer(cppCharVa) &&
                    PlausiblePointer(moveDictVa) && charMatchesLocal(cppCharVa)) {
                    pyOk = true;
                } else {
                    const uint64_t goDict = TkFindPyObjectDict(goVa);
                    uint64_t compsVa = 0;
                    if (goDict && TkReadPyDictLookupLarge(goDict, "____components__", compsVa)) {
                        uint64_t lh[4]{};
                        const bool listOk =
                            ReadMem(compsVa, lh, sizeof(lh)) &&
                            (lh[1] == g_base + kPyListTypeRva ||
                             ReadPyTypeNameFromPtr(lh[1]) == "list") &&
                            lh[2] > 0 && lh[2] <= 256 && PlausiblePointer(lh[3]);
                        if (listOk) {
                            const size_t n = static_cast<size_t>(lh[2]);
                            std::vector<uint64_t> comps(n);
                            if (ReadMem(lh[3], comps.data(), n * sizeof(uint64_t))) {
                                for (uint64_t c : comps) {
                                    if (ReadPyTypeName(c) == "MoveUnit") {
                                        const uint64_t md = TkFindPyObjectDict(c);
                                        uint64_t chVa = 0, cc = 0;
                                        if (md && TkReadPyDictLookupLarge(md, "character", chVa) &&
                                            PlausiblePointer(chVa) &&
                                            Read(chVa + kCharPyCppPtrOff, cc) &&
                                            PlausiblePointer(cc)) {
                                            cachedGoVa = goVa;
                                            moveDictVa = md;
                                            cppCharVa  = cc;
                                            fromHookFallback = false;
                                            pyOk = true;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (pyOk && moveDictVa) {
            uint64_t poseVa = 0;
            int32_t poseVal = -1;
            if (TkReadPyDictLookupLarge(moveDictVa, "_pose", poseVa) &&
                ReadPyNumberInt32(poseVa, poseVal)) {
                currentPose = static_cast<int>(poseVal);
            }
            bound = true;
            g_telekillBound = true;
            lastResolveMs = nowMs;
            return;
        }

        // Secondary fallback (supports RoS Reloaded where kPyInterpHeadRva differs):
        // reuse the live tracked C++ Character* from Aegis's physics hook.
        if (g_fastDropHook.installed && g_fastDropHook.remotePage) {
            uint64_t tracked = 0;
            if (Read(g_fastDropHook.remotePage + offsetof(FastDropSharedData, trackedChar), tracked) &&
                PlausiblePointer(tracked) && charMatchesLocal(tracked)) {
                cppCharVa = tracked;
                fromHookFallback = true;
                const Entity* self = nullptr;
                for (const auto& e : entities.items) {
                    if (e.id == localPlayerId) { self = &e; break; }
                }
                if (self && !self->inPlane && !self->parachuting && !self->riding &&
                    !self->dictInVehicle) {
                    currentPose = 0;
                } else {
                    currentPose = -1;
                }
                bound = true;
                g_telekillBound = true;
                lastResolveMs = nowMs;
                return;
            }
        }

        ResetMatch();
        lastResolveMs = nowMs;
    }
};

TelekillCharBinding g_tkBind;

void ResetTelekillMatchBinding()
{
    g_tkBind.ResetMatch();
}

void ResetTelekill(bool allowReturn, ULONGLONG nowMs)
{
    g_telekill.ReleaseFire();
    const bool didTp = g_telekill.hasTeleported;
    if (allowReturn && g_telekill.wasActive && didTp && g_telekill.hasSavedOrigin &&
        g_tkBind.bound && aegis_guard::IsVipPlan()) {
        g_tkBind.TeleportTo(g_telekill.savedOrigin[0], g_telekill.savedOrigin[1] + 3.0f,
                            g_telekill.savedOrigin[2]);
    }
    if (didTp && nowMs != 0) {
        g_telekill.noFallGraceUntilMs = nowMs + 1800;
    }
    g_telekill.active = false;
    g_telekill.wasActive = false;
    g_telekill.aimDriven = false;
    g_telekill.hasTeleported = false;
    g_telekill.killLatched = false;
    g_telekill.hasSavedOrigin = false;
    g_telekill.lockedId = 0;
    g_telekill.targetName.clear();
    g_telekill.targetDistM = 0.0f;
    g_telekill.consecutiveStalls = 0;
    g_telekill.tpWatchMs = 0;
    g_telekill.tpBestGap = 1.0e9f;
    g_telekill.aimGate.Reset();
}

bool IsTargetGameForeground()
{
    if (!g_proc)
        return false;
    HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid != 0 && fgPid == GetProcessId(g_proc);
}

void UpdateTelekill(const Camera& cam, const EntityList& entities,
                    Settings& s, int width, int height, ULONGLONG nowMs)
{
    // Strict subscription-plan enforcement: Standard users can NEVER run Telekill.
    if (!aegis_guard::IsVipPlan()) {
        s.telekillEnabled = false;
        g_telekill.toggled = false;
        g_telekill.keyPrev = false;
        if (g_telekill.wasActive || g_telekill.firing || g_telekill.active)
            ResetTelekill(false, nowMs);
        return;
    }

    if (s.telekillEnabled && g_writeOk) {
        // Ensure physics hook is installed so trackedChar fallback is always ready
        // even when CPython MoveUnit resolution fails or hasn't bound yet.
        EnsureFastDropHookInstalled();
        if (!g_tkBind.bound || nowMs - g_tkBind.lastResolveMs >= 500) {
            g_tkBind.Refresh(nowMs, entities, s.localPlayerId);
        } else if (g_tkBind.moveDictVa && !g_tkBind.fromHookFallback) {
            uint64_t poseVa = 0;
            int32_t poseVal = -1;
            if (TkReadPyDictLookupLarge(g_tkBind.moveDictVa, "_pose", poseVa) &&
                ReadPyNumberInt32(poseVa, poseVal)) {
                g_tkBind.currentPose = static_cast<int>(poseVal);
            }
        }
    } else if (g_menuOpen && nl::g_state.tab == 10 && nowMs - g_tkBind.lastResolveMs >= 250) {
        EnsureFastDropHookInstalled();
        g_tkBind.Refresh(nowMs, entities, s.localPlayerId);
    }

    const bool keyPhysDown = !g_bindArmed && (s.telekillKey != 0) && IsBindKeyDown(s.telekillKey);
    const bool keyEdge = keyPhysDown && !g_telekill.keyPrev;
    g_telekill.keyPrev = keyPhysDown;
    if (!s.telekillEnabled || g_menuOpen) {
        if (!s.telekillEnabled)
            g_telekill.toggled = false;
    } else if (!s.telekillHoldMode) {
        if (keyEdge)
            g_telekill.toggled = !g_telekill.toggled;
    } else {
        g_telekill.toggled = false;
    }
    const bool keyHeld = s.telekillHoldMode ? keyPhysDown : g_telekill.toggled;

    const uint32_t highlightedId =
        (s.aimbot && g_aimPreviewValid && g_aimPreviewId != 0) ? g_aimPreviewId : 0;
    const bool aimKeyActive = s.telekillUseAimbot && s.aimbot && (g_aimHeld == 1);
    const uint32_t activeAimId =
        (aimKeyActive && g_aimHit != 0 && g_aimPreviewId != 0) ? g_aimPreviewId : 0;

    // When "Use Aimbot to Teleport" is enabled, Telekill strictly targets the
    // highlighted/active aimbot player and never falls back to un-highlighted enemies.
    const bool aimTriggered =
        s.telekillUseAimbot &&
        ((keyHeld && (highlightedId != 0 ||
                      (g_telekill.aimDriven && g_telekill.lockedId != 0))) ||
         (aimKeyActive &&
          (activeAimId != 0 ||
           (g_telekill.aimDriven && g_telekill.lockedId != 0 &&
            (s.aimKey != 0 || (nowMs - g_telekill.lastTpMs <= 1500))))));
    const bool standaloneTriggered = !s.telekillUseAimbot && keyHeld;

    const Entity* localSelf = nullptr;
    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId) { localSelf = &e; break; }
    }
    const bool localCanTp = !localSelf ||
        (!localSelf->inPlane && !localSelf->parachuting && !localSelf->riding &&
         !localSelf->dictInVehicle && !localSelf->isDead && !localSelf->isDowned);

    const bool canRun = s.telekillEnabled && g_writeOk &&
                        cam.valid && !g_menuOpen && g_tkBind.bound && localCanTp &&
                        (standaloneTriggered || aimTriggered);

    if (!canRun) {
        if (g_telekill.wasActive || g_telekill.firing)
            ResetTelekill(s.telekillReturn && !g_menuOpen, nowMs);
        return;
    }

    if (g_telekill.killLatched && !s.telekillAutoChain && keyHeld) {
        g_telekill.active = false;
        g_telekill.ReleaseFire();
        return;
    }

    float myPos[3]{};
    if (!g_tkBind.ReadCharPos(myPos)) {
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
        g_telekill.tpWatchMs = 0;
        g_telekill.tpBestGap = 1.0e9f;
        g_telekill.aimGate.Reset();
    }

    const float dtSec =
        (g_telekill.lastTickMs > 0 && nowMs >= g_telekill.lastTickMs)
            ? (std::min)(0.05f, static_cast<float>(nowMs - g_telekill.lastTickMs) * 0.001f)
            : 0.016f;
    g_telekill.lastTickMs = nowMs;

    const bool useAimTarget = s.telekillUseAimbot;
    g_telekill.aimDriven = useAimTarget;

    auto isValidTkTarget = [&](const Entity& e, bool checkRange = true) -> bool {
        if (e.id == s.localPlayerId || e.isLocalAvatar)
            return false;
        if (e.isVehicle || e.isProp || e.isDead || e.isObserver || e.inPlane)
            return false;
        if (e.riding || e.synthetic)
            return false;
        if (!IsCharacter(e, s.localPlayerId))
            return false;
        if (s.teamFilter && e.isTeammate)
            return false;
        if (s.friendSkipAim && e.friendly)
            return false;
        if (s.skipBots && e.isBot)
            return false;
        if (e.hasHpField && e.hp <= 0)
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
    const Entity* target = nullptr;
    if (useAimTarget) {
        if (activeAimId != 0) {
            for (const auto& e : entities.items) {
                if (e.id == activeAimId && isValidTkTarget(e, false)) {
                    target = &e;
                    g_telekill.lockedId = e.id;
                    break;
                }
            }
        }
        if (!target && g_telekill.lockedId != 0) {
            for (const auto& e : entities.items) {
                if (e.id == g_telekill.lockedId && isValidTkTarget(e, false)) {
                    target = &e;
                    break;
                }
            }
            if (!target && !s.telekillAutoChain && g_telekill.hasTeleported && keyHeld) {
                g_telekill.lockedId = 0;
                g_telekill.killLatched = true;
                if (!s.telekillHoldMode)
                    g_telekill.toggled = false;
                g_telekill.active = false;
                g_telekill.targetName.clear();
                g_telekill.targetDistM = 0.0f;
                g_telekill.ReleaseFire();
                if (s.telekillReturn && g_telekill.hasSavedOrigin && g_tkBind.bound) {
                    g_tkBind.TeleportTo(g_telekill.savedOrigin[0],
                                        g_telekill.savedOrigin[1] + 3.0f,
                                        g_telekill.savedOrigin[2]);
                    g_telekill.noFallGraceUntilMs = nowMs + 1800;
                }
                return;
            }
        }
        if (!target && highlightedId != 0) {
            for (const auto& e : entities.items) {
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
            for (const auto& e : entities.items) {
                if (e.id == g_telekill.lockedId && isValidTkTarget(e, false)) {
                    target = &e;
                    break;
                }
            }
            if (!target && !s.telekillAutoChain && g_telekill.hasTeleported) {
                g_telekill.lockedId = 0;
                g_telekill.killLatched = true;
                if (!s.telekillHoldMode)
                    g_telekill.toggled = false;
                g_telekill.active = false;
                g_telekill.targetName.clear();
                g_telekill.targetDistM = 0.0f;
                g_telekill.ReleaseFire();
                if (s.telekillReturn && g_telekill.hasSavedOrigin && g_tkBind.bound) {
                    g_tkBind.TeleportTo(g_telekill.savedOrigin[0],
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
            for (const auto& e : entities.items) {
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
                    const float effHp = (e.hasHpField && e.hp > 0) ? static_cast<float>(e.hp) : 100.0f;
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
        g_telekill.orbitAngle = std::atan2(-std::cos(target->yaw), -std::sin(target->yaw));
    } else if (s.telekillMode == kTelekillModeOrbit) {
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

    float targetVel[3] = { target->vel[0], target->vel[1], target->vel[2] };
    auto mit = g_motion.find(target->id);
    if (mit != g_motion.end() && mit->second.primed) {
        targetVel[0] = mit->second.vel[0];
        targetVel[1] = mit->second.vel[1];
        targetVel[2] = mit->second.vel[2];
    }

    const float leadSec = s.telekillPredict ? 0.055f : 0.0f;
    float tpPos[3]{};
    if (ComputeTelekillPos(target->pos, targetVel, target->yaw, s.telekillMode,
                           s.telekillBehindDist, s.telekillHeight, g_telekill.orbitAngle,
                           leadSec, tpPos)) {
        const float dx = tpPos[0] - myPos[0];
        const float dy = tpPos[1] - myPos[1];
        const float dz = tpPos[2] - myPos[2];
        const float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (gap > 4.0f && nowMs - g_telekill.lastTpMs >= 14) {
            if (g_tkBind.TeleportTo(tpPos[0], tpPos[1], tpPos[2])) {
                g_telekill.lastTpMs = nowMs;
                g_telekill.hasTeleported = true;
                g_telekill.noFallGraceUntilMs = nowMs + 1800;
            }
        }

        // Liveness watch. If the offset never closes, the Character* we hold is
        // not the body being driven this life - the usual cause of Telekill
        // working in the first fight and then doing nothing after a respawn.
        // Dropping the binding forces a full component re-walk on the next
        // Refresh instead of writing the same coordinates into a corpse.
        if (g_telekill.tpWatchMs == 0) {
            g_telekill.tpWatchMs = nowMs;
            g_telekill.tpBestGap = gap;
        } else if (gap < g_telekill.tpBestGap) {
            g_telekill.tpBestGap = gap;
        } else if (nowMs - g_telekill.tpWatchMs > 500 && g_telekill.tpBestGap > 40.0f) {
            WriteStatusLog("telekill: binding went dead (best gap %.1f) - rebinding",
                           static_cast<double>(g_telekill.tpBestGap));
            g_tkBind.ResetMatch();
            g_telekill.tpWatchMs = 0;
            g_telekill.tpBestGap = 1.0e9f;
        }
    }

    if (!s.telekillAutoShoot || !IsTargetGameForeground()) {
        g_telekill.ReleaseFire();
        return;
    }

    float aimPt[3]{};
    AimPoint(*target, s, aimPt);

    float yawErr = 0.0f, pitchErr = 0.0f, dotFwd = 0.0f;
    if (!Compute360AimAngles(cam.eye, cam.basis, aimPt, yawErr, pitchErr, dotFwd)) {
        g_telekill.ReleaseFire();
        return;
    }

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
                (s.telekillMode == kTelekillModeAbove)
                    ? (48.0f + s.telekillHeight + 45.0f)
                    : (s.telekillBehindDist + s.telekillHeight + 45.0f);
            onTarget = (dTarget <= maxFireDist) && (screenErr <= 70.0f);
        }
    }

    if (!aimbotHandlingAim) {
        int moveX = 0, moveY = 0;
        ComputeTelekillAimStep(yawErr, pitchErr, dotFwd, onScreen, ex, ey, s.aimGain, moveX, moveY);
        const bool wantMove = (moveX != 0 || moveY != 0);
        float viewSig[12]{};
        std::memcpy(viewSig, cam.eye, sizeof(cam.eye));
        std::memcpy(viewSig + 3, cam.basis, sizeof(cam.basis));
        if (g_telekill.aimGate.Accept(viewSig, 12, nowMs, kTelekillAimStallMs, wantMove)) {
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

// ---------------------------------------------------------------------------
// Per-frame driver
// ---------------------------------------------------------------------------

void ExecuteGameFrame(Overlay& ov, Settings& settings, Camera& live,
                      EntityList& entities, int width, int height)
{
    g_allowWrites = (settings.aimbot && settings.aimMode == 1);
    const ULONGLONG frameNowMs = GetTickCount64();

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

    // Skin repaint runs outside the camera block on purpose: a broken camera
    // chain must not leave a descriptor holding a name that has no owner, and
    // the restore path has to keep running on frames that draw nothing.
    ApplySkinChanger(entities, settings);

    const bool standaloneTkHeld =
        aegis_guard::IsVipPlan() && settings.telekillEnabled &&
        !settings.telekillUseAimbot &&
        (settings.telekillHoldMode
            ? (settings.telekillKey != 0 && IsBindKeyDown(settings.telekillKey))
            : g_telekill.toggled);

    UpdateSilentAim(live, entities, settings);
    if (!standaloneTkHeld)
        UpdateAimbot(live, entities, settings, width, height);
    UpdateTelekill(live, entities, settings, width, height, frameNowMs);

    // Standalone no recoil, after the aim passes so a frame they own is
    // skipped rather than fought. The camera here is the one the player is
    // looking through, so the kick it measures is the current one.
    const bool viewOwned = (settings.aimbot && g_aimHeld == 1) ||
                           g_telekill.active || standaloneTkHeld;
    UpdateNoRecoil(live, settings, width, height, viewOwned, IsTargetGameForeground());

    // After the aim, so a held aim key always wins the view: force down only
    // ever writes pitch on frames where nothing else is steering.
    const bool tkNoFall =
        aegis_guard::IsVipPlan() &&
        (g_telekill.active || (frameNowMs < g_telekill.noFallGraceUntilMs));
    ApplyForceDrop(live, entities, settings, height);
    UpdateFastSpeed(entities, settings, tkNoFall);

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
