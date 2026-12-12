// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

inline ImU32 ToU32(const float c[4])
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], 1.0f));
}

// Scales RGB brightness smoothly while keeping non-black pixels above the
// LWA_COLORKEY (RGB 0,0,0) threshold so distant faded ESP never punches holes.
inline ImU32 ScaleColLuma(ImU32 col, float scale)
{
    const float k = (std::max)(0.35f, (std::min)(1.25f, scale));
    int r = static_cast<int>(static_cast<float>((col >> IM_COL32_R_SHIFT) & 0xFF) * k);
    int g = static_cast<int>(static_cast<float>((col >> IM_COL32_G_SHIFT) & 0xFF) * k);
    int b = static_cast<int>(static_cast<float>((col >> IM_COL32_B_SHIFT) & 0xFF) * k);
    const int a = static_cast<int>((col >> IM_COL32_A_SHIFT) & 0xFF);
    if (r < 14 && g < 14 && b < 14) {
        r = (std::max)(r, 14);
        g = (std::max)(g, 14);
        b = (std::max)(b, 14);
    }
    r = (std::min)(255, (std::max)(0, r));
    g = (std::min)(255, (std::max)(0, g));
    b = (std::min)(255, (std::max)(0, b));
    return IM_COL32(r, g, b, a);
}

// Deterministic high-contrast squad color from teamId using golden-angle hue.
inline ImU32 TeamIdColor(int32_t teamId)
{
    const float hue = std::fmod(std::fabs(static_cast<float>(teamId)) * 0.61803398875f, 1.0f);
    float r = 0.0f, g = 0.0f, b = 0.0f;
    ImGui::ColorConvertHSVtoRGB(hue, 0.78f, 0.96f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Smooth red -> yellow -> green health bar color.
inline ImU32 HealthGradientColor(float frac)
{
    const float f = (std::max)(0.0f, (std::min)(1.0f, frac));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (f >= 0.5f) {
        const float t = (f - 0.5f) * 2.0f;
        r = 0.96f + (0.18f - 0.96f) * t;
        g = 0.84f + (0.90f - 0.84f) * t;
        b = 0.18f + (0.36f - 0.18f) * t;
    } else {
        const float t = f * 2.0f;
        r = 0.94f + (0.96f - 0.94f) * t;
        g = 0.20f + (0.84f - 0.20f) * t;
        b = 0.20f + (0.18f - 0.20f) * t;
    }
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Four-way dark outlined text safe against RGB(0,0,0) colour key.
inline void DrawOutlinedText(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text)
{
    const ImU32 shadow = IM_COL32(16, 16, 16, 255);
    dl->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x - 1.0f, pos.y + 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x + 1.0f, pos.y - 1.0f), shadow, text);
    dl->AddText(ImVec2(pos.x - 1.0f, pos.y - 1.0f), shadow, text);
    dl->AddText(pos, col, text);
}

inline bool IsEntityRigVisible(const Entity& e)
{
    if (!e.poseFromRig || e.skelIndex < 0)
        return false;
    const size_t idx = static_cast<size_t>(e.skelIndex);
    if (idx >= g_frameSkeletons.size())
        return false;
    return IsFrameSkeletonVisible(g_frameSkeletons[idx]);
}

// Horizontal unit forward direction on the ground plane: uses live SpaceNode
// worldMatrix row 2 when rigged, falling back to entity yaw.
inline bool GetEntityHorizontalForward(const Entity& e, float& outFx, float& outFz)
{
    if (e.poseFromRig && e.skelIndex >= 0 &&
        static_cast<size_t>(e.skelIndex) < g_frameSkeletons.size()) {
        const float* m = g_frameSkeletons[static_cast<size_t>(e.skelIndex)].worldMatrix;
        const float fx = m[8];
        const float fz = m[10];
        const float len = std::sqrt(fx * fx + fz * fz);
        if (std::isfinite(len) && len > 1e-3f) {
            outFx = fx / len;
            outFz = fz / len;
            return true;
        }
    }
    if (std::isfinite(e.yaw)) {
        outFx = std::sin(e.yaw);
        outFz = std::cos(e.yaw);
        return true;
    }
    return false;
}

// World-space enemy aim ray: prefers live weapon grip -> muzzle socket,
// falling back to head + horizontal forward/pitch.
inline bool GetEntityAimRay(const Entity& e, const Settings& s,
                            float outOrigin[3], float outDir[3])
{
    if (e.hasPose && e.pose.hasWeaponGrip && e.pose.hasWeaponMuzzle) {
        const float dx = e.pose.weaponMuzzle[0] - e.pose.weaponGrip[0];
        const float dy = e.pose.weaponMuzzle[1] - e.pose.weaponGrip[1];
        const float dz = e.pose.weaponMuzzle[2] - e.pose.weaponGrip[2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::isfinite(len) && len > 0.25f && len < 25.0f) {
            outOrigin[0] = e.pose.weaponMuzzle[0];
            outOrigin[1] = e.pose.weaponMuzzle[1];
            outOrigin[2] = e.pose.weaponMuzzle[2];
            outDir[0] = dx / len;
            outDir[1] = dy / len;
            outDir[2] = dz / len;
            return true;
        }
    }

    float fx = 0.0f, fz = 0.0f;
    if (!GetEntityHorizontalForward(e, fx, fz))
        return false;
    const float pitch = std::isfinite(e.pitch) ? e.pitch : 0.0f;
    const float cp = std::cos(pitch);
    const float sp = -std::sin(pitch);

    if (e.hasPose && e.pose.hasHead) {
        outOrigin[0] = e.pose.headPos[0];
        outOrigin[1] = e.pose.headPos[1];
        outOrigin[2] = e.pose.headPos[2];
    } else {
        const float h = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
        outOrigin[0] = e.pos[0];
        outOrigin[1] = e.pos[1] + h * 0.88f;
        outOrigin[2] = e.pos[2];
    }
    outDir[0] = fx * cp;
    outDir[1] = sp;
    outDir[2] = fz * cp;
    const float len =
        std::sqrt(outDir[0] * outDir[0] + outDir[1] * outDir[1] + outDir[2] * outDir[2]);
    if (len < 1e-4f)
        return false;
    outDir[0] /= len;
    outDir[1] /= len;
    outDir[2] /= len;
    return true;
}

inline void DrawCornerBox(ImDrawList* dl, float x0, float y0, float x1, float y1,
                          ImU32 col, float thickness, bool outline)
{
    const float bw = x1 - x0;
    const float bh = y1 - y0;
    const float cw = (std::max)(3.0f, (std::min)(22.0f, bw * 0.28f));
    const float ch = (std::max)(3.0f, (std::min)(24.0f, bh * 0.22f));

    auto strokeCorners = [&](ImU32 c, float th) {
        // Top-left
        dl->AddLine(ImVec2(x0, y0), ImVec2(x0 + cw, y0), c, th);
        dl->AddLine(ImVec2(x0, y0), ImVec2(x0, y0 + ch), c, th);

        // Top-right
        dl->AddLine(ImVec2(x1, y0), ImVec2(x1 - cw, y0), c, th);
        dl->AddLine(ImVec2(x1, y0), ImVec2(x1, y0 + ch), c, th);

        // Bottom-left
        dl->AddLine(ImVec2(x0, y1), ImVec2(x0 + cw, y1), c, th);
        dl->AddLine(ImVec2(x0, y1), ImVec2(x0, y1 - ch), c, th);

        // Bottom-right
        dl->AddLine(ImVec2(x1, y1), ImVec2(x1 - cw, y1), c, th);
        dl->AddLine(ImVec2(x1, y1), ImVec2(x1, y1 - ch), c, th);
    };

    if (outline)
        strokeCorners(IM_COL32(16, 16, 16, 255), thickness + 2.0f);
    strokeCorners(col, thickness);
}

inline bool DrawOriented3DBox(ImDrawList* dl, const Camera& cam, const Entity& e,
                              const Settings& s, int width, int height,
                              ImU32 col, float thickness, bool outline,
                              const float visShift[3] = nullptr)
{
    float fx = 0.0f, fz = 1.0f;
    if (!GetEntityHorizontalForward(e, fx, fz))
        return false;
    const float rx = fz;
    const float rz = -fx;

    const float sxOff = visShift ? visShift[0] : 0.0f;
    const float syOff = visShift ? visShift[1] : 0.0f;
    const float szOff = visShift ? visShift[2] : 0.0f;

    float cx = e.pos[0];
    float cz = e.pos[2];
    const float bodyH = (e.bodyHeight > 0.0f) ? e.bodyHeight : s.boxHeight;
    float minY = e.pos[1] + s.boxOffset;
    float maxY = minY + bodyH;

    if (e.hasPose) {
        if (e.pose.hasPelvis) {
            cx = e.pose.pelvisPos[0];
            cz = e.pose.pelvisPos[2];
        }
        if (e.pose.hasFootL && e.pose.hasFootR)
            minY = (std::min)(e.pose.footLPos[1], e.pose.footRPos[1]) - 0.5f;
        if (e.pose.hasHeadTop)
            maxY = e.pose.headTop[1] + 0.6f;
        else if (e.pose.hasHead)
            maxY = e.pose.headPos[1] + 2.4f;
    }

    cx += sxOff;
    cz += szOff;
    minY += syOff;
    maxY += syOff;

    const float hSpan = (std::max)(6.0f, maxY - minY);
    const float hw = hSpan * 0.23f;
    const float hd = hSpan * 0.21f;

    ImVec2 pts[8]{};
    const float sxSign[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
    const float szSign[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
    for (int i = 0; i < 4; ++i) {
        const float wx = cx + rx * (sxSign[i] * hw) + fx * (szSign[i] * hd);
        const float wz = cz + rz * (sxSign[i] * hw) + fz * (szSign[i] * hd);
        const float botW[3] = { wx, minY, wz };
        const float topW[3] = { wx, maxY, wz };
        const ScreenPoint sb = WorldToScreen(cam, botW);
        const ScreenPoint st = WorldToScreen(cam, topW);
        if (sb.behind || st.behind)
            return false;
        pts[i]     = ImVec2((sb.x * 0.5f + 0.5f) * static_cast<float>(width),
                            (0.5f - sb.y * 0.5f) * static_cast<float>(height));
        pts[i + 4] = ImVec2((st.x * 0.5f + 0.5f) * static_cast<float>(width),
                            (0.5f - st.y * 0.5f) * static_cast<float>(height));
        if (!std::isfinite(pts[i].x) || !std::isfinite(pts[i].y) ||
            !std::isfinite(pts[i + 4].x) || !std::isfinite(pts[i + 4].y))
            return false;
    }

    auto strokeEdges = [&](ImU32 c, float th) {
        for (int i = 0; i < 4; ++i) {
            const int n = (i + 1) & 3;
            dl->AddLine(pts[i], pts[n], c, th);
            dl->AddLine(pts[i + 4], pts[n + 4], c, th);
            dl->AddLine(pts[i], pts[i + 4], c, th);
        }
    };

    if (outline)
        strokeEdges(IM_COL32(16, 16, 16, 255), thickness + 2.0f);
    strokeEdges(col, thickness);
    return true;
}

// Smooth red -> amber -> cyan gradient for live enemy shield/armor bar.
inline ImU32 ShieldGradientColor(float frac)
{
    const float f = (std::max)(0.0f, (std::min)(1.0f, frac));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (f >= 0.5f) {
        const float t = (f - 0.5f) * 2.0f;
        r = 0.96f + (0.28f - 0.96f) * t;
        g = 0.72f + (0.76f - 0.72f) * t;
        b = 0.22f + (1.00f - 0.22f) * t;
    } else {
        const float t = f * 2.0f;
        r = 0.95f + (0.96f - 0.95f) * t;
        g = 0.24f + (0.72f - 0.24f) * t;
        b = 0.22f + (0.22f - 0.22f) * t;
    }
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

// Always renders a high-contrast Health bar on every living character plus a
// live Armor/Shield bar beside it whenever the entity carries (or broke) armor:
//   - HP bar: exact live hp/actualHp/maxHp on self, teammates, downed state, or
//     any entity whose server replicates hp < maxHp; vivid full green bar on
//     living enemies whose flesh HP is withheld by the ROS Legacy server.
//   - Shield/Armor bar: live server-replicated shieldHp on all armored enemies,
//     using maxShieldHp (+ maxTempShieldHp) when present and falling back to
//     gear-tier inferred capacity (dtsHelmet + dtsVest) / observed peak whenever
//     the server sends shieldHp > 0 with maxShieldHp == 0.
//   - Smooth decaying damage-drop trail, minimum readable bar length at range,
//     and exact bottom-extent reporting so badges never overlap bottom bars/text.
inline int DrawHealthAndShieldBar(ImDrawList* dl, float x0, float y0, float x1, float y1,
                                  const Entity& e, bool isLocal, int posMode,
                                  bool drawText, float fade, float* outBottomExtent = nullptr)
{
    if (outBottomExtent)
        *outBottomExtent = 0.0f;
    if (e.isDead)
        return 0;

    int32_t peakShield = 0;
    {
        auto it = g_peakShield.find(e.id);
        if (it != g_peakShield.end())
            peakShield = it->second;
    }

    const int32_t reportedMaxShield = (e.maxShieldHp > 0 ? e.maxShieldHp : 0) +
                                      (e.maxTempShieldHp > 0 ? e.maxTempShieldHp : 0);
    const int32_t gearMaxShield = GearInferredMaxShield(e.dtsHelmet, e.dtsVest);
    const int32_t curShield = (std::max)(0, e.shieldHp);
    int32_t effMaxShield = (reportedMaxShield > 0) ? reportedMaxShield : gearMaxShield;
    if (peakShield > effMaxShield)
        effMaxShield = peakShield;
    if (curShield > effMaxShield)
        effMaxShield = curShield;

    const bool hasActiveShield = (curShield > 0) || (reportedMaxShield > 0 && e.shieldHp >= 0);
    const bool armorBroken = (effMaxShield > 0) &&
                             ((!hasActiveShield
                                 && peakShield > 0) || (hasActiveShield && curShield == 0));
    const bool drawShieldBar = (effMaxShield > 0) && (hasActiveShield || armorBroken);

    const int32_t effMaxHp = (e.maxHp > 0) ? e.maxHp : 100;
    int32_t rawHp = e.hasHpField ? e.hp : effMaxHp;
    if (e.actualHp > 0 && e.actualHp < rawHp)
        rawHp = e.actualHp;
    const int32_t effHp = (std::max)(0, (std::min)(rawHp, effMaxHp));
    const bool hasLiveHp = e.isDowned || isLocal || e.isTeammate || e.friendly ||
                           (e.hasHpField && effHp < effMaxHp);

    float hpFrac = 1.0f;
    if (e.isDowned)
        hpFrac = (hasLiveHp && effHp < effMaxHp && effHp > 0)
            ? (static_cast<float>(effHp) / static_cast<float>(effMaxHp))
            : 0.15f;
    else if (hasLiveHp)
        hpFrac = static_cast<float>(effHp) / static_cast<float>(effMaxHp);
    hpFrac = (std::max)(0.0f, (std::min)(1.0f, hpFrac));

    float shieldFrac = 0.0f;
    if (drawShieldBar && effMaxShield > 0)
        shieldFrac = (std::max)(
            0.0f,
            (std::min)(1.0f, static_cast<float>(curShield) / static_cast<float>(effMaxShield)));

    // Update smooth per-entity damage trail so live HP / armor hits flash visibly.
    const ULONGLONG nowMs = GetTickCount64();
    VitalTrailState& tr = g_vitalTrail[e.id];
    if (!tr.initialized) {
        tr.hpTrail = hpFrac;
        tr.shieldTrail = shieldFrac;
        tr.lastUpdateMs = nowMs;
        tr.initialized = true;
    } else {
        const float dtSec = (std::min)(0.25f, static_cast<float>(nowMs - tr.lastUpdateMs) * 0.001f);
        tr.lastUpdateMs = nowMs;
        if (hpFrac < tr.hpTrail - 0.005f) {
            if (tr.hpHoldUntilMs == 0)
                tr.hpHoldUntilMs = nowMs + 140;
            else if (nowMs >= tr.hpHoldUntilMs)
                tr.hpTrail = (std::max)(hpFrac, tr.hpTrail - dtSec * 0.85f);
        } else {
            tr.hpTrail = hpFrac;
            tr.hpHoldUntilMs = 0;
        }
        if (shieldFrac < tr.shieldTrail - 0.005f) {
            if (tr.shieldHoldUntilMs == 0)
                tr.shieldHoldUntilMs = nowMs + 140;
            else if (nowMs >= tr.shieldHoldUntilMs)
                tr.shieldTrail = (std::max)(shieldFrac, tr.shieldTrail - dtSec * 0.85f);
        } else {
            tr.shieldTrail = shieldFrac;
            tr.shieldHoldUntilMs = 0;
        }
    }

    const int totalSlots = 1 + (drawShieldBar ? 1 : 0);
    const ImU32 outlineCol = IM_COL32(14, 14, 14, 255);
    const ImU32 tickCol    = IM_COL32(16, 18, 24, 255);
    int barsDrawn = 0;
    float lastTextY = -1000.0f;
    float bottomExtent = 0.0f;

    const float bh = y1 - y0;
    const float bw = x1 - x0;
    if (posMode == 0 && bh < 2.0f) return 0;
    if (posMode != 0 && bw < 2.0f) return 0;

    // Guarantee a crisp readable bar even on distant / prone targets.
    const float visH = (std::max)(bh, 16.0f);
    const float midY = (y0 + y1) * 0.5f;
    const float barY0 = midY - visH * 0.5f;
    const float barY1 = midY + visH * 0.5f;
    const float barW  = (visH >= 48.0f) ? 5.0f : 4.0f;
    const float leftPitch = barW + 4.0f;

    const float visW = (std::max)(bw, 30.0f);
    const float midX = (x0 + x1) * 0.5f;
    const float barX0 = midX - visW * 0.5f;
    const float barX1 = midX + visW * 0.5f;
    const float barH  = (visW >= 48.0f) ? 5.0f : 4.0f;
    const float botPitch = barH + 4.0f;

    auto drawOneBar = [&](int slot, float frac, float trailFrac, ImU32 fillCol, ImU32 trailCol,
                          ImU32 trackCol, ImU32 frameCol, ImU32 textCol,
                          bool showNum, const char* numText) {
        frac = (std::max)(0.0f, (std::min)(1.0f, frac));
        trailFrac = (std::max)(frac, (std::min)(1.0f, trailFrac));
        if (posMode == 0) {
            const float bx1 = x0 - 5.0f - static_cast<float>(slot) * leftPitch;
            const float bx0 = bx1 - barW;
            dl->AddRectFilled(ImVec2(bx0 - 1.0f, barY0 - 1.0f), ImVec2(bx1 + 1.0f, barY1 + 1.0f),
                              trackCol);
            dl->AddRect(ImVec2(bx0 - 1.0f, barY0 - 1.0f), ImVec2(bx1 + 1.0f, barY1 + 1.0f),
                        frameCol, 0.0f, 0, 1.0f);

            const float trailTop = barY1 - visH * trailFrac;
            const float fillTop  = barY1 - visH * frac;
            if (fillTop - trailTop >= 1.0f)
                dl->AddRectFilled(ImVec2(bx0, trailTop), ImVec2(bx1, fillTop), trailCol);
            if (barY1 - fillTop >= 1.0f) {
                dl->AddRectFilled(ImVec2(bx0, fillTop), ImVec2(bx1, barY1), fillCol);
                if (frac > 0.04f && frac < 0.99f)
                    dl->AddLine(ImVec2(bx0, fillTop), ImVec2(bx1, fillTop),
                                ScaleColLuma(IM_COL32(250, 250, 250, 255), fade), 1.0f);
            }
            if (visH >= 28.0f) {
                for (int q = 1; q <= 3; ++q) {
                    const float qy = barY1 - visH * (0.25f * static_cast<float>(q));
                    dl->AddLine(ImVec2(bx0, qy), ImVec2(bx1, qy), tickCol, 1.0f);
                }
            }

            if (drawText && showNum && numText && numText[0] != '\0') {
                const ImVec2 sz = ImGui::CalcTextSize(numText);
                const float outerLeft =
                    x0 - 5.0f - static_cast<float>(totalSlots - 1) * leftPitch - barW;
                float ty = fillTop - sz.y * 0.5f;
                ty = (std::max)(barY0 - 2.0f, (std::min)(barY1 - sz.y + 2.0f, ty));
                if (std::fabs(ty - lastTextY) < sz.y + 1.0f)
                    ty = lastTextY + sz.y + 1.0f;
                lastTextY = ty;
                DrawOutlinedText(dl, ImVec2(outerLeft - sz.x - 4.0f, ty), textCol, numText);
            }
        } else {
            const float by0 = y1 + 5.0f + static_cast<float>(slot) * botPitch;
            const float by1 = by0 + barH;
            dl->AddRectFilled(ImVec2(barX0 - 1.0f, by0 - 1.0f), ImVec2(barX1 + 1.0f, by1 + 1.0f),
                              trackCol);
            dl->AddRect(ImVec2(barX0 - 1.0f, by0 - 1.0f), ImVec2(barX1 + 1.0f, by1 + 1.0f),
                        frameCol, 0.0f, 0, 1.0f);

            const float trailRight = barX0 + visW * trailFrac;
            const float fillRight  = barX0 + visW * frac;
            if (trailRight - fillRight >= 1.0f)
                dl->AddRectFilled(ImVec2(fillRight, by0), ImVec2(trailRight, by1), trailCol);
            if (fillRight - barX0 >= 1.0f) {
                dl->AddRectFilled(ImVec2(barX0, by0), ImVec2(fillRight, by1), fillCol);
                if (frac > 0.04f && frac < 0.99f)
                    dl->AddLine(ImVec2(fillRight, by0), ImVec2(fillRight, by1),
                                ScaleColLuma(IM_COL32(250, 250, 250, 255), fade), 1.0f);
            }
            if (visW >= 28.0f) {
                for (int q = 1; q <= 3; ++q) {
                    const float qx = barX0 + visW * (0.25f * static_cast<float>(q));
                    dl->AddLine(ImVec2(qx, by0), ImVec2(qx, by1), tickCol, 1.0f);
                }
            }
            const float barEnd = (by1 + 2.0f) - y1;
            if (barEnd > bottomExtent)
                bottomExtent = barEnd;

            if (drawText && showNum && numText && numText[0] != '\0') {
                const ImVec2 sz = ImGui::CalcTextSize(numText);
                const float ty = y1 + 5.0f + static_cast<float>(totalSlots) * botPitch +
                                 static_cast<float>(slot) * (sz.y + 1.0f);
                DrawOutlinedText(dl, ImVec2(midX - sz.x * 0.5f, ty), textCol, numText);
                const float txtEnd = (ty + sz.y + 2.0f) - y1;
                if (txtEnd > bottomExtent)
                    bottomExtent = txtEnd;
            }
        }
    };

    // Slot 0: Health bar (always visible on living characters).
    {
        ImU32 col = ScaleColLuma(HealthGradientColor(hpFrac), fade);
        const ImU32 hpTrack = (hpFrac < 0.99f)
            ? IM_COL32(68, 30, 34, 255)
            : IM_COL32(42, 46, 58, 255);
        const ImU32 hpTrailCol = ScaleColLuma(IM_COL32(255, 215, 200, 255), fade);
        ImU32 hpTxtCol = ScaleColLuma(IM_COL32(248, 248, 248, 255), fade);
        char txt[24]{};
        bool showNum = false;
        if (e.isDowned) {
            col = ScaleColLuma(IM_COL32(235, 55, 55, 255), fade);
            hpTxtCol = ScaleColLuma(IM_COL32(255, 95, 95, 255), fade);
            if (hasLiveHp && effHp > 0 && effHp < effMaxHp)
                std::snprintf(txt, sizeof(txt), "DN %d", effHp);
            else
                std::snprintf(txt, sizeof(txt), "DOWN");
            showNum = true;
        } else if (e.isHealing) {
            const float pulse =
                0.85f + 0.15f * std::sin(static_cast<float>(nowMs % 1000) * 0.006283185f);
            col = ScaleColLuma(IM_COL32(75, 245, 155, 255), fade * pulse);
            hpTxtCol = ScaleColLuma(IM_COL32(120, 255, 175, 255), fade);
            if (hasLiveHp && effHp < effMaxHp)
                std::snprintf(txt, sizeof(txt), "%d+", effHp);
            else
                std::snprintf(txt, sizeof(txt), "HEAL");
            showNum = true;
        } else if (hasLiveHp) {
            if (effHp < effMaxHp) {
                if (e.tmpHp > 0)
                    std::snprintf(txt, sizeof(txt), "%d+%d", effHp, e.tmpHp);
                else
                    std::snprintf(txt, sizeof(txt), "%d", effHp);
                showNum = true;
            } else if ((posMode == 0 ? visH : visW) >= 34.0f) {
                std::snprintf(txt, sizeof(txt), "%d", effHp);
                showNum = true;
            }
        }
        drawOneBar(barsDrawn, hpFrac, tr.hpTrail, col, hpTrailCol, hpTrack, outlineCol, hpTxtCol,
                   showNum, txt);
        ++barsDrawn;
    }

    // Slot 1: Live Armor / Shield bar (server-replicated on all armored enemies).
    if (drawShieldBar) {
        const ImU32 sCol = !armorBroken
            ? ScaleColLuma(ShieldGradientColor(shieldFrac), fade)
            : ScaleColLuma(IM_COL32(235, 65, 65, 255), fade);
        const ImU32 sTrack = armorBroken
            ? IM_COL32(66, 28, 32, 255)
            : IM_COL32(34, 46, 62, 255);
        const ImU32 sTrailCol = ScaleColLuma(IM_COL32(255, 200, 120, 255), fade);
        const ImU32 sFrame = armorBroken
            ? ScaleColLuma(IM_COL32(235, 65, 65, 255), fade)
            : outlineCol;
        const ImU32 sTxtCol = armorBroken
            ? ScaleColLuma(IM_COL32(255, 95, 95, 255), fade)
            : ScaleColLuma(IM_COL32(130, 220, 255, 255), fade);
        char txt[24]{};
        bool showNum = false;
        if (armorBroken) {
            std::snprintf(txt, sizeof(txt), "0 AR");
            showNum = true;
        } else if (curShield < effMaxShield || (posMode == 0 ? visH : visW) >= 28.0f) {
            std::snprintf(txt, sizeof(txt), "%d AR", curShield);
            showNum = true;
        }
        drawOneBar(barsDrawn, shieldFrac, tr.shieldTrail, sCol, sTrailCol, sTrack, sFrame, sTxtCol,
                   showNum, txt);
        ++barsDrawn;
    }

    if (outBottomExtent)
        *outBottomExtent = bottomExtent;
    return barsDrawn;
}

inline void DrawBadgePill(ImDrawList* dl, float x, float y, const char* text,
                          ImU32 accentCol, float& outWidth)
{
    const ImVec2 sz = ImGui::CalcTextSize(text);
    const float padX = 4.0f;
    const float padY = 1.0f;
    const float w = sz.x + padX * 2.0f;
    const float h = sz.y + padY * 2.0f;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(12, 16, 26, 255), 3.0f);
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), accentCol, 3.0f, 0, 1.0f);
    dl->AddText(ImVec2(x + padX, y + padY), accentCol, text);
    outWidth = w;
}

// Motion
//
// entity+0x28 is not a velocity - two entities held 101.0 there for fifteen
// seconds without moving, so it is a per-entity constant. Everything downstream
// of it was therefore fed a fixed number: the fifty-millisecond prediction never
// moved the box, and the lean vector was the same length whether the player was
// sprinting or standing.
//
// Velocity is measured instead, from the position history this tracker already
// keeps, and smoothed. That number is real, so the prediction cancels the lag
// between the read and the frame, and the lean points where the body is actually
// going.
//
// Cadence is time-driven, not distance-driven. Distance-driven looked correct
// on paper and blurred on screen: the old rate was 1.6 radians per world unit,
// and at a sprint of 80 units per second that is 128 rad/s - twenty gait cycles
// a second. Real cadence barely changes with speed; stride length does. A walk
// is about 1.35 Hz, a sprint about 1.7 Hz, and the eye reads that rate long
// before it reads the feet.
// ---------------------------------------------------------------------------
struct MotionState {
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float vel[3] = { 0.0f, 0.0f, 0.0f };   // world units per second, smoothed
    float fwd[3] = { 0.0f, 0.0f, 1.0f };   // last direction of travel, unit
    float speed = 0.0f;
    float phase = 0.0f;
    float amp = 0.0f;
    double sec = 0.0;
    bool primed = false;
};

std::unordered_map<uint32_t, MotionState> g_motion;

struct VehRiderState {
    ULONGLONG firstSeen = 0;
    ULONGLONG lastSeen = 0;
    ULONGLONG lastActiveAt = 0;
    ULONGLONG anchorTime = 0;
    float anchorPos[3]{};
    float lastYaw = 0.0f;
    bool hadPawn = false;
    bool active = false;
    // Last frame a real character was resolved inside this vehicle. Held so a
    // player who just climbed out does not come straight back as a synthetic
    // ghost rider sitting in the seat he left.
    ULONGLONG coveredAt = 0;
    // Last frame an unmatched humanoid rig stood in or around the hull. A
    // synthetic rider is a guess that somebody is in the car, and this is the
    // only witness that can back the guess: it survives the couple of frames a
    // rig spends streaming, and it never fires for a car nobody is sitting in.
    ULONGLONG rigNearAt = 0;
};

std::unordered_map<uint32_t, VehRiderState> g_vehRiders;

// Per-character seat confirmation: which vehicle the pawn was last seen
// actually sitting in, and where both of them were at that moment. The vehicle
// id in the pawn's dict is not enough on its own - it survives the ride - so
// the attachment is only honoured while this record backs it up.
//
// seatMs is the last frame the pawn was proven AT a seat. seenMs is the last
// frame the latch was honoured at all (seated proof or frozen-rider
// continuation), and it is what the cache pruner uses: a rider frozen at the
// boarding point never refreshes seatMs, so the old 30 s prune dropped his
// latch mid-drive and his box stayed at the entry point while the car left.
struct SeatLatch {
    uint32_t  vehId = 0;
    ULONGLONG seatMs = 0;          // last frame the pawn was proven at a seat
    ULONGLONG seenMs = 0;          // last frame this latch was honoured
    float     pawnAt[3]{};         // pawn origin when the latch was refreshed
    float     vehAt[3]{};          // vehicle origin at the same moment
    float     prevPawnPos[3]{};    // previous frame raw pawn origin (independent exit test)
    float     prevVehPos[3]{};     // previous frame vehicle origin
    bool      hasPrev = false;
};

std::unordered_map<uint32_t, SeatLatch> g_seatLatch;

// Defined with the other status helpers; declared here so the rider resolver
// can record seat transitions when the overlay is running with --debug.
void WriteStatusLog(const char* fmt, ...);

double NowSeconds()
{
    static const double invFreq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? (1.0 / static_cast<double>(f.QuadPart)) : 0.0;
    }();
    if (invFreq > 0.0) {
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * invFreq;
    }
    return static_cast<double>(GetTickCount64()) / 1000.0;
}

// One update per entity per frame. Returns the state the draw calls use, so the
// box, the lean and the gait are all reading the same motion in the same frame.
const MotionState& MotionUpdate(uint32_t id, const float pos[3])
{
    const double now = NowSeconds();
    auto& m = g_motion[id];

    if (!m.primed) {
        std::memcpy(m.pos, pos, sizeof(m.pos));
        m.sec = now;
        m.primed = true;
        return m;
    }

    const float dt = static_cast<float>(now - m.sec);

    // Sub-millisecond back-to-back calls keep the previous anchor intact so no
    // displacement is lost; long stalls re-anchor without spiking velocity.
    if (dt < 0.0005f)
        return m;
    if (dt > 0.5f) {
        std::memcpy(m.pos, pos, sizeof(m.pos));
        m.sec = now;
        return m;
    }

    const float dx = pos[0] - m.pos[0];
    const float dy = pos[1] - m.pos[1];
    const float dz = pos[2] - m.pos[2];
    const float moved = std::sqrt(dx * dx + dy * dy + dz * dz);

    // Respawn, streaming-in and the settle jump all land here: forty metres
    // between two frames is not a player running, and averaging it into the
    // velocity would throw the box across the map for a second afterwards.
    if (moved > 400.0f) {
        std::memcpy(m.pos, pos, sizeof(m.pos));
        m.sec = now;
        return m;
    }

    const float inv = 1.0f / dt;

    // Frame-rate-independent fast exponential velocity filter (~35 ms time constant)
    // so vehicle accelerations, turns, and stops settle with minimal lag at any Hz.
    const float k = 1.0f - std::exp(-dt * 28.0f);
    m.vel[0] += (dx * inv - m.vel[0]) * k;
    m.vel[1] += (dy * inv - m.vel[1]) * k;
    m.vel[2] += (dz * inv - m.vel[2]) * k;
    m.speed = std::sqrt(m.vel[0] * m.vel[0] + m.vel[1] * m.vel[1] +
                        m.vel[2] * m.vel[2]);

    // The direction the body is travelling, taken from this frame's movement
    // rather than from the smoothed velocity. The smoothed vector trails by
    // about three frames, and three frames of trail on the shoulders is what
    // made the figure look like it was sliding sideways through a turn.
    //
    // Measured, not read: entity+0x44 is a yaw but its axis convention was never
    // verified, and a wrong convention turns the shoulders ninety degrees.
    // Velocity cannot be wrong about which way a body is going, because it is
    // where the body went.
    const float flatMoved = std::sqrt(dx * dx + dz * dz);
    if (flatMoved > 0.05f) {
        const float wantX = dx / flatMoved;
        const float wantZ = dz / flatMoved;
        m.fwd[0] += (wantX - m.fwd[0]) * 0.60f;
        m.fwd[2] += (wantZ - m.fwd[2]) * 0.60f;
        const float flat = std::sqrt(m.fwd[0] * m.fwd[0] + m.fwd[2] * m.fwd[2]);
        if (flat > 0.0001f) {
            m.fwd[0] /= flat;
            m.fwd[2] /= flat;
        } else {
            m.fwd[0] = 0.0f;
            m.fwd[2] = 1.0f;
        }
    }
    m.fwd[1] = 0.0f;

    std::memcpy(m.pos, pos, sizeof(m.pos));
    m.sec = now;

    // Cadence, driven by ground covered rather than by the clock.
    //
    // A time-driven phase runs at a fixed rate whatever the player is doing, so
    // the legs keep their own rhythm while the body accelerates, and the figure
    // reads as skating. Driving the phase by distance makes a stride a stride:
    // the feet advance exactly as far as the body did, at any speed.
    //
    // Stride length grows with speed the way a real one does - a walk takes
    // short steps quickly, a sprint takes long ones - then clamps so a
    // teleport-sized frame cannot spin the legs.
    const float stride = (std::max)(12.0f, (std::min)(34.0f, m.speed * 0.55f));
    const float strideMoved = (moved > 200.0f) ? 0.0f : moved;
    m.phase += (strideMoved / stride) * 6.2831853f;
    if (m.phase > 6.2831853f)
        m.phase -= 6.2831853f;

    // Fast attack so a player who starts running has a gait immediately; a
    // faster release so the legs stop dead when he does, which is the frame
    // that reads worst when it is wrong.
    const float want = (m.speed > 4.0f) ? 1.0f : 0.0f;
    m.amp += (want - m.amp) * ((want > m.amp) ? 0.40f : 0.50f);

    return m;
}

// Drop entries for entities that left the match, so the map does not grow for
// the length of a session.
void MotionPrune()
{
    const double now = NowSeconds();
    for (auto it = g_motion.begin(); it != g_motion.end(); ) {
        if (now - it->second.sec > 5.0)
            it = g_motion.erase(it);
        else
            ++it;
    }
}
