// ---------------------------------------------------------------------------
// Fallback skeleton
// ---------------------------------------------------------------------------

void BuildDistantFallbackSkeleton(const Entity& e, float bodyH, float boxOffset,
                                  const float visShift[3], LiveSkeletonPose& pose)
{
    pose = LiveSkeletonPose{};
    const float h = (std::max)(4.0f, bodyH);
    const float baseX = e.pos[0] + visShift[0];
    const float baseY = e.pos[1] + h * kOriginFraction + boxOffset + visShift[1];
    const float baseZ = e.pos[2] + visShift[2];

    float fx = 0.0f, fz = 1.0f;
    float phase = 0.0f, amp = 0.0f;
    auto moIt = g_motion.find(e.id);
    if (moIt != g_motion.end()) {
        phase = moIt->second.phase;
        amp = moIt->second.amp;
        if (amp > 0.12f) {
            const float fl = std::hypot(moIt->second.fwd[0], moIt->second.fwd[2]);
            if (fl > 0.01f) {
                fx = moIt->second.fwd[0] / fl;
                fz = moIt->second.fwd[2] / fl;
            }
        }
    }
    if (amp <= 0.12f) {
        if (!GetEntityHorizontalForward(e, fx, fz)) {
            fx = 0.0f;
            fz = 1.0f;
        }
    }
    const float rx = fz;
    const float rz = -fx;

    auto toWorld = [&](float lat, float up, float fwd, float out[3]) {
        out[0] = baseX + rx * lat + fx * fwd;
        out[1] = baseY + up;
        out[2] = baseZ + rz * lat + fz * fwd;
    };
    auto addSeg = [&](const float a[3], const float b[3]) {
        if (pose.segmentCount >= 32)
            return;
        SkeletonSegment& s = pose.segments[pose.segmentCount++];
        std::memcpy(s.a, a, sizeof(s.a));
        std::memcpy(s.b, b, sizeof(s.b));
    };

    float pelvis[3], chest[3], neck[3], head[3], headTop[3];
    float shL[3], elL[3], haL[3], shR[3], elR[3], haR[3];
    float knL[3], ftL[3], knR[3], ftR[3];

    const bool isProne = e.isDowned || (!e.parachuting && h < 9.0f);
    const bool isCrouch = !isProne && !e.parachuting && h < 17.0f;

    if (isProne) {
        const float torsoY = (std::max)(2.2f, h * 0.45f);
        toWorld( 0.0f, torsoY * 0.70f, -1.5f, pelvis);
        toWorld( 0.0f, torsoY * 0.90f,  2.2f, chest);
        toWorld( 0.0f, torsoY * 1.05f,  4.4f, neck);
        toWorld( 0.0f, torsoY * 1.25f,  5.8f, head);
        toWorld( 0.0f, torsoY * 1.45f,  6.8f, headTop);

        toWorld(-2.1f, torsoY * 0.92f,  3.8f, shL);
        toWorld(-2.7f, torsoY * 0.40f,  5.6f, elL);
        toWorld(-1.2f, torsoY * 0.65f,  7.5f, haL);

        toWorld( 2.1f, torsoY * 0.92f,  3.8f, shR);
        toWorld( 2.7f, torsoY * 0.40f,  5.6f, elR);
        toWorld( 1.2f, torsoY * 0.65f,  7.5f, haR);

        toWorld(-1.5f, torsoY * 0.50f, -5.8f, knL);
        toWorld(-1.7f, torsoY * 0.25f, -9.8f, ftL);
        toWorld( 1.5f, torsoY * 0.50f, -5.8f, knR);
        toWorld( 1.7f, torsoY * 0.25f, -9.8f, ftR);
    } else {
        const float gaitAmp = e.parachuting ? 0.0f : amp;
        const float swing = std::sin(phase) * gaitAmp;
        const float lean = isCrouch ? (h * 0.14f) : (gaitAmp * h * 0.08f);

        const float hipH   = isCrouch ? (h * 0.42f) : (h * 0.52f);
        const float chestH = h * 0.72f;
        const float shH    = h * 0.81f;
        const float neckH  = h * 0.86f;
        const float headH  = h * 0.92f;
        const float topH   = h * 0.99f;
        const float shHalf = (std::max)(1.6f, h * 0.115f);
        const float hipHalf = (std::max)(1.0f, h * 0.068f);
        const float legStride = isCrouch ? (h * 0.18f) : (h * 0.22f);
        const float armSwing = h * 0.16f;

        toWorld( 0.0f, hipH,   isCrouch ? -0.8f : 0.0f, pelvis);
        toWorld( 0.0f, chestH, lean * 0.65f, chest);
        toWorld( 0.0f, neckH,  lean, neck);
        toWorld( 0.0f, headH,  lean * 1.15f, head);
        toWorld( 0.0f, topH,   lean * 1.15f, headTop);

        // Arms
        const float handLF = -swing * armSwing + (isCrouch ? 1.8f : 0.6f);
        const float handRF =  swing * armSwing + (isCrouch ? 1.8f : 0.6f);
        toWorld(-shHalf,        shH,        lean, shL);
        toWorld(-shHalf * 1.15f, h * 0.64f, lean * 0.5f + handLF * 0.55f, elL);
        toWorld(-shHalf * 0.95f, h * 0.50f, lean * 0.4f + handLF, haL);

        toWorld( shHalf,        shH,        lean, shR);
        toWorld( shHalf * 1.15f, h * 0.64f, lean * 0.5f + handRF * 0.55f, elR);
        toWorld( shHalf * 0.95f, h * 0.50f, lean * 0.4f + handRF, haR);

        // Legs
        const float footLF =  swing * legStride;
        const float footRF = -swing * legStride;
        const float liftL  = (std::max)(0.0f, -swing) * hipH * 0.14f;
        const float liftR  = (std::max)(0.0f,  swing) * hipH * 0.14f;
        const float kneeBias = isCrouch ? (h * 0.18f) : (h * 0.05f);

        toWorld(-hipHalf,        hipH * 0.52f + liftL * 0.5f, footLF * 0.55f + kneeBias, knL);
        toWorld(-hipHalf * 1.05f, liftL,                      footLF, ftL);

        toWorld( hipHalf,        hipH * 0.52f + liftR * 0.5f, footRF * 0.55f + kneeBias, knR);
        toWorld( hipHalf * 1.05f, liftR,                      footRF, ftR);
    }

    addSeg(pelvis, chest);
    addSeg(chest, neck);
    addSeg(neck, head);
    addSeg(neck, shL);
    addSeg(shL, elL);
    addSeg(elL, haL);
    addSeg(neck, shR);
    addSeg(shR, elR);
    addSeg(elR, haR);
    addSeg(pelvis, knL);
    addSeg(knL, ftL);
    addSeg(pelvis, knR);
    addSeg(knR, ftR);

    std::memcpy(pose.headPos, head, sizeof(head));
    std::memcpy(pose.headTop, headTop, sizeof(headTop));
    std::memcpy(pose.pelvisPos, pelvis, sizeof(pelvis));
    std::memcpy(pose.footLPos, ftL, sizeof(ftL));
    std::memcpy(pose.footRPos, ftR, sizeof(ftR));
    pose.hasHead = true;
    pose.hasHeadTop = true;
    pose.hasPelvis = true;
    pose.hasFootL = true;
    pose.hasFootR = true;
}
