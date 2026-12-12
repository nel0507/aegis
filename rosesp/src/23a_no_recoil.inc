// ---------------------------------------------------------------------------
// No recoil - standalone
//
// Recoil in this engine lands on the same angles the camera is built from: by
// the time a frame is on screen the kick *is* the view. There is no punch field
// to read and the camera-vs-pawn offset cannot see it - that difference is the
// body-follow lag, not the shot. So the only thing left to measure from outside
// is the kick's own signature: a camera step upward that is faster than a hand
// can slew the mouse.
//
// This is a per-frame high-pass on the view angles. While the trigger is held,
// pitch that rises above the player's own learned aim rate is treated as recoil
// and pushed straight back through relative mouse counts. The horizontal
// component of that same frame is cancelled in proportion to how much of the
// pitch step was attributed to the kick, so a shot that climbs up-and-left
// loses both, while the player's smooth tracking - which never crosses the gate
// - is left alone.
//
// What the gate does not catch (a slow, sustained climb of a few tenths of a
// degree per frame) is still owed: it goes into a pending pool that every later
// frame drains, so a gradual kick is cancelled by the end of the burst instead
// of being lost below the deadband. The pool is emptied when the trigger comes
// up, so nothing leaks into the next burst.
//
// It runs on the fire button alone (no target, no aim key), stands down on any
// frame another feature owns the view, and touches nothing those features read
// or write.
// ---------------------------------------------------------------------------

bool      g_nrHavePrev = false;     // previous tick's view angles are valid
float     g_nrPrevYawDeg = 0.0f;
float     g_nrPrevPitchDeg = 0.0f;
float     g_nrAimRateDeg = 6.0f;    // learned player aim rate, deg/sec
float     g_nrPendingYawDeg = 0.0f; // drift detected but not yet pushed back
float     g_nrPendingPitchDeg = 0.0f;
ULONGLONG g_nrLastMs = 0;

// A frame this large is a respawn, a seat change, a spectate switch or a hard
// flick - never a shot's recoil. Jumping the view there would be worse than
// leaving it.
constexpr float kNoRecoilMaxStepDeg    = 10.0f;
constexpr float kNoRecoilMaxYawStepDeg = 25.0f;
constexpr float kNoRecoilMaxKickDeg    = 8.0f;
constexpr float kNoRecoilMaxPendingDeg = 20.0f;
constexpr float kNoRecoilMaxCounts     = 120.0f;

void ResetNoRecoilRuntime()
{
    g_nrHavePrev = false;
    g_nrPrevYawDeg = 0.0f;
    g_nrPrevPitchDeg = 0.0f;
    g_nrPendingYawDeg = 0.0f;
    g_nrPendingPitchDeg = 0.0f;
    g_nrLastMs = 0;
}

// View angles exactly as the engine built them for this frame: same extraction
// the aimbot uses, so both features read the same numbers off the same basis.
bool ReadNoRecoilViewAngles(const Camera& cam, float& outYawDeg, float& outPitchDeg)
{
    const float fLen = std::sqrt(cam.basis[6] * cam.basis[6] +
                                 cam.basis[7] * cam.basis[7] +
                                 cam.basis[8] * cam.basis[8]);
    if (!(fLen > 1.0e-5f))
        return false;

    outYawDeg = std::atan2(cam.basis[6] / fLen, cam.basis[8] / fLen) * kRadToDeg;
    outPitchDeg = std::asin((std::max)(-1.0f, (std::min)(1.0f, cam.basis[7] / fLen))) * kRadToDeg;
    return std::isfinite(outYawDeg) && std::isfinite(outPitchDeg);
}

// viewOwned: the aimbot or telekill is steering the camera this frame. Their
// own math already accounts for the kick, and a second compensator pushing
// against them is how a clean build starts shaking.
void UpdateNoRecoil(const Camera& cam, Settings& settings, int width, int height,
                    bool viewOwned, bool foreground)
{
    float camYawDeg = 0.0f;
    float camPitchDeg = 0.0f;

    if (!settings.noRecoil || settings.noRecoilStrength <= 0.0f || !cam.valid ||
        !settings.localPlayerId ||
        !ReadNoRecoilViewAngles(cam, camYawDeg, camPitchDeg)) {
        ResetNoRecoilRuntime();
        return;
    }

    const ULONGLONG nowMs = GetTickCount64();
    double dtSec = (g_nrLastMs != 0 && nowMs > g_nrLastMs)
        ? static_cast<double>(nowMs - g_nrLastMs) / 1000.0
        : (1.0 / 60.0);
    if (dtSec < (1.0 / 240.0))
        dtSec = 1.0 / 240.0;
    if (dtSec > 0.25)
        dtSec = 0.25;
    g_nrLastMs = nowMs;

    if (!g_nrHavePrev) {
        g_nrPrevYawDeg = camYawDeg;
        g_nrPrevPitchDeg = camPitchDeg;
        g_nrHavePrev = true;
        g_nrPendingYawDeg = 0.0f;
        g_nrPendingPitchDeg = 0.0f;
        return;
    }

    const float dYawDeg = NormalizeYawDeg(camYawDeg - g_nrPrevYawDeg);
    const float dPitchDeg = camPitchDeg - g_nrPrevPitchDeg;
    g_nrPrevYawDeg = camYawDeg;
    g_nrPrevPitchDeg = camPitchDeg;

    const bool firing = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);

    // Learn what a hand on the mouse looks like while the trigger is up. This is
    // the whole calibration: a low-sensitivity player and a high-sensitivity one
    // get different gates without a slider for it, and the gate tracks however
    // the player actually aims instead of a number guessed at the bench.
    if (!firing) {
        const float rate = std::fabs(dPitchDeg) / static_cast<float>(dtSec);
        if (std::isfinite(rate) && rate < 400.0f)
            g_nrAimRateDeg += (rate - g_nrAimRateDeg) * 0.05f;
        g_nrAimRateDeg = (std::max)(2.0f, (std::min)(30.0f, g_nrAimRateDeg));
    }

    if (!firing || viewOwned || g_menuOpen || !foreground) {
        g_nrPendingYawDeg = 0.0f;
        g_nrPendingPitchDeg = 0.0f;
        return;
    }

    // Anything above this rate is not a hand: an additive margin keeps a player
    // who barely aims from getting a gate so low that ordinary tracking is
    // cancelled, and the proportional part keeps a fast player's own flicks out
    // of it. Above 1.0 the strength slider tightens the gate instead of
    // over-pulling - a view dragged below where the player left it is a worse
    // bug than a kick that comes back at all.
    const float cancelScale = (std::min)(1.0f, settings.noRecoilStrength);
    const float gateScale = (std::max)(1.0f, settings.noRecoilStrength);
    const float gateDegPerSec =
        (std::max)(5.0f, (std::min)(45.0f, g_nrAimRateDeg * 1.25f + 3.0f)) / gateScale;
    const float slewDeg = gateDegPerSec * static_cast<float>(dtSec);

    if (dPitchDeg > slewDeg &&
        dPitchDeg <= kNoRecoilMaxStepDeg &&
        std::fabs(dYawDeg) <= kNoRecoilMaxYawStepDeg) {
        const float kickDeg = (std::min)(dPitchDeg - slewDeg, kNoRecoilMaxKickDeg);
        const float share = (dPitchDeg > 1.0e-4f) ? (std::min)(1.0f, kickDeg / dPitchDeg) : 1.0f;
        g_nrPendingPitchDeg += kickDeg * cancelScale;
        g_nrPendingYawDeg += dYawDeg * share * cancelScale;
        g_nrPendingPitchDeg = (std::max)(0.0f, (std::min)(kNoRecoilMaxPendingDeg,
                                                          g_nrPendingPitchDeg));
        g_nrPendingYawDeg = (std::max)(-kNoRecoilMaxPendingDeg,
                                       (std::min)(kNoRecoilMaxPendingDeg, g_nrPendingYawDeg));
    }

    if (std::fabs(g_nrPendingPitchDeg) < 0.005f && std::fabs(g_nrPendingYawDeg) < 0.005f)
        return;

    // Live projection, so ADS and scopes convert degrees to counts at the same
    // focal length the game is drawing with, and the aimbot's mouse gain (which
    // is the calibrated counts-per-pixel for this game) carries the scale.
    const float projX = (cam.proj[0] > 0.05f) ? cam.proj[0] : 1.0f;
    const float projY = (cam.proj[5] > 0.05f) ? cam.proj[5] : 1.0f;
    const float pxPerDegX = projX * static_cast<float>(width) * 0.5f * kDegToRad;
    const float pxPerDegY = projY * static_cast<float>(height) * 0.5f * kDegToRad;
    const float gain = (std::max)(0.35f, (std::min)(3.0f, settings.aimGain));

    // Opposite the drift. A view that climbed needs to go down (mouse dy is
    // positive down); a view that slid right needs to go left.
    float moveX = -g_nrPendingYawDeg * pxPerDegX * gain;
    float moveY = g_nrPendingPitchDeg * pxPerDegY * gain;

    if (!std::isfinite(moveX) || !std::isfinite(moveY)) {
        g_nrPendingYawDeg = 0.0f;
        g_nrPendingPitchDeg = 0.0f;
        return;
    }

    moveX = (std::max)(-kNoRecoilMaxCounts, (std::min)(kNoRecoilMaxCounts, moveX));
    moveY = (std::max)(-kNoRecoilMaxCounts, (std::min)(kNoRecoilMaxCounts, moveY));

    // Same 0.65-count gate the aimbot uses: a half count must not alternate
    // +1 / -1 between adjacent frames. What is below it stays in the pool.
    auto quantize = [](float v) -> LONG {
        if (std::fabs(v) < 0.65f)
            return 0;
        return static_cast<LONG>(std::lround(v));
    };
    const LONG dx = quantize(moveX);
    const LONG dy = quantize(moveY);

    if (dx == 0 && dy == 0)
        return;

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    if (SendInput(1, &in, sizeof(INPUT)) != 1)
        return;

    // Take out of the pool exactly the drift the counts actually moved, so the
    // unrounded remainder is retried next frame instead of being dropped.
    g_nrPendingPitchDeg -= static_cast<float>(dy) / (pxPerDegY * gain);
    g_nrPendingYawDeg -= static_cast<float>(-dx) / (pxPerDegX * gain);
    if (std::fabs(g_nrPendingPitchDeg) < 0.002f)
        g_nrPendingPitchDeg = 0.0f;
    if (std::fabs(g_nrPendingYawDeg) < 0.002f)
        g_nrPendingYawDeg = 0.0f;
}
