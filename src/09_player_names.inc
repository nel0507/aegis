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
