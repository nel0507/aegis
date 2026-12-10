// ---------------------------------------------------------------------------
// Radar
//
// Top-down, rotated so the camera's forward points up. The rotation comes from
// the camera basis, which is the one orientation in this whole program that has
// been verified against the engine - entity yaw never has, and a radar built on
// an unverified yaw would rotate the world by ninety degrees the first time it
// mattered.
//
// Every dot is the same position the boxes are drawn from, in the same frame, so
// the two views cannot disagree. A dot that is missing here is a box that is
// missing there, which makes the radar a second opinion rather than a second
// implementation.
// ---------------------------------------------------------------------------
void DrawRadar(ImDrawList* dl, const Settings& s, const Camera& cam,
               const EntityList& entities, const float localPos[3],
               bool haveLocal, int width, int height)
{
    if (!s.showRadar || s.radarSize < 40.0f || s.radarRange < 1.0f)
        return;

    const float radius = s.radarSize * 0.5f;
    const ImVec2 mid(radius + 16.0f, radius + 16.0f);
    if (mid.x + radius > static_cast<float>(width) ||
        mid.y + radius > static_cast<float>(height))
        return;

    const ImU32 ring = ToU32(s.radarColor);
    const ImU32 dim = IM_COL32(120, 130, 125, 90);

    dl->AddCircleFilled(mid, radius, IM_COL32(8, 12, 10, 170), 64);
    dl->AddCircle(mid, radius, ring, 64, 1.6f);

    // Quarter rings, so a dot's distance is readable without a number on it.
    for (int i = 1; i <= 3; ++i) {
        const float rr = radius * (0.25f * static_cast<float>(i));
        dl->AddCircle(mid, rr, dim, 48, 1.0f);
        if (s.radarShowRings && radius >= 65.0f) {
            char rb[16]{};
            const float meters = (s.radarRange * 0.1f) * (0.25f * static_cast<float>(i));
            std::snprintf(rb, sizeof(rb), "%.0fm", meters);
            dl->AddText(ImVec2(mid.x + 3.0f, mid.y - rr + 1.0f),
                        IM_COL32(150, 165, 185, 220), rb);
        }
    }
    dl->AddLine(ImVec2(mid.x - radius, mid.y), ImVec2(mid.x + radius, mid.y), dim, 1.0f);
    dl->AddLine(ImVec2(mid.x, mid.y - radius), ImVec2(mid.x, mid.y + radius), dim, 1.0f);

    // Camera right and forward, flattened to the ground plane. forward points up
    // the radar, right points across it.
    float fx = cam.basis[6], fz = cam.basis[8];
    float rx = cam.basis[0], rz = cam.basis[2];
    const float fl = std::sqrt(fx * fx + fz * fz);
    const float rl = std::sqrt(rx * rx + rz * rz);
    if (fl < 1e-4f || rl < 1e-4f)
        return;
    fx /= fl; fz /= fl;
    rx /= rl; rz /= rl;

    // A view cone, so the radar says which way the screen is looking.
    dl->AddTriangleFilled(
        mid,
        ImVec2(mid.x - radius * 0.30f, mid.y - radius * 0.92f),
        ImVec2(mid.x + radius * 0.30f, mid.y - radius * 0.92f),
        IM_COL32(40, 70, 55, 90));

    if (!haveLocal)
        return;

    const float range = s.radarRange;
    const float r2 = range * range;
    const ImU32 charCol = ToU32(s.boxColor);
    const ImU32 vehCol = ToU32(s.vehicleColor);
    const ImU32 friendCol = ToU32(s.friendColor);
    const ImU32 downedCol = ToU32(s.downedColor);
    const ImU32 botCol = ToU32(s.botColor);
    const ImU32 visCol = ToU32(s.visColor);
    const ImU32 occCol = ToU32(s.occColor);

    for (const auto& e : entities.items) {
        if (e.id == s.localPlayerId)
            continue;
        if (!e.isVehicle && !e.isProp) {
            if ((s.teamFilter && e.isTeammate) || e.isDead || e.isObserver || e.inPlane)
                continue;
            if (s.skipBots && e.isBot)
                continue;
        }
        const float dx = e.pos[0] - localPos[0];
        const float dz = e.pos[2] - localPos[2];
        if (dx * dx + dz * dz > r2)
            continue;
        if (s.maxDistance > 0 && e.distance > static_cast<float>(s.maxDistance))
            continue;

        // World offset to radar pixels: forward up, right across.
        const float fwd = dx * fx + dz * fz;
        const float rgt = dx * rx + dz * rz;
        const ImVec2 at(mid.x + (rgt / range) * radius,
                        mid.y - (fwd / range) * radius);

        if (e.isVehicle) {
            if (s.hideVehicles)
                continue;

            // An occupied car is not the same threat as a parked one, and on a
            // top-down view the two look identical without a mark.
            bool occupied = false;
            for (const auto& o : entities.items) {
                if (o.isVehicle || o.isProp)
                    continue;
                if (!IsCharacter(o, s.localPlayerId))
                    continue;
                const float ox = o.pos[0] - e.pos[0];
                const float oy = o.pos[1] - e.pos[1];
                const float oz = o.pos[2] - e.pos[2];
                if (ox * ox + oz * oz < kRiderRadius * kRiderRadius &&
                    (std::fabs)(oy) < kRiderUp) {
                    occupied = true;
                    break;
                }
            }
            dl->AddRectFilled(ImVec2(at.x - 2.5f, at.y - 2.5f),
                              ImVec2(at.x + 2.5f, at.y + 2.5f), vehCol);
            if (occupied)
                dl->AddCircle(at, 5.5f, charCol, 12, 1.5f);
        } else if (e.isProp) {
            continue;
        } else {
            ImU32 dotCol = charCol;
            if (e.friendly)
                dotCol = friendCol;
            else if (e.isDowned)
                dotCol = downedCol;
            else if (s.teamColorMode && e.teamId > 0)
                dotCol = TeamIdColor(e.teamId);
            else if (s.visColorSplit)
                dotCol = IsEntityRigVisible(e) ? visCol : occCol;
            else if (e.isBot)
                dotCol = botCol;

            if (s.radarShowFacing) {
                float efx = 0.0f, efz = 0.0f;
                if (GetEntityHorizontalForward(e, efx, efz)) {
                    // Project enemy horizontal forward into camera-relative radar axes.
                    const float df = efx * fx + efz * fz;
                    const float dr = efx * rx + efz * rz;
                    const float dlen = std::sqrt(df * df + dr * dr);
                    if (dlen > 1e-3f) {
                        const float ux = dr / dlen;
                        const float uy = -df / dlen;
                        const ImVec2 tip(at.x + ux * 10.0f, at.y + uy * 10.0f);
                        const ImVec2 wL(at.x + ux * 8.5f - uy * 4.0f, at.y + uy * 8.5f + ux * 4.0f);
                        const ImVec2 wR(at.x + ux * 8.5f + uy * 4.0f, at.y + uy * 8.5f - ux * 4.0f);
                        dl->AddTriangleFilled(at, wL, wR, ScaleColLuma(dotCol, 0.55f));
                        dl->AddLine(at, tip, dotCol, 1.3f);
                    }
                }
            }
            dl->AddCircleFilled(at, 3.2f, dotCol, 10);
            dl->AddCircle(at, 3.2f, IM_COL32(16, 16, 16, 255), 10, 1.0f);
        }
    }

    // You, at the centre, pointing up.
    dl->AddTriangleFilled(ImVec2(mid.x, mid.y - 5.0f),
                          ImVec2(mid.x - 4.0f, mid.y + 4.0f),
                          ImVec2(mid.x + 4.0f, mid.y + 4.0f), ToU32(s.localColor));
}
