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

bool CollectEntities(EntityList& out, const Camera& cam)
{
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
                            out.items.emplace_back(std::move(e));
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

    // Team anchor. g_localTeamId is published from the local avatar's Python
    // dict; when that read misses - a spectated frame, a vehicle, an avatar
    // whose dict is not up yet - it stays 0, getLocalTeamId stays 0, and every
    // player in the lobby then reads as an enemy: boxes, snaplines and a threat
    // count over teammates. The local pawn carries battleGroundTeamID itself,
    // so the entity is used as the fallback anchor for the same value.
    for (const auto& e : out.items) {
        if (!(e.isLocalAvatar || (localAvatarId && e.id == localAvatarId)))
            continue;
        if (e.teamId > 0 && e.teamId != g_localTeamId) {
            g_localTeamId = e.teamId;
            g_teammateIds.clear();   // the roster was read for the old team
        }
        break;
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
