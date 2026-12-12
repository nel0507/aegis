// ---------------------------------------------------------------------------
// Aimbot
//
// This moves the mouse. It does not touch the game's memory.
//
// The first version wrote the engine's yaw and pitch straight into the local
// entity, and the game hung: one spinning thread, window unresponsive, no crash
// report, three gigabytes still mapped. Writing live engine state from outside
// is a race against the tick that owns those fields, and it is also the most
// visible thing a usermode anti-cheat can look for. Mouse input is neither: the
// engine reads it the same way it reads a hand.
//
// Target selection is by distance to the crosshair, not distance to the player.
// Closest-in-space picks whatever is standing beside you; closest-to-crosshair
// picks what you are actually looking at, which is what "the target" means.
// ---------------------------------------------------------------------------
// Aimbot telemetry. Every one of these is a reason the aimbot can silently do
// nothing: the key is not held, no entity passed the filters, or nothing passed
// was close enough to the crosshair. Reading them off the log beats guessing.
int   g_aimCand = 0;      // entities that survived the filters this frame
int   g_aimHit  = 0;      // 1 when a target was picked
float g_aimErr  = -1.0f;  // crosshair distance of that target, in pixels
int   g_aimHeld = -1;     // -1 disabled, 0 key up, 1 key down
int   g_aimSent = 0;      // mouse moves sent this frame
int   g_aimFails = 0;     // SendInput calls that were rejected
uint32_t g_aimPreviewId = 0;
bool     g_aimPreviewValid = false;

// Visual height used by both the ESP box and fallback aim point when an enemy
// is beyond skeletal streaming distance.
float EffectiveBodyHeight(const Entity& e, const Settings& s)
{
    float h = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
    if (!e.isVehicle && !e.isProp && h >= 10.0f && h < 17.0f)
        h *= s.crouchScale;
    return h;
}

constexpr float kPi       = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kDegToRad = kPi / 180.0f;

float NormalizeYawDeg(float yaw)
{
    while (yaw > 180.0f)  yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    return yaw;
}

float ClampPitchDeg(float pitch)
{
    return (std::max)(-89.0f, (std::min)(89.0f, pitch));
}

// Detects live ADS / scope zoom directly from the engine's live projection
// matrix (cam.proj[5] = 1 / tan(vfov/2)). Updates baseline hipfire vFOV when
// un-scoped and scales the effective aim cone by (curVfov / hipfireVfov),
// clamped to <= 4.0 deg while scoped so wide presets never blow out.
struct ScopeState {
    float curVfov = kFovYDegrees;
    float zoomRatio = 1.0f;
    bool  scoped = false;
};

ScopeState GetScopeState(const Camera& cam)
{
    ScopeState st;
    if (cam.valid && cam.proj[5] > 0.05f) {
        st.curVfov = 2.0f * std::atan(1.0f / cam.proj[5]) * kRadToDeg;

        // Recompute hipfire baseline every tick whenever the projection sits in
        // normal hipfire range (44..75 deg), with no RMB latch so toggle-ADS and
        // un-scoping recover on the very first tick.
        if (st.curVfov >= 44.0f && st.curVfov <= 75.0f) {
            if (st.curVfov > g_hipfireVfov)
                g_hipfireVfov = st.curVfov;
            else
                g_hipfireVfov += (st.curVfov - g_hipfireVfov) * 0.12f;
        }
        g_hipfireVfov = (std::max)(45.0f, (std::min)(75.0f, g_hipfireVfov));
        st.zoomRatio = (std::max)(0.05f, (std::min)(1.0f, st.curVfov / g_hipfireVfov));
        st.scoped = (st.zoomRatio < 0.88f);
    }
    return st;
}

// Applies one of the four named aim presets (Smooth / Legit / Snap / Blatant)
// immediately without requiring aimbot to be toggled off and back on.
void ApplyAimPreset(Settings& s, int preset)
{
    s.aimPreset = (std::max)(0, (std::min)(4, preset));
    switch (s.aimPreset) {
    case 0: // Smooth
        s.aimFovDeg       = 6.0f;
        s.aimSmoothFactor = 11.0f;
        s.aimFilter       = 0.82f;
        s.aimGain         = 1.15f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 1: // Legit
        s.aimFovDeg       = 8.0f;
        s.aimSmoothFactor = 6.0f;
        s.aimFilter       = 0.75f;
        s.aimGain         = 1.35f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 2: // Snap
        s.aimFovDeg       = 14.0f;
        s.aimSmoothFactor = 2.5f;
        s.aimFilter       = 0.65f;
        s.aimGain         = 1.50f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    case 3: // Blatant
        s.aimFovDeg       = 28.0f;
        s.aimSmoothFactor = 1.2f;
        s.aimFilter       = 0.55f;
        s.aimGain         = 1.60f;
        s.aimBone         = 0;
        s.aimCrownOffset  = 1.35f;
        break;
    default: // Custom
        break;
    }
}

float EffectiveAimFovDeg(const Camera& cam, const Settings& s, ScopeState* outScope = nullptr)
{
    const ScopeState st = GetScopeState(cam);
    if (outScope)
        *outScope = st;
    if (st.scoped) {
        const float scaled = s.aimFovDeg * st.zoomRatio;
        return (std::max)(0.5f, (std::min)(4.0f, scaled));
    }
    return s.aimFovDeg;
}

// Silent aim compares world-space angles in camera space, so a fixed number of
// degrees is not a fixed amount of screen. The moment a scope narrows the
// vertical FOV, the same 8 deg reaches further out in pixels and the drawn ring
// grows with the magnification - the cone "opens up" exactly when the player is
// trying to be precise. Scaling by the same zoomRatio the aimbot uses puts the
// gate back on the screen-space budget, and drawing the ring from THIS value is
// what keeps the picture and the gate the same number instead of two opinions.
float EffectiveSilentFovDeg(const Camera& cam, const Settings& s, ScopeState* outScope = nullptr)
{
    const ScopeState st = GetScopeState(cam);
    if (outScope)
        *outScope = st;
    if (st.scoped) {
        // Strict ratio, no ceiling: a 4 deg cap here would make the ring jump
        // smaller the moment a scope engages, which is the same bug wearing a
        // different shape. Floor stays so the gate never collapses to nothing.
        const float scaled = s.silentAimFov * st.zoomRatio;
        return (std::max)(0.5f, (std::min)(45.0f, scaled));
    }
    return (std::max)(1.0f, (std::min)(45.0f, s.silentAimFov));
}

// Converts angular FOV cone (degrees) to viewport pixel radius using live
// vertical projection so the drawn ring matches ADS and zoom scopes exactly.
float FovConeRadiusPx(const Camera& cam, float fovDeg, int height)
{
    const float clamped = (std::max)(0.5f, (std::min)(60.0f, fovDeg));
    const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
    return std::tan(clamped * kDegToRad) * projY * (static_cast<float>(height) * 0.5f);
}

// Computes target angular delta directly in camera space using the live
// orthonormal camera basis (right, up, forward):
//   deltaYawDeg   horizontal angle from crosshair (+ = right of crosshair)
//   deltaPitchDeg vertical angle from crosshair   (+ = above crosshair)
//   coneAngleDeg  3D angle in degrees between camera forward and target ray.
// Working in camera space matches WorldToScreen identically and avoids
// 1/cos(pitch) yaw blowup when aiming steeply up or down.
bool ComputeAimAngleDelta(const Camera& cam, const float aimPoint[3],
                          float& outDeltaYawDeg, float& outDeltaPitchDeg,
                          float& outConeAngleDeg)
{
    const float dx = aimPoint[0] - cam.eye[0];
    const float dy = aimPoint[1] - cam.eye[1];
    const float dz = aimPoint[2] - cam.eye[2];
    const float dLen = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dLen < 1.0e-4f)
        return false;

    const float vRight = dx * cam.basis[0] + dy * cam.basis[1] + dz * cam.basis[2];
    const float vUp    = dx * cam.basis[3] + dy * cam.basis[4] + dz * cam.basis[5];
    const float vFwd   = dx * cam.basis[6] + dy * cam.basis[7] + dz * cam.basis[8];
    if (vFwd <= 0.001f)
        return false;

    const float cosCone = (std::max)(-1.0f, (std::min)(1.0f, vFwd / dLen));
    const float horizFwd = std::hypot(vFwd, vRight);
    outConeAngleDeg  = std::acos(cosCone) * kRadToDeg;
    outDeltaYawDeg   = std::atan2(vRight, vFwd) * kRadToDeg;
    outDeltaPitchDeg = std::atan2(vUp,    horizFwd) * kRadToDeg;
    return std::isfinite(outDeltaYawDeg) && std::isfinite(outDeltaPitchDeg) &&
           std::isfinite(outConeAngleDeg);
}

// Compensates for projectile flight time using target velocity with 2-step
// intercept convergence and an idle micro-jitter gate:
//   aim_point += target_velocity * t_intercept
// Skipped when hitscan mode is enabled.
void ApplyProjectilePrediction(const Entity& e, const Camera& cam,
                               const Settings& s, float pos[3])
{
    if (s.aimHitscan || s.aimProjSpeed <= 1.0f)
        return;
    auto it = g_motion.find(e.id);
    if (it == g_motion.end())
        return;
    const MotionState& m = it->second;
    if (!std::isfinite(m.vel[0]) || !std::isfinite(m.vel[1]) || !std::isfinite(m.vel[2]) ||
        !std::isfinite(m.speed) || m.speed > 500.0f)
        return;

    // Ignore tiny idle jitter so stationary targets stay rock-steady.
    const float horizSpeed = std::hypot(m.vel[0], m.vel[2]);
    if (horizSpeed < 1.5f)
        return;
    const float dx = pos[0] - cam.eye[0];
    const float dy = pos[1] - cam.eye[1];
    const float dz = pos[2] - cam.eye[2];
    float travelTime = (std::min)(0.50f, std::sqrt(dx * dx + dy * dy + dz * dz) / s.aimProjSpeed);

    // 2nd-order intercept refinement for moving targets / vehicles.
    const float px1 = dx + m.vel[0] * travelTime;
    const float pz1 = dz + m.vel[2] * travelTime;
    travelTime = (std::min)(0.50f, std::sqrt(px1 * px1 + dy * dy + pz1 * pz1) / s.aimProjSpeed);

    // Horizontal XZ lead only: vertical velocity spikes on terrain slopes,
    // jumps, and vehicle suspension throw the aim point above the head.
    pos[0] += m.vel[0] * travelTime;
    pos[2] += m.vel[2] * travelTime;
}

// Resolves the target's live bone world position (crown / head / neck / chest / pelvis)
// using the EXACT same per-frame matched rig / seated vehicle pose that ESP draws,
// falling back to posture-scaled live position when unstreamed.
bool ResolveTargetAimPoint(const Entity& e, const Camera& cam, const Settings& s,
                           bool enforceVis, float out[3], bool& outCollapsedDead)
{
    outCollapsedDead = false;
    const FrameSkeleton* fs = nullptr;
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        fs = &g_frameSkeletons[static_cast<size_t>(e.skelIndex)];
    } else if (!e.riding) {
        fs = FindEntitySkeleton(e.pos, e.parachuting ? 40.0f : 16.0f);
    }
    if (fs) {
        if (enforceVis && !IsFrameSkeletonVisible(*fs))
            return false;
        if (ReadAimBoneWorldPos(*fs, s.aimBone, s.aimCrownOffset, out,
                                outCollapsedDead, s.aimSkipDowned)) {
            ApplyProjectilePrediction(e, cam, s, out);
            return true;
        }
        if (outCollapsedDead)
            return false;
    }

    // Seated vehicle placeholder pose: target the live vehicle-attached head/pelvis.
    if (e.hasPose && !e.poseFromRig && e.pose.hasHead) {
        if (s.aimBone == 4 && e.pose.hasPelvis) {
            std::memcpy(out, e.pose.pelvisPos, sizeof(e.pose.pelvisPos));
        } else if (s.aimBone == 3 && e.pose.hasPelvis) {
            out[0] = (e.pose.headPos[0] + e.pose.pelvisPos[0]) * 0.5f;
            out[1] = (e.pose.headPos[1] + e.pose.pelvisPos[1]) * 0.5f;
            out[2] = (e.pose.headPos[2] + e.pose.pelvisPos[2]) * 0.5f;
        } else if (s.aimBone == 0 && e.pose.hasHeadTop) {
            out[0] = (e.pose.headPos[0] + e.pose.headTop[0]) * 0.5f;
            out[1] = (e.pose.headPos[1] + e.pose.headTop[1]) * 0.5f;
            out[2] = (e.pose.headPos[2] + e.pose.headTop[2]) * 0.5f;
        } else {
            std::memcpy(out, e.pose.headPos, sizeof(e.pose.headPos));
        }
        ApplyProjectilePrediction(e, cam, s, out);
        return true;
    }

    // Fallback when enemy is beyond skeletal streaming radius.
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
    ApplyProjectilePrediction(e, cam, s, out);
    return true;
}

// Wrapper retained for triggerbot / silent aim / friend mark paths so every
// consumer targets the exact same live bone + transform point.
void AimPoint(const Entity& e, const Settings& s, float out[3])
{
    bool collapsed = false;
    const FrameSkeleton* fs = nullptr;
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        fs = &g_frameSkeletons[static_cast<size_t>(e.skelIndex)];
    } else if (!e.riding) {
        fs = FindEntitySkeleton(e.pos, e.parachuting ? 40.0f : 16.0f);
    }
    if (fs && ReadAimBoneWorldPos(*fs, s.aimBone, s.aimCrownOffset, out,
                                  collapsed, s.aimSkipDowned))
        return;
    if (e.hasPose && !e.poseFromRig && e.pose.hasHead) {
        std::memcpy(out, e.pose.headPos, sizeof(e.pose.headPos));
        return;
    }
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
}

bool IsAimCandidate(const Entity& e, const Settings& settings)
{
    if (e.id == settings.localPlayerId || e.isLocalAvatar)
        return false;
    if (e.isVehicle || e.isProp)
        return false;
    if (!IsCharacter(e, settings.localPlayerId))
        return false;

    // Team, spectator, dead, drop-plane, and optional bot filters (shared with ESP).
    if (settings.teamFilter && e.isTeammate)
        return false;
    if (settings.friendSkipAim && e.friendly)
        return false;
    if (e.isDead || e.isObserver || e.inPlane)
        return false;
    if (settings.skipBots && e.isBot)
        return false;

    // Reject dead / unstreamed entities.
    if (!e.riding && !e.parachuting && e.bodyHeight > 0.0f && e.bodyHeight < 2.0f)
        return false;

    // Reject downed / knocked / crawling targets when configured.
    if (settings.aimSkipDowned &&
        (e.isDowned
            || (!e.riding && !e.parachuting && e.bodyHeight >= 2.0f && e.bodyHeight < 8.5f)))
        return false;
    if (settings.aimMaxDistance > 0 && e.distance > static_cast<float>(settings.aimMaxDistance))
        return false;
    return true;
}

struct SelectedAimTarget {
    const Entity* entity = nullptr;
    float aimPos[3]{};
    float deltaYawDeg = 0.0f;
    float deltaPitchDeg = 0.0f;
    float coneAngleDeg = 0.0f;
    float distance = 0.0f;
};

// Target selector: filters dead/downed/teammates/spectators/occluded, enforces
// scope-scaled FOV cone, and prioritizes smallest angular separation from crosshair.
// preferredId keeps the target that is already held when a challenger is only
// marginally closer to the crosshair, so tracking stays on one enemy instead of
// re-picking between two of similar angle every frame.
bool SelectBestAimTarget(const Camera& cam, const EntityList& entities,
                         const Settings& settings, SelectedAimTarget& out,
                         int* outCandCount, uint32_t preferredId = 0)
{
    out = SelectedAimTarget{};
    int cands = 0;
    bool found = false;
    float bestScore = 1.0e30f;
    constexpr float kAngleTieDeg = 0.15f;
    const float fovLimitDeg = EffectiveAimFovDeg(cam, settings);
    // Held-target bias grows with the cone: a 6 deg default gets 0.90 deg of
    // tolerance before a challenger steals the lock, a wide 12 deg cone gets
    // 1.8. Fixed 0.55 stopped meaning anything once the cone widened, and the
    // selector flipped between two enemies of similar angle mid-pull.
    const float kStickyPreferDeg =
        (std::max)(0.55f, (std::min)(2.0f, fovLimitDeg * 0.15f));

    for (const auto& e : entities.items) {
        if (!IsAimCandidate(e, settings))
            continue;

        float aimPos[3]{};
        bool collapsedDead = false;
        if (!ResolveTargetAimPoint(e, cam, settings, settings.aimVisCheck,
                                   aimPos, collapsedDead))
            continue;
        if (collapsedDead)
            continue;
        ++cands;

        float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
        if (!ComputeAimAngleDelta(cam, aimPos, dYaw, dPitch, coneDeg))
            continue;

        // Strict scope-aware FOV cone gate.
        if (coneDeg > fovLimitDeg)
            continue;

        const float score = coneDeg -
            ((preferredId != 0 && e.id == preferredId) ? kStickyPreferDeg : 0.0f);

        bool better = !found;
        if (found) {
            if (score + kAngleTieDeg < bestScore)
                better = true;
            else if (std::fabs(score - bestScore) <= kAngleTieDeg &&
                     e.distance < out.distance)
                better = true;
        }
        if (better) {
            found = true;
            bestScore = score;
            out.entity = &e;
            std::memcpy(out.aimPos, aimPos, sizeof(aimPos));
            out.deltaYawDeg = NormalizeYawDeg(dYaw);
            out.deltaPitchDeg = ClampPitchDeg(dPitch);
            out.coneAngleDeg = coneDeg;
            out.distance = e.distance;
        }
    }

    if (outCandCount)
        *outCandCount = cands;
    return found;
}

void UpdateAimbot(const Camera& cam, const EntityList& entities, Settings& settings,
                  int width, int height)
{
    g_aimCand = 0;
    g_aimHit = 0;
    g_aimErr = -1.0f;
    g_aimHeld = -1;
    g_aimPreviewId = 0;
    g_aimPreviewValid = false;

    const double nowSec = NowSeconds();

    if (!settings.aimbot) {
        g_aimToggled = false;
        g_aimKeyPrev = false;
        ResetAimRuntimeState();
        return;
    }
    if (!cam.valid || !settings.localPlayerId || g_menuOpen) {
        ResetAimRuntimeState();
        return;
    }

    // Hold or Toggle activation, with optional secondary LMB hold trigger.
    // Releasing / toggling off immediately clears target lock, low-pass state,
    // and sub-pixel residuals.
    const bool primaryDown = (settings.aimKey != 0)
        ? ((GetAsyncKeyState(settings.aimKey) & 0x8000) != 0)
        : !settings.aimAlsoLmb;
    const bool lmbDown = settings.aimAlsoLmb &&
                         (settings.aimKey != VK_LBUTTON) &&
                         ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
    bool active = false;
    if (settings.aimActivation == 1 && settings.aimKey != 0) {
        if (primaryDown && !g_aimKeyPrev)
            g_aimToggled = !g_aimToggled;
        g_aimKeyPrev = primaryDown;
        active = g_aimToggled || lmbDown;
    } else {
        g_aimToggled = false;
        g_aimKeyPrev = primaryDown;
        active = primaryDown || lmbDown;
    }

    g_aimHeld = active ? 1 : 0;
    if (!active) {
        if (aegis_guard::IsVipPlan() && settings.telekillEnabled && settings.telekillUseAimbot) {
            // Preview stickiness lives here rather than on g_aimPreviewId,
            // which is cleared at the top of every frame for the menu readout.
            static uint32_t s_lastPreviewId = 0;
            SelectedAimTarget preview{};
            if (SelectBestAimTarget(cam, entities, settings, preview, nullptr,
                                    s_lastPreviewId) && preview.entity) {
                g_aimPreviewId = preview.entity->id;
                g_aimPreviewValid = true;
                s_lastPreviewId = preview.entity->id;
            }
        }
        ResetAimRuntimeState();
        return;
    }

    ScopeState scope{};
    const float effectiveFovDeg = EffectiveAimFovDeg(cam, settings, &scope);

    // Sticky target-lock on key press: keep interpolating toward the locked
    // target without re-picking mid-pull unless it dies, becomes invalid, or
    // leaves the extended sticky FOV cone (with 120 ms flicker grace so 1-frame
    // vis/bone glitches never break target lock).
    SelectedAimTarget target;
    bool haveTarget = false;
    if (g_aimLockedId != 0) {
        const Entity* lockedEnt = nullptr;
        for (const auto& e : entities.items) {
            if (e.id == g_aimLockedId) {
                lockedEnt = &e;
                break;
            }
        }
        if (lockedEnt && IsAimCandidate(*lockedEnt, settings)) {
            float aimPos[3]{};
            bool collapsedDead = false;
            if (ResolveTargetAimPoint(*lockedEnt, cam, settings, settings.aimVisCheck,
                                      aimPos, collapsedDead)) {
                if (!collapsedDead) {
                    float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
                    if (ComputeAimAngleDelta(cam, aimPos, dYaw, dPitch, coneDeg)) {
                        const float keepFov = (std::min)(
                            30.0f,
                            (std::max)(effectiveFovDeg * 2.0f, effectiveFovDeg + 6.0f));
                        if (coneDeg <= keepFov) {
                            target.entity = lockedEnt;
                            std::memcpy(target.aimPos, aimPos, sizeof(aimPos));
                            target.deltaYawDeg = NormalizeYawDeg(dYaw);
                            target.deltaPitchDeg = ClampPitchDeg(dPitch);
                            target.coneAngleDeg = coneDeg;
                            target.distance = lockedEnt->distance;
                            g_aimCand = 1;
                            g_aimLockGraceUntilSec = nowSec + 0.120;
                            g_aimLockHoldUntilSec  = nowSec + 0.250;
                            haveTarget = true;
                        }
                    }
                }
            } else if (!collapsedDead && g_aimWorldPrimed && nowSec < g_aimLockGraceUntilSec) {
                // Brief vis/bone flicker: hold target smoothly at last world lock point.
                float dYaw = 0.0f, dPitch = 0.0f, coneDeg = 0.0f;
                if (ComputeAimAngleDelta(cam, g_aimWorldPos, dYaw, dPitch, coneDeg)) {
                    const float keepFov = (std::min)(
                        30.0f,
                        (std::max)(effectiveFovDeg * 2.0f, effectiveFovDeg + 6.0f));
                    if (coneDeg <= keepFov) {
                        target.entity = lockedEnt;
                        std::memcpy(target.aimPos, g_aimWorldPos, sizeof(g_aimWorldPos));
                        target.deltaYawDeg = NormalizeYawDeg(dYaw);
                        target.deltaPitchDeg = ClampPitchDeg(dPitch);
                        target.coneAngleDeg = coneDeg;
                        target.distance = lockedEnt->distance;
                        g_aimCand = 1;
                        g_aimLockHoldUntilSec = nowSec + 0.250;
                        haveTarget = true;
                    }
                }
            }
        }
        if (!haveTarget) {
            g_aimLockedId = 0;
            g_aimLockGraceUntilSec = 0.0;
            g_aimFilterPrimed = false;
            g_aimWorldPrimed = false;
            g_aimFilteredYaw = 0.0f;
            g_aimFilteredPitch = 0.0f;
            g_aimPrevStepYaw = 0.0f;
            g_aimPrevStepPitch = 0.0f;
            g_aimResX = 0.0f;
            g_aimResY = 0.0f;
            g_aimPushYaw = 0;
            g_aimPushPitch = 0;
        }
    }

    if (!haveTarget) {
        if (!SelectBestAimTarget(cam, entities, settings, target, &g_aimCand,
                                 g_aimLastTargetId)) {
            // Hold instead of wipe. Resetting here threw away the lock, the
            // world-space filter and the angular filter whenever the rig went
            // unstreamed for one frame, and the next frame restarted the pull
            // from a 35% ramp. The lock is only really dropped when it stays
            // gone past the hold window.
            if (g_aimLockedId != 0 && nowSec < g_aimLockHoldUntilSec) {
                g_aimLastSec = nowSec;   // keep dt at one frame across the gap
                return;
            }
            ResetAimRuntimeState();
            return;
        }
        if (target.entity) {
            g_aimLockedId = target.entity->id;
            g_aimLockGraceUntilSec = nowSec + 0.120;
            g_aimLockHoldUntilSec  = nowSec + 0.250;
        }
    }

    g_aimHit = 1;
    g_aimErr = target.coneAngleDeg;
    if (target.entity) {
        g_aimPreviewId = target.entity->id;
        g_aimPreviewValid = true;
    }

    // Reset residuals & filter whenever the locked target changes so zero stale
    // angular delta carries over from a previous enemy. When switching directly
    // from one target to another while held, apply a brief 90 ms ease-in ramp
    // so target handoff is smooth with zero double-pull twitch.
    if (target.entity && target.entity->id != g_aimLastTargetId) {
        const bool switchedFromPrevious = (g_aimLastTargetId != 0);
        g_aimResX = 0.0f;
        g_aimResY = 0.0f;
        g_aimFilteredYaw = 0.0f;
        g_aimFilteredPitch = 0.0f;
        g_aimPrevStepYaw = 0.0f;
        g_aimPrevStepPitch = 0.0f;
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
        g_aimFilterPrimed = false;
        g_aimWorldPrimed = false;
        g_aimLastTargetId = target.entity->id;
        if (switchedFromPrevious)
            g_aimSwitchUntilSec = nowSec + 0.090;
    }

    // Frame-rate-independent dt scaling (60 Hz reference).
    constexpr float kTargetRate = 60.0f;
    float dt = (g_aimLastSec > 0.0) ? static_cast<float>(nowSec - g_aimLastSec)
                                    : (1.0f / kTargetRate);
    dt = (std::max)(0.001f, (std::min)(0.05f, dt));
    g_aimLastSec = nowSec;
    const float dtTicks = dt * kTargetRate;

    // Adaptive One-Euro-style world-space target filter: suppresses micro-jitter on
    // stationary/peeking bone reads (alpha ~0.28) while tracking fast sprints/vehicles
    // with near-zero lag (alpha -> 0.95). Turning your own camera has zero lag.
    if (!g_aimWorldPrimed) {
        std::memcpy(g_aimWorldPos, target.aimPos, sizeof(g_aimWorldPos));
        g_aimWorldPrimed = true;
    } else {
        const float wdx = target.aimPos[0] - g_aimWorldPos[0];
        const float wdy = target.aimPos[1] - g_aimWorldPos[1];
        const float wdz = target.aimPos[2] - g_aimWorldPos[2];
        const float moveDist = std::sqrt(wdx * wdx + wdy * wdy + wdz * wdz);
        if (moveDist > 25.0f) {
            std::memcpy(g_aimWorldPos, target.aimPos, sizeof(g_aimWorldPos));
        } else {
            const float worldSpeed = moveDist / dt; // u/sec
            const float baseAlpha = (std::max)(0.26f,
                                               (std::min)(0.96f, 0.26f + (worldSpeed / 42.0f) * 0.70f));
            const float worldAlpha = 1.0f - std::pow(1.0f - baseAlpha, dtTicks);
            g_aimWorldPos[0] += wdx * worldAlpha;
            g_aimWorldPos[1] += wdy * worldAlpha;
            g_aimWorldPos[2] += wdz * worldAlpha;
        }
        std::memcpy(target.aimPos, g_aimWorldPos, sizeof(target.aimPos));
        float fdYaw = 0.0f, fdPitch = 0.0f, fCone = 0.0f;
        if (ComputeAimAngleDelta(cam, target.aimPos, fdYaw, fdPitch, fCone)) {
            target.deltaYawDeg = NormalizeYawDeg(fdYaw);
            target.deltaPitchDeg = ClampPitchDeg(fdPitch);
            target.coneAngleDeg = fCone;
            g_aimErr = fCone;
        }
    }

    // Continuous-time exponential decay + sticky inner tracking boost:
    // smooth pull-in from afar, tighter lock onto strafing targets inside core cone.
    const float smooth = (std::max)(1.0f, settings.aimSmoothFactor);
    const float baseStepScale = (smooth <= 1.001f)
        ? 1.0f
        : (1.0f - std::pow((std::max)(0.0f, 1.0f - (1.0f / smooth)), dtTicks));

    // Sticky core. Close range the pull converges at the same rate whatever the
    // smoothness slider says: at smooth 1 baseStepScale is already 1.0, so the
    // core lift only fills the gap that 2, 3.5 and 5 leave behind. Outside the
    // zone baseStepScale is untouched, so the long approach keeps every bit of
    // its smoothing. The zone is an angle, so it tracks effectiveFovDeg: 6 deg
    // crosses at 3.0, a scoped 1.5 deg crosses at 2.5 (floor) because pixels
    // are being spent faster there. The blend starts at 0.60 and gains 0.10 per
    // smoothness step, saturating at smooth 5; above that the core sits at the
    // nonOvershootFrac ceiling the guard already allows.
    const float coreZoneDeg = (std::max)(2.5f, (std::min)(8.0f, effectiveFovDeg * 0.50f));
    const float coreFrac = 1.0f - (std::min)(1.0f, target.coneAngleDeg / coreZoneDeg);
    const float stickyBlend = (std::max)(0.60f, (std::min)(1.0f, 0.60f + 0.10f * (smooth - 1.0f)));
    float stepScale = (std::min)(1.0f, baseStepScale + (1.0f - baseStepScale) * coreFrac * stickyBlend);
    if (g_aimSwitchUntilSec > nowSec) {
        const float rem = static_cast<float>(g_aimSwitchUntilSec - nowSec);
        const float ramp = (std::max)(0.25f, 1.0f - (rem / 0.090f) * 0.75f);
        stepScale *= ramp;
    }

    // Stronger dt-normalized low-pass filter on angular delta:
    //   at 60 Hz with default aimFilter=0.75 -> smoothed = prev * 0.75 + new * 0.25
    const float baseKeep = (std::max)(0.0f, (std::min)(0.95f, settings.aimFilter));
    const float keep = (baseKeep > 0.001f) ? std::pow(baseKeep, dtTicks) : 0.0f;
    const float gainNew = 1.0f - keep;

    // Per-tick 2D radial angular ceiling & anti-tremor settle dead-zone.
    const float maxDegPerTick = (scope.scoped ? (2.0f * scope.zoomRatio + 0.25f) : 4.5f) * dtTicks;
    const float deadZoneDeg = scope.scoped ? (0.016f * scope.zoomRatio) : 0.028f;

    // Fast 2nd-order step velocity smoothing eliminates micro-jerk without adding tracking lag.
    const float velBlend = (smooth <= 1.25f) ? 1.0f : (1.0f - std::pow(0.45f, dtTicks));

    // In SendInput mode (aimMode == 0), cap max step by 1 / effectiveGain so
    // aimGain > 1.0 can never overshoot past the target center and cause shaking.
    const bool isMouseMode = !(settings.aimMode == 1 && g_writeOk && g_aimMemStage < 2);
    const float gainGuard = isMouseMode ? (std::max)(1.0f, settings.aimGain) : 1.0f;
    const float nonOvershootFrac = isMouseMode ? (0.90f / gainGuard) : 1.0f;

    auto computeSmoothedStep = [&](float normYawDeg, float normPitchDeg,
                                   float& outStepYawDeg, float& outStepPitchDeg) -> bool {

        // Normalize yaw to [-180, 180] BEFORE filtering or dividing by smooth factor.
        const float dYaw = NormalizeYawDeg(normYawDeg);
        const float dPitch = ClampPitchDeg(normPitchDeg);

        if (!g_aimFilterPrimed) {
            g_aimFilteredYaw   = dYaw   * (std::max)(gainNew, 0.35f);
            g_aimFilteredPitch = dPitch * (std::max)(gainNew, 0.35f);
            g_aimPrevStepYaw   = 0.0f;
            g_aimPrevStepPitch = 0.0f;
            g_aimFilterPrimed  = true;
        } else {
            // Softly bleed opposite-sign momentum on center crossing without hard step cuts.
            if (g_aimFilteredYaw * dYaw < 0.0f) {
                g_aimFilteredYaw *= 0.30f;
                g_aimPrevStepYaw *= 0.30f;
            }
            if (g_aimFilteredPitch * dPitch < 0.0f) {
                g_aimFilteredPitch *= 0.30f;
                g_aimPrevStepPitch *= 0.30f;
            }

            g_aimFilteredYaw   = g_aimFilteredYaw   * keep + dYaw   * gainNew;
            g_aimFilteredPitch = g_aimFilteredPitch * keep + dPitch * gainNew;
        }

        // Anti-tremor settle zone: hold dead-steady once crosshair is parked on bone.
        const bool yawDead   =
            (std::fabs(dYaw)   < deadZoneDeg && std::fabs(g_aimFilteredYaw)   < deadZoneDeg * 1.4f);
        const bool pitchDead =
            (std::fabs(dPitch) < deadZoneDeg && std::fabs(g_aimFilteredPitch) < deadZoneDeg * 1.4f);
        if (yawDead) {
            g_aimFilteredYaw = 0.0f;
            g_aimPrevStepYaw *= 0.5f;
            g_aimResX = 0.0f;
        }
        if (pitchDead) {
            g_aimFilteredPitch = 0.0f;
            g_aimPrevStepPitch *= 0.5f;
            g_aimResY = 0.0f;
        }
        if (yawDead && pitchDead) {
            outStepYawDeg = 0.0f;
            outStepPitchDeg = 0.0f;
            return false;
        }

        auto computeAxisStep = [&](float filtered, float raw, float& prevStep) -> float {
            if (filtered == 0.0f) {
                prevStep = 0.0f;
                return 0.0f;
            }
            float desired = filtered * stepScale;

            // Blend output velocity for fluid, jerk-free hand glide.
            float step = prevStep + (desired - prevStep) * velBlend;
            if (step * raw < 0.0f)
                step = desired;

            // Never step past remaining angular delta after mouse gain scaling (zero overshoot).
            const float maxAllowed = std::fabs(raw) * nonOvershootFrac;
            if (std::fabs(step) > maxAllowed)
                step = (step > 0.0f) ? maxAllowed : -maxAllowed;
            prevStep = step;
            return step;
        };

        outStepYawDeg   = computeAxisStep(g_aimFilteredYaw,   dYaw,   g_aimPrevStepYaw);
        outStepPitchDeg = computeAxisStep(g_aimFilteredPitch, dPitch, g_aimPrevStepPitch);

        // 2D radial speed clamp preserves straight-line diagonal trajectories.
        const float stepMag = std::hypot(outStepYawDeg, outStepPitchDeg);
        if (stepMag > maxDegPerTick && stepMag > 1.0e-6f) {
            const float s = maxDegPerTick / stepMag;
            outStepYawDeg   *= s;
            outStepPitchDeg *= s;
            g_aimPrevStepYaw   = outStepYawDeg;
            g_aimPrevStepPitch = outStepPitchDeg;
        }
        return (outStepYawDeg != 0.0f || outStepPitchDeg != 0.0f);
    };

    // Mode 1: memory write path with live next-tick readback verification and
    // automatic fallthrough (holder SpaceNode -> localPawn angles -> SendInput).
    if (settings.aimMode == 1 && g_writeOk && g_aimMemStage < 2) {
        const float curCamYaw = std::atan2(cam.basis[6], cam.basis[8]);
        const float curCamPitch = -std::asin((std::max)(-1.0f, (std::min)(1.0f, cam.basis[7])));

        if (g_aimMemVerifyPending) {
            g_aimMemVerifyPending = false;
            const float gotDYaw =
                NormalizeYawDeg((curCamYaw - g_aimMemPreYaw) * kRadToDeg) * kDegToRad;
            const float gotDPitch = curCamPitch - g_aimMemPrePitch;
            const float wantMag = std::fabs(g_aimMemWantDYaw) + std::fabs(g_aimMemWantDPitch);
            if (wantMag > 0.003f) {
                const float proj = gotDYaw * g_aimMemWantDYaw + gotDPitch * g_aimMemWantDPitch;
                const float wantSq = g_aimMemWantDYaw * g_aimMemWantDYaw +
                                     g_aimMemWantDPitch * g_aimMemWantDPitch;
                if (proj < wantSq * 0.15f) {
                    if (++g_aimMemMisses >= 3) {
                        if (g_aimMemStage >= 0
                            && g_aimMemStage < 3
                            && !g_loggedMemStageFallback[g_aimMemStage]) {
                            g_loggedMemStageFallback[g_aimMemStage] = true;
                            std::printf("fallback: aim mem stage %d reverted/shadow"
                                         " (dCam %.4f,%.4f vs want %.4f,%.4f) -> stage %d\n",
                                        g_aimMemStage,
                                        static_cast<double>(gotDYaw),
                                        static_cast<double>(gotDPitch),
                                        static_cast<double>(g_aimMemWantDYaw),
                                        static_cast<double>(g_aimMemWantDPitch),
                                        g_aimMemStage + 1);
                        }
                        ++g_aimMemStage;
                        g_aimMemMisses = 0;
                    }
                } else {
                    g_aimMemMisses = 0;
                }
            }
        }

        if (g_aimMemStage < 2) {
            const float dxW = target.aimPos[0] - cam.eye[0];
            const float dyW = target.aimPos[1] - cam.eye[1];
            const float dzW = target.aimPos[2] - cam.eye[2];
            const float dLen = std::sqrt(dxW * dxW + dyW * dyW + dzW * dzW);
            if (dLen > 1.0e-4f) {
                const float wantYaw = std::atan2(dxW, dzW);
                const float wantPitch = (std::max)(-1.2f, (std::min)(1.2f,
                    -std::asin((std::max)(-1.0f, (std::min)(1.0f, dyW / dLen)))));
                float stepYawDeg = 0.0f, stepPitchDeg = 0.0f;
                if (!computeSmoothedStep((wantYaw - curCamYaw) * kRadToDeg,
                                         (wantPitch - curCamPitch) * kRadToDeg,
                                         stepYawDeg, stepPitchDeg))
                    return;

                const float stepYawRad = stepYawDeg * kDegToRad;
                const float stepPitchRad = stepPitchDeg * kDegToRad;
                const float nextYaw =
                    NormalizeYawDeg((curCamYaw + stepYawRad) * kRadToDeg) * kDegToRad;
                const float nextPitch = (std::max)(-1.2f,
                                                   (std::min)(1.2f, curCamPitch + stepPitchRad));

                bool wrote = false;
                if (g_aimMemStage == 0 && PlausiblePointer(cam.holder)) {
                    const float cy = std::cos(nextYaw), sy = std::sin(nextYaw);
                    const float cp = std::cos(nextPitch), sp = std::sin(nextPitch);
                    const float f[3] = { sy * cp, -sp, cy * cp };
                    const float r[3] = { cy, 0.0f, -sy };
                    const float u[3] = { sy * sp, cp, cy * sp };
                    float nb[9] = { r[0], r[1], r[2], u[0], u[1], u[2], f[0], f[1], f[2] };
                    wrote = WriteMem(cam.holder + 0x60, nb, sizeof(nb)) &&
                            WriteMem(cam.holder + kHolderBasis, nb, sizeof(nb));
                } else if (g_aimMemStage == 1) {
                    const Entity* self = nullptr;
                    for (const auto& e : entities.items) {
                        if (e.id == settings.localPlayerId) { self = &e; break; }
                    }
                    if (self && self->address) {
                        wrote = WriteMem(self->address + kEntityYaw, &nextYaw, sizeof(nextYaw)) &&
                                WriteMem(self->address + kEntityPitch, &nextPitch,
                                         sizeof(nextPitch));
                        WriteMem(self->address + 0x84, &nextYaw, sizeof(nextYaw));
                        WriteMem(self->address + 0x88, &nextPitch, sizeof(nextPitch));
                    }
                }

                if (wrote) {
                    g_aimPushYaw = 0;
                    g_aimPushPitch = 0;
                    g_aimMemPreYaw = curCamYaw;
                    g_aimMemPrePitch = curCamPitch;
                    g_aimMemWantDYaw = stepYawRad;
                    g_aimMemWantDPitch = stepPitchRad;
                    g_aimMemVerifyPending = true;
                    ++g_aimSent;
                    return;
                }
                ++g_aimFails;
            }
        }
    }

    // Normalize yaw delta into [-180, 180] BEFORE filtering or dividing.
    float deltaYaw = NormalizeYawDeg(target.deltaYawDeg);
    float deltaPitch = ClampPitchDeg(target.deltaPitchDeg);

    // Optional recoil compensation: lightly smoothed live camera recoil punch
    // while firing so spray compensation glides smoothly without shaking.
    const bool rcsFiring = settings.aimRcs && settings.aimRcsStrength > 0.0f &&
                           (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (rcsFiring) {
        const Entity* self = nullptr;
        for (const auto& e : entities.items) {
            if (e.id == settings.localPlayerId) {
                self = &e;
                break;
            }
        }
        if (self) {
            const float fLen = std::sqrt(cam.basis[6] * cam.basis[6] +
                                         cam.basis[7] * cam.basis[7] +
                                         cam.basis[8] * cam.basis[8]);
            if (fLen > 1.0e-5f) {
                const float curYaw   =
                    std::atan2(cam.basis[6] / fLen, cam.basis[8] / fLen) * kRadToDeg;
                const float curPitch = ClampPitchDeg(
                    std::asin((std::max)(-1.0f, (std::min)(1.0f, cam.basis[7] / fLen))) * kRadToDeg);
                const float baseYaw   = NormalizeYawDeg(self->yaw * kRadToDeg);
                const float basePitch = ClampPitchDeg(-self->pitch * kRadToDeg);
                const float punchYaw   = (std::max)(-12.0f,
                                                    (std::min)(12.0f, NormalizeYawDeg(curYaw - baseYaw)));
                const float punchPitch =
                    (std::max)(-12.0f, (std::min)(12.0f, curPitch - basePitch));
                const float rcsAlpha   = 1.0f - std::pow(0.45f, dtTicks);
                g_rcsFilteredYaw   += (punchYaw   - g_rcsFilteredYaw)   * rcsAlpha;
                g_rcsFilteredPitch += (punchPitch - g_rcsFilteredPitch) * rcsAlpha;
                const float cosPitch   = (std::max)(0.2f, std::cos(curPitch * kDegToRad));
                deltaYaw   =
                    NormalizeYawDeg(deltaYaw - g_rcsFilteredYaw * cosPitch * settings.aimRcsStrength);
                deltaPitch =
                    ClampPitchDeg(deltaPitch - g_rcsFilteredPitch * settings.aimRcsStrength);
            }
        }
    } else {
        g_rcsFilteredYaw = 0.0f;
        g_rcsFilteredPitch = 0.0f;
    }

    // Closed-loop gain trim (mouse mode only). Each axis judges the push it
    // actually sent against what the camera did with it:
    //   - the error came back on the other side and is still large -> overshoot
    //   - the error shrank far less than the step asked for         -> undershoot
    // Everything else teaches nothing. The previous rule read "the error grew"
    // as overshoot, which is also exactly what a strafing target and the user's
    // own mouse look like, so the trim ratcheted down on every engagement and
    // then could not come back: recovery needed a 20% collapse in one tick, and
    // a too-small trim never produces one. That one-way ratchet is the dead
    // pull - the aim sent counts, the camera barely moved, the crosshair looked
    // like it was ignoring the key.
    if (settings.aimGain != g_aimTrimSeed) {
        g_aimTrimYaw = 1.0f;
        g_aimTrimPitch = 1.0f;
        g_aimTrimSeed = settings.aimGain;
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
    }
    if (isMouseMode) {
        auto judgeAxis = [](int pushed, float prevDelta, float stepDeg,
                            float nowDelta, float& trim) {
            const float prevMag = std::fabs(prevDelta);
            const float nowMag  = std::fabs(nowDelta);
            if (pushed == 0 || !std::isfinite(prevMag) || !std::isfinite(nowMag))
                return;
            if (prevMag < 0.35f)                     // nothing worth judging
                return;
            const float asked = (std::min)(1.0f, std::fabs(stepDeg) / prevMag);
            if (asked < 0.02f)
                return;
            const bool flipped = (nowDelta * prevDelta) < 0.0f;
            const float ratio = nowMag / prevMag;
            // A push toward the crosshair can only ever shrink the error. If it
            // grew, the geometry moved (target strafed, user pulled the mouse)
            // and the tick says nothing about our counts - the old code read
            // that as "too much" and ratcheted the gain down for it.
            if (!flipped && ratio > 1.0f)
                return;
            if (flipped && nowMag > prevMag * 0.35f) {
                trim *= 0.80f;                       // really went past the bone
            } else if (!flipped) {
                const float ideal = 1.0f - asked;    // error left if 1 count == 1 px
                if (ratio > ideal * 1.10f + 0.02f)
                    trim *= 1.08f;                   // under-rotated for what we sent
                else if (ratio < ideal * 0.78f && ratio > ideal * 0.45f)
                    trim *= 0.92f;                   // over-rotated, plausibly our doing
            }
            trim = (std::max)(0.55f, (std::min)(3.00f, trim));
        };
        judgeAxis(g_aimPushYaw, g_aimLastDeltaYawDeg, g_aimLastStepYawDeg,
                  deltaYaw, g_aimTrimYaw);
        judgeAxis(g_aimPushPitch, g_aimLastDeltaPitchDeg, g_aimLastStepPitchDeg,
                  deltaPitch, g_aimTrimPitch);
    }

    float stepYawDeg = 0.0f, stepPitchDeg = 0.0f;
    if (!computeSmoothedStep(deltaYaw, deltaPitch, stepYawDeg, stepPitchDeg)) {
        // Nothing sent this tick, so the next judgement must not pair a stale
        // push with a fresh error.
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
        return;
    }

    // Convert camera-space angular step (deg) into relative mouse counts via
    // live engine projection focal lengths. Clear opposing sub-pixel residuals
    // on direction change and avoid 1-count rounding spikes on sub-0.55px micro-errors.
    const float projX = (cam.proj[0] > 0.05f) ? cam.proj[0] : 1.0f;
    const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
    const float pxPerDegX = (projX * static_cast<float>(width)  * 0.5f) * kDegToRad;
    const float pxPerDegY = (projY * static_cast<float>(height) * 0.5f) * kDegToRad;

    const float rawPxX = (stepYawDeg * pxPerDegX) * settings.aimGain * g_aimTrimYaw;
    const float rawPxY = (-stepPitchDeg * pxPerDegY) * settings.aimGain * g_aimTrimPitch;
    if (rawPxX * g_aimResX < 0.0f) g_aimResX = 0.0f;
    if (rawPxY * g_aimResY < 0.0f) g_aimResY = 0.0f;
    const float wantX = rawPxX + g_aimResX;
    const float wantY = rawPxY + g_aimResY;

    if (!std::isfinite(wantX) || !std::isfinite(wantY)) {
        ResetAimRuntimeState();
        return;
    }

    const float limit = scope.scoped ? 120.0f : 260.0f;
    const float moveX = (std::max)(-limit, (std::min)(limit, wantX));
    const float moveY = (std::max)(-limit, (std::min)(limit, wantY));

    // Only emit a 1-count step when rounded magnitude >= 0.65 px so borderline 0.5px
    // values never oscillate +1 / -1 across adjacent frames.
    auto quantizeMouseDelta = [](float movePx) -> LONG {
        if (std::fabs(movePx) < 0.65f)
            return 0;
        return static_cast<LONG>(std::lround(movePx));
    };
    const LONG dx = quantizeMouseDelta(moveX);
    const LONG dy = quantizeMouseDelta(moveY);
    g_aimResX = (std::max)(-0.95f, (std::min)(0.95f, moveX - static_cast<float>(dx)));
    g_aimResY = (std::max)(-0.95f, (std::min)(0.95f, moveY - static_cast<float>(dy)));

    if (dx == 0 && dy == 0) {
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
        return;
    }

    // Mode 0: SendInput relative mouse movement.
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    if (SendInput(1, &in, sizeof(INPUT)) == 1) {
        ++g_aimSent;

        // Record what went out so next tick can judge it. Presence is gated on
        // counts actually sent for that axis; sign is the angular direction
        // asked for (dy is inverted vs pitch by design above).
        g_aimPushYaw = (dx != 0)
            ? ((stepYawDeg > 0.0f) ? 1 : (stepYawDeg < 0.0f) ? -1 : 0) : 0;
        g_aimPushPitch = (dy != 0)
            ? ((stepPitchDeg > 0.0f) ? 1 : (stepPitchDeg < 0.0f) ? -1 : 0) : 0;
        g_aimLastDeltaYawDeg = deltaYaw;
        g_aimLastDeltaPitchDeg = deltaPitch;
        g_aimLastStepYawDeg = stepYawDeg;
        g_aimLastStepPitchDeg = stepPitchDeg;
    } else {
        ++g_aimFails;
        g_aimPushYaw = 0;
        g_aimPushPitch = 0;
    }
}

float WrapPi(float a)
{
    while (a > 3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
    return a;
}

// ---------------------------------------------------------------------------
// Telekill math & runtime state (ported from Solis, gated by VIP plan)
// ---------------------------------------------------------------------------
constexpr int kTelekillModeBehind = 0;
constexpr int kTelekillModeAbove  = 1;
constexpr int kTelekillModeOrbit  = 2;
constexpr int kMovePoseSwim       = 7;
constexpr ULONGLONG kTelekillAimStallMs = 55;

inline bool IsGroundMovePose(int pose) {
    return pose == 0 || pose == 1 || pose == 2;
}

inline bool IsSwimPose(int pose) {
    return pose == kMovePoseSwim;
}

inline bool IsSpeedMovePose(int pose) {
    return IsGroundMovePose(pose) || IsSwimPose(pose);
}

inline bool ComputeTelekillPos(const float enemyPos[3], const float enemyVel[3],
                               float enemyYaw, int mode, float behindDist,
                               float yOffset, float orbitAngleRad,
                               float leadSec, float outPos[3])
{
    if (!std::isfinite(enemyPos[0]) || !std::isfinite(enemyPos[1]) ||
        !std::isfinite(enemyPos[2]))
        return false;

    float bx = enemyPos[0];
    float by = enemyPos[1];
    float bz = enemyPos[2];

    const float dt = (std::max)(0.0f, (std::min)(0.12f, leadSec));
    if (enemyVel && dt > 0.0f && std::isfinite(enemyVel[0]) &&
        std::isfinite(enemyVel[2])) {
        float vx = enemyVel[0];
        float vz = enemyVel[2];
        const float hSpd = std::sqrt(vx * vx + vz * vz);
        constexpr float kMaxLeadSpeed = 150.0f;
        if (hSpd > kMaxLeadSpeed) {
            const float scale = kMaxLeadSpeed / hSpd;
            vx *= scale;
            vz *= scale;
        }
        bx += vx * dt;
        bz += vz * dt;
    }

    const float dist = (std::max)(10.0f, (std::min)(60.0f, behindDist));
    const float yOff = (std::max)(-5.0f, (std::min)(35.0f, yOffset));
    const float yaw  = std::isfinite(enemyYaw) ? enemyYaw : 0.0f;

    if (mode == kTelekillModeAbove) {
        const float fx = std::sin(yaw);
        const float fz = std::cos(yaw);
        outPos[0] = bx - fx * 6.0f;
        outPos[1] = by + (std::max)(22.0f, (std::min)(48.0f, 22.0f + (std::max)(0.0f, yOff)));
        outPos[2] = bz - fz * 6.0f;
    } else if (mode == kTelekillModeOrbit) {
        const float ang = std::isfinite(orbitAngleRad) ? orbitAngleRad : 0.0f;
        outPos[0] = bx + std::cos(ang) * dist;
        outPos[1] = by + yOff;
        outPos[2] = bz + std::sin(ang) * dist;
    } else {
        const float fx = std::sin(yaw);
        const float fz = std::cos(yaw);
        outPos[0] = bx - fx * dist;
        outPos[1] = by + yOff;
        outPos[2] = bz - fz * dist;
    }

    return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) &&
           std::isfinite(outPos[2]);
}

inline bool Compute360AimAngles(const float eye[3], const float camBasis[9],
                                const float targetPos[3], float& outYawErrRad,
                                float& outPitchErrRad, float& outDotFwd)
{
    outYawErrRad = 0.0f;
    outPitchErrRad = 0.0f;
    outDotFwd = 0.0f;
    const float dx = targetPos[0] - eye[0];
    const float dy = targetPos[1] - eye[1];
    const float dz = targetPos[2] - eye[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(len) || len < 1.0e-3f)
        return false;
    const float nx = dx / len, ny = dy / len, nz = dz / len;
    const float dotR = nx * camBasis[0] + ny * camBasis[1] + nz * camBasis[2];
    const float dotU = nx * camBasis[3] + ny * camBasis[4] + nz * camBasis[5];
    const float dotF = nx * camBasis[6] + ny * camBasis[7] + nz * camBasis[8];
    outDotFwd = dotF;
    outYawErrRad = std::atan2(dotR, dotF);
    outPitchErrRad = std::atan2(dotU, std::sqrt(dotF * dotF + dotR * dotR));
    return std::isfinite(outYawErrRad) && std::isfinite(outPitchErrRad);
}

inline void ComputeTelekillAimStep(float yawErrRad, float pitchErrRad,
                                   float dotFwd, bool onScreen, float errX,
                                   float errY, float aimGain, int& outMoveX,
                                   int& outMoveY)
{
    outMoveX = 0;
    outMoveY = 0;
    if (dotFwd > 0.35f && onScreen && std::isfinite(errX) && std::isfinite(errY)) {
        const float gain = (std::max)(0.35f, (std::min)(0.90f, aimGain * 0.42f));
        if (std::fabs(errX) > 2.0f) {
            outMoveX = static_cast<int>(std::lround(
                (std::max)(-180.0f, (std::min)(180.0f, errX * gain))));
        }
        if (std::fabs(errY) > 2.0f) {
            outMoveY = static_cast<int>(std::lround(
                (std::max)(-140.0f, (std::min)(140.0f, errY * gain))));
        }
        return;
    }

    if (std::isfinite(yawErrRad)) {
        outMoveX = static_cast<int>(std::lround(
            (std::max)(-220.0f, (std::min)(220.0f, yawErrRad * 220.0f))));
    }
    if (std::isfinite(pitchErrRad)) {
        outMoveY = static_cast<int>(std::lround(
            (std::max)(-110.0f, (std::min)(110.0f, -pitchErrRad * 140.0f))));
    }
}

struct TelekillAimSampleGate {
    float sig[12]{};
    int sigLen = 0;
    bool have = false;
    bool lastWasStall = false;
    ULONGLONG lastAcceptMs = 0;
    ULONGLONG accepts = 0;
    ULONGLONG stalls = 0;

    void Reset() {
        sigLen = 0;
        have = false;
        lastWasStall = false;
    }

    bool Accept(const float* view, int count, ULONGLONG nowMs,
                ULONGLONG stallMs, bool wantStep) {
        lastWasStall = false;
        if (!wantStep || !view || count <= 0)
            return false;

        const int n = (std::min)(count, 12);
        bool changed = !have || n != sigLen;
        for (int i = 0; !changed && i < n; ++i)
            changed = std::memcmp(&view[i], &sig[i], sizeof(float)) != 0;

        const bool stalled =
            have && nowMs >= lastAcceptMs && nowMs - lastAcceptMs >= stallMs;
        if (!changed && !stalled)
            return false;

        for (int i = 0; i < n; ++i)
            sig[i] = view[i];
        sigLen = n;
        have = true;
        lastAcceptMs = nowMs;
        lastWasStall = stalled && !changed;
        if (lastWasStall)
            ++stalls;
        else
            ++accepts;
        return true;
    }
};

struct TelekillController {
    bool active = false;
    bool wasActive = false;
    bool aimDriven = false;
    bool hasTeleported = false;
    bool killLatched = false;
    bool firing = false;
    bool hasSavedOrigin = false;
    bool toggled = false;
    bool keyPrev = false;
    float savedOrigin[3]{};
    uint32_t lockedId = 0;
    std::string targetName;
    float targetDistM = 0.0f;
    float orbitAngle = 0.0f;
    ULONGLONG lastTpMs = 0;
    ULONGLONG lastTickMs = 0;
    ULONGLONG noFallGraceUntilMs = 0;
    ULONGLONG lastRecenterMs = 0;
    // Teleport liveness watch. A healthy binding closes the offset within a
    // couple of ticks; one left pointing at a dead Character reports a healthy
    // gap forever and silently teleports into nothing.
    ULONGLONG tpWatchMs = 0;
    float tpBestGap = 1.0e9f;
    int consecutiveStalls = 0;
    TelekillAimSampleGate aimGate;

    void ReleaseFire() {
        if (!firing)
            return;
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &in, sizeof(INPUT));
        firing = false;
    }

    void HoldFire() {
        if (firing)
            return;
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        if (SendInput(1, &in, sizeof(INPUT)) == 1)
            firing = true;
    }
};

TelekillController g_telekill;
bool g_telekillBound = false;
HWND g_gameHwnd = nullptr;

inline bool IsBindKeyDown(int vk) {
    return vk > 0 && vk < 256 && ((GetAsyncKeyState(vk) & 0x8000) != 0);
}

inline void RecenterGameCursor() {
    if (!g_gameHwnd || !IsWindow(g_gameHwnd))
        return;
    RECT rc{};
    if (!GetClientRect(g_gameHwnd, &rc))
        return;
    POINT c{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
    if (!ClientToScreen(g_gameHwnd, &c))
        return;
    SetCursorPos(c.x, c.y);
}

void ResetTelekill(bool allowReturn = false, ULONGLONG nowMs = 0);
void ResetTelekillMatchBinding();
