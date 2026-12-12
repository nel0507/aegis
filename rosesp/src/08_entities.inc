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
    // Per-frame classifier cache. The list is rebuilt from the process every
    // frame, so a value computed here cannot survive into the next one: the
    // render pass, the aim selector, radar, silent aim and the threat HUD all
    // ask the same question about the same entity, and this turns that into one
    // track lookup instead of up to six.
    mutable int8_t charFlag = -1;   // -1 = not asked, 0 = no, 1 = yes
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
