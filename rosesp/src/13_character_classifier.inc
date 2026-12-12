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

    // A body whose height has not been read yet has no class signal at all.
    // Facing alone is not enough: every static prop in the world carries a
    // prefab rotation, and any prop authored off-axis passes YawIsPlayerLike.
    // That is where boxes with nobody under them came from - the unread height
    // used to fall straight through to the yaw vote. Real movement is the only
    // thing a pre-stream player and a crate cannot share, so unread height now
    // needs travel; a player who has not streamed in has not moved either, and
    // the model check above already caught every player archetype.
    if (!(e.bodyHeight > 0.5f))
        return it != g_tracks.end() && it->second.moved;

    if (YawIsPlayerLike(e.yaw))
        return true;
    return it != g_tracks.end() && it->second.moved;
}

void UpdateClassifier(EntityList& entities, uint32_t localId)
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

    // The per-entity cache is filled by whoever asks first. Nothing may be
    // cached across the track update above, so it is dropped here once the
    // tracks are current and the count below is the first fresh read.
    for (auto& e : entities.items)
        e.charFlag = -1;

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
    if (e.charFlag >= 0)
        return e.charFlag != 0;
    const bool isCharacter = LooksLikeCharacter(e);
    e.charFlag = isCharacter ? 1 : 0;
    return isCharacter;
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
