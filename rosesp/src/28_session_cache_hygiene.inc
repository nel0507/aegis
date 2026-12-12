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
    ResetNoRecoilRuntime();
    ResetSkinChanger(true);
    ClearSkinPalette();
    g_poseHoldCache.clear();
    g_boxDimCache.clear();
    g_modelNames.clear();
    g_airTrack.clear();
    g_characterCount = 0;
    ResetTelekill(false, 0);
    ResetTelekillMatchBinding();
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
        if (it->second.seenMs == 0 || nowMs - it->second.seenMs > 30000)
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
    // Skin palette: evict archetypes unseen for > 30 s so the 512-entry cap
    // is a working set, not a one-way ratchet that stops harvesting for the
    // rest of the session. A descriptor an active name-mode slot still holds
    // stays until the slot restores it.
    for (auto it = g_skinPalette.begin(); it != g_skinPalette.end(); ) {
        if (nowMs - it->second.lastSeenMs <= 30000) { ++it; continue; }
        bool held = false;
        for (const auto& kv : g_skinSlots) {
            if (kv.second.mode == 0 && kv.second.key == it->first) { held = true; break; }
        }
        if (held) { ++it; continue; }
        it = g_skinPalette.erase(it);
    }
}

// Isolated Camera FOV changer:
// Auto-discovers the engine's source vertical FOV scalar float inside
// cam.projectionObject (+0x00..+0x88) and cam.cameraObj (+0x00..+0x180)
// by matching the live engine projection's vFOV (degrees or radians).
// Never fakes local cam.proj, so ESP / aimbot always stay 100% locked to
// the engine's real rendered projection with zero glitching.
void ApplyCameraFov(Camera& cam, const EntityList& entities, const Settings& s, int width,
                    int height)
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
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                      "read-only handle (write access needed)");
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
        std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus), "off (live %.1f deg)",
                      static_cast<double>(curVfov));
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
    const bool selfSetLow =
        (s_lastWrittenDeg < 44.0f && std::fabs(curVfov - s_lastWrittenDeg) < 2.5f);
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
            const bool slotSelfLow =
                (s_lastWrittenDeg < 44.0f && std::fabs(curSlotDeg - s_lastWrittenDeg) < 2.5f);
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
                                  "paused (ADS transition | %.1f deg)",
                                  static_cast<double>(curSlotDeg));
                    return;
                }
                ++s_engineFightStreak;
                if (s_engineFightStreak >= 2) {
                    s_engineFightPauseUntilMs = nowMs + 250;
                    s_wasActive = false;
                    s_engineFightStreak = 0;
                    std::snprintf(g_cameraFovStatus, sizeof(g_cameraFovStatus),
                                  "paused (engine transition | %.1f deg)",
                                  static_cast<double>(curSlotDeg));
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
