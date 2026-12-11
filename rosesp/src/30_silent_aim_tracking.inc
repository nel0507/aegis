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
    const bool lmbEdge = lmbDown && !g_silentKeyPrev;
    g_silentKeyPrev = lmbDown;

    if (s.silentAimActivation == 1 && hasSilentBind) {
        if (lmbEdge)
            g_silentToggled = !g_silentToggled;
    } else if (s.silentAimActivation != 1) {
        g_silentToggled = false;
    }

    const bool triggerActive =
        (s.silentAimActivation == 2) ||
        (s.silentAimActivation == 1 ? (!hasSilentBind || g_silentToggled)
                                    : (!hasSilentBind || lmbDown || !s.silentAimLmbOnly));

    const ULONGLONG nowMs = GetTickCount64();
    const bool s2wTicked = (g_silentS2wCalls != g_silentHook.lastS2wCalls);
    g_silentHook.lastS2wCalls = g_silentS2wCalls;

    const int chance = (std::max)(10, (std::min)(100, s.silentAimHitChance));
    const bool fireTrigger = (s.silentAimActivation == 0 && hasSilentBind) ? lmbDown
                                                                           : ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
    const bool fireEdge = (s.silentAimActivation == 0 && hasSilentBind) ? lmbEdge : fireTrigger;
    if (chance >= 100) {
        g_silentHook.shotRollPass = true;
    } else if (fireEdge || (fireTrigger && (s2wTicked || (nowMs - g_silentHook.lastRollMs >= 100)))) {
        g_silentHook.lastRollMs = nowMs;
        g_silentHook.shotRollPass =
            (SilentNextRand(g_silentHook.rngState) % 100u) < static_cast<uint32_t>(chance);
    }

    const bool wantArmed = found && triggerActive && g_silentHook.shotRollPass;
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
        WriteStatusLog("silent: mask=0x%X s2w=%u/%u hbr=%u/%u skip(s=%u d=%u) mdl=%u/%u"
                        " dotS2w=%.3f arm=%d lock=#%u %.2fdeg %.1fm src=%c lead=%.2fm",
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
