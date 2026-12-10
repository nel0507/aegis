// ---------------------------------------------------------------------------
// Projection
// ---------------------------------------------------------------------------

struct ScreenPoint {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    bool behind = true;
};

ScreenPoint WorldToScreen(const Camera& cam, const float world[3])
{
    ScreenPoint sp;
    const float v[4] = { world[0], world[1], world[2], 1.0f };

    float view[4]{};
    for (int c = 0; c < 4; ++c)
        view[c] = v[0] * cam.view[0 * 4 + c] + v[1] * cam.view[1 * 4 + c] +
                  v[2] * cam.view[2 * 4 + c] + v[3] * cam.view[3 * 4 + c];

    sp.w = view[2];
    if (view[2] <= 0.001f)
        return sp;

    float clip[4]{};
    for (int c = 0; c < 4; ++c)
        clip[c] = view[0] * cam.proj[0 * 4 + c] + view[1] * cam.proj[1 * 4 + c] +
                  view[2] * cam.proj[2 * 4 + c] + view[3] * cam.proj[3 * 4 + c];

    if (clip[3] <= 0.001f)
        return sp;

    sp.behind = false;
    sp.x = clip[0] / clip[3];
    sp.y = clip[1] / clip[3];
    return sp;
}

    // Projects a world-space joint into viewport pixel space and clips behind-camera
    // or offscreen coordinates. Returns false if the joint must not be drawn.
    bool WorldToScreenClipped(const Camera& cam, const float world[3],
                            int width, int height, ImVec2& out)
    {
        if (!std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2]))
            return false;
        const ScreenPoint sp = WorldToScreen(cam, world);
        if (sp.behind || !std::isfinite(sp.x) || !std::isfinite(sp.y))
            return false;
        const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
        const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
        if (!std::isfinite(sx) || !std::isfinite(sy))
            return false;
        if (sx < 0.0f || sx > static_cast<float>(width) ||
            sy < 0.0f || sy > static_cast<float>(height))
            return false;
        out = ImVec2(sx, sy);
        return true;
}
