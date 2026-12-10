// ---------------------------------------------------------------------------
// Off-screen arrows
//
// Pinned to the edge of the screen, pointing at an entity the projection placed
// outside it. The direction is not guessed: it is the vector from screen centre
// to where the projection actually put him, so the arrow and the radar and the
// box all come from the same number.
// ---------------------------------------------------------------------------
void DrawOffscreenArrow(ImDrawList* dl, float width, float height,
                        float sx, float sy, ImU32 colour,
                        float distMeters, bool showDist, bool aimingAlert)
{
    const float cx = width * 0.5f;
    const float cy = height * 0.5f;
    const float dx = sx - cx;
    const float dy = sy - cy;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.0f || width < 80.0f || height < 80.0f)
        return;

    const float ux = dx / len;
    const float uy = dy / len;

    // Proximity factor: closer off-screen threats render brighter & slightly larger.
    const float prox = 1.0f - (std::max)(0.0f, (std::min)(1.0f, (distMeters - 15.0f) / 85.0f));
    const ImU32 finalCol = aimingAlert
        ? IM_COL32(255, 55, 55, 255)
        : ScaleColLuma(colour, 0.55f + 0.55f * prox);

    // Walk out from the centre until one axis hits the margin, which pins the
    // arrow to the edge without letting it land in a corner it does not belong
    // in.
    const float margin = 36.0f;
    const float hx = cx - margin;
    const float hy = cy - margin;
    const float t = (std::min)(hx / ((std::fabs)(ux) + 1.0e-4f),
                               hy / ((std::fabs)(uy) + 1.0e-4f));
    const ImVec2 tip(cx + ux * t, cy + uy * t);

    const float size = (aimingAlert ? 14.0f : (9.5f + 4.0f * prox));
    const ImVec2 base(tip.x - ux * size, tip.y - uy * size);
    const ImVec2 left(base.x - uy * size * 0.58f, base.y + ux * size * 0.58f);
    const ImVec2 right(base.x + uy * size * 0.58f, base.y - ux * size * 0.58f);

    dl->AddTriangleFilled(tip, left, right, finalCol);
    dl->AddTriangle(tip, left, right, IM_COL32(16, 16, 16, 255), aimingAlert ? 1.8f : 1.0f);

    if (showDist && distMeters > 0.5f) {
        char distBuf[20]{};
        std::snprintf(distBuf, sizeof(distBuf), aimingAlert ? "! %.0fm" : "%.0fm", distMeters);
        const ImVec2 dsz = ImGui::CalcTextSize(distBuf);
        const ImVec2 labelPos(base.x - ux * 16.0f - dsz.x * 0.5f,
                              base.y - uy * 16.0f - dsz.y * 0.5f);
        DrawOutlinedText(dl, labelPos, finalCol, distBuf);
    }
}
