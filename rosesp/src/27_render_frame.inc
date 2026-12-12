// ---------------------------------------------------------------------------
// RenderFrame - one draw pass
// ---------------------------------------------------------------------------

void RenderFrame(Overlay& ov, Settings& settings, const Camera& cam,
                 const EntityList& entities, int width, int height)
{
    if (!ov.imgui)
        return;
    if (!CreateTarget(ov, width, height))
        return;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImU32 boxCol = ToU32(settings.boxColor);
    const ImU32 skelCol = ToU32(settings.skeletonColor);
    const ImU32 friendCol = ToU32(settings.friendColor);
    const ImU32 textCol = ToU32(settings.textColor);
    const ImU32 localCol = ToU32(settings.localColor);

    // Reset per-frame skeleton match flags (g_frameSkeletons is already
    // refreshed before UpdateAimbot in the main loop).
    for (auto& fs : g_frameSkeletons)
        fs.matched = false;

    const int centreX = width / 2;
    const int centreY = height / 2;
    g_lastOnScreen = 0;
    g_lastSkelDrawn = 0;

    // Once a second is enough to keep the motion map from growing with every
    // player that leaves the match.
    {
        static ULONGLONG lastPrune = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - lastPrune > 1000) {
            lastPrune = now;
            MotionPrune();
        }
    }

    int friendCount = 0;

    // The fov circle belongs to the aimbot module and renders independently of
    // Enable ESP whenever both Enable Aimbot and FOV circle are on.
    if (settings.aimbot && settings.showFov && cam.valid) {
        const float effFovDeg = EffectiveAimFovDeg(cam, settings);
        const float fovPx = FovConeRadiusPx(cam, effFovDeg, height);
        const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
        dl->AddCircle(mid, fovPx + 1.0f, IM_COL32(16, 16, 16, 110), 128, 1.0f);
        dl->AddCircle(mid, fovPx, ToU32(settings.fovColor), 128, 1.6f);
    }

    // Ray-redirect FOV ring and locked target bone indicator.
    if (settings.silentAim && settings.silentAimDrawFov && cam.valid && !g_menuOpen) {
        const float sFovPx = FovConeRadiusPx(cam, EffectiveSilentFovDeg(cam, settings), height);
        const ImVec2 mid(static_cast<float>(centreX), static_cast<float>(centreY));
        const ImU32 ringCol = g_silentLockedValid
            ? (g_silentArmed ? IM_COL32(60, 240, 255, 220) : IM_COL32(80, 210, 255, 165))
            : IM_COL32(110, 175, 220, 115);
        dl->AddCircle(mid, sFovPx + 1.0f, IM_COL32(10, 14, 20, 110), 128, 1.0f);
        dl->AddCircle(mid, sFovPx, ringCol, 128, 1.4f);
        if (g_silentLockedValid) {
            ImVec2 lockPt{};
            if (WorldToScreenClipped(cam, g_silentLockedPos, width, height, lockPt)) {
                const ImU32 mkCol = g_silentArmed ? IM_COL32(255, 95, 120, 240)
                                                  : IM_COL32(70, 235, 255, 215);
                if (g_silentArmed)
                    dl->AddLine(mid, lockPt, IM_COL32(255, 95, 120, 140), 1.2f);
                const float r = 4.5f;
                dl->AddQuad(ImVec2(lockPt.x, lockPt.y - r),
                            ImVec2(lockPt.x + r, lockPt.y),
                            ImVec2(lockPt.x, lockPt.y + r),
                            ImVec2(lockPt.x - r, lockPt.y),
                            mkCol, 1.6f);
            }
        }
    }

    // All enemy/world/HUD/radar visual overlays are strictly gated behind the
    // master Enable ESP toggle (and Hold hotkey when espHoldMode is selected).
    const bool espRenderOn =
        settings.enabled && (!settings.espHoldMode || settings.espToggleKey == 0 || g_espHoldDown);
    if (espRenderOn) {

    // Where the local player is, if the list still carries him. Everything
    // inside the mount radius of that point is either him or the vehicle he is
    // sitting on, and neither deserves a box: one is under the camera and the
    // other is the same thing. This also covers the case where the local pick
    // landed on the vehicle instead of the player - the pair gets hidden
    // together instead of the player drawing a box on himself.
    float localAt[3] = { 0.0f, 0.0f, 0.0f };
    bool haveLocalAt = false;

    // Same pass, same entity: the Fast Drop meter reads the local player's own
    // air phase and measured descent, which are collected with everyone else's.
    int   localAirPhase = 0;
    float localFallRate = 0.0f;
    if (settings.localPlayerId) {
        for (const auto& e : entities.items) {
            if (e.id == settings.localPlayerId) {
                std::memcpy(localAt, e.pos, sizeof(localAt));
                haveLocalAt = true;
                localAirPhase = e.airPhase;
                localFallRate = e.fallRate;
                break;
            }
        }
    }

    // The entity under the camera is either the player or the vehicle he is
    // sitting on, and neither deserves a box. The local-player pick can land on
    // either one - on a bike it lands on the bike, because a bike is nearer the
    // eye and passes every character test - so instead of trusting the id, the
    // single nearest entity to the eye is hidden outright. That is always self.
    uint32_t selfNearest = 0;
    if (cam.valid) {
        // Only something inside two metres of the eye can be your own body.
        // The old rule hid whatever was nearest, which also hid the player you
        // are spectating - the camera sits behind him, not inside him.
        float best = 20.0f * 20.0f;
        for (const auto& e : entities.items) {
            const float dx = e.pos[0] - cam.eye[0];
            const float dy = e.pos[1] - cam.eye[1];
            const float dz = e.pos[2] - cam.eye[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < best) { best = d2; selfNearest = e.id; }
        }
    }

    const ImU32 visCol = ToU32(settings.visColor);
    const ImU32 occCol = ToU32(settings.occColor);
    const ImU32 downedCol = ToU32(settings.downedColor);
    const ImU32 botCol = ToU32(settings.botColor);
    const ImU32 headCol = ToU32(settings.headColor);
    const ImU32 laserCol = ToU32(settings.laserColor);
    const ImU32 vehCol = ToU32(settings.vehicleColor);
    const float alertCos = std::cos(settings.lookingAtYouDeg * 3.14159265358979f / 180.0f);

    int characters = 0;
    int nearbyEnemies = 0;
    int aimingAtMeCount = 0;
    float closestEnemyDist = 1.0e9f;
    const ULONGLONG frameNowMs = GetTickCount64();

    for (const auto& e : entities.items) {
        // Riders were resolved before this function ran - co-location for a real
        // seated body, and a synthetic body for a vehicle whose driver was never
        // replicated. Both are characters, and both are visible to the aim.
        const bool character = IsCharacter(e, settings.localPlayerId);
        const bool vehicle = e.isVehicle && settings.drawVehicles;
        if (character)
            ++characters;
        if (character && e.friendly)
            ++friendCount;

        // Default view is characters only. Until the classifier has promoted
        // at least one entity there is nothing to filter on, so draw everything
        // rather than nothing - a blank screen at match start looks exactly
        // like a broken overlay. Vehicles ride along on their own switch: they
        // are worth seeing, but they are not players and never count as one.
        if (settings.showAll) {
            if (!character && !vehicle) {
                if (g_characterCount > 0)
                    continue;

                // Nothing has been classified yet, so the overlay draws
                // candidates rather than nothing. A candidate has to be shaped
                // like a person, though - otherwise the first seconds of every
                // match paint a box on every signpost in the map.
                if (e.isVehicle || e.isProp || !IsCharacterHeight(e.bodyHeight))
                    continue;
            }
        } else if (e.id != settings.localPlayerId && !vehicle) {
            continue;
        }

        // The hard vehicle switch. This sits after the classification and
        // before every draw call, so a hidden vehicle leaves no box and no
        // label behind - it is simply not in the frame.
        if (settings.hideVehicles && e.isVehicle)
            continue;
        if (settings.maxDistance > 0 &&
            e.distance > static_cast<float>(settings.maxDistance))
            continue;

        const bool isLocal = (settings.localPlayerId && e.id == settings.localPlayerId) ||
                             e.isLocalAvatar;

        // Your own box sits under the camera and tells you nothing you cannot
        // already see. Off by default, one setting away when it is wanted.
        if (isLocal && !settings.drawSelf)
            continue;

        // Team, dead, spectator, drop-plane, and optional bot filters (shared
        // with aimbot so teammates / spectators never draw box, skeleton, name,
        // snapline, or offscreen arrow when team filter is active).
        if (!isLocal && !vehicle) {
            if ((settings.teamFilter && e.isTeammate) || e.isDead || e.isObserver || e.inPlane)
                continue;
            if (settings.skipBots && e.isBot)
                continue;
        }

        // The nearest-entity and mount-radius skips exist to hide the rig you
        // are sitting on, not the player standing on top of you. Applied to
        // characters they deleted the single most important box on the screen:
        // an enemy at two metres. Both now apply to non-characters only.
        if (!settings.drawSelf && !character && selfNearest && e.id == selfNearest)
            continue;
        if (!settings.drawSelf && !character && haveLocalAt) {
            const float px = e.pos[0] - localAt[0];
            const float py = e.pos[1] - localAt[1];
            const float pz = e.pos[2] - localAt[2];
            if (px * px + py * py + pz * pz < kMountRadius * kMountRadius)
                continue;
        }

        if (!espRenderOn)
            continue;

        const bool isEnemyChar = character && !vehicle && !isLocal && !e.friendly && !e.isTeammate;

        // Evaluate enemy aim ray + "Looking At You" cone before screen clipping
        // so off-screen flankers aiming at you still trigger alerts & red arrows.
        float rayOrig[3]{}, rayDir[3]{};
        const bool haveAimRay = isEnemyChar && !e.isDowned &&
            (settings.drawEnemyLaser || settings.lookingAtYouAlert) &&
            GetEntityAimRay(e, settings, rayOrig, rayDir);
        bool aimingAtMe = false;
        if (haveAimRay && settings.lookingAtYouAlert && cam.valid && e.distance <= 1500.0f) {
            const float tx = cam.eye[0] - rayOrig[0];
            const float ty = cam.eye[1] - rayOrig[1];
            const float tz = cam.eye[2] - rayOrig[2];
            const float tlen = std::sqrt(tx * tx + ty * ty + tz * tz);
            if (tlen > 2.0f) {
                const float dot = (rayDir[0] * tx + rayDir[1] * ty + rayDir[2] * tz) / tlen;
                if (dot >= alertCos)
                    aimingAtMe = true;
            }
        }

        // Accumulate Threat / Proximity HUD counts across all live enemies (360 deg).
        if (isEnemyChar && !e.isDowned) {
            if (e.distance < closestEnemyDist)
                closestEnemyDist = e.distance;
            if (e.distance <= settings.threatRadius)
                ++nearbyEnemies;
            if (aimingAtMe)
                ++aimingAtMeCount;
        }

        // Helper for 360-degree off-screen arrows when an enemy is behind the camera.
        auto drawBehindOffscreen = [&]() {
            if (!settings.showOffscreen || !character || isLocal || !cam.valid)
                return;
            const float vx = e.pos[0] - cam.eye[0];
            const float vy = e.pos[1] - cam.eye[1];
            const float vz = e.pos[2] - cam.eye[2];
            float rx = vx * cam.basis[0] + vy * cam.basis[1] + vz * cam.basis[2];
            float ry = vx * cam.basis[3] + vy * cam.basis[4] + vz * cam.basis[5];
            if (std::fabs(rx) < 0.05f && std::fabs(ry) < 0.05f)
                ry = -1.0f;
            DrawOffscreenArrow(dl, static_cast<float>(width), static_cast<float>(height),
                               static_cast<float>(centreX) + rx * 1000.0f,
                               static_cast<float>(centreY) - ry * 1000.0f,
                               ToU32(settings.offscreenColor),
                               e.distance * 0.1f, settings.offscreenShowDist, aimingAtMe);
        };

        const float rawH = (e.bodyHeight > 0.0f) ? e.bodyHeight : settings.boxHeight;
        const bool isCrouched = character && !vehicle && !e.riding && !e.parachuting &&
                                rawH > 4.0f && rawH < 17.0f;

        // Visual-only DWM compositor latency compensation (~1 display frame)
        // strictly gated to high-speed movement (vehicles / fast diving > 55 u/s)
        // so standing and walking players have zero overshoot while fast vehicles
        // stay centered in their box & skeleton on screen.
        float visShift[3] = { 0.0f, 0.0f, 0.0f };
        {
            auto moIt = g_motion.find(e.id);
            if ((moIt == g_motion.end() || moIt->second.speed < 20.0f)
                && e.riding
                && e.vehicleEntId != 0)
                moIt = g_motion.find(e.vehicleEntId);
            if (moIt != g_motion.end()) {
                const MotionState& ms = moIt->second;
                const float hSpeed = std::hypot(ms.vel[0], ms.vel[2]);
                if (std::isfinite(hSpeed) && hSpeed > 55.0f && hSpeed < 700.0f) {
                    const bool liveBacked = e.poseFromRig || e.hasWorldMatrix;
                    const float leadSec = liveBacked ? 0.011f : 0.022f;
                    const float maxShift = liveBacked ? 5.5f : 11.0f;
                    float sx = ms.vel[0] * leadSec;
                    float sz = ms.vel[2] * leadSec;
                    const float mag = std::hypot(sx, sz);
                    if (mag > maxShift && mag > 1e-4f) {
                        const float sc = maxShift / mag;
                        sx *= sc;
                        sz *= sc;
                    }
                    visShift[0] = sx;
                    visShift[2] = sz;
                }
            }
        }
        const bool hasVisShift = (visShift[0] != 0.0f || visShift[2] != 0.0f);

        // Compute sub-pixel 2D bounding box directly from live bone/root coordinates.
        float fx0 = 0.0f, fx1 = 0.0f, fy0 = 0.0f, fy1 = 0.0f;
        bool haveBox = false;
        if (!vehicle && e.hasPose) {
            float minX = 1.0e9f, maxX = -1.0e9f;
            float minY = 1.0e9f, maxY = -1.0e9f;
            int validPts = 0;
            bool headOk = false;
            bool lowerOk = false;
            const float lowerYRef = e.pose.hasHead ? (e.pose.headPos[1] - 2.0f) : 1.0e9f;

            auto accumPoint = [&](const float w[3], bool isHeadPt, bool isLowerPt) {
                const float ws[3] = { w[0] + visShift[0], w[1] + visShift[1], w[2] + visShift[2] };
                const ScreenPoint sp = WorldToScreen(cam, ws);
                if (sp.behind)
                    return;
                const float px = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
                const float py = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
                if (!std::isfinite(px) || !std::isfinite(py))
                    return;
                if (px < minX) minX = px;
                if (px > maxX) maxX = px;
                if (py < minY) minY = py;
                if (py > maxY) maxY = py;
                ++validPts;
                if (isHeadPt)  headOk = true;
                if (isLowerPt || (e.pose.hasHead && w[1] < lowerYRef))
                    lowerOk = true;
            };

            if (e.pose.hasHead)    accumPoint(e.pose.headPos, true, false);
            if (e.pose.hasHeadTop) accumPoint(e.pose.headTop, true, false);
            if (e.pose.hasPelvis)  accumPoint(e.pose.pelvisPos, false, true);
            if (e.pose.hasFootL)   accumPoint(e.pose.footLPos, false, true);
            if (e.pose.hasFootR)   accumPoint(e.pose.footRPos, false, true);
            for (int si = 0; si < e.pose.segmentCount; ++si) {
                accumPoint(e.pose.segments[si].a, false, false);
                accumPoint(e.pose.segments[si].b, false, false);
            }

            if (headOk && lowerOk && validPts >= 4) {
                const float bh = maxY - minY;
                if (bh >= 2.0f && bh <= static_cast<float>(height) * 3.0f) {
                    const float padX = (std::max)(3.0f, bh * 0.08f);
                    const float padY = (std::max)(2.0f, bh * 0.03f);
                    fx0 = minX - padX;
                    fx1 = maxX + padX;
                    fy0 = minY - padY;
                    fy1 = maxY + padY;
                    haveBox = true;
                }
            }
        } else {
            const float bodyH = EffectiveBodyHeight(e, settings);
            const float pp[3] =
                { e.pos[0] + visShift[0], e.pos[1] + visShift[1], e.pos[2] + visShift[2] };
            const float baseY = pp[1] + bodyH * kOriginFraction + settings.boxOffset;
            const float base[3] = { pp[0], baseY, pp[2] };
            ScreenPoint feet = WorldToScreen(cam, base);
            if (!feet.behind) {
                const float head[3] = { pp[0], baseY + bodyH, pp[2] };
                ScreenPoint top = WorldToScreen(cam, head);
                if (!top.behind) {
                    const float sx = (feet.x * 0.5f + 0.5f) * static_cast<float>(width);
                    const float sy = (0.5f - feet.y * 0.5f) * static_cast<float>(height);
                    const float ty = (0.5f - top.y * 0.5f) * static_cast<float>(height);

                    const float boxHeightPx = sy - ty;
                    if (boxHeightPx >= 2.0f && boxHeightPx <= static_cast<float>(height) * 3.0f) {
                        const float halfWidth = boxHeightPx * (isCrouched ? 0.30f : 0.22f);
                        fx0 = sx - halfWidth;
                        fx1 = sx + halfWidth;
                        fy0 = ty;
                        fy1 = sy;
                        haveBox = true;
                    }
                }
            }
        }

        if (!haveBox) {
            drawBehindOffscreen();
            continue;
        }

        if (fx1 < 0.0f || fx0 > static_cast<float>(width) ||
            fy1 < 0.0f || fy0 > static_cast<float>(height)) {
            if (settings.showOffscreen && character && !isLocal)
                DrawOffscreenArrow(dl, static_cast<float>(width),
                                   static_cast<float>(height),
                                   (fx0 + fx1) * 0.5f,
                                   (fy0 + fy1) * 0.5f,
                                   ToU32(settings.offscreenColor),
                                   e.distance * 0.1f, settings.offscreenShowDist, aimingAtMe);
            continue;
        }

        // Smooth only box width/height around the live un-lagged center so
        // camera pans have zero delay while limb bone micro-jitter never strobes.
        if (!vehicle && character) {
            const float boxW = (std::max)(2.0f, fx1 - fx0);
            const float boxH = (std::max)(2.0f, fy1 - fy0);
            const float cx = (fx0 + fx1) * 0.5f;
            const float cy = (fy0 + fy1) * 0.5f;
            const double curSec = NowSeconds();
            BoxDimEntry& bd = g_boxDimCache[e.id];
            if (!bd.valid || frameNowMs - bd.lastSeenMs > 250 ||
                std::fabs(boxW - bd.w) > boxW * 0.40f ||
                std::fabs(boxH - bd.h) > boxH * 0.40f) {
                bd.w = boxW;
                bd.h = boxH;
                bd.valid = true;
            } else {
                const float dtDim = (std::max)(0.001f,
                                               (std::min)(0.05f, static_cast<float>(curSec - bd.lastSec)));
                const float alpha = 1.0f - std::pow(1.0f - 0.52f, dtDim * 60.0f);
                bd.w += (boxW - bd.w) * alpha;
                bd.h += (boxH - bd.h) * alpha;
            }
            bd.lastSeenMs = frameNowMs;
            bd.lastSec = curSec;
            fx0 = cx - bd.w * 0.5f;
            fx1 = cx + bd.w * 0.5f;
            fy0 = cy - bd.h * 0.5f;
            fy1 = cy + bd.h * 0.5f;
        }

        ++g_lastOnScreen;

        // Distance-based dynamic fade & clutter gates.
        float fade = 1.0f;
        if (settings.dynamicEspFade && !isLocal && e.distance > settings.fadeStartDist) {
            // The fade curve needs a finite span. When the range limit is 0
            // (unlimited) there is no cap to fade towards, so the curve is
            // stretched to the slider's own ceiling instead - otherwise a span
            // of 100 u would take every distant target down to 45% alpha the
            // moment the range limit was lifted.
            const float fadeCeil = (settings.maxDistance > 0)
                                 ? static_cast<float>(settings.maxDistance)
                                 : 10000.0f;
            const float span = (std::max)(100.0f, fadeCeil - settings.fadeStartDist);
            const float t = (std::max)(0.0f,
                                       (std::min)(1.0f, (e.distance - settings.fadeStartDist) / span));
            fade = 1.0f - 0.55f * t;
        }
        const bool allowSkelDist = !settings.dynamicEspFade ||
                                   e.distance <= static_cast<float>(settings.skeletonMaxDist);
        const bool allowDetailDist = !settings.dynamicEspFade ||
                                     e.distance <= static_cast<float>(settings.detailMaxDist);

        // Resolve unified entity color (priority: local > friend > vehicle >
        // aiming > downed > squad > vis/occ > bot > default).
        const bool isVis = isEnemyChar && IsEntityRigVisible(e);
        ImU32 baseCol = boxCol;
        if (isLocal)
            baseCol = localCol;
        else if (e.friendly || e.isTeammate)
            baseCol = friendCol;
        else if (vehicle)
            baseCol = vehCol;
        else if (aimingAtMe)
            baseCol = IM_COL32(255, 58, 58, 255);
        else if (e.isDowned)
            baseCol = downedCol;
        else if (settings.teamColorMode && e.teamId > 0)
            baseCol = TeamIdColor(e.teamId);
        else if (settings.visColorSplit)
            baseCol = isVis ? visCol : occCol;
        else if (e.isBot)
            baseCol = botCol;

        const ImU32 colour = ScaleColLuma(baseCol, aimingAtMe ? 1.0f : fade);

        // 1. Skeleton (uses live streamed rig when available; falls back to a
        // stance/gait 3D skeleton only for un-streamed ON-FOOT characters, never
        // for vehicles or seated synthetic placeholders).
        LiveSkeletonPose fallbackSkelPose;
        bool haveFallbackSkel = false;
        const bool canDrawSkeleton =
            settings.drawSkeleton && allowSkelDist && (character || g_characterCount == 0) &&
            !vehicle && !e.isVehicle && !e.isProp && !e.synthetic &&
            (!e.riding || (e.hasPose && e.poseFromRig));
        if (canDrawSkeleton) {
            ImU32 boneBase = skelCol;
            if (isLocal)
                boneBase = localCol;
            else if (e.friendly || e.isTeammate)
                boneBase = friendCol;
            else if (e.isDowned)
                boneBase = downedCol;
            else if (settings.visColorSplit)
                boneBase = isVis ? visCol : occCol;

            // Keep distant skeleton lines legible instead of dimming into terrain.
            const float skelFade = (std::max)(0.78f, fade);
            const float skelThick = (std::max)(1.25f, settings.skeletonThickness);
            const ImU32 boneDrawCol = ScaleColLuma(boneBase, skelFade);

            if (e.hasPose) {
                if (hasVisShift) {
                    LiveSkeletonPose shifted = e.pose;
                    auto addShift = [&](float p[3]) {
                        p[0] += visShift[0];
                        p[1] += visShift[1];
                        p[2] += visShift[2];
                    };
                    if (shifted.hasHead)         addShift(shifted.headPos);
                    if (shifted.hasHeadTop)      addShift(shifted.headTop);
                    if (shifted.hasPelvis)       addShift(shifted.pelvisPos);
                    if (shifted.hasFootL)        addShift(shifted.footLPos);
                    if (shifted.hasFootR)        addShift(shifted.footRPos);
                    if (shifted.hasWristR)       addShift(shifted.wristR);
                    if (shifted.hasWeaponGrip)   addShift(shifted.weaponGrip);
                    if (shifted.hasWeaponMuzzle) addShift(shifted.weaponMuzzle);
                    for (int si = 0; si < shifted.segmentCount; ++si) {
                        addShift(shifted.segments[si].a);
                        addShift(shifted.segments[si].b);
                    }
                    DrawEntitySkeleton(dl, cam, shifted, boneDrawCol, skelThick, width, height);
                } else {
                    DrawEntitySkeleton(dl, cam, e.pose, boneDrawCol, skelThick, width, height);
                }
            } else {
                const float bodyH = EffectiveBodyHeight(e, settings);
                BuildDistantFallbackSkeleton(e, bodyH, settings.boxOffset, visShift,
                                             fallbackSkelPose);
                haveFallbackSkel = true;
                DrawEntitySkeleton(dl, cam, fallbackSkelPose, boneDrawCol, skelThick, width, height);
            }
            ++g_lastSkelDrawn;
        }

        // 2. Box Styles: Full / Corner / 3D Oriented (+ dark outline + optional inner accent).
        if (settings.drawBox) {
            const float boxThick = aimingAtMe ? 2.1f : 1.5f;
            bool drew3D = false;
            if (settings.boxStyle == 2 && !vehicle) {
                drew3D = DrawOriented3DBox(dl, cam, e, settings, width, height,
                                           colour, boxThick, settings.boxOutline,
                                           hasVisShift ? visShift : nullptr);
            }
            if (!drew3D) {
                if (settings.boxStyle == 1) {
                    DrawCornerBox(dl, fx0, fy0, fx1, fy1, colour, boxThick, settings.boxOutline);
                } else {
                    if (settings.boxOutline) {
                        dl->AddRect(ImVec2(fx0 - 1.0f, fy0 - 1.0f), ImVec2(fx1 + 1.0f, fy1 + 1.0f),
                                    IM_COL32(16, 16, 16, 255), 0.0f, 0, boxThick + 1.5f);
                    }
                    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy1), colour, 0.0f, 0, boxThick);
                }
                if (settings.boxAccent && (fx1 - fx0) > 10.0f && (fy1 - fy0) > 14.0f) {
                    const ImU32 innerCol = ScaleColLuma(colour, 0.65f);
                    dl->AddRect(ImVec2(fx0 + 2.0f, fy0 + 2.0f), ImVec2(fx1 - 2.0f, fy1 - 2.0f),
                                innerCol, 0.0f, 0, 1.0f);
                }
            }
        }

        // 3. Head Dot / Distance-Scaled Hitbox Circle.
        if (settings.drawHeadDot && allowDetailDist && character && !vehicle && !isLocal) {
            float headW[3]{}, topW[3]{};
            bool haveHeadDot = false, haveHeadTopDot = false;
            if (e.hasPose && e.pose.hasHead) {
                headW[0] = e.pose.headPos[0] + visShift[0];
                headW[1] = e.pose.headPos[1] + visShift[1];
                headW[2] = e.pose.headPos[2] + visShift[2];
                haveHeadDot = true;
                if (e.pose.hasHeadTop) {
                    topW[0] = e.pose.headTop[0] + visShift[0];
                    topW[1] = e.pose.headTop[1] + visShift[1];
                    topW[2] = e.pose.headTop[2] + visShift[2];
                    haveHeadTopDot = true;
                }
            } else if (haveFallbackSkel && fallbackSkelPose.hasHead) {
                std::memcpy(headW, fallbackSkelPose.headPos, sizeof(headW));
                haveHeadDot = true;
                if (fallbackSkelPose.hasHeadTop) {
                    std::memcpy(topW, fallbackSkelPose.headTop, sizeof(topW));
                    haveHeadTopDot = true;
                }
            } else {
                const float bodyH = EffectiveBodyHeight(e, settings);
                const float baseY =
                    e.pos[1] + bodyH * kOriginFraction + settings.boxOffset + visShift[1];
                headW[0] = e.pos[0] + visShift[0];
                headW[1] = baseY + bodyH * 0.92f;
                headW[2] = e.pos[2] + visShift[2];
                haveHeadDot = true;
            }
            ImVec2 headPx;
            if (haveHeadDot && WorldToScreenClipped(cam, headW, width, height, headPx)) {
                float headRad = (std::max)(2.5f, (std::min)(18.0f, (fy1 - fy0) * 0.085f));
                if (haveHeadTopDot) {
                    ImVec2 topPx;
                    if (WorldToScreenClipped(cam, topW, width, height, topPx)) {
                        const float dx = headPx.x - topPx.x;
                        const float dy = headPx.y - topPx.y;
                        const float d = std::sqrt(dx * dx + dy * dy);
                        if (d >= 1.5f && d <= 40.0f)
                            headRad = (std::max)(2.5f, (std::min)(22.0f, d * 0.92f));
                    }
                }
                const ImU32 hc = ScaleColLuma(headCol, fade);
                dl->AddCircle(headPx, headRad + 1.0f, IM_COL32(16, 16, 16, 255), 20, 1.5f);
                dl->AddCircle(headPx, headRad, hc, 20, 1.3f);
                dl->AddCircleFilled(headPx, 1.8f, hc, 12);
            }
        }

        // 4. Enemy Barrel / Aim Laser (projected world ray).
        if (settings.drawEnemyLaser && allowDetailDist && haveAimRay) {
            const float tipW[3] = {
                rayOrig[0] + rayDir[0] * settings.laserLength,
                rayOrig[1] + rayDir[1] * settings.laserLength,
                rayOrig[2] + rayDir[2] * settings.laserLength
            };
            ImVec2 p0, p1;
            if (WorldToScreenClipped(cam, rayOrig, width, height, p0) &&
                WorldToScreenClipped(cam, tipW, width, height, p1)) {
                const ImU32 lc = aimingAtMe
                    ? IM_COL32(255, 50, 50, 255)
                    : ScaleColLuma(laserCol, fade);
                dl->AddLine(p0, p1, IM_COL32(16, 16, 16, 255), aimingAtMe ? 3.2f : 2.4f);
                dl->AddLine(p0, p1, lc, aimingAtMe ? 1.8f : 1.2f);
                dl->AddCircleFilled(p1, aimingAtMe ? 3.0f : 2.2f, lc, 10);
            }
        }

        // 5. Armor & Live HP Bar (live shieldHp/inferred maxShield on armored
        //    enemies; live HP on self/teammates/downed/damaged).
        float bottomBarExtent = 0.0f;
        if (settings.drawHealthBar
            && (character || g_characterCount == 0)
            && !vehicle
            && !e.isProp) {
            DrawHealthAndShieldBar(
                dl, fx0, fy0, fx1, fy1, e, isLocal, settings.healthBarPos,
                settings.drawHealthText && allowDetailDist, fade, &bottomBarExtent);
        }

        // 6. Snaplines from bottom center to foot of box.
        if (settings.showSnaplines && (character || g_characterCount == 0) &&
            !vehicle && !e.isProp && !isLocal)
            dl->AddLine(ImVec2(static_cast<float>(width) * 0.5f,
                               static_cast<float>(height)),
                        ImVec2((fx0 + fx1) * 0.5f, fy1),
                        ScaleColLuma(aimingAtMe ? IM_COL32(255, 58, 58, 255)
                                                : ToU32(settings.snaplineColor), fade),
                        aimingAtMe ? 1.8f : 1.25f);

        // 7. Labels, Names, and State/Role Badges (DOWN, BOT, T#, AIMING, PARA, VEH).
        const float centerX = (fx0 + fx1) * 0.5f;
        if (settings.drawLabel || (settings.drawNames && !vehicle && !e.name.empty()) ||
            (settings.drawBadges && allowDetailDist && character && !vehicle) ||
            (settings.airTags && !vehicle && !isLocal && (e.parachuting || e.inPlane))) {
            const ImU32 labelCol = ScaleColLuma(
                isLocal ? localCol : ((e.friendly
                    || e.isTeammate) ? friendCol : (vehicle ? vehCol : textCol)),
                fade);
            const bool showPlayerName = settings.drawNames && !vehicle && !e.name.empty();

            // Anchor name & distance directly on top of this entity's box (single
            // compact line, never stacked upward into the sky in crowded lobbies).
            char header[160]{};
            const char* stance = isCrouched ? " crouch" : "";
            const char* riderTag =
                (!settings.drawBadges && character && !vehicle && e.riding) ? " veh"
              : (!settings.drawBadges && character && !vehicle && e.parachuting) ? " para"
              : "";
            const char* mate =
                (!settings.drawBadges && (e.friendly || e.isTeammate)) ? " mate" : "";

            if (vehicle && settings.drawLabel) {
                if (!e.model.empty())
                    std::snprintf(header, sizeof(header), "%s [%.0fm]",
                                  e.model.c_str(), e.distance * 0.1f);
                else
                    std::snprintf(header, sizeof(header), "%u [%.0fm]",
                                  e.id, e.distance * 0.1f);
            } else if (showPlayerName && settings.drawLabel) {
                std::snprintf(header, sizeof(header), "%s [%.0fm]%s%s%s",
                              e.name.c_str(), e.distance * 0.1f, stance, riderTag, mate);
            } else if (showPlayerName) {
                std::snprintf(header, sizeof(header), "%s", e.name.c_str());
            } else if (settings.drawLabel) {
                std::snprintf(header, sizeof(header), "%.0fm%s%s%s",
                              e.distance * 0.1f, stance, riderTag, mate);
            }

            if (header[0] != '\0') {
                const ImVec2 hSz = ImGui::CalcTextSize(header);
                const float textY = (std::max)(2.0f, fy0 - hSz.y - 3.0f);
                DrawOutlinedText(dl, ImVec2(centerX - hSz.x * 0.5f, textY), labelCol, header);
            }

            // Standard badges need State badges on and the detail distance.
            // The airborne tags need neither - they are their own switch, so a
            // user who never turned badges on still gets PLANE / DIVE / CHUTE.
            const bool showStdBadges = settings.drawBadges && allowDetailDist &&
                                       character && !vehicle && !isLocal;
            const bool showAirBadges = settings.airTags && !vehicle && !isLocal &&
                                       (e.parachuting || e.inPlane);
            if (showStdBadges || showAirBadges) {
                struct BadgeItem { char text[20]; ImU32 col; };
                BadgeItem badges[7]{};
                int badgeCount = 0;
                auto pushBadge = [&](const char* txt, ImU32 c) {
                    if (badgeCount >= 7) return;
                    std::snprintf(badges[badgeCount].text, sizeof(badges[badgeCount].text), "%s",
                                  txt);
                    badges[badgeCount].col = c;
                    ++badgeCount;
                };

                if (showStdBadges) {
                    if (aimingAtMe)
                        pushBadge("AIMING", IM_COL32(255, 70, 70, 255));
                    if (e.isDowned)
                        pushBadge("DOWN", downedCol);
                    if (e.isHealing)
                        pushBadge("HEAL", IM_COL32(75, 235, 130, 255));
                    if (e.friendly || e.isTeammate)
                        pushBadge("MATE", friendCol);
                    if (e.isBot)
                        pushBadge("BOT", botCol);
                    if (e.teamId > 0 && !e.friendly && !e.isTeammate) {
                        char tb[16]{};
                        std::snprintf(tb, sizeof(tb), "T%d", e.teamId);
                        pushBadge(tb, TeamIdColor(e.teamId));
                    }
                }
                if (showAirBadges) {
                    // Named from the dict key each phase comes from - fallPhase
                    // is FALL, glidePhase / dtsParaglidingInUse is GLIDE - not
                    // from an inference about the game's own state machine. The
                    // first live run showed fallPhase covering a slow canopy
                    // descent as well as a fast one, so calling it DIVE would
                    // have been a claim the data does not support.
                    const char* phase = e.airPhase == 1 ? "PLANE"
                                      : e.airPhase == 2 ? "FALL"
                                      : "GLIDE";
                    pushBadge(phase, IM_COL32(95, 200, 255, 255));
                    const float mps = e.fallRate * 0.1f;
                    if (e.airPhase != 1 && mps >= settings.airMinFall && mps > 0.05f) {
                        char fb[20]{};
                        std::snprintf(fb, sizeof(fb), "%.1f m/s", mps);
                        pushBadge(fb, IM_COL32(165, 222, 255, 255));
                    }
                } else if (showStdBadges && e.parachuting) {
                    pushBadge("PARA", IM_COL32(95, 200, 255, 255));
                } else if (showStdBadges && e.riding) {
                    pushBadge("VEH", vehCol);
                }

                if (badgeCount > 0) {
                    float totalW = 0.0f;
                    for (int bi = 0; bi < badgeCount; ++bi) {
                        totalW += ImGui::CalcTextSize(badges[bi].text).x + 8.0f;
                        if (bi > 0) totalW += 3.0f;
                    }
                    float bx = centerX - totalW * 0.5f;
                    const float by = (bottomBarExtent > 0.0f)
                        ? (fy1 + bottomBarExtent + 2.0f)
                        : (fy1 + 3.0f);
                    for (int bi = 0; bi < badgeCount; ++bi) {
                        float bw = 0.0f;
                        DrawBadgePill(dl, bx, by, badges[bi].text,
                                      ScaleColLuma(badges[bi].col, aimingAtMe ? 1.0f : fade), bw);
                        bx += bw + 3.0f;
                    }
                }
            }
        }
    }

    // Top-center Threat / Proximity HUD banner (only shown when enemies are
    // nearby or aiming at you).
    if (settings.showThreatHud && cam.valid &&
        (nearbyEnemies > 0 || aimingAtMeCount > 0)) {
        char banner[160]{};
        const float closeM = (closestEnemyDist < 1.0e8f) ? (closestEnemyDist * 0.1f) : 0.0f;
        const float radM = settings.threatRadius * 0.1f;
        if (aimingAtMeCount > 0 && nearbyEnemies > 0) {
            std::snprintf(banner, sizeof(banner),
                          "%d %s <%.0fm  |  CLOSEST %.0fm  |  %d AIMING AT YOU",
                          nearbyEnemies, nearbyEnemies == 1 ? "ENEMY" : "ENEMIES",
                          radM, closeM, aimingAtMeCount);
        } else if (aimingAtMeCount > 0) {
            std::snprintf(banner, sizeof(banner),
                          "WARNING: %d %s AIMING AT YOU  |  CLOSEST %.0fm",
                          aimingAtMeCount, aimingAtMeCount == 1 ? "ENEMY" : "ENEMIES", closeM);
        } else {
            std::snprintf(banner, sizeof(banner),
                          "%d %s <%.0fm  |  CLOSEST %.0fm",
                          nearbyEnemies, nearbyEnemies == 1 ? "ENEMY" : "ENEMIES",
                          radM, closeM);
        }

        const ImVec2 bsz = ImGui::CalcTextSize(banner);
        const float padX = 12.0f, padY = 5.0f;
        const ImVec2 bMin(static_cast<float>(centreX) - bsz.x * 0.5f - padX, 46.0f);
        const ImVec2 bMax(static_cast<float>(centreX) + bsz.x * 0.5f + padX,
                          46.0f + bsz.y + padY * 2.0f);
        const ImU32 accentCol = (aimingAtMeCount > 0)
            ? IM_COL32(255, 58, 76, 255)
            : ((closeM > 0.0f && closeM <= 25.0f) ? IM_COL32(255, 168, 52, 255)
                                                  : IM_COL32(239, 35, 60, 255));
        dl->AddRectFilled(bMin, bMax, IM_COL32(16, 11, 14, 255), 6.0f);
        dl->AddRect(bMin, bMax, accentCol, 6.0f, 0, 1.3f);
        dl->AddText(ImVec2(bMin.x + padX, bMin.y + padY),
                    aimingAtMeCount > 0 ? IM_COL32(255, 105, 118, 255) : IM_COL32(248, 242, 244, 255),
                    banner);
    }

    // Fast Drop meter. Your own descent, measured the same way the tags are and
    // drawn only while the toggle is on. It is a readout, not an assist: this
    // engine gives the client no writable descent, gravity or move-speed field,
    // so there is nothing here that could honestly change how fast you land.
    if (FeatureAllowed(kFeatFastDrop) && settings.fastDropMeter && haveLocalAt) {
        const int effHudPhase = EffectiveFastDropAirPhase(localAirPhase);
        const char* phase = effHudPhase == 1 ? "DROP PLANE"
                          : effHudPhase == 2 ? "FALLING"
                          : effHudPhase == 3 ? "GLIDING"
                          : "ON GROUND";
        const ImU32 accent = effHudPhase == 0 ? IM_COL32(140, 148, 145, 255)
                           : effHudPhase == 1 ? IM_COL32(120, 180, 255, 255)
                           : effHudPhase == 2 ? IM_COL32(255, 168, 52, 255)
                           : IM_COL32(95, 200, 255, 255);

        char fd[96]{};
        if (effHudPhase == 0)
            std::snprintf(fd, sizeof(fd), "FAST DROP   %s", phase);
        else
            std::snprintf(fd, sizeof(fd), "FAST DROP   %s   %.1f m/s",
                          phase, localFallRate * 0.1f);

        const ImVec2 fsz = ImGui::CalcTextSize(fd);
        const float barW = 132.0f;
        const float boxW = (std::max)(fsz.x, barW) + 24.0f;
        const ImVec2 fMin(static_cast<float>(centreX) - boxW * 0.5f,
                          static_cast<float>(height) - 132.0f);
        const ImVec2 fMax(fMin.x + boxW, fMin.y + fsz.y + 18.0f);
        dl->AddRectFilled(fMin, fMax, IM_COL32(16, 11, 14, 235), 6.0f);
        dl->AddRectFilled(fMin, ImVec2(fMin.x + 3.0f, fMax.y), accent, 2.0f);
        dl->AddRect(fMin, fMax, IM_COL32(239, 35, 60, 110), 6.0f);
        dl->AddText(ImVec2(fMin.x + 12.0f, fMin.y + 5.0f), accent, fd);

        // Bar is the descent rate against 60 m/s, which is beyond anything this
        // game produces, so the bar reads full only if the sample is broken.
        float frac = localFallRate * 0.1f / 60.0f;
        frac = (std::max)(0.0f, (std::min)(1.0f, frac));
        const ImVec2 bMin(fMin.x + 12.0f, fMax.y - 8.0f);
        dl->AddRectFilled(bMin, ImVec2(bMin.x + barW, bMin.y + 3.0f),
                          IM_COL32(52, 40, 44, 255), 1.0f);
        if (frac > 0.0f)
            dl->AddRectFilled(bMin, ImVec2(bMin.x + barW * frac, bMin.y + 3.0f),
                              accent, 1.0f);
    }

    // The radar is drawn after the boxes so it sits on top, and before the menu
    // so the menu can cover it. Top-left, because the game's own scoreboard and
    // compass live along the top edge and the bottom-left corner is the minimap.
    DrawRadar(dl, settings, cam, entities, localAt, haveLocalAt, width, height);

    // Bottom-left, not top-left: the game draws its own scoreboard and compass
    // along the top edge and the two HUDs fight for the same pixels.
    if (settings.showHud) {
        char hud[192];
        std::snprintf(hud, sizeof(hud),
                      "AEGIS ESP   |   %d chars / %zu ents   |   FOV %.0f   |   [%s]",
                      characters, entities.items.size(),
                      2.0f * std::atan(1.0f / cam.proj[5]) * 57.29578f,
                      KeyName(settings.menuKey));
        const ImVec2 hsz = ImGui::CalcTextSize(hud);
        const ImVec2 hMin(10.0f, static_cast<float>(height) - hsz.y - 18.0f);
        const ImVec2 hMax(hMin.x + hsz.x + 22.0f, hMin.y + hsz.y + 10.0f);
        dl->AddRectFilled(hMin, hMax, IM_COL32(16, 11, 14, 255), 5.0f);
        dl->AddRectFilled(hMin, ImVec2(hMin.x + 3.0f, hMax.y), IM_COL32(239, 35, 60, 255), 2.0f);
        dl->AddRect(hMin, hMax, IM_COL32(239, 35, 60, 110), 5.0f);
        dl->AddText(ImVec2(hMin.x + 12.0f, hMin.y + 5.0f), textCol, hud);
    }

    if (!cam.valid)
        dl->AddText(ImVec2(static_cast<float>(centreX) - 60.0f, static_cast<float>(centreY)),
                    IM_COL32(255, 80, 80, 255), "camera unresolved");

    } else if (g_menuOpen) {
        for (const auto& e : entities.items) {
            if (IsCharacter(e, settings.localPlayerId) && e.friendly)
                ++friendCount;
        }
    } // end if (settings.enabled)

    // -----------------------------------------------------------------------
    // Aegis Watermark (independent of ESP master; toggled in Settings)
    // -----------------------------------------------------------------------
    float watermarkBottomY = 0.0f;
    if (settings.showWatermark) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char clockBuf[16]{};
        std::snprintf(clockBuf, sizeof(clockBuf), "%02u:%02u:%02u", st.wHour, st.wMinute,
                      st.wSecond);

        char tags[96]{};
        auto appendTag = [&](const char* tag) {
            if (tags[0] != '\0')
                std::strncat(tags, " ", sizeof(tags) - std::strlen(tags) - 1);
            std::strncat(tags, tag, sizeof(tags) - std::strlen(tags) - 1);
        };
        if (aegis_guard::IsVipPlan())  appendTag("VIP");
        if (settings.aimbot)           appendTag("AIM");
        if (settings.silentAim)        appendTag("SILENT");
        if (aegis_guard::IsVipPlan() && settings.telekillEnabled) appendTag("TK");
        if (settings.enabled)          appendTag("ESP");
        if (FeatureAllowed(kFeatFastDrop) && settings.fastDropArmed) appendTag("DROP");
        if (settings.fastSpeedEnabled) appendTag("HEALER");

        watermarkBottomY = nl::DrawAegisWatermark(
            ImGui::GetBackgroundDrawList(), width, ROSESP_VERSION_STR,
            ImGui::GetIO().Framerate, clockBuf, tags);
    }

    // -----------------------------------------------------------------------
    // Menu
    // -----------------------------------------------------------------------
    static bool s_wasMenuOpen = false;
    if (!g_menuOpen) {
        s_wasMenuOpen = false;
        nl::g_state.openAnim = 0.0f;
    }
    if (g_menuOpen) {
        if (!s_wasMenuOpen) {
            s_wasMenuOpen = true;
            nl::g_state.openAnim = 0.0f;
            nl::g_state.anim = 0.0f;
            nl::g_state.tabRailPrimed = false;
            nl::g_state.subRailPrimed = false;
        }

        // A capture is copied at the end of this frame, before the open
        // animation has had a second frame to run. Snap it fully open so the
        // file gets the finished menu instead of a ghost of the fade-in.
        if (g_screenshotForcedMenu) {
            nl::g_state.openAnim = 1.0f;
            nl::g_state.anim = 1.0f;
        }
        nl::g_state.openAnim = nl::SmoothLerp(nl::g_state.openAnim, 1.0f, 0.14f);
        const float openEase = nl::EaseOutCubic(nl::g_state.openAnim);

        static ULONGLONG s_savedFlashUntilMs = 0;
        const ULONGLONG menuNowMs = GetTickCount64();

        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, (std::max)(0.12f, openEase));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(860.0f, 614.0f), ImGuiCond_Always);
        ImGui::Begin("AEGIS ESP", &g_menuOpen,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground);
        {
            ImGuiWindow* win = ImGui::GetCurrentWindow();
            ImDrawList* wdl = win->DrawList;
            const ImVec2 pos = win->Pos;
            const ImVec2 size = win->Size;

            nl::g_state.anim = nl::SmoothLerp(nl::g_state.anim, 1.0f, 0.11f);
            const float tabEase = nl::EaseOutCubic(nl::g_state.anim);

            char fpsBuf[96]{};
            std::snprintf(fpsBuf, sizeof(fpsBuf), "%s | %.0f fps",
                          g_attachStatus,
                          static_cast<double>(ImGui::GetIO().Framerate));
            const auto& ident = Identity();
            nl::DrawWindowShell(wdl, pos, size, "AEGIS ESP", "", fpsBuf,
                                ident.holder.empty() ? "Licensed User" : ident.holder.c_str(),
                                ident.licence.c_str(),
                                aegis_guard::IsVipPlan());

            // Sidebar navigation (grouped cleanly by category with live emerald activity dots)
            ImGui::SetCursorPos(ImVec2(12.0f, 68.0f));
            ImGui::BeginChild("##nl_sidebar", ImVec2(170.0f, size.y - 134.0f));
            {
                const bool isVipPlan = aegis_guard::IsVipPlan();

                // A VIP licence that expires mid-session - or a downgrade the
                // heartbeat picks up - can leave the menu parked on a tab the
                // account no longer owns. Move it before the rail is built so
                // the highlight never lands on a lock.
                if (!isVipPlan && (nl::g_state.tab == 7 || nl::g_state.tab == 10 ||
                                   nl::g_state.tab == 11)) {
                    nl::g_state.tab = 0;
                    nl::g_state.subRailPrimed = false;
                }

                const bool combatTab = (nl::g_state.tab == 0 || nl::g_state.tab == 1 || nl::g_state.tab == 10);
                const bool visualTab = ((nl::g_state.tab >= 2 && nl::g_state.tab <= 5) ||
                                        nl::g_state.tab == 11);
                const bool moveTab   = (nl::g_state.tab == 7 || nl::g_state.tab == 8);
                const bool systemTab = (nl::g_state.tab == 6 || nl::g_state.tab == 9);

                nl::GroupTitle("COMBAT");
                if (nl::Tab(NL_ICON_CROSSHAIRS, "Aimbot", nl::g_state.tab == 0, settings.aimbot)
                    && nl::g_state.tab != 0) {
                    nl::g_state.tab = 0;
                    nl::g_state.anim = 0.0f;
                    if (!combatTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_BULLSEYE, "Silent Aim", nl::g_state.tab == 1,
                            settings.silentAim)
                    && nl::g_state.tab != 1) {
                    nl::g_state.tab = 1;
                    nl::g_state.anim = 0.0f;
                    if (!combatTab) nl::g_state.subRailPrimed = false;
                }
                if (isVipPlan) {
                    if (nl::Tab(NL_ICON_BOLT, "Telekill", nl::g_state.tab == 10,
                                settings.telekillEnabled)
                        && nl::g_state.tab != 10) {
                        nl::g_state.tab = 10;
                        nl::g_state.anim = 0.0f;
                        if (!combatTab) nl::g_state.subRailPrimed = false;
                    }
                }

                ImGui::Spacing();

                nl::GroupTitle("VISUALS");
                if (nl::Tab(NL_ICON_EYE, "Player ESP", nl::g_state.tab == 2, settings.enabled)
                    && nl::g_state.tab != 2) {
                    nl::g_state.tab = 2;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                const bool hudActive = settings.showRadar || settings.showThreatHud ||
                                       settings.cameraFovOverride || settings.showSnaplines ||
                                       settings.showOffscreen || settings.drawEnemyLaser;
                if (nl::Tab(NL_ICON_COMPASS, "HUD & Radar", nl::g_state.tab == 3, hudActive)
                    && nl::g_state.tab != 3) {
                    nl::g_state.tab = 3;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_USERS, "Players & Squad", nl::g_state.tab == 4, settings.teamFilter
                    || friendCount > 0)
                    && nl::g_state.tab != 4) {
                    nl::g_state.tab = 4;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_PALETTE, "Color Theme", nl::g_state.tab == 5)
                    && nl::g_state.tab != 5) {
                    nl::g_state.tab = 5;
                    nl::g_state.anim = 0.0f;
                    if (!visualTab) nl::g_state.subRailPrimed = false;
                }
                if (isVipPlan) {
                    if (nl::Tab(NL_ICON_PALETTE, "Skin Changer", nl::g_state.tab == 11,
                                settings.skinChanger)
                        && nl::g_state.tab != 11) {
                        nl::g_state.tab = 11;
                        nl::g_state.anim = 0.0f;
                        if (!visualTab) nl::g_state.subRailPrimed = false;
                    }
                }

                ImGui::Spacing();

                nl::GroupTitle("MOVEMENT");
                if (isVipPlan) {
                    if (nl::Tab(NL_ICON_BOLT, "Fast Drop", nl::g_state.tab == 7, settings.fastDropArmed)
                        && nl::g_state.tab != 7) {
                        nl::g_state.tab = 7;
                        nl::g_state.anim = 0.0f;
                        if (!moveTab) nl::g_state.subRailPrimed = false;
                    }
                }
                if (nl::Tab(NL_ICON_SLIDERS_H, "Healer Speed", nl::g_state.tab == 8,
                            settings.fastSpeedEnabled)
                    && nl::g_state.tab != 8) {
                    nl::g_state.tab = 8;
                    nl::g_state.anim = 0.0f;
                    if (!moveTab) nl::g_state.subRailPrimed = false;
                }

                ImGui::Spacing();

                nl::GroupTitle("SYSTEM");
                if (nl::Tab(NL_ICON_COG, "Settings", nl::g_state.tab == 6,
                            settings.showWatermark
                                || settings.streamProof) && nl::g_state.tab != 6) {
                    nl::g_state.tab = 6;
                    nl::g_state.anim = 0.0f;
                    if (!systemTab) nl::g_state.subRailPrimed = false;
                }
                if (nl::Tab(NL_ICON_SAVE, "Configs", nl::g_state.tab == 9,
                            settings.activeConfigPreset >= 0
                                && settings.activeConfigPreset <= 3) && nl::g_state.tab != 9) {
                    nl::g_state.tab = 9;
                    nl::g_state.anim = 0.0f;
                    if (!systemTab) nl::g_state.subRailPrimed = false;
                }

                nl::DrawSidebarTabRail();
            }
            ImGui::EndChild();

            // Top bar: quick Save button + contextual sliding subtabs + menu keycap + close
            const bool justSaved = (menuNowMs < s_savedFlashUntilMs);
            ImGui::SetCursorPos(ImVec2(212.0f, 17.0f));
            if (nl::Button(justSaved ? (NL_ICON_CHECK " Saved") : (NL_ICON_SAVE " Save"),
                           ImVec2(98.0f, 28.0f), justSaved)) {
                SaveConfig(settings);
                s_savedFlashUntilMs = menuNowMs + 1200;
            }

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            ImGui::SetCursorPos(ImVec2(322.0f, 17.0f));
            const bool planVip = aegis_guard::IsVipPlan();
            const bool visualRail = ((nl::g_state.tab >= 2 && nl::g_state.tab <= 5) ||
                                     nl::g_state.tab == 11);
            const float subBarW = visualRail ? (planVip ? 445.0f : 356.0f)
                                : (nl::g_state.tab == 0 || nl::g_state.tab == 1 || nl::g_state.tab == 10)
                                      ? (planVip ? 316.0f : 212.0f)
                                : 248.0f;
            ImGui::BeginChild("##nl_subtabs", ImVec2(subBarW, 28.0f), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar);
            {
                ImDrawList* sdl = ImGui::GetWindowDrawList();
                sdl->AddRectFilled(ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize(),
                                   nl::g_state.button.to_u32(), 6.0f);
                sdl->AddRect(ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize(),
                             nl::g_state.border.to_u32(), 6.0f);

                if (nl::g_state.tab == 0 || nl::g_state.tab == 1 || nl::g_state.tab == 10) {
                    const int combatCount = planVip ? 3 : 2;
                    if (nl::Subtab("Aimbot", nl::g_state.tab == 0, combatCount,
                                   ImDrawFlags_RoundCornersLeft)
                        && nl::g_state.tab != 0) {
                        nl::g_state.tab = 0;
                        nl::g_state.anim = 0.0f;
                    }
                    ImGui::SameLine();
                    if (nl::Subtab("Silent Aim", nl::g_state.tab == 1, combatCount,
                                   planVip ? ImDrawFlags_None : ImDrawFlags_RoundCornersRight)
                        && nl::g_state.tab != 1) {
                        nl::g_state.tab = 1;
                        nl::g_state.anim = 0.0f;
                    }
                    if (planVip) {
                        ImGui::SameLine();
                        if (nl::Subtab("Telekill", nl::g_state.tab == 10, combatCount,
                                       ImDrawFlags_RoundCornersRight)
                            && nl::g_state.tab != 10) {
                            nl::g_state.tab = 10;
                            nl::g_state.anim = 0.0f;
                        }
                    }
                } else if ((nl::g_state.tab >= 2 && nl::g_state.tab <= 5) ||
                           nl::g_state.tab == 11) {
                    const char* visNames[5] = { "Player ESP", "HUD & Radar", "Players",
                                                "Colors", "Skin" };
                    const int visCount = planVip ? 5 : 4;
                    for (int i = 0; i < visCount; ++i) {
                        const int targetTab = (i == 4) ? 11 : (2 + i);
                        const ImDrawFlags rFlags = (i == 0) ? ImDrawFlags_RoundCornersLeft
                                                 : (i == visCount - 1) ? ImDrawFlags_RoundCornersRight
                                                                       : ImDrawFlags_None;
                        if (nl::Subtab(visNames[i], nl::g_state.tab == targetTab, visCount, rFlags)
                            && nl::g_state.tab != targetTab) {
                            nl::g_state.tab = targetTab;
                            nl::g_state.anim = 0.0f;
                        }
                        if (i != visCount - 1)
                            ImGui::SameLine();
                    }
                } else if (nl::g_state.tab == 7 || nl::g_state.tab == 8) {
                    if (!planVip) {
                        // Standard keeps the movement rail, just without the
                        // second tab it does not own.
                        if (nl::Subtab("Healer Speed", true, 1, ImDrawFlags_RoundCornersAll)
                            && nl::g_state.tab != 8) {
                            nl::g_state.tab = 8;
                            nl::g_state.anim = 0.0f;
                        }
                    } else {
                        if (nl::Subtab("Fast Drop", nl::g_state.tab == 7, 2,
                                       ImDrawFlags_RoundCornersLeft)
                            && nl::g_state.tab != 7) {
                            nl::g_state.tab = 7;
                            nl::g_state.anim = 0.0f;
                        }
                        ImGui::SameLine();
                        if (nl::Subtab("Healer Speed", nl::g_state.tab == 8, 2,
                                       ImDrawFlags_RoundCornersRight)
                            && nl::g_state.tab != 8) {
                            nl::g_state.tab = 8;
                            nl::g_state.anim = 0.0f;
                        }
                    }
                } else {
                    if (nl::Subtab("Settings", nl::g_state.tab == 6, 2,
                                   ImDrawFlags_RoundCornersLeft)
                        && nl::g_state.tab != 6) {
                        nl::g_state.tab = 6;
                        nl::g_state.anim = 0.0f;
                    }
                    ImGui::SameLine();
                    if (nl::Subtab("Configs", nl::g_state.tab == 9, 2,
                                   ImDrawFlags_RoundCornersRight)
                        && nl::g_state.tab != 9) {
                        nl::g_state.tab = 9;
                        nl::g_state.anim = 0.0f;
                    }
                }
                nl::DrawSubtabRail();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();

            // Keybind pill badge next to Close button
            {
                char hintBuf[32]{};
                std::snprintf(hintBuf, sizeof(hintBuf), "%s", KeyName(settings.menuKey));
                const ImVec2 hsz = ImGui::CalcTextSize(hintBuf);
                const float pillW = hsz.x + 16.0f;
                const ImVec2 pMin(pos.x + size.x - 52.0f - pillW, pos.y + 17.0f);
                const ImVec2 pMax(pMin.x + pillW, pos.y + 45.0f);
                wdl->AddRectFilled(pMin, pMax, nl::g_state.frame_inactive.to_u32(), 6.0f);
                wdl->AddRect(pMin, pMax, nl::g_state.border.to_u32(), 6.0f);
                wdl->AddText(ImVec2(pMin.x + 8.0f, pMin.y + (28.0f - hsz.y) * 0.5f),
                             nl::g_state.text_disabled.to_u32(0.90f), hintBuf);
            }
            ImGui::SetCursorPos(ImVec2(size.x - 44.0f, 17.0f));
            if (nl::Button(NL_ICON_TIMES "##nl_close", ImVec2(28.0f, 28.0f)))
                g_menuOpen = false;

            // Main content area with cubic ease-out fade + vertical glide on tab switch & open
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, tabEase * openEase);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f, 8.0f));

            const float slideOffset = (1.0f - tabEase) * 12.0f + (1.0f - openEase) * 10.0f;
            ImGui::SetCursorPos(ImVec2(210.0f, 76.0f + slideOffset));
            ImGui::BeginChild("##nl_childs", ImVec2(size.x - 226.0f, size.y - 116.0f),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            {
                const float colW =
                    ImGui::GetWindowWidth() * 0.5f - ImGui::GetStyle().ItemSpacing.x * 0.5f;
                const float colH = ImGui::GetWindowHeight();

                switch (nl::g_state.tab) {

                // ===========================================================
                // Tab 0: COMBAT -> Aimbot
                // ===========================================================
                case 0: {
                    nl::GroupBox(NL_ICON_CROSSHAIRS " Aimbot", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Aimbot", &settings.aimbot)) {
                            if (!settings.aimbot) {
                                if (g_bindArmed && g_bindTarget == 0)
                                    g_bindArmed = false;
                                g_aimToggled = false;
                                g_aimKeyPrev = false;
                                ResetAimRuntimeState();
                            }
                            SaveConfig(settings);
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.aimbot);

                        nl::SectionHeader("Activation");
                        const bool aimBindArmed = (g_bindArmed && g_bindTarget == 0);
                        const int aimKbAction = nl::KeyBindRow("Aim key", KeyName(settings.aimKey),
                                                               aimBindArmed, true);
                        if (aimKbAction == 1) {
                            if (aimBindArmed) g_bindArmed = false;
                            else              ArmKeyBind(0);
                        } else if (aimKbAction == 2) {
                            if (aimBindArmed) g_bindArmed = false;
                            settings.aimKey = 0;
                            SaveConfig(settings);
                        }
                        if (aimBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        if (settings.aimKey != 0) {
                            const char* actModes[] = { "Hold", "Toggle" };
                            if (nl::Combo("Activation mode", &settings.aimActivation, actModes, 2)) {
                                g_aimToggled = false;
                                g_aimKeyPrev = false;
                                SaveConfig(settings);
                            }
                        }

                        if (settings.aimKey != VK_LBUTTON) {
                            if (nl::Checkbox("Also aim on Left Click", &settings.aimAlsoLmb))
                                SaveConfig(settings);
                        } else {
                            settings.aimAlsoLmb = false;
                        }

                        nl::Separator();
                        nl::SectionHeader("Target Selection");
                        const char* presetNames[] =
                            { "Smooth", "Legit", "Snap", "Blatant", "Custom" };
                        int chosenPreset = settings.aimPreset;
                        if (nl::Combo("Aim preset", &chosenPreset, presetNames, 5)
                            && chosenPreset != settings.aimPreset) {
                            if (chosenPreset < 4)
                                ApplyAimPreset(settings, chosenPreset);
                            else
                                settings.aimPreset = 4;
                            SaveConfig(settings);
                        }

                        const char* boneNames[] = { "Crown", "Head", "Neck", "Chest", "Pelvis" };
                        nl::Combo("Target bone", &settings.aimBone, boneNames, 5);

                        nl::Checkbox("Visibility check", &settings.aimVisCheck);
                        nl::Checkbox("Skip downed players", &settings.aimSkipDowned);
                        nl::Checkbox("Show FOV circle", &settings.showFov);
                        if (settings.showFov)
                            nl::ColorEdit4("FOV circle color", settings.fovColor);

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Precision & Recoil", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.aimbot);

                        nl::SectionHeader("Aim Tuning");
                        bool advEdited = false;
                        advEdited |= nl::SliderFloat("FOV cone", &settings.aimFovDeg, 1.0f, 45.0f,
                                                     "%.1f deg");
                        advEdited |= nl::SliderFloat("Smoothness", &settings.aimSmoothFactor, 1.0f,
                                                     30.0f, "%.1f");
                        advEdited |= nl::SliderFloat("Mouse gain", &settings.aimGain, 0.10f, 3.0f,
                                                     "%.2f");
                        if (advEdited)
                            settings.aimPreset = 4;
                        nl::SliderInt("Max range", &settings.aimMaxDistance, 0, 10000, "%d u");

                        nl::Separator();
                        nl::SectionHeader("Prediction & Recoil");
                        bool leadTargets = !settings.aimHitscan;
                        if (nl::Checkbox("Lead moving targets", &leadTargets))
                            settings.aimHitscan = !leadTargets;
                        if (!settings.aimHitscan)
                            nl::SliderFloat("Bullet speed", &settings.aimProjSpeed, 1000.0f,
                                            25000.0f, "%.0f u/s");

                        nl::Checkbox("Recoil control (RCS)", &settings.aimRcs);
                        if (settings.aimRcs)
                            nl::SliderFloat("RCS strength", &settings.aimRcsStrength, 0.0f, 1.5f,
                                            "%.2f");

                        ImGui::EndDisabled();

                        // Outside the block above on purpose: standalone no
                        // recoil runs on the fire button alone, with the
                        // aimbot switched off.
                        nl::Separator();
                        nl::Checkbox("No recoil (standalone)", &settings.noRecoil);
                        if (settings.noRecoil)
                            nl::SliderFloat("No-recoil strength", &settings.noRecoilStrength,
                                            0.0f, 2.5f, "%.2f");

                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 1: COMBAT -> Silent Aim
                // ===========================================================
                case 1: {
                    nl::GroupBox(NL_ICON_BULLSEYE " Silent Aim", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Silent Aim", &settings.silentAim)) {
                            if (!settings.silentAim) {
                                if (g_bindArmed && g_bindTarget == 1)
                                    g_bindArmed = false;
                                DisarmSilentAim(settings);
                            }
                            SaveConfig(settings);
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.silentAim);

                        nl::SectionHeader("Activation & Hitbox");
                        const char* sActModes[] = { "Hold", "Toggle", "Always On" };
                        if (nl::Combo("Activation mode", &settings.silentAimActivation, sActModes, 3)) {
                            settings.silentAimLmbOnly = (settings.silentAimActivation != 2);
                            g_silentToggled = false;
                            g_silentKeyPrev = false;
                            SaveConfig(settings);
                        }

                        if (settings.silentAimActivation != 2) {
                            const bool silKeyBindArmed = (g_bindArmed && g_bindTarget == 1);
                            const int silKbAction = nl::KeyBindRow("Silent key",
                                                                   KeyName(settings.silentAimKey),
                                                                   silKeyBindArmed, true);
                            if (silKbAction == 1) {
                                if (silKeyBindArmed) g_bindArmed = false;
                                else                 ArmKeyBind(1);
                            } else if (silKbAction == 2) {
                                if (silKeyBindArmed) g_bindArmed = false;
                                settings.silentAimKey = 0;
                                SaveConfig(settings);
                            }
                            if (silKeyBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        const char* sBoneNames[] = { "Crown", "Head", "Neck", "Chest", "Pelvis" };
                        nl::Combo("Target bone", &settings.silentAimBone, sBoneNames, 5);

                        nl::SliderFloat("Silent FOV", &settings.silentAimFov, 1.0f, 45.0f,
                                        "%.1f deg");
                        nl::SliderInt("Hit chance", &settings.silentAimHitChance, 10, 100, "%d%%");
                        nl::SliderInt("Max range", &settings.silentAimMaxDist, 0, 10000, "%d u");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Behavior & Status", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.silentAim);

                        nl::SectionHeader("Targeting Options");
                        nl::Checkbox("Velocity lead", &settings.silentAimPredict);
                        nl::Checkbox("Sticky target lock", &settings.silentAimLockStick);
                        nl::Checkbox("Show silent FOV & lock", &settings.silentAimDrawFov);

                        nl::Separator();
                        nl::SectionHeader("Live Status");
                        const bool hookReady = (g_silentHookMask & kSilentSlotS2w) != 0;
                        ImGui::Text("State:");
                        ImGui::SameLine(80.0f);
                        ImGui::TextColored(
                            !settings.silentAim ? ImVec4(0.56f, 0.54f, 0.58f, 1.0f)
                            : hookReady         ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s",
                            !settings.silentAim
                                ? "OFF"
                                : (g_silentArmed ? "ACTIVE" : (hookReady ? "READY" : "WAITING")));

                        ImGui::Text("Target:");
                        ImGui::SameLine(80.0f);
                        if (g_silentLockedValid) {
                            ImGui::Text("Locked (%.0fm | %.1f deg)",
                                        static_cast<double>(g_silentLockedDistM),
                                        static_cast<double>(g_silentLockedConeDeg));
                        } else {
                            ImGui::TextDisabled("None in FOV");
                        }

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 10: COMBAT -> Telekill (VIP Plan Only)
                // ===========================================================
                case 10: {
                    const bool isVip = aegis_guard::IsVipPlan();
                    settings.telekillEnabled = settings.telekillEnabled && isVip;
                    if (!isVip) {
                        ResetTelekill(false, menuNowMs);
                        nl::GroupBox(NL_ICON_SHIELD_ALT " VIP Feature Locked", ImVec2(colW * 2.0f + ImGui::GetStyle().ItemSpacing.x, colH));
                        {
                            ImGui::Spacing();
                            ImGui::TextColored(ImVec4(0.99f, 0.84f, 0.34f, 1.0f),
                                               "TELEKILL REQUIRES THE VIP PLAN");
                            ImGui::Spacing();
                            nl::Separator();
                            ImGui::Spacing();
                            ImGui::TextWrapped(
                                "Your active license is on the Standard Plan, which includes:");
                            ImGui::Spacing();
                            ImGui::BulletText("Aimbot & Silent Aim");
                            ImGui::BulletText("Player / Vehicle ESP & 2D Radar");
                            ImGui::BulletText("Healer Speed");
                            ImGui::BulletText("Stream Proof Overlay");
                            ImGui::Spacing();
                            ImGui::TextDisabled(
                                "Fast Drop and Telekill are VIP only. Upgrade the account license to unlock them.");
                        }
                        nl::EndGroupBox();
                        break;
                    }

                    const ImVec4 okCol(0.20f, 0.88f, 0.60f, 1.0f);
                    const ImVec4 warnCol(1.00f, 0.72f, 0.24f, 1.0f);
                    const ImVec4 readyCol(0.42f, 0.78f, 1.00f, 1.0f);
                    const ImVec4 dimCol = nl::g_state.text_disabled.to_vec4();

                    nl::GroupBox(NL_ICON_BOLT " Telekill (VIP)", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Telekill", &settings.telekillEnabled)) {
                            if (!settings.telekillEnabled)
                                ResetTelekill(false, menuNowMs);
                            SaveConfig(settings);
                        }
                        if (nl::Checkbox("Use Aimbot to Teleport", &settings.telekillUseAimbot)) {
                            if (settings.telekillUseAimbot)
                                settings.telekillEnabled = true;
                            SaveConfig(settings);
                        }

                        {
                            const char* tkActNames[] = { "Hold", "Toggle" };
                            int tkAct = settings.telekillHoldMode ? 0 : 1;
                            if (nl::Combo("Activation", &tkAct, tkActNames, 2)) {
                                settings.telekillHoldMode = (tkAct == 0);
                                g_telekill.toggled = false;
                                g_telekill.keyPrev = false;
                                SaveConfig(settings);
                            }
                        }
                        {
                            const bool tkBindArmed = (g_bindArmed && g_bindTarget == 12);
                            const int tkKbAction = nl::KeyBindRow("Telekill key",
                                                                  KeyName(settings.telekillKey),
                                                                  tkBindArmed, true);
                            if (tkKbAction == 1) {
                                if (tkBindArmed) g_bindArmed = false;
                                else             ArmKeyBind(12);
                            } else if (tkKbAction == 2) {
                                if (tkBindArmed) g_bindArmed = false;
                                settings.telekillKey = 0;
                                g_telekill.toggled = false;
                                SaveConfig(settings);
                            }
                            if (tkBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.telekillEnabled);
                        if (nl::Checkbox("Auto aim & shoot", &settings.telekillAutoShoot))
                            SaveConfig(settings);
                        if (nl::Checkbox("Return on release", &settings.telekillReturn))
                            SaveConfig(settings);
                        if (nl::Checkbox("Auto-chain next target", &settings.telekillAutoChain))
                            SaveConfig(settings);
                        if (nl::Checkbox("Velocity prediction", &settings.telekillPredict))
                            SaveConfig(settings);
                        ImGui::EndDisabled();

                        nl::Separator();
                        const char* tkState = "Off";
                        ImVec4 tkCol = dimCol;
                        if (!g_writeOk) {
                            tkState = "Read-only";
                            tkCol = warnCol;
                        } else if (settings.telekillEnabled) {
                            if (g_telekill.active) {
                                tkState = g_telekill.aimDriven ? "Active (Aimbot)" : "Active";
                                tkCol = okCol;
                            } else if (g_telekillBound) {
                                tkState = settings.telekillUseAimbot ? "Ready (Aimbot)" : "Ready";
                                tkCol = readyCol;
                            } else {
                                tkState = "Waiting";
                            }
                        }
                        if (g_telekill.active && !g_telekill.targetName.empty()) {
                            ImGui::TextColored(tkCol, "Target: %s (%.0fm)",
                                               g_telekill.targetName.c_str(),
                                               static_cast<double>(g_telekill.targetDistM));
                        } else {
                            ImGui::TextColored(tkCol, "Status: %s", tkState);
                        }
                        if (settings.telekillUseAimbot && !settings.aimbot) {
                            ImGui::PushStyleColor(ImGuiCol_Text, warnCol);
                            ImGui::TextWrapped("Enable Aimbot in Combat -> Aimbot to teleport to its active target.");
                            ImGui::PopStyleColor();
                        } else {
                            ImGui::PushStyleColor(ImGuiCol_Text, dimCol);
                            ImGui::TextWrapped(
                                settings.telekillUseAimbot
                                    ? "Teleports strictly to the highlighted aimbot target (via Aim key or Telekill key)."
                                    : (settings.telekillHoldMode
                                        ? "Hold Telekill key to teleport to the prioritized enemy with 360 snap and fall guard."
                                        : "Press Telekill key to toggle teleporting to the prioritized enemy with 360 snap and fall guard."));
                            ImGui::PopStyleColor();
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Telekill Tuning", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.telekillEnabled);

                        const char* tkModes[] = { "Behind", "Above", "Orbit" };
                        int modeIdx = (std::max)(0, (std::min)(2, settings.telekillMode));
                        if (nl::Combo("Position##tk", &modeIdx, tkModes, 3)) {
                            settings.telekillMode = modeIdx;
                            SaveConfig(settings);
                        }

                        const char* tkPrios[] = { "Closest", "Crosshair", "Lowest HP" };
                        int prioIdx = (std::max)(0, (std::min)(2, settings.telekillPriority));
                        if (nl::Combo("Priority##tk", &prioIdx, tkPrios, 3)) {
                            settings.telekillPriority = prioIdx;
                            SaveConfig(settings);
                        }

                        if (nl::SliderFloat("Offset dist##tk", &settings.telekillBehindDist,
                                            12.0f, 45.0f, "%.0f u"))
                            SaveConfig(settings);
                        if (nl::SliderFloat("Height##tk", &settings.telekillHeight,
                                            0.0f, 24.0f, "%.0f u"))
                            SaveConfig(settings);
                        if (nl::SliderFloat("Max range##tk", &settings.telekillMaxRange,
                                            0.0f, 6000.0f,
                                            settings.telekillMaxRange < 1.0f ? "Unlimited" : "%.0f u"))
                            SaveConfig(settings);

                        nl::Separator();
                        nl::SectionHeader("Presets");
                        const float innerW = ImGui::GetContentRegionAvail().x;
                        const float btn2W = (innerW - 8.0f) * 0.5f;
                        if (nl::Button("Close Back##tkp", ImVec2(btn2W, 25.0f))) {
                            settings.telekillMode = kTelekillModeBehind;
                            settings.telekillBehindDist = 16.0f;
                            settings.telekillHeight = 2.0f;
                            SaveConfig(settings);
                        }
                        ImGui::SameLine(0.0f, 8.0f);
                        if (nl::Button("Balanced##tkp", ImVec2(btn2W, 25.0f))) {
                            settings.telekillMode = kTelekillModeBehind;
                            settings.telekillBehindDist = 22.0f;
                            settings.telekillHeight = 4.0f;
                            SaveConfig(settings);
                        }
                        if (nl::Button("Orbit Strafe##tkp", ImVec2(btn2W, 25.0f))) {
                            settings.telekillMode = kTelekillModeOrbit;
                            settings.telekillBehindDist = 24.0f;
                            settings.telekillHeight = 4.0f;
                            SaveConfig(settings);
                        }
                        ImGui::SameLine(0.0f, 8.0f);
                        if (nl::Button("Sky Drop##tkp", ImVec2(btn2W, 25.0f))) {
                            settings.telekillMode = kTelekillModeAbove;
                            settings.telekillBehindDist = 18.0f;
                            settings.telekillHeight = 6.0f;
                            SaveConfig(settings);
                        }

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 11: VISUALS -> Skin Changer (VIP Plan Only)
                // ===========================================================
                case 11: {
                    const bool isVip = aegis_guard::IsVipPlan();
                    settings.skinChanger = settings.skinChanger && isVip;
                    if (!isVip) {
                        ResetSkinChanger(true);
                        nl::GroupBox(NL_ICON_SHIELD_ALT " VIP Feature Locked", ImVec2(colW * 2.0f + ImGui::GetStyle().ItemSpacing.x, colH));
                        {
                            ImGui::Spacing();
                            ImGui::TextColored(ImVec4(0.99f, 0.84f, 0.34f, 1.0f),
                                               "SKIN CHANGER REQUIRES THE VIP PLAN");
                            ImGui::Spacing();
                            nl::Separator();
                            ImGui::Spacing();
                            ImGui::TextWrapped(
                                "Your active license is on the Standard Plan, which includes:");
                            ImGui::Spacing();
                            ImGui::BulletText("Aimbot & Silent Aim");
                            ImGui::BulletText("Player / Vehicle ESP & 2D Radar");
                            ImGui::BulletText("Healer Speed");
                            ImGui::BulletText("Stream Proof Overlay");
                            ImGui::Spacing();
                            ImGui::TextDisabled(
                                "Fast Drop, Telekill and the Skin Changer are VIP only. "
                                "Upgrade the account license to unlock them.");
                        }
                        nl::EndGroupBox();
                        break;
                    }

                    nl::GroupBox(NL_ICON_PALETTE " Skin Changer (VIP)", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Skin Changer", &settings.skinChanger)) {
                            if (!settings.skinChanger)
                                ResetSkinChanger(true);
                            SaveConfig(settings);
                        }

                        {
                            const char* skinModeNames[] = { "Name rewrite (per archetype)",
                                                            "Pointer swap (per body)" };
                            int sm = settings.skinMode;
                            if (nl::Combo("Mode", &sm, skinModeNames, 2)) {
                                settings.skinMode = sm;
                                SaveConfig(settings);
                            }
                        }
                        {
                            const char* skinScopeNames[] = { "Characters",
                                                             "Props & Vehicles",
                                                             "Everything" };
                            int sc = settings.skinScope;
                            if (nl::Combo("Scope", &sc, skinScopeNames, 3)) {
                                settings.skinScope = sc;
                                SaveConfig(settings);
                            }
                        }

                        nl::Separator();

                        // The picker offers exactly what the game has streamed this
                        // session. Typing a name from someone else's shop would be
                        // an archetype this build of the game does not have, so
                        // there is nothing to resolve it against.
                        std::vector<const char*> skinModels;
                        BuildSkinComboItems(settings.skinScope, skinModels);

                        ImGui::BeginDisabled(!settings.skinChanger || skinModels.empty());
                        {
                            int srcSel = 0, dstSel = 0;
                            for (size_t i = 0; i < skinModels.size(); ++i) {
                                if (_stricmp(skinModels[i], settings.skinSource) == 0)
                                    srcSel = static_cast<int>(i);
                                if (_stricmp(skinModels[i], settings.skinTarget) == 0)
                                    dstSel = static_cast<int>(i);
                            }
                            if (nl::Combo("Replace", &srcSel, skinModels.data(),
                                          static_cast<int>(skinModels.size()))) {
                                std::snprintf(settings.skinSource, sizeof(settings.skinSource),
                                              "%s", skinModels[static_cast<size_t>(srcSel)]);
                                SaveConfig(settings);
                            }
                            if (nl::Combo("With", &dstSel, skinModels.data(),
                                          static_cast<int>(skinModels.size()))) {
                                std::snprintf(settings.skinTarget, sizeof(settings.skinTarget),
                                              "%s", skinModels[static_cast<size_t>(dstSel)]);
                                SaveConfig(settings);
                            }
                        }
                        ImGui::EndDisabled();

                        if (!skinModels.empty()) {
                            const int live = static_cast<int>(skinModels.size());
                            ImGui::TextDisabled("%d models on the palette this session", live);
                        } else {
                            ImGui::TextDisabled("No models yet - load into a match.");
                        }

                        if (settings.skinSource[0] || settings.skinTarget[0]) {
                            if (nl::Button(NL_ICON_TIMES " Clear pick",
                                           ImVec2(ImGui::GetContentRegionAvail().x, 25.0f))) {
                                settings.skinSource[0] = '\0';
                                settings.skinTarget[0] = '\0';
                                ResetSkinChanger(true);
                                SaveConfig(settings);
                            }
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Repaint State", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("How it lands");
                        ImGui::TextWrapped(
                            "The descriptor is rewritten on this machine only. Position, velocity, "
                            "capsule height and the network copy are untouched, so the server and "
                            "every other player still see the real item.");
                        ImGui::Spacing();
                        nl::Separator();
                        nl::SectionHeader("Live");
                        ImGui::TextDisabled("%s", g_skinStatus);
                        ImGui::Spacing();
                        ImGui::TextDisabled(
                            "Name rewrite is shared by every instance of the archetype, so a ground "
                            "weapon repainted this way keeps the skin after pickup. Pointer swap is "
                            "per body and only works inside one height class.");
                        ImGui::Spacing();
                        ImGui::TextDisabled("Palette: %zu archetypes", g_skinPalette.size());
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 2: VISUALS -> Player ESP
                // ===========================================================
                case 2: {
                    nl::GroupBox(NL_ICON_EYE " Player Visuals", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Player ESP", &settings.enabled))
                            SaveConfig(settings);

                        {
                            const bool espBindArmed = (g_bindArmed && g_bindTarget == 9);
                            const int espKbAction = nl::KeyBindRow("ESP hotkey",
                                                                   KeyName(settings.espToggleKey),
                                                                   espBindArmed, true);
                            if (espKbAction == 1) {
                                if (espBindArmed) g_bindArmed = false;
                                else              ArmKeyBind(9);
                            } else if (espKbAction == 2) {
                                if (espBindArmed) g_bindArmed = false;
                                settings.espToggleKey = 0;
                                g_espToggleKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (espBindArmed)
                                ImGui::TextDisabled("esc cancels");
                            const char* espActNames[] = { "Toggle", "Hold" };
                            int espAct = settings.espHoldMode ? 1 : 0;
                            if (nl::Combo("Activation##esp", &espAct, espActNames, 2)) {
                                settings.espHoldMode = (espAct == 1);
                                SaveConfig(settings);
                            }
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Box & Skeleton");
                        nl::Checkbox("Bounding box", &settings.drawBox);
                        if (settings.drawBox) {
                            const char* boxStyles[] = { "Full 2D", "Corner", "3D Oriented" };
                            nl::Combo("Box style", &settings.boxStyle, boxStyles, 3);
                            nl::Checkbox("Box outline", &settings.boxOutline);
                        }

                        nl::Checkbox("Skeleton bones", &settings.drawSkeleton);
                        if (settings.drawSkeleton)
                            nl::SliderFloat("Skeleton thickness", &settings.skeletonThickness, 1.0f,
                                            5.0f, "%.1f px");

                        nl::Checkbox("Head marker", &settings.drawHeadDot);

                        nl::Separator();
                        nl::SectionHeader("Health & Armor");
                        nl::Checkbox("Health & armor bar", &settings.drawHealthBar);
                        if (settings.drawHealthBar) {
                            const char* barPos[] = { "Left side", "Bottom" };
                            nl::Combo("Bar position", &settings.healthBarPos, barPos, 2);
                            nl::Checkbox("Show numeric HP", &settings.drawHealthText);
                        }

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SLIDERS_H " Labels & Filters", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Player Tags");
                        nl::Checkbox("Player names", &settings.drawNames);
                        nl::Checkbox("Distance & posture", &settings.drawLabel);
                        nl::Checkbox("State badges", &settings.drawBadges);

                        nl::Separator();
                        nl::SectionHeader("Color & World Filters");
                        nl::Checkbox("Visible / occluded colors", &settings.visColorSplit);
                        nl::Checkbox("Per-squad colors", &settings.teamColorMode);
                        if (nl::Checkbox("Show vehicles", &settings.drawVehicles)) {
                            settings.hideVehicles = !settings.drawVehicles;
                            SaveConfig(settings);
                        }

                        nl::Separator();
                        nl::SectionHeader("Range");
                        nl::Checkbox("Distance fade", &settings.dynamicEspFade);
                        nl::SliderInt("Max draw distance", &settings.maxDistance, 0, 10000, "%d u");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 3: VISUALS -> HUD & Radar
                // ===========================================================
                case 3: {
                    nl::GroupBox(NL_ICON_COMPASS " Radar & Camera", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("2D Minimap Radar");
                        nl::Checkbox("Enable 2D Radar", &settings.showRadar);
                        if (settings.showRadar) {
                            nl::Checkbox("Enemy facing cones", &settings.radarShowFacing);
                            nl::Checkbox("Distance rings", &settings.radarShowRings);
                            nl::SliderFloat("Radar range", &settings.radarRange, 100.0f, 3000.0f,
                                            "%.0f u");
                            nl::SliderFloat("Radar size", &settings.radarSize, 90.0f, 400.0f,
                                            "%.0f px");
                        }

                        ImGui::EndDisabled();

                        nl::Separator();
                        nl::SectionHeader("Camera FOV");
                        if (nl::Checkbox("Enable Camera FOV override", &settings.cameraFovOverride))
                            SaveConfig(settings);
                        if (settings.cameraFovOverride) {
                            nl::SliderFloat("Vertical FOV", &settings.cameraFovDeg, 40.0f, 110.0f,
                                            "%.0f deg");
                            nl::Checkbox("Pause while scoped", &settings.cameraFovSkipAds);
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_LOCATION_ARROW " Tactical Alerts", ImVec2(colW, colH));
                    {
                        ImGui::BeginDisabled(!settings.enabled);

                        nl::SectionHeader("Proximity & Guides");
                        nl::Checkbox("Threat proximity banner", &settings.showThreatHud);
                        if (settings.showThreatHud)
                            nl::SliderFloat("Threat radius", &settings.threatRadius, 100.0f,
                                            1500.0f, "%.0f u");

                        nl::Checkbox("Snaplines", &settings.showSnaplines);
                        nl::Checkbox("Off-screen arrows", &settings.showOffscreen);
                        if (settings.showOffscreen)
                            nl::Checkbox("Show distance on arrows", &settings.offscreenShowDist);

                        nl::Separator();
                        nl::SectionHeader("Enemy Line-of-Sight");
                        nl::Checkbox("Enemy aim lasers", &settings.drawEnemyLaser);
                        if (settings.drawEnemyLaser)
                            nl::SliderFloat("Laser length", &settings.laserLength, 10.0f, 120.0f,
                                            "%.0f u");

                        nl::Checkbox("Looking-at-you alert", &settings.lookingAtYouAlert);
                        if (settings.lookingAtYouAlert)
                            nl::SliderFloat("Alert cone angle", &settings.lookingAtYouDeg, 3.0f,
                                            30.0f, "%.0f deg");

                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 4: VISUALS -> Players & Squad
                // ===========================================================
                case 4: {
                    nl::GroupBox(NL_ICON_USER_FRIENDS " Squad & Friends", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Filters");
                        nl::Checkbox("Hide teammates", &settings.teamFilter);
                        nl::Checkbox("Exclude friends from aim", &settings.friendSkipAim);
                        nl::Checkbox("Skip AI bots", &settings.skipBots);

                        nl::Separator();
                        nl::SectionHeader("Friend Marking");
                        const bool mateBindArmed = (g_bindArmed && g_bindTarget == 3);
                        const int mateKbAction = nl::KeyBindRow("Mark friend hotkey",
                                                                KeyName(settings.friendKey),
                                                                mateBindArmed, true);
                        if (mateKbAction == 1) {
                            if (mateBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(3);
                        } else if (mateKbAction == 2) {
                            if (mateBindArmed) g_bindArmed = false;
                            settings.friendKey = 0;
                            SaveConfig(settings);
                        }
                        if (mateBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        if (nl::InputText("##friends", settings.friendSpec, sizeof(settings.friendSpec),
                                          "friend nicknames, comma separated"))
                            SetFriendSpec(settings.friendSpec);

                        if (ManualFriendCount() > 0) {
                            if (nl::Button(NL_ICON_TIMES " Clear manual marks",
                                           ImVec2(ImGui::GetContentRegionAvail().x, 25.0f)))
                                g_manualFriends.clear();
                        }
                        ImGui::TextDisabled("Friends: %d  |  Squad ID: %d", friendCount,
                                            g_localTeamId);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_USERS " Live Players", ImVec2(colW, colH));
                    {
                        int shownPlayers = 0;
                        for (const auto& e : entities.items) {
                            if (e.isVehicle || e.isProp || e.synthetic || e.name.empty())
                                continue;
                            ++shownPlayers;
                            if (e.id == settings.localPlayerId) {
                                ImGui::TextColored(ImVec4(settings.localColor[0], settings.localColor[1],
                                                          settings.localColor[2], 1.0f),
                                                   "%s  [self]", e.name.c_str());
                            } else if (e.friendly) {
                                ImGui::TextColored(ImVec4(settings.friendColor[0], settings.friendColor[1],
                                                          settings.friendColor[2], 1.0f),
                                                   "%s  %.0fm  [mate]", e.name.c_str(),
                                                   e.distance * 0.1f);
                            } else {
                                ImGui::Text("%s  %.0fm", e.name.c_str(), e.distance * 0.1f);
                            }
                        }
                        if (!shownPlayers)
                            ImGui::TextDisabled("No named players in range");
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 5: VISUALS -> Color Theme
                // ===========================================================
                case 5: {
                    nl::GroupBox(NL_ICON_PALETTE " ESP & Combat Palette", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Player & Visibility");
                        nl::ColorEdit4("Bounding box", settings.boxColor);
                        nl::ColorEdit4("Visible enemy", settings.visColor);
                        nl::ColorEdit4("Occluded enemy", settings.occColor);
                        nl::Separator();
                        nl::SectionHeader("Skeleton, Text & Aim");
                        nl::ColorEdit4("Skeleton lines", settings.skeletonColor);
                        nl::ColorEdit4("Head marker", settings.headColor);
                        nl::ColorEdit4("Name & distance text", settings.textColor);
                        nl::ColorEdit4("Aimbot FOV circle", settings.fovColor);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_PAINT_BRUSH " Overlay & Entity Palette",
                                 ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Tactical Indicators");
                        nl::ColorEdit4("Radar enemies", settings.radarColor);
                        nl::ColorEdit4("Snaplines", settings.snaplineColor);
                        nl::ColorEdit4("Off-screen arrows", settings.offscreenColor);
                        nl::ColorEdit4("Enemy aim lasers", settings.laserColor);
                        nl::Separator();
                        nl::SectionHeader("Entity States");
                        nl::ColorEdit4("Friends / teammates", settings.friendColor);
                        nl::ColorEdit4("Vehicles", settings.vehicleColor);
                        nl::ColorEdit4("Downed players", settings.downedColor);
                        nl::ColorEdit4("AI bots", settings.botColor);
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 7: MOVEMENT -> Fast Drop
                // ===========================================================
                case 7: {
                    if (!FeatureAllowed(kFeatFastDrop)) {
                        settings.fastDropArmed = false;
                        DisarmFastDropHook(settings);
                        FastDropReleaseInputs("plan lock");
                        g_fastDropActive = false;
                        nl::GroupBox(NL_ICON_SHIELD_ALT " VIP Feature Locked",
                                     ImVec2(colW * 2.0f + ImGui::GetStyle().ItemSpacing.x, colH));
                        {
                            ImGui::Spacing();
                            ImGui::TextColored(ImVec4(0.99f, 0.84f, 0.34f, 1.0f),
                                               "FAST DROP REQUIRES THE VIP PLAN");
                            ImGui::Spacing();
                            nl::Separator();
                            ImGui::Spacing();
                            ImGui::PushStyleColor(ImGuiCol_Text, nl::g_state.text_disabled.to_vec4());
                            ImGui::TextWrapped(
                                "Upgrade the account license to VIP to unlock Fast Drop (freefall & canopy boost). "
                                "A config carrying fast_drop settings is cleared when the license is checked.");
                            ImGui::PopStyleColor();
                        }
                        nl::EndGroupBox();
                        break;
                    }

                    nl::GroupBox(NL_ICON_BOLT " Fast Drop", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Fast Drop", &settings.fastDropArmed)) {
                            if (!settings.fastDropArmed) {
                                DisarmFastDropHook(settings);
                                FastDropReleaseInputs("disarmed");
                                g_fastDropActive = false;
                            }
                            SaveConfig(settings);
                        }

                        nl::Separator();
                        nl::SectionHeader("Activation");
                        {
                            const char* fdActNames[] = { "Toggle", "Hold" };
                            int fdAct = settings.fastDropHoldMode ? 1 : 0;
                            if (nl::Combo("Activation##fd", &fdAct, fdActNames, 2)) {
                                settings.fastDropHoldMode = (fdAct == 1);
                                g_fastDropKeyHeld = false;
                                SaveConfig(settings);
                            }
                        }
                        {
                            const bool dropBindArmed = (g_bindArmed && g_bindTarget == 10);
                            const int dropKbAction = nl::KeyBindRow(
                                "Drop key",
                                KeyName(settings.fastDropKey),
                                dropBindArmed, true);
                            if (dropKbAction == 1) {
                                if (dropBindArmed) g_bindArmed = false;
                                else               ArmKeyBind(10);
                            } else if (dropKbAction == 2) {
                                if (dropBindArmed) g_bindArmed = false;
                                settings.fastDropKey = 0;
                                g_fastDropKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (dropBindArmed)
                                ImGui::TextDisabled("Press any key (ESC to cancel)");
                        }

                        nl::Separator();
                        nl::SectionHeader("Drop Tuning");
                        ImGui::BeginDisabled(!settings.fastDropArmed);
                        {
                            if (nl::SliderFloat("Drop speed", &settings.fastDropSpeedMult,
                                                1.0f, 6.0f, "%.1fx"))
                                SaveConfig(settings);

                            {
                                constexpr float kSpeedPresets[4] = { 1.5f, 2.5f, 4.0f, 6.0f };
                                constexpr const char* kSpeedLabels[4] = {
                                    "1.5x##fdp", "2.5x##fdp", "4.0x##fdp", "6.0x##fdp"
                                };
                                const float innerW = ImGui::GetContentRegionAvail().x;
                                const float btnGap = 6.0f;
                                const float btnW = (innerW - btnGap * 3.0f) * 0.25f;
                                for (int pi = 0; pi < 4; ++pi) {
                                    const bool activePreset =
                                        std::fabs(settings.fastDropSpeedMult - kSpeedPresets[pi]) < 0.05f;
                                    if (nl::Button(kSpeedLabels[pi], ImVec2(btnW, 24.0f), activePreset)) {
                                        settings.fastDropSpeedMult = kSpeedPresets[pi];
                                        SaveConfig(settings);
                                    }
                                    if (pi < 3)
                                        ImGui::SameLine(0.0f, btnGap);
                                }
                            }

                            if (nl::Checkbox("Boost under canopy", &settings.fastDropCanopy))
                                SaveConfig(settings);
                            if (nl::Checkbox("Dive input assist", &settings.fastDropDiveAssist)) {
                                if (!settings.fastDropDiveAssist)
                                    FastDropReleaseInputs("assist off");
                                SaveConfig(settings);
                            }
                            if (settings.fastDropDiveAssist) {
                                if (nl::SliderFloat("Dive angle", &settings.fastDropPitchDeg,
                                                    20.0f, 85.0f, "%.0f deg"))
                                    SaveConfig(settings);
                                if (nl::Checkbox("Hold forward (W)", &settings.fastDropHoldW))
                                    SaveConfig(settings);
                            }
                        }
                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SHIELD_ALT " Airborne HUD & Status", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Airborne Indicators");
                        ImGui::BeginDisabled(!settings.enabled);
                        if (nl::Checkbox("Parachute & glider tags", &settings.airTags))
                            SaveConfig(settings);
                        if (nl::Checkbox("Fast Drop HUD meter", &settings.fastDropMeter))
                            SaveConfig(settings);
                        ImGui::EndDisabled();
                        if (!settings.enabled) {
                            ImGui::PushStyleColor(ImGuiCol_Text, nl::g_state.text_disabled.to_vec4());
                            ImGui::TextWrapped("Requires Enable Player ESP in Visuals.");
                            ImGui::PopStyleColor();
                        }

                        nl::Separator();
                        nl::SectionHeader("Live Flight Status");
                        int   phase = 0;
                        float rate = 0.0f;
                        bool  haveSelf = false;
                        for (const auto& e : entities.items) {
                            if (e.id != settings.localPlayerId)
                                continue;
                            phase = EffectiveFastDropAirPhase(e.airPhase);
                            rate = e.fallRate;
                            haveSelf = true;
                            break;
                        }
                        const char* phaseName = !haveSelf ? "Waiting for match"
                            : phase == 1 ? "Drop plane"
                            : phase == 2 ? "Freefall"
                            : phase == 3 ? "Under canopy"
                                         : "On the ground";

                        ImGui::Text("Status:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            !settings.fastDropArmed ? nl::g_state.text_disabled.to_vec4()
                            : g_fastDropActive      ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                    : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s",
                            settings.fastDropArmed
                                ? (g_fastDropActive ? "ACTIVE"
                                                    : (settings.fastDropHoldMode ? "STANDBY (Hold)" : "STANDBY"))
                                : "OFF");

                        ImGui::Text("Phase:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%s", phaseName);

                        ImGui::Text("Descent:");
                        ImGui::SameLine(105.0f);
                        if (g_fastDropPeakRate > 0.1f)
                            ImGui::Text("%.1f m/s (peak %.1f)",
                                        static_cast<double>(rate * 0.1f),
                                        static_cast<double>(g_fastDropPeakRate));
                        else
                            ImGui::Text("%.1f m/s", static_cast<double>(rate * 0.1f));

                        ImGui::Text("Multiplier:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%.1fx", static_cast<double>(settings.fastDropSpeedMult));

                        ImGui::Text("Canopy:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            settings.fastDropCanopy ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                    : nl::g_state.text_disabled.to_vec4(),
                            "%s", settings.fastDropCanopy ? "BOOSTED" : "NORMAL");

                        ImGui::Text("Hotkey:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%s (%s)", KeyName(settings.fastDropKey),
                                    settings.fastDropHoldMode ? "Hold" : "Toggle");

                        nl::Separator();
                        ImGui::PushStyleColor(ImGuiCol_Text, nl::g_state.text_disabled.to_vec4());
                        ImGui::TextWrapped("%s", g_fastDropStatus);
                        ImGui::PopStyleColor();
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 8: MOVEMENT -> Healer Speed
                // ===========================================================
                case 8: {
                    nl::GroupBox(NL_ICON_SLIDERS_H " Healer Speed", ImVec2(colW, colH));
                    {
                        if (nl::Checkbox("Enable Healer Speed", &settings.fastSpeedEnabled)) {
                            if (!settings.fastSpeedEnabled)
                                DisarmFastSpeed(settings);
                            SaveConfig(settings);
                        }
                        {
                            const char* spdActNames[] = { "Toggle", "Hold" };
                            int spdAct = settings.fastSpeedHoldMode ? 1 : 0;
                            if (nl::Combo("Activation##spd", &spdAct, spdActNames, 2)) {
                                settings.fastSpeedHoldMode = (spdAct == 1);
                                SaveConfig(settings);
                            }
                        }
                        {
                            const bool spdBindArmed = (g_bindArmed && g_bindTarget == 11);
                            const int spdKbAction = nl::KeyBindRow(
                                "Speed key",
                                KeyName(settings.fastSpeedKey),
                                spdBindArmed, true);
                            if (spdKbAction == 1) {
                                if (spdBindArmed) g_bindArmed = false;
                                else              ArmKeyBind(11);
                            } else if (spdKbAction == 2) {
                                if (spdBindArmed) g_bindArmed = false;
                                settings.fastSpeedKey = 0;
                                g_fastSpeedKeyHeld = true;
                                SaveConfig(settings);
                            }
                            if (spdBindArmed)
                                ImGui::TextDisabled("esc cancels");
                        }

                        nl::Separator();
                        ImGui::BeginDisabled(!settings.fastSpeedEnabled);
                        {
                            if (nl::SliderFloat("Speed multiplier", &settings.fastSpeedMult,
                                                0.25f, 5.00f, "%.2fx"))
                                SaveConfig(settings);
                            if (nl::Checkbox("No fall damage", &settings.fastSpeedNoFall))
                                SaveConfig(settings);
                            ImGui::TextDisabled("Zeroes landing impact with normal jump/fall speed.");
                        }
                        ImGui::EndDisabled();
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_INFO_CIRCLE " Live Status", ImVec2(colW, colH));
                    {
                        ImGui::Text("Status:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            !settings.fastSpeedEnabled ? ImVec4(0.56f, 0.54f, 0.58f, 1.0f)
                            : g_fastSpeedActive        ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                       : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s",
                            settings.fastSpeedEnabled
                                ? (g_fastSpeedActive ? "ACTIVE"
                                                     : (settings.fastSpeedHoldMode ? "STANDBY (Hold)" : "STANDBY"))
                                : "OFF");

                        ImGui::Text("Multiplier:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%.2fx", static_cast<double>(settings.fastSpeedMult));

                        ImGui::Text("No fall:");
                        ImGui::SameLine(105.0f);
                        ImGui::TextColored(
                            g_fastSpeedNoFallActive ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                                    : ImVec4(0.56f, 0.54f, 0.58f, 1.0f),
                            "%s",
                            g_fastSpeedNoFallActive
                                ? "PROTECTED"
                                : (settings.fastSpeedNoFall ? "READY" : "OFF"));

                        ImGui::Text("Hotkey:");
                        ImGui::SameLine(105.0f);
                        ImGui::Text("%s", KeyName(settings.fastSpeedKey));

                        nl::Separator();
                        ImGui::Text("Base speed:    %.1f m/s",
                                    static_cast<double>(g_fastSpeedOrigMps));
                        ImGui::Text("Scaled speed:  %.1f m/s",
                                    static_cast<double>(g_fastSpeedAppliedMps));
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 6: SYSTEM -> Settings
                // ===========================================================
                case 6: {
                    nl::GroupBox(NL_ICON_SHIELD_ALT " Interface & Privacy", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("Display");
                        if (nl::Checkbox("Aegis Watermark", &settings.showWatermark))
                            SaveConfig(settings);

                        if (nl::Checkbox("Stream proof", &settings.streamProof)) {
                            SyncStreamProof(ov.hwnd, settings.streamProof, true);
                            SaveConfig(settings);
                        }
                        if (settings.streamProof) {
                            if (g_streamProofAffinity == WDA_EXCLUDEFROMCAPTURE) {
                                ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.48f, 1.0f),
                                                   "Hidden from capture & streams");
                            } else if (g_streamProofAffinity == WDA_MONITOR) {
                                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.25f, 1.0f),
                                                   "Protected (legacy mode)");
                            } else {
                                ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.30f, 1.0f),
                                                   "Capture exclusion failed");
                            }
                        }

                        if (nl::Checkbox("Low-end PC mode", &settings.lowEndMode))
                            SaveConfig(settings);

                        nl::Separator();
                        nl::SectionHeader("Screenshots");
                        const bool shotBindArmed = (g_bindArmed && g_bindTarget == 8);
                        const int shotKbAction = nl::KeyBindRow("Screenshot key",
                                                                KeyName(settings.screenshotKey),
                                                                shotBindArmed, true);
                        if (shotKbAction == 1) {
                            if (shotBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(8);
                        } else if (shotKbAction == 2) {
                            if (shotBindArmed) g_bindArmed = false;
                            settings.screenshotKey = VK_F6;
                            SaveConfig(settings);
                        }
                        if (nl::Checkbox("Include menu in capture", &settings.screenshotIncludeMenu))
                            SaveConfig(settings);
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_COG " Hotkeys & Session", ImVec2(colW, colH));
                    {
                        const float fullW = ImGui::GetContentRegionAvail().x;

                        nl::SectionHeader("Global Hotkeys");
                        const bool menuBindArmed = (g_bindArmed && g_bindTarget == 4);
                        const int menuKbAction = nl::KeyBindRow("Menu key",
                                                                KeyName(settings.menuKey),
                                                                menuBindArmed, true);
                        if (menuKbAction == 1) {
                            if (menuBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(4);
                        } else if (menuKbAction == 2) {
                            if (menuBindArmed) g_bindArmed = false;
                            settings.menuKey = VK_INSERT;
                            SaveConfig(settings);
                        }

                        const bool exitBindArmed = (g_bindArmed && g_bindTarget == 5);
                        const int exitKbAction = nl::KeyBindRow("Unload key",
                                                                KeyName(settings.exitKey),
                                                                exitBindArmed, true);
                        if (exitKbAction == 1) {
                            if (exitBindArmed) g_bindArmed = false;
                            else               ArmKeyBind(5);
                        } else if (exitKbAction == 2) {
                            if (exitBindArmed) g_bindArmed = false;
                            settings.exitKey = VK_END;
                            SaveConfig(settings);
                        }
                        if (menuBindArmed || exitBindArmed)
                            ImGui::TextDisabled("esc cancels");

                        nl::Separator();
                        nl::SectionHeader("Status");
                        ImGui::Text("Plan:");
                        ImGui::SameLine(86.0f);
                        ImGui::TextColored(
                            aegis_guard::IsVipPlan()
                                ? ImVec4(0.99f, 0.84f, 0.34f, 1.0f)
                                : ImVec4(0.96f, 0.45f, 0.54f, 1.0f),
                            "%s", aegis_guard::ActivePlanName());
                        ImGui::Text("Version:    v%s", ROSESP_VERSION_STR);
                        ImGui::Text("Profile:    %s", ConfigPresetName(settings.activeConfigPreset));
                        ImGui::Text("Framerate:  %.0f fps",
                                    static_cast<double>(ImGui::GetIO().Framerate));
                        ImGui::Text("Entities:   %zu (%d on screen)",
                                    entities.items.size(), g_lastOnScreen);

                        nl::Separator();
                        if (nl::Button(NL_ICON_TIMES " Unload & Exit", ImVec2(fullW, 28.0f), true))
                            g_requestExit = true;
                    }
                    nl::EndGroupBox();
                    break;
                }

                // ===========================================================
                // Tab 9: SYSTEM -> Configs (Best Config presets & custom slots)
                // ===========================================================
                case 9: {
                    static bool s_keepBindsOnPreset = true;
                    static ULONGLONG s_presetStatusUntilMs = 0;
                    static char s_presetStatusMsg[80] = "";

                    nl::GroupBox(NL_ICON_BOLT " Built-in Presets", ImVec2(colW, colH));
                    {
                        nl::SectionHeader("One-Click Profiles",
                                          "New users start on Best Config automatically.");

                        const auto applyPresetFromCard = [&](int presetIdx) {
                            ApplyConfigPreset(settings, presetIdx, s_keepBindsOnPreset);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            SaveConfig(settings);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "%s applied & saved", ConfigPresetName(presetIdx));
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        };

                        if (nl::PresetCard("##preset_best",
                                           "Best Config", "RECOMMENDED",
                                           planVip
                                               ? "Corner ESP + Skeleton + HP + Vis colors +"
                                                 " Threat HUD. Crown Aimbot (6 deg) + Silent"
                                                 " Aim (8 deg, 100%) + Fast Drop 2.5x."
                                               : "Corner ESP + Skeleton + HP + Vis colors +"
                                                 " Threat HUD. Crown Aimbot (6 deg) + Silent"
                                                 " Aim (8 deg, 100%).",
                                           settings.activeConfigPreset == 0, true)) {
                            applyPresetFromCard(0);
                        }
                        if (nl::PresetCard("##preset_legit",
                                           "Legit / Low-Profile", "STEALTH",
                                           planVip
                                               ? "Clean Corner Box + HP + Vis colors only."
                                                 " Smooth Head Aimbot (4.5 deg) + 75% Silent"
                                                 " Aim (5 deg) + gentle Drop."
                                               : "Clean Corner Box + HP + Vis colors only."
                                                 " Smooth Head Aimbot (4.5 deg) + 75% Silent"
                                                 " Aim (5 deg).",
                                           settings.activeConfigPreset == 1, false)) {
                            applyPresetFromCard(1);
                        }
                        if (nl::PresetCard("##preset_aggr",
                                           "Aggressive", "MAX INTEL",
                                           planVip
                                               ? "Full ESP + Radar + Snaplines + Lasers."
                                                 " Snappy Crown Aimbot (12 deg, LMB) + 15 deg"
                                                 " Silent Aim + Fast Drop 4x & Speed 2x."
                                               : "Full ESP + Radar + Snaplines + Lasers."
                                                 " Snappy Crown Aimbot (12 deg, LMB) + 15 deg"
                                                 " Silent Aim + Healer Speed 2x.",
                                           settings.activeConfigPreset == 2, false)) {
                            applyPresetFromCard(2);
                        }
                        if (nl::PresetCard("##preset_perf",
                                           "Performance", "LOW-END PC",
                                           "60 Hz budget mode + lightweight Box/HP/Names"
                                            " + Threat HUD. Full Crown Aimbot & Silent"
                                             " Aim with zero heavy overlays.",
                                           settings.activeConfigPreset == 3, false)) {
                            applyPresetFromCard(3);
                        }

                        nl::Separator();
                        nl::Checkbox("Keep hotkeys & friends on load", &s_keepBindsOnPreset);
                        if (menuNowMs < s_presetStatusUntilMs) {
                            ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.52f, 1.0f),
                                               NL_ICON_CHECK " %s", s_presetStatusMsg);
                        }
                    }
                    nl::EndGroupBox();

                    ImGui::SameLine();

                    nl::GroupBox(NL_ICON_SAVE " Active Config & Custom Slots", ImVec2(colW, colH));
                    {
                        const float fullW = ImGui::GetContentRegionAvail().x;
                        const float halfW = (fullW - 8.0f) * 0.5f;

                        nl::SectionHeader("Active Profile");
                        ImGui::Text("Profile:");
                        ImGui::SameLine();
                        ImGui::TextColored(
                            (settings.activeConfigPreset == 0)
                                ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                : ImVec4(0.98f, 0.72f, 0.30f, 1.0f),
                            "%s", ConfigPresetName(settings.activeConfigPreset));
                        ImGui::TextDisabled("ESP:      %s%s%s%s",
                                            settings.enabled ? "ON" : "OFF",
                                            (settings.enabled
                                                && settings.drawSkeleton) ? " + Skel" : "",
                                            (settings.enabled
                                                && settings.drawHealthBar) ? " + HP" : "",
                                            (settings.enabled
                                                && settings.visColorSplit) ? " + Vis" : "");
                        ImGui::TextDisabled("Aimbot:   %s (%.1f deg | %.1f sm)",
                                            settings.aimbot ? "ON" : "OFF",
                                            static_cast<double>(settings.aimFovDeg),
                                            static_cast<double>(settings.aimSmoothFactor));
                        ImGui::TextDisabled("Silent:   %s (%.1f deg | %d%%)",
                                            settings.silentAim ? "ON" : "OFF",
                                            static_cast<double>(settings.silentAimFov),
                                            settings.silentAimHitChance);
                        if (FeatureAllowed(kFeatFastDrop)) {
                            ImGui::TextDisabled("Movement: Drop %s (%.1fx) | Speed %s",
                                                settings.fastDropArmed ? "ON" : "OFF",
                                                static_cast<double>(settings.fastDropSpeedMult),
                                                settings.fastSpeedEnabled ? "ON" : "OFF");
                        } else {
                            ImGui::TextDisabled("Movement: Healer Speed %s (%.2fx)",
                                                settings.fastSpeedEnabled ? "ON" : "OFF",
                                                static_cast<double>(settings.fastSpeedMult));
                        }
                        if (FeatureAllowed(kFeatTelekill)) {
                            ImGui::TextDisabled("Telekill: %s",
                                                settings.telekillEnabled ? "ON" : "OFF");
                        }

                        nl::Separator();
                        nl::SectionHeader("Custom Slots",
                                          "Save your own tuned setups alongside built-in presets.");

                        for (int slot = 1; slot <= 3; ++slot) {
                            const bool exists = ConfigSlotExists(slot);
                            ImGui::PushID(slot);
                            ImGui::AlignTextToFramePadding();
                            ImGui::Text("Slot %d", slot);
                            ImGui::SameLine(62.0f);
                            ImGui::TextColored(
                                exists ? ImVec4(0.25f, 0.90f, 0.52f, 1.0f)
                                       : ImVec4(0.56f, 0.54f, 0.58f, 1.0f),
                                "%s", exists ? "Saved" : "Empty");

                            const float btnW = 68.0f;
                            const float rightStart = fullW - (btnW * 2.0f + 6.0f);
                            ImGui::SameLine(rightStart > 118.0f ? rightStart : 118.0f);
                            if (nl::Button("Save", ImVec2(btnW, 24.0f))) {
                                Settings slotCopy = settings;
                                slotCopy.activeConfigPreset = 4;
                                if (SaveConfigToPath(slotCopy, ConfigSlotPath(slot))) {
                                    std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                                  "Saved to Slot %d", slot);
                                    s_presetStatusUntilMs = menuNowMs + 1800;
                                }
                            }
                            ImGui::SameLine(0.0f, 6.0f);
                            ImGui::BeginDisabled(!exists);
                            if (nl::Button("Load", ImVec2(btnW, 24.0f), exists)) {
                                if (LoadConfigFromPath(settings, ConfigSlotPath(slot), false)) {
                                    settings.activeConfigPreset = 4;
                                    SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                                    SaveConfig(settings);
                                    std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                                  "Loaded Slot %d", slot);
                                    s_presetStatusUntilMs = menuNowMs + 1800;
                                }
                            }
                            ImGui::EndDisabled();
                            ImGui::PopID();
                        }

                        nl::Separator();
                        if (nl::Button(NL_ICON_SYNC " Reload", ImVec2(halfW, 26.0f))) {
                            LoadConfig(settings);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "Reloaded rosesp.ini");
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        }
                        ImGui::SameLine();
                        if (nl::Button(NL_ICON_UNDO " Reset Best", ImVec2(halfW, 26.0f))) {
                            ApplyConfigPreset(settings, 0, false);
                            SyncRuntimeAfterConfigChange(settings, ov.hwnd);
                            SaveConfig(settings);
                            std::snprintf(s_presetStatusMsg, sizeof(s_presetStatusMsg),
                                          "Reset to Best Config");
                            s_presetStatusUntilMs = menuNowMs + 1800;
                        }
                    }
                    nl::EndGroupBox();
                    break;
                }
                }
            }
            ImGui::EndChild();

            ImGui::PopStyleVar(2);
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    // Capture confirmation. Drawn into the frame so the toast lands in the file
    // it is describing, not on top of it.
    if (g_screenshotToastUntilMs != 0 && GetTickCount64() < g_screenshotToastUntilMs) {
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        const float padX = 12.0f;
        const float padY = 7.0f;
        const ImVec2 ts = ImGui::CalcTextSize(g_screenshotToast);
        const float boxW = ts.x + padX * 2.0f;
        const float boxH = ts.y + padY * 2.0f;
        const float toastTop = (watermarkBottomY > 0.0f) ? (watermarkBottomY + 8.0f) : 12.0f;
        const ImVec2 a(static_cast<float>(width) - boxW - 14.0f, toastTop);
        const ImVec2 b(a.x + boxW, a.y + boxH);
        fg->AddRectFilled(a, b, IM_COL32(10, 13, 18, 225), 6.0f);
        fg->AddRect(a, b, IM_COL32(90, 220, 140, 200), 6.0f);
        fg->AddText(ImVec2(a.x + padX, a.y + padY), IM_COL32(140, 235, 170, 255), g_screenshotToast);
    }

    ImGui::Render();

    // Clear with zero alpha so DWM per-pixel alpha composition keeps untouched
    // areas completely transparent on both Windows 10 and Windows 11.
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ov.ctx->OMSetRenderTargets(1, &ov.rtv, nullptr);
    ov.ctx->ClearRenderTargetView(ov.rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ov.swap->Present(0, 0);
}
