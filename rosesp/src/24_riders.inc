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

void ResolveRiders(EntityList& entities, const Camera& cam, uint32_t localId,
                   bool readMuzzle = true)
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

            // 2. Otherwise match nearest unmatched vehicle model within tight 22u horiz
            //    so adjacent parked bikes in a garage never swap SpaceNodes.
            if (bestFm < 0) {
                float bestD2 = 22.0f * 22.0f;
                for (size_t fi = 0; fi < g_frameVehicleModels.size(); ++fi) {
                    const FrameVehicleModel& fm = g_frameVehicleModels[fi];
                    if (fm.matched)
                        continue;
                    const float dx = fm.origin[0] - v.pos[0];
                    const float dy = fm.origin[1] - v.pos[1];
                    const float dz = fm.origin[2] - v.pos[2];
                    const float h2 = dx * dx + dz * dz;
                    if (h2 < bestD2 && std::fabs(dy) <= 18.0f) {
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

        const auto prevLatchIt = g_seatLatch.find(e.id);
        const bool wasLatched =
            (prevLatchIt != g_seatLatch.end() && prevLatchIt->second.seatMs != 0);

        int vehSlot = -1;
        if (e.vehicleEntId != 0) {
            auto it = vehById.find(e.vehicleEntId);
            if (it != vehById.end())
                vehSlot = static_cast<int>(it->second);
        }
        if (vehSlot < 0 && e.dictInVehicle && !vehicleIdx.empty()) {
            vehSlot = findNearestVehicle(pawnPos);
        }
        // Latch continuation. The pawn's own record is not the only witness:
        // once this pawn has been proven in a seat, that vehicle is still the
        // right one while the pawn has not moved off the point where the proof
        // was taken. A remote avatar whose dict drops vehicleEntID, or a frozen
        // seated pawn that drifts past the 16u proximity gate below, used to
        // drop here - and the box stayed at the boarding point while the car
        // drove away. Release paths stay ahead of this: a real exit clears the
        // latch before the next frame asks for it.
        if (vehSlot < 0 && wasLatched) {
            const SeatLatch& pl = prevLatchIt->second;
            const float lx = pawnPos[0] - pl.pawnAt[0];
            const float ly = pawnPos[1] - pl.pawnAt[1];
            const float lz = pawnPos[2] - pl.pawnAt[2];
            if (lx * lx + ly * ly + lz * lz <= kSeatLatchR2) {
                auto it = vehById.find(pl.vehId);
                if (it != vehById.end())
                    vehSlot = static_cast<int>(it->second);
            }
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

        if (vehSlot < 0) {
            if (wasLatched)
                g_poseHoldCache.erase(e.id);
            g_seatLatch.erase(e.id);
            continue;
        }

        const Entity& v = entities.items[static_cast<size_t>(vehSlot)];

        // Ground-truth on-foot exit checks (beat lingering Python dict flags so
        // an enemy who exits a vehicle NEVER gets left behind / welded to the car):
        //   1. pawnPos is moving independently of the vehicle while off any seat.
        //   2. A live humanoid skeletal rig stands right at pawnPos outside the cabin.
        const float vdx = pawnPos[0] - v.pos[0];
        const float vdy = pawnPos[1] - v.pos[1];
        const float vdz = pawnPos[2] - v.pos[2];
        const float pawnToVehH2 = vdx * vdx + vdz * vdz;

        // Where the pawn reads against the seat right now, computed before the
        // exit tests. A seated body that follows the seat swings around the car
        // root through every turn, so "moved relative to the vehicle" only
        // means an exit while the pawn is not at any seat.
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

        bool provenOnFoot = false;

        // Independent motion is the exit witness at any range while the pawn is
        // not at a seat: a player who climbs out beside the door moves relative
        // to the car from the first step. This test used to live inside the
        // 1.45 m distance gate, so an enemy who stepped out next to the vehicle
        // stayed pinned to its seat until he had already walked clear of it.
        if (!atSeat && prevLatchIt != g_seatLatch.end() &&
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

        // A live humanoid rig standing at the pawn's own point, itself clear of
        // the vehicle, is the body drawn there: he is on foot. Only meaningful
        // once the pawn is outside the cabin, or a seated pawn at the boarding
        // point would be matched against his own rig.
        if (!provenOnFoot && pawnToVehH2 > 14.5f * 14.5f) {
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
        }

        if (provenOnFoot) {
            if (wasLatched)
                g_poseHoldCache.erase(e.id);
            g_seatLatch.erase(e.id);
            continue;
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
        sl.seenMs = nowMs;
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
        if (!seated && sl.seatMs != 0) {
            const float px = pawnPos[0] - sl.pawnAt[0];
            const float py = pawnPos[1] - sl.pawnAt[1];
            const float pz = pawnPos[2] - sl.pawnAt[2];
            const float mx = v.pos[0] - sl.vehAt[0];
            const float my = v.pos[1] - sl.vehAt[1];
            const float mz = v.pos[2] - sl.vehAt[2];
            const bool pawnFrozen = (px * px + py * py + pz * pz) <= kSeatPawnStill2;
            const bool vehicleMoved = (mx * mx + my * my + mz * mz) > kSeatVehMoved2;
            bool rigInCabin = false;
            bool rigAtPawn = false;
            if (pawnFrozen && vehicleMoved) {
                for (const auto& fs : g_frameSkeletons) {
                    const float rdx = fs.origin[0] - v.pos[0];
                    const float rdy = fs.origin[1] - v.pos[1];
                    const float rdz = fs.origin[2] - v.pos[2];
                    if (rdx * rdx + rdz * rdz <= 16.0f * 16.0f && std::fabs(rdy) <= 22.0f)
                        rigInCabin = true;
                    // Same rig, two questions. Near the frozen pawn and clear of
                    // the cabin: the body is rendered at the pawn, so he is out.
                    const float pdx = fs.origin[0] - pawnPos[0];
                    const float pdy = fs.origin[1] - pawnPos[1];
                    const float pdz = fs.origin[2] - pawnPos[2];
                    if (pdx * pdx + pdz * pdz <= 10.0f * 10.0f && std::fabs(pdy) <= 16.0f &&
                        rdx * rdx + rdz * rdz > 15.5f * 15.5f)
                        rigAtPawn = true;
                }
            }
            // The Python dict is one witness, not the only one. A remote
            // avatar whose vehicleEntID/inVehicle read misses for a frame used
            // to drop the seat right here, and the box stayed at the boarding
            // point while the car drove off. A frozen pawn that has no rig
            // rendered at its own point, in a vehicle that demonstrably moved
            // away from it, is the same seated body the dict describes.
            const bool claimsVehicle = (e.dictInVehicleStrict || e.seatSocket);
            seated = pawnFrozen && vehicleMoved && !rigAtPawn &&
                     (vehFast || rigInCabin || claimsVehicle);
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

        // Vehicle riders without a live streamed humanoid rig do not fabricate a
        // placeholder seated skeleton (keeps vehicle ESP clean of phantom bones).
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
        const bool vehSettled = (nowMs - st.firstSeen >= kSettleMs);

        // Require settled vehicle + real horizontal driving speed or sustained travel so
        // parked / newly streamed bikes NEVER spawn phantom riders or skeletons.
        const bool fastMove = vehSettled && (vehSpeed > 26.0f);

        bool slowMove = false;
        if (nowMs - st.anchorTime >= 1000) {
            const float ax = v.pos[0] - st.anchorPos[0];
            const float az = v.pos[2] - st.anchorPos[2];
            const float dispH = std::sqrt(ax * ax + az * az);
            if (vehSettled && dispH > 22.0f && dispH < 400.0f)
                slowMove = true;
            std::memcpy(st.anchorPos, v.pos, sizeof(st.anchorPos));
            st.anchorTime = nowMs;
        }

        const float dYaw = std::fabs(WrapPi(v.yaw - st.lastYaw));
        st.lastYaw = v.yaw;
        const bool yawMove = vehSettled && (vehSpeed > 10.0f && dYaw > 0.04f);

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
        // Presence radius: an unmatched rig in or around the hull, used only as
        // proof that somebody is riding. Wider than the binding radius because
        // the rig origin is the character's feet, which sits well off the
        // vehicle root inside a cabin; the tight radius is still what binds the
        // pose, this one only decides whether a rider may exist at all.
        constexpr float kRigNearR2 = 45.0f * 45.0f;
        constexpr float kRigNearUp = 32.0f;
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
            if (d2 < kRigNearR2 && std::fabs(rdy) <= kRigNearUp)
                st.rigNearAt = nowMs;
        }

        // A character was resolved inside this vehicle a moment ago and is not
        // one now: he climbed out. Never invent a ghost rider on a vacated car.
        if (st.coveredAt != 0 && nowMs - st.coveredAt <= kRiderHoldMs && bestSynRig < 0)
            continue;

        // The box needs a body. Without this test any vehicle that kept rolling
        // with no replicated occupant held a placeholder pinned to its seat for
        // as long as it moved - a box sliding with the car and nobody under it,
        // which is the phantom indicator people actually notice. The bridge
        // window covers the frames a real rider's rig spends streaming in, so
        // coverage is unchanged for a car that has somebody in it.
        constexpr ULONGLONG kRigBridgeMs = 700;
        const bool rigPresent =
            (bestSynRig >= 0) ||
            (st.rigNearAt != 0 && nowMs - st.rigNearAt <= kRigBridgeMs);

        // Drop synthetic rider immediately (within 600 ms) once a vehicle stops
        // moving and has no humanoid rig inside, so empty parked cars NEVER hold
        // a stuck ghost box.
        constexpr ULONGLONG kSynthStopClearMs = 600;
        if (!rigPresent || !st.active || nowMs - st.lastActiveAt > kSynthStopClearMs) {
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
        rider.hasHpField = false;
        rider.hp = 0;
        rider.maxHp = 0;
        // Fresh entity: the per-frame classifier cache belongs to the vehicle it
        // was copied from and must not travel with the box.
        rider.charFlag = -1;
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
            rider.hasPose = false;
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
