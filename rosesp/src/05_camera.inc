// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------

struct Camera {
    float eye[3]{};
    float basis[9]{};     // right, up, forward, each three floats
    float view[16]{};     // row-vector world -> view
    float proj[16]{};
    uint64_t holder = 0;             // camera+0x38, live SpaceNode resolved each tick
    uint64_t cameraObj = 0;          // live camera object (B)
    uint64_t projectionObject = 0;   // camera+0x78, owns the live projection
    bool projFromEngine = false;
    bool valid = false;
};

// Row-vector convention: v_view[c] = sum over r of v[r] * m[r * 4 + c].
// The basis vector for output axis c therefore belongs in COLUMN c. Writing
// the triple into the rows instead transposes the camera, which still produces
// a coherent-looking scene but puts everything in the wrong place.
void BuildView(Camera& cam)
{
    std::memset(cam.view, 0, sizeof(cam.view));
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            cam.view[r * 4 + c] = cam.basis[c * 3 + r];

    cam.view[15] = 1.0f;
    for (int c = 0; c < 3; ++c) {
        cam.view[12 + c] = -(cam.eye[0] * cam.basis[c * 3 + 0] +
                             cam.eye[1] * cam.basis[c * 3 + 1] +
                             cam.eye[2] * cam.basis[c * 3 + 2]);
    }
}

void BuildProjection(Camera& cam, int width, int height)
{
    const float fov = kFovYDegrees * 3.14159265358979f / 180.0f;
    const float aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height)
                                    : 16.0f / 9.0f;
    const float ph = 1.0f / std::tan(fov * 0.5f);
    const float pw = ph / aspect;

    std::memset(cam.proj, 0, sizeof(cam.proj));
    cam.proj[0]  = pw;
    cam.proj[5]  = ph;
    cam.proj[10] = kFarPlane / (kFarPlane - kNearPlane);
    cam.proj[11] = 1.0f;
    cam.proj[14] = -kNearPlane * kFarPlane / (kFarPlane - kNearPlane);
}

bool ReadEngineProjection(const Camera& cam, float out[16])
{
    if (!cam.projectionObject)
        return false;
    if (!ReadMem(cam.projectionObject + kProjectionMatrix, out, sizeof(float) * 16))
        return false;

    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(out[i]))
            return false;

    // Same shape the engine builds: w lands in m[11], m[15] is zero, and the
    // two fov terms are positive. Anything else means the object moved or the
    // camera is mid-rebuild, and a stale projection is worse than a fallback.
    if (std::fabs(out[11] - 1.0f) > 0.05f || std::fabs(out[15]) > 0.05f)
        return false;
    if (out[0] < 0.05f || out[5] < 0.05f || out[0] > 20.0f || out[5] > 20.0f)
        return false;
    return true;
}

bool ResolveCamera(Camera& cam)
{
    uint64_t reg = 0, space = 0, a9 = 0, camera = 0, holder = 0;
    if (!Read(g_base + kRegistryRva, reg) || !PlausiblePointer(reg))
        return false;
    if (!Read(reg + kRegistrySpace, space) || !PlausiblePointer(space))
        return false;
    if (!Read(space + kSpaceCamera, a9) || !PlausiblePointer(a9))
        return false;
    if (!Read(a9 + kCameraFromSpace, camera) || !PlausiblePointer(camera))
        return false;
    if (!Read(camera + kHolderFromCamera, holder) || !PlausiblePointer(holder))
        return false;
    cam.holder = holder;
    cam.cameraObj = camera;

    uint64_t projectionObject = 0;
    if (Read(camera + kCameraProjectionObj, projectionObject) &&
        PlausiblePointer(projectionObject))
        cam.projectionObject = projectionObject;

    uint8_t holderCamBuf[0x3C]{};
    if (!ReadMem(holder + kHolderEye, holderCamBuf, sizeof(holderCamBuf)))
        return false;
    std::memcpy(cam.eye, holderCamBuf + 0x00, sizeof(cam.eye));
    std::memcpy(cam.basis, holderCamBuf + (kHolderBasis - kHolderEye), sizeof(cam.basis));

    for (int i = 0; i < 9; ++i) {
        if (!std::isfinite(cam.basis[i]) || std::fabs(cam.basis[i]) > 4.0f)
            return false;
    }

    // A basis that is not orthonormal means the object is mid-update or the
    // offset has shifted under a patch. Refusing here is better than drawing
    // boxes from a half-written transform.
    const float rr = cam.basis[0] * cam.basis[0] + cam.basis[1] * cam.basis[1] +
                     cam.basis[2] * cam.basis[2];
    const float uu = cam.basis[3] * cam.basis[3] + cam.basis[4] * cam.basis[4] +
                     cam.basis[5] * cam.basis[5];
    const float ff = cam.basis[6] * cam.basis[6] + cam.basis[7] * cam.basis[7] +
                     cam.basis[8] * cam.basis[8];
    if (std::fabs(rr - 1.0f) > 0.05f || std::fabs(uu - 1.0f) > 0.05f ||
        std::fabs(ff - 1.0f) > 0.05f)
        return false;

    BuildView(cam);
    cam.valid = true;
    return true;
}
