#pragma once

// Pure, game-independent math, targeting, threat, RCS, and config helpers
// shared by rosesp.cpp and isolated unit tests.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rosesp_logic {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;

// Verified ROS Legacy forward mapping from OFFSETS.txt section 6:
//   yaw   = entity + 0x44, pitch = entity + 0x48
//   fwd   = (cos(pitch) * sin(yaw), -sin(pitch), cos(pitch) * cos(yaw))
inline void ForwardFromYawPitch(float yaw, float pitch, float outFwd[3]) {
  const float cp = std::cos(pitch);
  outFwd[0] = cp * std::sin(yaw);
  outFwd[1] = -std::sin(pitch);
  outFwd[2] = cp * std::cos(yaw);
}

// Angle in degrees [0, 180] between an enemy's look vector and the vector from
// enemy eye to local player chest/eye. Returns 180.0f on invalid/degenerate
// input.
inline float ComputeThreatAngleDeg(const float enemyPos[3], float enemyYaw,
                                   float enemyPitch, float enemyHeight,
                                   const float localPos[3], float localHeight) {
  if (!std::isfinite(enemyYaw) || !std::isfinite(enemyPitch))
    return 180.0f;

  const float ex = enemyPos[0];
  const float ey = enemyPos[1] + enemyHeight * 0.85f;
  const float ez = enemyPos[2];

  const float lx = localPos[0];
  const float ly = localPos[1] + localHeight * 0.75f;
  const float lz = localPos[2];

  const float dx = lx - ex;
  const float dy = ly - ey;
  const float dz = lz - ez;
  const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!std::isfinite(len) || len < 1.0e-3f)
    return 180.0f;

  float fwd[3]{};
  ForwardFromYawPitch(enemyYaw, enemyPitch, fwd);
  const float dot = (fwd[0] * dx + fwd[1] * dy + fwd[2] * dz) / len;
  const float clamped = (std::max)(-1.0f, (std::min)(1.0f, dot));
  return std::acos(clamped) * kRadToDeg;
}

// 8-way relative direction label from camera ground-plane basis to target
// delta.
inline const char *RelativeBearingLabel(float camRightX, float camRightZ,
                                        float camFwdX, float camFwdZ, float dx,
                                        float dz) {
  const float fwd = dx * camFwdX + dz * camFwdZ;
  const float rgt = dx * camRightX + dz * camRightZ;
  if (fwd * fwd + rgt * rgt < 1.0e-6f)
    return "HERE";

  // Angle clockwise from forward in degrees: [-180, 180].
  const float deg = std::atan2(rgt, fwd) * kRadToDeg;
  if (deg >= -22.5f && deg < 22.5f)
    return "FRONT";
  if (deg >= 22.5f && deg < 67.5f)
    return "FRONT-R";
  if (deg >= 67.5f && deg < 112.5f)
    return "RIGHT";
  if (deg >= 112.5f && deg < 157.5f)
    return "BACK-R";
  if (deg >= 157.5f || deg < -157.5f)
    return "BACK";
  if (deg >= -157.5f && deg < -112.5f)
    return "BACK-L";
  if (deg >= -112.5f && deg < -67.5f)
    return "LEFT";
  return "FRONT-L";
}

// Project an entity's horizontal facing vector (sin(yaw), cos(yaw)) into
// radar screen coordinates (+X right, -Y up on radar).
inline bool RadarFacingDir(float yaw, float camRightX, float camRightZ,
                           float camFwdX, float camFwdZ, float &outScreenX,
                           float &outScreenY) {
  if (!std::isfinite(yaw))
    return false;
  const float ex = std::sin(yaw);
  const float ez = std::cos(yaw);
  const float fwd = ex * camFwdX + ez * camFwdZ;
  const float rgt = ex * camRightX + ez * camRightZ;
  const float len = std::sqrt(fwd * fwd + rgt * rgt);
  if (len < 1.0e-4f)
    return false;
  outScreenX = rgt / len;
  outScreenY = -fwd / len;
  return true;
}

// Linear velocity lead + ballistic gravity drop compensation (Y is up).
// gravityU is world units / s^2 (0 disables drop; uncalibrated per weapon).
inline void ApplyBallisticLeadAndDrop(const float basePos[3],
                                      const float vel[3], float distance,
                                      float projSpeed, float extraLeadSec,
                                      float gravityU, float out[3]) {
  out[0] = basePos[0];
  out[1] = basePos[1];
  out[2] = basePos[2];

  const float flight =
      (projSpeed > 1.0f && distance > 0.0f) ? (distance / projSpeed) : 0.0f;
  const float leadSec =
      (std::min)(0.75f, flight + (std::max)(0.0f, extraLeadSec));

  if (leadSec > 0.0f) {
    out[0] += vel[0] * leadSec;
    out[1] += vel[1] * leadSec;
    out[2] += vel[2] * leadSec;
  }

  if (gravityU > 0.0f && flight > 0.0f) {
    const float dropT = (std::min)(0.75f, flight);
    out[1] += 0.5f * gravityU * dropT * dropT;
  }
}

// Lower score wins. Used by both Aimbot and Magic Bullet target pickers.
// priority:
//   0 = Crosshair (screen distance^2)
//   1 = Lowest HP (with crosshair tie-breaker; unknown HP ranked after known)
//   2 = Closest 3D distance
//   3 = Threat first (aimingAtMe gets strong preference, then crosshair)
inline float TargetPriorityScore(int priority, float screenDistSq,
                                 bool hasHealth, float hp, float worldDist,
                                 bool aimingAtMe) {
  switch (priority) {
  case 1: {
    const float hpKey =
        (hasHealth && std::isfinite(hp) && hp >= 0.0f) ? hp : 10000.0f;
    return hpKey * 1000.0f + std::sqrt((std::max)(0.0f, screenDistSq));
  }
  case 2:
    return (std::max)(0.0f, worldDist);
  case 3:
    return (aimingAtMe ? 0.0f : 1.0e9f) + screenDistSq;
  default:
    return screenDistSq;
  }
}

// Frame-rate independent RCS step with sub-count residual accumulation.
inline void StepRecoilComp(float pullXPerSec, float pullYPerSec, float dtSec,
                           float &resX, float &resY, int &outDx, int &outDy) {
  outDx = 0;
  outDy = 0;
  if (!std::isfinite(dtSec) || dtSec <= 0.0f)
    return;
  const float clampedDt = (std::min)(0.05f, dtSec);
  const float fx = pullXPerSec * clampedDt + resX;
  const float fy = pullYPerSec * clampedDt + resY;
  if (!std::isfinite(fx) || !std::isfinite(fy))
    return;
  outDx = static_cast<int>(std::lround(fx));
  outDy = static_cast<int>(std::lround(fy));
  resX = fx - static_cast<float>(outDx);
  resY = fy - static_cast<float>(outDy);
}

// Sanitize a user-entered config preset name to [A-Za-z0-9_-], max 32 chars.
inline std::string SanitizePresetName(const char *raw) {
  std::string out;
  if (!raw)
    return out;
  for (const char *p = raw; *p && out.size() < 32; ++p) {
    const unsigned char ch = static_cast<unsigned char>(*p);
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
      out.push_back(static_cast<char>(ch));
    }
  }
  return out;
}

// Split one config line into trimmed key and trimmed remainder value.
// Prevents an empty value on one line (e.g. "friend_list\n") from consuming
// the next line's key token.
inline bool ParseConfigLine(const char *line, std::string &outKey,
                            std::string &outVal) {
  outKey.clear();
  outVal.clear();
  if (!line)
    return false;

  const char *p = line;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
    ++p;
  if (*p == '\0' || *p == '#' || *p == ';')
    return false;

  const char *kStart = p;
  while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
    ++p;
  outKey.assign(kStart, static_cast<size_t>(p - kStart));

  while (*p == ' ' || *p == '\t')
    ++p;
  const char *vStart = p;
  const char *vEnd = vStart + std::strlen(vStart);
  while (vEnd > vStart && (vEnd[-1] == '\r' || vEnd[-1] == '\n' ||
                           vEnd[-1] == ' ' || vEnd[-1] == '\t'))
    --vEnd;
  if (vEnd > vStart)
    outVal.assign(vStart, static_cast<size_t>(vEnd - vStart));
  return !outKey.empty();
}

// Case-insensitive keyword check for highlighting combat/health/equipment/zone
// keys during a live Python __dict__ dump or before/after damage diff.
inline bool IsCombatRelevantKey(const std::string &key) {
  if (key.empty())
    return false;
  std::string low;
  low.reserve(key.size());
  for (char c : key)
    low.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);

  static const char *kNeedles[] = {
      "hp",     "health", "blood",  "dmg",    "damage", "hurt",   "hit",
      "armor",  "vest",   "helm",   "dead",   "down",   "die",    "knock",
      "revive", "life",   "gun",    "weapon", "equip",  "ammo",   "pose",
      "team",   "bot",    "ai",     "spec",   "watch",  "observ", "zone",
      "circle", "gas",    "poison", "storm",  "item",   "loot"};
  for (const char *n : kNeedles) {
    if (low.find(n) != std::string::npos)
      return true;
  }
  return false;
}

// Canonical animated skeleton slots matched dynamically by NeoX bone name
// (supports both 64-bone and 68-bone player rigs without hardcoded indices).
enum SkelSlot : int {
  SKEL_HEAD = 0,
  SKEL_NECK,
  SKEL_SPINE2,
  SKEL_SPINE1,
  SKEL_SPINE,
  SKEL_PELVIS,
  SKEL_L_CLAVICLE,
  SKEL_L_UPPERARM,
  SKEL_L_FOREARM,
  SKEL_L_HAND,
  SKEL_R_CLAVICLE,
  SKEL_R_UPPERARM,
  SKEL_R_FOREARM,
  SKEL_R_HAND,
  SKEL_L_THIGH,
  SKEL_L_CALF,
  SKEL_L_FOOT,
  SKEL_R_THIGH,
  SKEL_R_CALF,
  SKEL_R_FOOT,
  SKEL_SLOT_COUNT
};

struct SkelEdge {
  SkelSlot a;
  SkelSlot b;
};

constexpr SkelEdge kSkelEdges[] = {
    {SKEL_HEAD, SKEL_NECK},
    {SKEL_NECK, SKEL_SPINE2},
    {SKEL_SPINE2, SKEL_SPINE1},
    {SKEL_SPINE1, SKEL_SPINE},
    {SKEL_SPINE, SKEL_PELVIS},
    {SKEL_NECK, SKEL_L_CLAVICLE},
    {SKEL_L_CLAVICLE, SKEL_L_UPPERARM},
    {SKEL_L_UPPERARM, SKEL_L_FOREARM},
    {SKEL_L_FOREARM, SKEL_L_HAND},
    {SKEL_NECK, SKEL_R_CLAVICLE},
    {SKEL_R_CLAVICLE, SKEL_R_UPPERARM},
    {SKEL_R_UPPERARM, SKEL_R_FOREARM},
    {SKEL_R_FOREARM, SKEL_R_HAND},
    {SKEL_PELVIS, SKEL_L_THIGH},
    {SKEL_L_THIGH, SKEL_L_CALF},
    {SKEL_L_CALF, SKEL_L_FOOT},
    {SKEL_PELVIS, SKEL_R_THIGH},
    {SKEL_R_THIGH, SKEL_R_CALF},
    {SKEL_R_CALF, SKEL_R_FOOT},
};

// Case-insensitive match of a NeoX skeleton bone name (e.g. "biped head") to
// a canonical SkelSlot, or -1 if the bone is decorative (cloth/hair/fingers).
inline int MatchSkeletonBoneSlot(const char *rawName) {
  if (!rawName || !rawName[0])
    return -1;
  std::string low;
  low.reserve(32);
  for (size_t i = 0; i < 32 && rawName[i] != '\0'; ++i) {
    const char c = rawName[i];
    low.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);
  }
  if (low == "biped head" || low == "head")
    return SKEL_HEAD;
  if (low == "biped neck" || low == "neck")
    return SKEL_NECK;
  if (low == "biped spine2" || low == "spine2")
    return SKEL_SPINE2;
  if (low == "biped spine1" || low == "spine1")
    return SKEL_SPINE1;
  if (low == "biped spine" || low == "spine")
    return SKEL_SPINE;
  if (low == "biped pelvis" || low == "pelvis")
    return SKEL_PELVIS;
  if (low == "biped l clavicle" || low == "l clavicle")
    return SKEL_L_CLAVICLE;
  if (low == "biped l upperarm" || low == "l upperarm")
    return SKEL_L_UPPERARM;
  if (low == "biped l forearm" || low == "l forearm")
    return SKEL_L_FOREARM;
  if (low == "biped l hand" || low == "l hand")
    return SKEL_L_HAND;
  if (low == "biped r clavicle" || low == "r clavicle")
    return SKEL_R_CLAVICLE;
  if (low == "biped r upperarm" || low == "r upperarm")
    return SKEL_R_UPPERARM;
  if (low == "biped r forearm" || low == "r forearm")
    return SKEL_R_FOREARM;
  if (low == "biped r hand" || low == "r hand")
    return SKEL_R_HAND;
  if (low == "biped l thigh" || low == "l thigh")
    return SKEL_L_THIGH;
  if (low == "biped l calf" || low == "l calf")
    return SKEL_L_CALF;
  if (low == "biped l foot" || low == "l foot")
    return SKEL_L_FOOT;
  if (low == "biped r thigh" || low == "r thigh")
    return SKEL_R_THIGH;
  if (low == "biped r calf" || low == "r calf")
    return SKEL_R_CALF;
  if (low == "biped r foot" || low == "r foot")
    return SKEL_R_FOOT;
  return -1;
}

// Reconstruct NeoX modelNode 4x4 row-vector world matrix from TRS at
// modelNode+0xC8 (verified from 0x140356220) when cached flag +0x1C8 is 0.
inline void BuildNodeWorldMatrixFromTRS(const float pos[3],
                                        const float scale[3],
                                        const float rot3x3[9],
                                        float outMat[16]) {
  outMat[0] = scale[0] * rot3x3[0];
  outMat[1] = scale[0] * rot3x3[1];
  outMat[2] = scale[0] * rot3x3[2];
  outMat[3] = 0.0f;

  outMat[4] = scale[1] * rot3x3[3];
  outMat[5] = scale[1] * rot3x3[4];
  outMat[6] = scale[1] * rot3x3[5];
  outMat[7] = 0.0f;

  outMat[8] = scale[2] * rot3x3[6];
  outMat[9] = scale[2] * rot3x3[7];
  outMat[10] = scale[2] * rot3x3[8];
  outMat[11] = 0.0f;

  outMat[12] = pos[0];
  outMat[13] = pos[1];
  outMat[14] = pos[2];
  outMat[15] = 1.0f;
}

// Transform bone local translation (row 3 of 4x4 row-vector boneMat) by
// modelNode 4x4 row-vector worldMat (verified from GetBoneMatrix 0x1403DEDA0).
inline bool TransformBoneRow3(const float boneMat[16], const float worldMat[16],
                              float outWorld[3]) {
  const float lx = boneMat[12];
  const float ly = boneMat[13];
  const float lz = boneMat[14];
  if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz))
    return false;
  const float wx =
      lx * worldMat[0] + ly * worldMat[4] + lz * worldMat[8] + worldMat[12];
  const float wy =
      lx * worldMat[1] + ly * worldMat[5] + lz * worldMat[9] + worldMat[13];
  const float wz =
      lx * worldMat[2] + ly * worldMat[6] + lz * worldMat[10] + worldMat[14];
  if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz))
    return false;
  outWorld[0] = wx;
  outWorld[1] = wy;
  outWorld[2] = wz;
  return true;
}

// Compute center of the head hitbox along the live leaning spine->head axis.
// NeoX "biped head" sits near the base/jaw of the skull (~19.76u on a 20u
// standing rig, with crown/ponytail around ~21.85u). Advancing along
// normalize(head - spine2) (falling back to head - neck, then world +Y) keeps
// the aim point centered inside the skull instead of projecting forward past
// the nose, while tracking lean, crouch, and prone tilts accurately.
inline void ComputeHeadAimCenter(const float headPos[3], const float refPos[3],
                                 bool hasRef, float headBiasU,
                                 float outHead[3]) {
  outHead[0] = headPos[0];
  outHead[1] = headPos[1];
  outHead[2] = headPos[2];
  if (!std::isfinite(headBiasU) || std::fabs(headBiasU) < 1.0e-4f)
    return;
  const float clampedBias = (std::max)(-1.5f, (std::min)(2.0f, headBiasU));
  float ax = 0.0f, ay = 1.0f, az = 0.0f;
  if (hasRef) {
    const float dx = headPos[0] - refPos[0];
    const float dy = headPos[1] - refPos[1];
    const float dz = headPos[2] - refPos[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (std::isfinite(len) && len >= 0.1f && len <= 12.0f) {
      ax = dx / len;
      ay = dy / len;
      az = dz / len;
    }
  }
  outHead[0] += ax * clampedBias;
  outHead[1] += ay * clampedBias;
  outHead[2] += az * clampedBias;
}

// Anti-oscillation damping helper for closed-loop mouse steering:
// if screen error flipped sign across the target bone inside a tight radius,
// damp that axis to eliminate back-and-forth micro-jitter on the head/chest.
inline float DampAxisOnSignFlip(float err, float prevErr, bool hasPrev,
                                float dampRadiusPx = 18.0f,
                                float dampFactor = 0.55f) {
  if (!hasPrev || !std::isfinite(err) || !std::isfinite(prevErr))
    return 1.0f;
  if (std::fabs(err) <= dampRadiusPx && std::fabs(prevErr) <= dampRadiusPx &&
      ((err > 0.0f && prevErr < 0.0f) || (err < 0.0f && prevErr > 0.0f))) {
    return dampFactor;
  }
  return 1.0f;
}

// ---------------------------------------------------------------------------
// Closed-loop mouse steering.
//
// The aimbot is a proportional controller: the pixel gap between the crosshair
// and the aim point is turned into mouse counts, the game applies them, and the
// next frame measures whatever is left. Two things in that arithmetic decide
// whether it settles, and neither of them is the aim point:
//
//   1. The command used to be `error * aimGain * aimSmooth` with nothing
//      stopping the product from exceeding 1. A product above 1 asks the view
//      to travel further than the gap, so the crosshair crosses the target and
//      the error changes sign. Once the product passes `2 / (pixels per mouse
//      count)` the error grows every frame, the crosshair is thrown out of the
//      aim FOV, the target is dropped, and the aim looks dead until something
//      else wanders in. The stock 1.5 * 0.90 is already 1.35; a gain of 3 at
//      smooth 1.0 is 3.0 and cannot settle at any sensitivity a player runs.
//   2. How far the view moves per mouse count is a property of the game's
//      sensitivity, the current zoom, and the DPI. The program never measures
//      it, so a step that is safe on one machine overshoots on the next.
//
// The limiter below fixes both without asking the user to calibrate anything.
// It never commands more counts than the pixels left, and it watches the sign
// flips it causes: every overshoot halves a per-axis guard, and a shrinking
// error slowly restores it. Too low a gain costs a few frames of approach; too
// high a gain costs the target. Only one of those recovers, so the limiter is
// deliberately conservative.
// ---------------------------------------------------------------------------

// A deadzone smaller than a pixel cannot do anything except round the crosshair
// back and forth between two counts, so it is floored here whatever the config
// says. Zero is a legal value in the ini and it is what the field configs use.
inline constexpr float kMinAimDeadzonePx = 1.0f;

// Floor on the learned step scale. Kept high enough that the crosshair stays
// glued to fast-strafing targets even after recoil crossings.
inline constexpr float kMinAimGuard = 0.45f;

// Upper bound on mouse counts commanded per screen pixel of error. Allows
// aim_gain > 1.0 to drive lower in-game sensitivities crisply without letting
// extreme gains launch the view past the target.
inline constexpr float kMaxAimCountsPerPx = 2.25f;

// Crossings smaller than this many pixels are normal micro-tracking around a
// head bone or recoil kick and must not halve the learned guard.
inline constexpr float kAimOvershootMinPx = 4.5f;

struct AimLoopState {
  float resX = 0.0f; // sub-count remainder, kept so slow moves still land
  float resY = 0.0f;
  float prevErrX = 0.0f;
  float prevErrY = 0.0f;
  float guardX = 1.0f; // learned step scale, 1.0 = trusting the configured gain
  float guardY = 1.0f;
  bool hasPrev = false;
  // What the last accepted step actually commanded, per axis. A sign flip with
  // no command behind it is the target moving across the crosshair, not the
  // loop overshooting, and it must not be charged to the guard.
  int lastDx = 0;
  int lastDy = 0;
};

// Drop the accumulated remainder and the previous error, and gently relax the
// learned guard toward 1.0 between engagements so one wild recoil fight never
// permanently dulls subsequent locks.
inline void AimLoopIdle(AimLoopState &st) {
  st.resX = 0.0f;
  st.resY = 0.0f;
  st.prevErrX = 0.0f;
  st.prevErrY = 0.0f;
  st.lastDx = 0;
  st.lastDy = 0;
  st.hasPrev = false;
  st.guardX = (std::min)(1.0f, st.guardX + (1.0f - st.guardX) * 0.5f);
  st.guardY = (std::min)(1.0f, st.guardY + (1.0f - st.guardY) * 0.5f);
}

namespace aim_loop_detail {

// One axis of the loop. `fraction` is gain * smooth * zoom * damp already
// multiplied out; `limitCounts` is the per-frame ceiling on injected movement;
// `lastMove` is what this axis commanded on the previous accepted step.
inline int Axis(float &res, float &prev, float &guard, float err,
                float fraction, float deadzonePx, float limitCounts,
                bool hasPrev, int lastMove) {
  if (!std::isfinite(res))
    res = 0.0f;
  guard = std::isfinite(guard)
              ? (std::max)(kMinAimGuard, (std::min)(1.0f, guard))
              : 1.0f;
  if (!std::isfinite(err) || !std::isfinite(fraction)) {
    res = 0.0f;
    prev = 0.0f;
    return 0;
  }

  const float mag = std::fabs(err);
  if (mag <= deadzonePx) {
    res = 0.0f;
    prev = err;
    return 0;
  }

  const bool signFlipped =
      hasPrev && lastMove != 0 &&
      ((err > 0.0f && prev < 0.0f) || (err < 0.0f && prev > 0.0f));
  const bool realOvershoot = signFlipped && mag > kAimOvershootMinPx &&
                             std::fabs(prev) > kAimOvershootMinPx;
  const bool shrinking = hasPrev && mag < std::fabs(prev);
  if (realOvershoot)
    guard = (std::max)(kMinAimGuard, guard * 0.5f);
  else if (!signFlipped && guard < 1.0f)
    guard =
        (std::min)(1.0f, guard + (1.0f - guard) * (shrinking ? 0.18f : 0.08f));
  prev = err;

  // Respect user aim_gain up to kMaxAimCountsPerPx (scaled by guard) so lower
  // in-game sensitivities stay sticky without permitting runaway flicks.
  float step = err * fraction * guard;
  const float maxStep = mag * kMaxAimCountsPerPx * guard;
  if (std::fabs(step) > maxStep)
    step = (err >= 0.0f) ? maxStep : -maxStep;

  float move = step + res;
  move = (std::max)(-limitCounts, (std::min)(limitCounts, move));
  if (!std::isfinite(move)) {
    res = 0.0f;
    return 0;
  }

  const int out = static_cast<int>(std::lround(move));
  res = move - static_cast<float>(out);
  res = (std::max)(-0.5f, (std::min)(0.5f, res));
  return out;
}

} // namespace aim_loop_detail

// Gentle scope zoom scaling: ROS already scales angular mouse sensitivity
// down per optic (and players typically run lower 2x/4x/8x sens sliders), so
// aggressively halving gain causes scoped aim to crawl/stall. Keep [0.78..1.0]
// damping to steady high magnification without starving scoped tracking.
inline float ComputeScopeZoomScale(float proj5, bool enableComp) {
  if (!enableComp || !std::isfinite(proj5) || proj5 <= 0.05f)
    return 1.0f;
  const float fovY = 2.0f * std::atan(1.0f / proj5) * kRadToDeg;
  if (!std::isfinite(fovY) || fovY >= 45.0f)
    return 1.0f;
  const float r = (std::max)(0.20f, (std::min)(1.0f, fovY / 45.0f));
  return 0.72f + 0.28f * r;
}

// Validate a Win32 Virtual-Key code for keybind capture (mouse buttons,
// letters A-Z, digits 0-9, OEM characters, function keys, numpad, modifiers).
// Returns 0 for non-bindable / system / escape keys.
inline int NormalizeBindVirtualKey(int vk) {
  if (vk <= 0 || vk >= 255)
    return 0;
  if (vk == 0x1B /*VK_ESCAPE*/ || vk == 0x5B /*VK_LWIN*/ ||
      vk == 0x5C /*VK_RWIN*/ || vk == 0x5D /*VK_APPS*/ ||
      vk == 0x5F /*VK_SLEEP*/ || vk == 0xE7 /*VK_PACKET*/)
    return 0;
  // Mouse buttons: LMB, RMB, MMB, X1, X2
  if (vk == 0x01 || vk == 0x02 || vk == 0x04 || vk == 0x05 || vk == 0x06)
    return vk;
  // Common control/navigation keys: Backspace, Tab, Enter, Shift, Ctrl, Alt,
  // Caps Lock, Space, PgUp..Down, Ins, Del
  if (vk == 0x08 || vk == 0x09 || vk == 0x0D || vk == 0x10 || vk == 0x11 ||
      vk == 0x12 || vk == 0x14 || vk == 0x20 ||
      (vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E)
    return vk;
  // Digits '0'..'9' and Letters 'A'..'Z'
  if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
    return vk;
  // Numpad 0..9 + numpad ops, Function keys F1..F24
  if ((vk >= 0x60 && vk <= 0x6F) || (vk >= 0x70 && vk <= 0x87))
    return vk;
  // Left/Right Shift, Ctrl, Alt
  if (vk >= 0xA0 && vk <= 0xA5)
    return vk;
  // OEM character punctuation keys (; = , - . / ` [ \ ] ')
  if ((vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xDF) || vk == 0xE2)
    return vk;
  return 0;
}

// Returns the mouse counts to inject this frame. Zero on both axes means the
// crosshair is inside the deadzone or the input was not usable.
inline void AimLoopStep(AimLoopState &st, float errX, float errY, float gain,
                        float smooth, float zoomScale, float dtSec,
                        float deadzonePx, float limitCounts, int &outDx,
                        int &outDy) {
  outDx = 0;
  outDy = 0;

  float alpha = smooth;
  if (alpha < 0.99f) {
    // Reference 60 Hz step so 60-70 FPS systems match the configured smoothing
    // exactly without dt*120 inflating alpha into overshoot.
    const float dt = (std::max)(0.002f, (std::min)(0.05f, dtSec));
    const float steps = (std::max)(0.25f, (std::min)(1.35f, dt * 60.0f));
    alpha = 1.0f - std::pow(1.0f - (std::max)(0.02f, alpha), steps);
  }

  const float base =
      (std::max)(0.0f, gain) * (std::max)(0.01f, zoomScale) * alpha;
  const float dz = (std::max)(kMinAimDeadzonePx, deadzonePx);
  const float dampX = DampAxisOnSignFlip(errX, st.prevErrX, st.hasPrev);
  const float dampY = DampAxisOnSignFlip(errY, st.prevErrY, st.hasPrev);

  outDx =
      aim_loop_detail::Axis(st.resX, st.prevErrX, st.guardX, errX, base * dampX,
                            dz, limitCounts, st.hasPrev, st.lastDx);
  outDy =
      aim_loop_detail::Axis(st.resY, st.prevErrY, st.guardY, errY, base * dampY,
                            dz, limitCounts, st.hasPrev, st.lastDy);
  st.lastDx = outDx;
  st.lastDy = outDy;
  st.hasPrev = true;
}

// ---------------------------------------------------------------------------
// Control-rate gate - the root cause of "it works, then it goes wild, then it
// does nothing".
//
// The overlay loop is paced at 240 Hz. The game consumes mouse deltas once per
// rendered frame - 30 to 144 Hz, so two to eight times slower. The loop has no
// acknowledgement: it measures the camera, commands a correction, and measures
// the same camera again before the game has applied anything. With gain 3.0 and
// smooth 1.0 that is up to four full corrections per frame, all computed from
// one stale error, so the view is asked to travel up to four times the gap. It
// crosses the target, the next sample reports a huge error on the other side,
// the aim point leaves the FOV, PickAimTarget drops the lock, and the guard
// halves on the way out. Repeat that for a minute and the guard sits at its
// floor and the aim reads as dead.
//
// This admits one control step per distinct camera sample. When the sample has
// not moved for `stallMs` and a correction is still wanted, it admits one
// retry: the last command was swallowed (cursor clamped at a screen edge, game
// paused, input dropped) and re-sending is the only way forward.
// ---------------------------------------------------------------------------
struct AimSampleGate {
  float sig[12]{};
  int sigLen = 0;
  bool have = false;
  bool lastWasStall = false;
  unsigned long long lastAcceptMs = 0;
  unsigned long long accepts = 0;
  unsigned long long stalls = 0;

  // Forget what the last sample looked like without forgetting when it landed,
  // so a new engagement always gets admitted and the stall timer stays honest.
  void Reset() {
    sigLen = 0;
    have = false;
    lastWasStall = false;
  }

  bool Accept(const float *view, int count, unsigned long long nowMs,
              unsigned long long stallMs, bool wantStep) {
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

// Reject corrupt/stale bone coordinates that stray unreasonably far from the
// owning entity's world position.
inline bool IsBonePlausibleForEntity(const float boneWorld[3],
                                     const float entPos[3],
                                     float maxRadius = 26.0f) {
  if (!std::isfinite(boneWorld[0]) || !std::isfinite(boneWorld[1]) ||
      !std::isfinite(boneWorld[2]))
    return false;
  const float dx = boneWorld[0] - entPos[0];
  const float dy = boneWorld[1] - entPos[1];
  const float dz = boneWorld[2] - entPos[2];
  const float d2 = dx * dx + dy * dy + dz * dz;
  return std::isfinite(d2) && d2 <= maxRadius * maxRadius;
}

// Reject origin (0,0,0), NaN/Inf, and out-of-world ghost positions.
inline bool IsEntityWorldPosValid(const float pos[3]) {
  if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) ||
      !std::isfinite(pos[2]))
    return false;
  if (std::fabs(pos[0]) < 1.0e-3f && std::fabs(pos[1]) < 1.0e-3f &&
      std::fabs(pos[2]) < 1.0e-3f)
    return false;
  if (std::fabs(pos[0]) > 150000.0f || std::fabs(pos[1]) > 25000.0f ||
      std::fabs(pos[2]) > 150000.0f)
    return false;
  return true;
}

// Validate and re-normalize a 3x3 camera basis (right, up, forward).
// Vehicle boost/shake and ROS Reborn camera interpolation can briefly drift
// basis vector lengths by 5-15%; normalizing within [0.80, 1.25] prevents
// transient camera drops and frozen overlay frames.
inline bool NormalizeCameraBasis(float basis[9]) {
  for (int i = 0; i < 9; ++i) {
    if (!std::isfinite(basis[i]) || std::fabs(basis[i]) > 4.0f)
      return false;
  }
  for (int row = 0; row < 3; ++row) {
    float *v = basis + row * 3;
    const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (lenSq < 0.64f || lenSq > 1.5625f) // len outside [0.80, 1.25]
      return false;
    const float invLen = 1.0f / std::sqrt(lenSq);
    v[0] *= invLen;
    v[1] *= invLen;
    v[2] *= invLen;
  }
  return true;
}

// Decide whether a vehicle belongs to the local player (driver or passenger)
// so ResolveRiders never spawns a glitching synthetic enemy box on the local
// player's own vehicle, even if the local pawn freezes at the boarding point.
inline bool ShouldSuppressLocalVehicleRider(uint32_t vehId,
                                            uint32_t vehDriverId,
                                            uint32_t vehOwnerId,
                                            float vehDistToCam,
                                            bool vehMoving, uint32_t localId,
                                            uint32_t localVehId,
                                            bool localTrackedMounted,
                                            bool localPawnNearCam) {
  if (localTrackedMounted)
    return true;
  if (localVehId != 0 && vehId == localVehId)
    return true;
  if (localId != 0 && (vehDriverId == localId || vehOwnerId == localId))
    return true;
  if (vehMoving && vehDistToCam < 115.0f && !localPawnNearCam)
    return true;
  return false;
}

// Compute screen-space tracer endpoints for originMode:
//   0 = Top    (top-center -> top of box)
//   1 = Middle (screen center -> center of box)
//   2 = Bottom (bottom-center -> bottom/feet of box)
inline void ComputeTracerEndpoints(int originMode, float screenW, float screenH,
                                   float boxMidX, float boxTopY, float boxBotY,
                                   float &outStartX, float &outStartY,
                                   float &outEndX, float &outEndY) {
  outStartX = screenW * 0.5f;
  outEndX = boxMidX;
  if (originMode == 0) {
    outStartY = 0.0f;
    outEndY = boxTopY;
  } else if (originMode == 1) {
    outStartY = screenH * 0.5f;
    outEndY = (boxTopY + boxBotY) * 0.5f;
  } else {
    outStartY = screenH;
    outEndY = boxBotY;
  }
}

// Angle in degrees [0, 180] from an enemy's live eye/head position and verified
// look angles (yaw, pitch) to our local eye/chest point.
inline float ComputeThreatAngleFromPoints(const float enemyEye[3],
                                          float enemyYaw, float enemyPitch,
                                          const float localTarget[3]) {
  if (!std::isfinite(enemyYaw) || !std::isfinite(enemyPitch))
    return 180.0f;
  const float dx = localTarget[0] - enemyEye[0];
  const float dy = localTarget[1] - enemyEye[1];
  const float dz = localTarget[2] - enemyEye[2];
  const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!std::isfinite(len) || len < 1.0e-3f)
    return 180.0f;
  float fwd[3]{};
  ForwardFromYawPitch(enemyYaw, enemyPitch, fwd);
  const float dot = (fwd[0] * dx + fwd[1] * dy + fwd[2] * dz) / len;
  const float clamped = (std::max)(-1.0f, (std::min)(1.0f, dot));
  return std::acos(clamped) * kRadToDeg;
}

// Parse an integer damage value (1..999) from a DamageTextJump label string
// (e.g. "28", "-42", " 105 "). Returns 0 if no valid positive damage is found.
inline int ParseDamageNumber(const std::string &raw) {
  int val = 0;
  bool anyDigit = false;
  for (char ch : raw) {
    if (ch >= '0' && ch <= '9') {
      anyDigit = true;
      val = val * 10 + (ch - '0');
      if (val > 9999)
        return 0;
    } else if (anyDigit) {
      break;
    }
  }
  return (anyDigit && val >= 1 && val <= 999) ? val : 0;
}

// DamageTextJumpComp sign enum filter: accept player HP hit signs (normal,
// critical, block, decay, headshot, secret-treasure decay) and reject
// invincible/vehicle.
inline bool IsPlayerDamageSign(int sign) {
  return sign == 0 || sign == 1 || sign == 2 || sign == 4 || sign == 5 ||
         sign == 6 || sign == 7 || sign == 9;
}

struct DamageMatchCandidate {
  uint32_t id = 0;
  float center[3]{};
};

// Match a 3D damage popup world position (model center_w) to the closest
// living enemy candidate within maxRadius world units.
inline uint32_t MatchDamagePosToEntity(const float hitPos[3],
                                       const DamageMatchCandidate *cands,
                                       size_t count, float maxRadius = 50.0f,
                                       float *outDist = nullptr) {
  if (outDist)
    *outDist = -1.0f;
  if (!cands || count == 0 || !std::isfinite(hitPos[0]) ||
      !std::isfinite(hitPos[1]) || !std::isfinite(hitPos[2]))
    return 0;

  float bestD2 = maxRadius * maxRadius;
  uint32_t bestId = 0;
  for (size_t i = 0; i < count; ++i) {
    const float dx = cands[i].center[0] - hitPos[0];
    const float dy = cands[i].center[1] - hitPos[1];
    const float dz = cands[i].center[2] - hitPos[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (std::isfinite(d2) && d2 <= bestD2) {
      bestD2 = d2;
      bestId = cands[i].id;
    }
  }
  if (bestId && outDist)
    *outDist = std::sqrt(bestD2);
  return bestId;
}

struct TrackedEnemyHealth {
  float trackedHp = 100.0f;
  float trailHp = 100.0f;
  float maxHp = 100.0f;
  float prevShieldHp = 0.0f;
  float prevMaxShieldHp = 0.0f;
  float peakShieldHp = 0.0f;
  float candShieldHp = -1.0f;
  int candShieldFrames = 0;
  float recentShieldDrop = 0.0f;
  uint64_t recentShieldDropMs = 0;
  float pendingPeerShieldDrop = 0.0f;
  uint64_t pendingPeerShieldMs = 0;
  double prevHitAnimReadyTime = 0.0;
  bool hasHitAnimPrev = false;
  uint64_t pendingPeerHitAnimMs = 0;
  bool hasShieldPrev = false;
  bool wasDead = false;
  bool wasWounded = false;
  int woundedFrames = 0;
  int standingFrames = 0;
  bool wasHealing = false;
  uint64_t healStartMs = 0;
  int lastHitDmg = 0;
  uint64_t lastHitMs = 0;
  uint64_t lastSeenMs = 0;
};

// Filter out armor unequips / dict rescan blips from real bullet armor drops.
// Live match audit: max real single-shot armor drop observed was 114
// (headshot); bogus unequip/blip drops were 148..417 (dropping straight to 0).
inline bool IsPlausibleArmorDamageDrop(float curShieldHp, float drop) {
  if (!std::isfinite(curShieldHp) || !std::isfinite(drop))
    return false;
  if (drop <= 0.5f || drop > 140.0f)
    return false;
  if (curShieldHp <= 0.5f && drop > 120.0f)
    return false;
  return true;
}

// Convert a replicated armor/vest durability drop (shieldHp delta) into the
// corresponding post-armor HP damage taken when two enemies fight each other.
// Ratios verified live from job.log (Lv3 55% DR -> 0.45, Lv2 40% DR -> 0.60,
// Lv1 30% DR -> 0.70). Uses max(maxShieldHp, peakShieldHp) as reference tier.
inline float EstimateHpDamageFromArmorDrop(float shieldDrop,
                                           float refMaxShieldHp) {
  if (!std::isfinite(shieldDrop) || shieldDrop <= 0.0f)
    return 0.0f;
  float ratio = 0.60f;
  if (refMaxShieldHp >= 250.0f)
    ratio = 0.45f;
  else if (refMaxShieldHp >= 180.0f)
    ratio = 0.60f;
  else if (refMaxShieldHp > 0.0f)
    ratio = 0.70f;
  return shieldDrop * ratio;
}

// Apply a confirmed HP damage event to an enemy's tracked HP state.
// DamageTextJump reports post-armor hpDamage directly (shieldHp is separate
// vest/helmet durability, not an over-shield), so shieldDropped is not
// subtracted from damage. Clamps living enemies to >= 1 HP until deadInGame.
inline void ApplyEnemyDamageHit(TrackedEnemyHealth &st, float damage,
                                float /*shieldDropped*/, bool deadInGame,
                                uint64_t nowMs) {
  if (!std::isfinite(damage) || damage <= 0.0f)
    return;
  st.lastHitDmg = static_cast<int>(std::lround(damage));
  st.lastHitMs = nowMs;
  if (st.trailHp < st.trackedHp)
    st.trailHp = st.trackedHp;
  st.trackedHp -= damage;
  if (deadInGame) {
    st.trackedHp = 0.0f;
  } else {
    if (st.trackedHp < 1.0f)
      st.trackedHp = 1.0f;
    if (st.maxHp > 0.0f && st.trackedHp > st.maxHp)
      st.trackedHp = st.maxHp;
  }
}

// Restore tracked HP when an enemy finishes a healing channel (isHealing
// transitions true -> false while alive and standing/crouched).
inline bool ApplyEnemyHealCompletion(TrackedEnemyHealth &st,
                                     uint64_t healDurMs) {
  if (healDurMs < 2600 || st.maxHp <= 0.0f)
    return false;
  const float before = st.trackedHp;
  if (healDurMs >= 7200) {
    st.trackedHp = st.maxHp;
  } else if (healDurMs >= 4800) {
    st.trackedHp = (std::max)(st.trackedHp, st.maxHp * 0.75f);
  } else {
    st.trackedHp = (std::min)(st.maxHp, st.trackedHp + 15.0f);
  }
  if (st.trackedHp > before + 0.5f) {
    st.trailHp = st.trackedHp;
    return true;
  }
  return false;
}

// Smoothly decay the post-hit damage trail bar behind the live HP bar.
inline void StepHealthTrail(TrackedEnemyHealth &st, float dtSec,
                            uint64_t nowMs) {
  if (st.trailHp <= st.trackedHp) {
    st.trailHp = st.trackedHp;
    return;
  }
  if (nowMs >= st.lastHitMs && (nowMs - st.lastHitMs) < 160)
    return;
  const float step = (std::max)(0.0f, dtSec) * 115.0f;
  st.trailHp = (std::max)(st.trackedHp, st.trailHp - step);
}

// Capsule height at entity+0x1A4: standing is ~20u, crouched is ~14u.
// Scenery/vehicles read 15u; keep crouch tolerance < 1.0u so 15u never matches.
// 0 means unread/no capsule.
inline bool IsCharacterCapsuleHeight(float h) {
  return (std::fabs)(h - 20.0f) < 1.5f || (std::fabs)(h - 14.0f) < 0.75f;
}

inline bool IsCharacterHeightOrUnread(float h) {
  if (!(h > 0.5f))
    return true;
  return IsCharacterCapsuleHeight(h);
}

struct CharacterClassInput {
  bool synthetic = false;
  bool isVehicle = false;
  bool isProp = false;
  bool riding = false;
  bool isMonModel = false;
  bool hasPlayerDictState = false;
  float bodyHeight = 0.0f;
  bool mounted = false;
  bool yawPlayerLike = false;
  bool moved = false;
};

// Classify whether a replicated entity is a character/player.
// Requires a mon* archetype, player __dict__/skeleton state, or a 20/14u
// capsule height so moving non-player objects with 0 height (such as
// plane-phase entities 7200000/7200001) cannot qualify via motion/yaw alone.
inline bool ClassifyCharacterEntity(const CharacterClassInput &in) {
  if (in.synthetic)
    return true;
  if (in.isVehicle || in.isProp)
    return false;
  if (in.riding)
    return true;
  if (in.isMonModel)
    return true;
  if (in.mounted)
    return false;
  // Scenery and vehicles uniquely carry a 15u capsule; never classify them as
  // players even if they expose an HP dict or nickname.
  if (in.bodyHeight > 0.5f && (std::fabs)(in.bodyHeight - 15.0f) < 0.75f)
    return false;
  // Verified player Avatar __dict__ state (hp/pose/_mesh/nickname) qualifies
  // in every real player posture (standing, crouch, prone, knocked, unread).
  if (in.hasPlayerDictState)
    return true;
  if (!IsCharacterHeightOrUnread(in.bodyHeight))
    return false;
  const bool hasCapsuleHeight =
      (in.bodyHeight > 0.5f && IsCharacterCapsuleHeight(in.bodyHeight));
  if (!hasCapsuleHeight)
    return false;
  return in.yawPlayerLike || in.moved;
}

// Decide whether match-scoped caches (prop/loot/team/nick/squad) must be
// purged. ROS Reborn reuses sequential entity IDs (localPlayerId = 1073741825)
// across matches, so checking localObjVa, clientApp, and loading gaps prevents
// Match 1 prop/loot/teammate IDs from hiding real players in Match 2+.
inline bool ShouldResetMatchCaches(uint32_t curLocalId, uint64_t curLocalObjVa,
                                   uint64_t curClientApp, uint32_t prevLocalId,
                                   uint64_t prevLocalObjVa,
                                   uint64_t prevClientApp,
                                   bool hadLoadingGap) {
  if (curLocalId == 0)
    return false;
  if (curLocalId != prevLocalId)
    return true;
  if (curLocalObjVa != 0 && prevLocalObjVa != 0 &&
      curLocalObjVa != prevLocalObjVa)
    return true;
  if (curClientApp != 0 && prevClientApp != 0 &&
      curClientApp != prevClientApp)
    return true;
  if (hadLoadingGap)
    return true;
  return false;
}

// ROS Reborn 2.0 retains out-of-AOI and dead/drop-plane entities inside
// ClientEntityMap with frozen sky/edge coordinates (600m-2600m away) and no
// live skeleton. Identify those stale ghosts without ever hiding real campers
// inside the active ~500m AOI bubble.
struct StaleAoiInput {
  float distance = 0.0f;
  float altAboveLocal = 0.0f;
  bool hasLocalPos = false;
  bool hasSkeleton = false;
  bool inSight = false;
  bool explicitOutOfAoi = false;
  bool ridingOrSynthetic = false;
  uint64_t posFrozenMs = 0;
  uint64_t yawFrozenMs = 0;
};

inline bool IsStaleAoiGhost(const StaleAoiInput &in) {
  if (in.explicitOutOfAoi)
    return true;
  if (in.inSight)
    return false;
  // Nothing beyond 900m is ever replicated live on ROS; entries at 1000m-2600m
  // on ROS Reborn 2.0 are frozen out-of-AOI/dead ghosts.
  if (in.distance > 9000.0f)
    return true;
  // Frozen skybox / airplane-drop ghosts hovering >120m above the player.
  // Real parachuters fall continuously (posFrozenMs stays near 0).
  if (in.hasLocalPos && in.altAboveLocal > 1200.0f) {
    if (!in.hasSkeleton && in.posFrozenMs >= 600)
      return true;
    if (in.posFrozenMs >= 1500)
      return true;
    if (in.distance > 5200.0f && in.posFrozenMs >= 300)
      return true;
  }
  // Beyond NeoX's active ~620m AOI render radius: hide unless actively
  // rendered with a live skeleton or actively moving on the ground.
  if (in.distance > 6200.0f) {
    if (!in.hasSkeleton && in.posFrozenMs >= 600)
      return true;
    if (!in.hasSkeleton && !in.ridingOrSynthetic && in.yawFrozenMs >= 600)
      return true;
  }
  // Between 500m and 620m: hide completely frozen entities with no live model.
  if (in.distance > 5000.0f && !in.hasSkeleton && !in.ridingOrSynthetic &&
      in.posFrozenMs >= 1200 && in.yawFrozenMs >= 1200) {
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Universal FPS Booster helpers (works on both ROS Legacy & ROS Reborn 2.0).
// Pure scheduling / pacing math; zero engine offsets or game-memory writes.
// ---------------------------------------------------------------------------
inline uint64_t ComputeOverlayAffinityMask(uint64_t processAffinityMask) {
  int bits[64];
  int count = 0;
  for (int i = 0; i < 64; ++i) {
    if ((processAffinityMask & (uint64_t{1} << i)) != 0)
      bits[count++] = i;
  }
  // Never restrict 1-3 logical CPU machines; leave OS scheduler free.
  if (count < 4)
    return 0;
  // On 4-7 logical CPUs, pin overlay to the highest 1 CPU.
  // On 8+ logical CPUs, pin overlay to the highest 2 CPUs so the game's
  // main render/physics/audio threads on cores 0..N-3 are never preempted.
  if (count < 8)
    return (uint64_t{1} << bits[count - 1]);
  return (uint64_t{1} << bits[count - 1]) | (uint64_t{1} << bits[count - 2]);
}

inline int ComputeEffectiveOverlayFpsCap(bool boostEnabled, int configuredCap,
                                         bool menuOpen, bool idleLobby) {
  if (idleLobby && !menuOpen)
    return 60;
  if (!boostEnabled) {
    if (configuredCap > 0)
      return (std::max)(30, (std::min)(240, configuredCap));
    return 240;
  }
  if (configuredCap > 0)
    return (std::max)(30, (std::min)(240, configuredCap));
  return 90;
}

inline float ComputeEffectiveSkelDistanceCap(float currentMaxSkelDist,
                                             bool boostEnabled,
                                             bool lowOverheadOverlay,
                                             bool targetingActive) {
  if (!boostEnabled || !lowOverheadOverlay)
    return currentMaxSkelDist;
  const float boostCap = targetingActive ? 4500.0f : 3500.0f;
  return (currentMaxSkelDist > 0.0f) ? (std::min)(currentMaxSkelDist, boostCap)
                                     : boostCap;
}

// How many skeletons one frame may re-read.
//
// This replaces the old distance cap as the FPS Boost cost control. Capping the
// distance meant a player past 3500 units kept the last pose he was read at, so
// his skeleton stood in the open where he used to be — the "skeleton left
// behind" report. A per-frame budget costs the same or less, but it spreads the
// work: the pose simply goes stale for a frame and is retired, and the entity
// keeps being refreshed in rotation.
//
// The budget is generous when nothing is boosted and tight when the user asked
// for frames. Targeting gets a wider budget back, because that is when a stale
// skeleton costs the most.
inline int ComputeSkelReadBudget(bool boostEnabled, bool lowOverheadOverlay,
                                 bool targetingActive, int candidates) {
  if (candidates <= 0)
    return 0;
  int base = 32;
  if (boostEnabled)
    base = lowOverheadOverlay ? (targetingActive ? 20 : 12) : 24;
  return (std::min)(candidates, base);
}

// A pose older than this is not drawn. Long enough to ride out an animation or
// LOD transition (the last-pose fallback itself lives 90 ms), short enough that
// nobody sees a body standing wherever it was a third of a second ago.
inline constexpr unsigned long long kSkelPoseMaxAgeMs = 300;

// How often the CPython state walk behind a character is re-read. It is the
// largest fixed cost per character per frame, and nothing it carries changes
// faster than this.
inline constexpr unsigned long long kPyStateRefreshMs = 150;

inline bool ShouldUseSpinWaitPacing(bool boostEnabled, bool lowOverheadOverlay,
                                    bool targetingHoldActive) {
  if (!boostEnabled || !lowOverheadOverlay)
    return true;
  return targetingHoldActive;
}

// ---------------------------------------------------------------------------
// Loot classification & display name normalization (DtsProp /
// DtsPlayerHeritage) Covers ROS Legacy & ROS Reborn 2.0: live string/model
// hints, CPython PROP_TYPE class names, and numeric propId fallback tables.
// ---------------------------------------------------------------------------
enum class LootCategory : uint8_t {
  Unknown = 0,
  Weapon = 1,
  Armor = 2,
  Medical = 3,
  ScopeAttach = 4,
  Ammo = 5,
  AirdropCrate = 6,
  Throwable = 7
};

struct LootMeta {
  LootCategory category = LootCategory::Unknown;
  int tier =
      1; // 1 = standard, 2 = rare, 3 = high-tier (Lv.3 / sniper / airdrop)
  std::string label;
};

inline std::string ToLowerAsciiStr(const std::string &s) {
  std::string out = s;
  for (char &ch : out) {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  }
  return out;
}

inline bool ContainsToken(const std::string &hay, const char *needle) {
  return needle && *needle && hay.find(needle) != std::string::npos;
}

inline bool IsPrintableAscii(const std::string &s) {
  if (s.empty())
    return false;
  for (unsigned char c : s) {
    if (c < 0x20 || c > 0x7E)
      return false;
  }
  return true;
}

inline bool IsLootArchetypeModel(const std::string &model) {
  if (model.empty())
    return false;
  if (model == "DtsProp" || model == "DtsPlayerHeritage" ||
      model == "AutoRoyaleProp" || model == "LinePropBase")
    return true;
  if (model == "DtsZipLine" || model == "DtsPaintEntity")
    return false;
  return model.rfind("Dts", 0) == 0;
}

inline bool IsAirdropOrCrateModel(const std::string &model) {
  if (model.empty())
    return false;
  const std::string low = ToLowerAsciiStr(model);
  return ContainsToken(low, "heritage") || ContainsToken(low, "airdrop") ||
         ContainsToken(low, "supply") || ContainsToken(low, "treasure") ||
         ContainsToken(low, "crate") || ContainsToken(low, "coffin") ||
         ContainsToken(low, "dropbox") || ContainsToken(low, "kongtou");
}

inline bool IsPropArchetypeName(const std::string &s) {
  if (s.empty())
    return false;
  return s == "DtsProp" || s == "DtsPlayerHeritage" || s == "AutoRoyaleProp" ||
         s == "LinePropBase" || s == "DtsZipLine" || s == "DtsPaintEntity";
}

inline bool IsUsableLootDisplayName(const std::string &s) {
  if (!IsPrintableAscii(s) || s.size() < 2 || s.size() > 48)
    return false;
  if (IsPropArchetypeName(s))
    return false;
  // Reject divider strings like "---------"
  size_t alnum = 0;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9'))
      ++alnum;
  }
  return alnum >= 2;
}

inline LootCategory
ClassifyLootByPropTypeName(const std::string &propTypeName) {
  if (propTypeName.empty())
    return LootCategory::Unknown;
  const std::string low = ToLowerAsciiStr(propTypeName);
  // Cosmetic floor clothing / skins (2,776 entries) stay Unknown so they
  // never pollute Armor/Weapon filters.
  if (ContainsToken(low, "appearance") || ContainsToken(low, "singitem"))
    return LootCategory::Unknown;
  if (ContainsToken(low, "guncomponent") || ContainsToken(low, "scope") ||
      ContainsToken(low, "attach") || ContainsToken(low, "weaponcomp") ||
      ContainsToken(low, "dronecomponent") ||
      ContainsToken(low, "jetbagcooler") ||
      ContainsToken(low, "jetbagstabilizer"))
    return LootCategory::ScopeAttach;
  if (ContainsToken(low, "bombweapon") || ContainsToken(low, "grenade") ||
      ContainsToken(low, "throw"))
    return LootCategory::Throwable;
  if (ContainsToken(low, "coldweapon"))
    return LootCategory::Weapon;
  if (ContainsToken(low, "fueltank"))
    return LootCategory::Unknown;
  if (ContainsToken(low, "proptypegun") || ContainsToken(low, "weapon"))
    return LootCategory::Weapon;
  if (ContainsToken(low, "helmet") || ContainsToken(low, "vest") ||
      ContainsToken(low, "package") || ContainsToken(low, "armor") ||
      ContainsToken(low, "backpack") || ContainsToken(low, "playertransform") ||
      ContainsToken(low, "safetygear") || ContainsToken(low, "jetbag") ||
      ContainsToken(low, "paragliding"))
    return LootCategory::Armor;
  if (ContainsToken(low, "medicine") || ContainsToken(low, "medical") ||
      ContainsToken(low, "heal") || ContainsToken(low, "replaceprop"))
    return LootCategory::Medical;
  if (ContainsToken(low, "bullet") || ContainsToken(low, "ammo"))
    return LootCategory::Ammo;
  if (ContainsToken(low, "heritage") || ContainsToken(low, "airdrop") ||
      ContainsToken(low, "supply") || ContainsToken(low, "crate"))
    return LootCategory::AirdropCrate;
  return LootCategory::Unknown;
}

inline LootCategory ClassifyLootByPropId(int propId) {
  if (propId >= 1 && propId <= 15)
    return LootCategory::Armor;
  if (propId >= 100 && propId <= 149)
    return LootCategory::Medical;
  if ((propId >= 1000 && propId <= 1099) || propId == 90050)
    return LootCategory::Weapon;
  if ((propId >= 1100 && propId <= 1149) || propId == 90051)
    return LootCategory::Ammo;
  if (propId >= 1200 && propId <= 1299)
    return LootCategory::ScopeAttach;
  if (propId >= 1300 && propId <= 1399)
    return LootCategory::Throwable;
  return LootCategory::Unknown;
}

inline const char *FallbackLootLabelById(int propId) {
  switch (propId) {
  case 1:
    return "Lv 1 Helmet";
  case 2:
    return "Lv 2 Helmet";
  case 3:
    return "Lv 3 Helmet";
  case 4:
  case 5:
    return "Lv 1 Armor";
  case 6:
    return "Lv 2 Armor";
  case 7:
    return "Lv 3 Armor";
  case 8:
    return "Lv 1 Backpack";
  case 9:
    return "Lv 2 Backpack";
  case 10:
    return "Lv 3 Backpack";
  case 101:
    return "Bandage";
  case 102:
    return "Med Kit";
  case 103:
    return "First Aid Kit";
  case 104:
    return "Painkiller";
  case 105:
    return "Sports Drink";
  case 1001:
    return "M4A1 Rifle";
  case 1002:
    return "AKM Rifle";
  case 1003:
    return "M14EBR";
  case 1004:
    return "M249";
  case 1006:
    return "AWM SR";
  case 1101:
    return "SG Ammo";
  case 1102:
    return "Rifle Ammo";
  case 1103:
    return "Sniper Ammo";
  case 1104:
    return "SMG Ammo";
  case 1105:
    return "Pistol Ammo";
  case 1273:
    return "2x Scope";
  case 1277:
    return "SMG EX-Mag";
  default:
    return nullptr;
  }
}

inline int FallbackLootTierById(int propId) {
  switch (propId) {
  case 3:
  case 7:
  case 10:
  case 103:
  case 1004:
  case 1006:
    return 3;
  case 2:
  case 6:
  case 9:
  case 102:
  case 1001:
  case 1002:
  case 1003:
    return 2;
  default:
    return 1;
  }
}

inline std::string CleanLootBasename(const std::string &raw) {
  if (raw.empty() || IsPropArchetypeName(raw))
    return std::string();
  std::string s = raw;
  const size_t slash = s.find_last_of("/\\");
  if (slash != std::string::npos)
    s = s.substr(slash + 1);
  const size_t dot = s.find_last_of('.');
  if (dot != std::string::npos)
    s.resize(dot);
  if (IsPropArchetypeName(s))
    return std::string();
  // Strip common NeoX ground/LOD suffixes
  const char *kSuffixes[] = {"_dimian", "_lod0", "_lod1", "_lod2",
                             "_drop",   "_icon", "_ui",   "_item"};
  std::string low = ToLowerAsciiStr(s);
  for (const char *suf : kSuffixes) {
    const size_t slen = std::strlen(suf);
    if (low.size() > slen && low.compare(low.size() - slen, slen, suf) == 0) {
      s.resize(s.size() - slen);
      low.resize(low.size() - slen);
    }
  }
  for (char &ch : s) {
    if (ch == '_')
      ch = ' ';
  }
  while (!s.empty() && s.front() == ' ')
    s.erase(s.begin());
  while (!s.empty() && s.back() == ' ')
    s.pop_back();
  return IsPropArchetypeName(s) ? std::string() : s;
}

inline LootMeta ClassifyLootItem(int propId, int propType,
                                 const std::string &rawName,
                                 const std::string &rawHint,
                                 const std::string &propTypeName = "",
                                 int quality = 0) {
  LootMeta m;
  if (quality >= 3)
    m.tier = 3;
  else if (quality == 2)
    m.tier = 2;

  const bool hasRealName = IsUsableLootDisplayName(rawName);
  const std::string combined = ToLowerAsciiStr(rawName + " " + rawHint);
  const std::string lowPt = ToLowerAsciiStr(propTypeName);

  // Detect tier from real name (or hint when rawName is absent).
  const std::string tierSrc = hasRealName ? ToLowerAsciiStr(rawName) : combined;
  if (ContainsToken(tierSrc, "lv3") || ContainsToken(tierSrc, "lv_3") ||
      ContainsToken(tierSrc, "lv.3") || ContainsToken(tierSrc, "lv. 3") ||
      ContainsToken(tierSrc, "lv 3") || ContainsToken(tierSrc, "level3") ||
      ContainsToken(tierSrc, "level 3") || ContainsToken(tierSrc, " iii") ||
      (!hasRealName && ContainsToken(tierSrc, "_03")) ||
      ContainsToken(tierSrc, "8x") || ContainsToken(tierSrc, "15x") ||
      ContainsToken(tierSrc, "awm") || ContainsToken(tierSrc, "barrett") ||
      ContainsToken(tierSrc, "m249") || ContainsToken(tierSrc, "aug") ||
      ContainsToken(tierSrc, "rpg") || ContainsToken(tierSrc, "m110") ||
      ContainsToken(tierSrc, "gatling") || ContainsToken(tierSrc, "jetpack") ||
      ContainsToken(tierSrc, "ghillie") ||
      ContainsToken(tierSrc, "grass guise") ||
      ContainsToken(tierSrc, "first aid kit") ||
      ContainsToken(tierSrc, "medkit") || ContainsToken(tierSrc, "med_kit")) {
    m.tier = 3;
  } else if (m.tier < 2 &&
             (ContainsToken(tierSrc, "lv2") || ContainsToken(tierSrc, "lv_2") ||
              ContainsToken(tierSrc, "lv.2") ||
              ContainsToken(tierSrc, "lv. 2") ||
              ContainsToken(tierSrc, "lv 2") ||
              (!hasRealName && ContainsToken(tierSrc, "_02")) ||
              ContainsToken(tierSrc, "level2") ||
              ContainsToken(tierSrc, "level 2") ||
              ContainsToken(tierSrc, " ii") || ContainsToken(tierSrc, "4x") ||
              ContainsToken(tierSrc, "silencer") ||
              ContainsToken(tierSrc, "suppressor") ||
              ContainsToken(tierSrc, "med kit") ||
              ContainsToken(tierSrc, "first aid") ||
              ContainsToken(tierSrc, "adrenaline"))) {
    m.tier = 2;
  }

  // 1. Airdrops / Crates (always highest priority)
  if (ContainsToken(combined, "airdrop") || ContainsToken(combined, "supply") ||
      ContainsToken(combined, "heritage") ||
      ContainsToken(combined, "treasure") ||
      ContainsToken(combined, "coffinbox") ||
      ContainsToken(combined, "kongtou")) {
    m.category = LootCategory::AirdropCrate;
    m.tier = 3;
    if (hasRealName)
      m.label = rawName;
    else if (ContainsToken(combined, "airdrop") ||
             ContainsToken(combined, "kongtou"))
      m.label = "Airdrop";
    else if (ContainsToken(combined, "treasure"))
      m.label = "Treasure Box";
    else
      m.label = "Supply Crate";
    return m;
  }

  // 2. Authoritative CPython PROP_TYPE classification (from
  // data_battle_ground_prop) Cosmetic appearances (PropTypeAppearance) stay
  // Unknown so floor clothing never shows up under Armor or Weapons.
  if (!propTypeName.empty()) {
    if (ContainsToken(lowPt, "appearance") ||
        ContainsToken(lowPt, "singitem")) {
      m.category = LootCategory::Unknown;
      if (hasRealName)
        m.label = rawName;
      else if (propId > 0)
        m.label = "Item #" + std::to_string(propId);
      else
        m.label = "Loot";
      return m;
    }
    m.category = ClassifyLootByPropTypeName(propTypeName);
    // Guard against legacy or generic ammo prop types wrapping throwables.
    if (m.category == LootCategory::Ammo &&
        (ContainsToken(combined, "grenade") ||
         ContainsToken(combined, "shoulei") ||
         ContainsToken(combined, "smoke") ||
         ContainsToken(combined, "yanwu") ||
         ContainsToken(combined, "flashbang") ||
         ContainsToken(combined, "molotov") ||
         ContainsToken(combined, "/sl/"))) {
      m.category = LootCategory::Throwable;
    }
    if (m.category == LootCategory::Weapon && m.tier < 2)
      m.tier = 2;
  }

  // 3. String / model hint classification when PROP_TYPE didn't resolve
  // category
  if (m.category == LootCategory::Unknown) {
    if (ContainsToken(combined, "medkit") ||
        ContainsToken(combined, "med_kit") ||
        ContainsToken(combined, "med kit") ||
        ContainsToken(combined, "firstaid") ||
        ContainsToken(combined, "first_aid") ||
        ContainsToken(combined, "first aid") ||
        ContainsToken(combined, "bandage") ||
        ContainsToken(combined, "drink") ||
        ContainsToken(combined, "syringe") ||
        ContainsToken(combined, "adrenaline") ||
        ContainsToken(combined, "painkiller") ||
        ContainsToken(combined, "yaobao") ||
        ContainsToken(combined, "bengdai") ||
        ContainsToken(combined, "yinliao") ||
        ContainsToken(combined, "yiliao") || ContainsToken(combined, "heal")) {
      m.category = LootCategory::Medical;
    } else if (ContainsToken(combined, "helmet") ||
               ContainsToken(combined, "toukui") ||
               ContainsToken(combined, "armor") ||
               ContainsToken(combined, "vest") ||
               ContainsToken(combined, "fangdanyi") ||
               ContainsToken(combined, "hujia") ||
               ContainsToken(combined, "backpack") ||
               ContainsToken(combined, "beibao") ||
               ContainsToken(combined, "bag_") ||
               ContainsToken(combined, "ghillie") ||
               ContainsToken(combined, "grass guise") ||
               ContainsToken(combined, "jili")) {
      m.category = LootCategory::Armor;
    } else if (ContainsToken(combined, "scope") ||
               ContainsToken(combined, "sight") ||
               ContainsToken(combined, "reddot") ||
               ContainsToken(combined, "red dot") ||
               ContainsToken(combined, "holo") ||
               ContainsToken(combined, "2x") || ContainsToken(combined, "4x") ||
               ContainsToken(combined, "8x") ||
               ContainsToken(combined, "15x") ||
               ContainsToken(combined, "silencer") ||
               ContainsToken(combined, "suppressor") ||
               ContainsToken(combined, "compensator") ||
               ContainsToken(combined, "flashhider") ||
               ContainsToken(combined, "flash hider") ||
               ContainsToken(combined, "ext_mag") ||
               ContainsToken(combined, "ex-mag") ||
               ContainsToken(combined, "quickdraw") ||
               ContainsToken(combined, "magazine") ||
               ContainsToken(combined, "grip") ||
               ContainsToken(combined, "stock") ||
               ContainsToken(combined, "choke") ||
               ContainsToken(combined, "/jmj/") ||
               ContainsToken(combined, "/mj/") ||
               ContainsToken(combined, "/xsq/") ||
               ContainsToken(combined, "/dj/") ||
               ContainsToken(combined, "/wb/") ||
               ContainsToken(combined, "/qt/")) {
      m.category = LootCategory::ScopeAttach;
    } else if (ContainsToken(combined, "grenade") ||
               ContainsToken(combined, "shoulei") ||
               ContainsToken(combined, "smoke") ||
               ContainsToken(combined, "yanwu") ||
               ContainsToken(combined, "flashbang") ||
               ContainsToken(combined, "flash bomb") ||
               ContainsToken(combined, "stun") ||
               ContainsToken(combined, "molotov") ||
               ContainsToken(combined, "c4") ||
               ContainsToken(combined, "/sl/")) {
      m.category = LootCategory::Throwable;
    } else if (ContainsToken(combined, "ammo") ||
               ContainsToken(combined, "bullet") ||
               ContainsToken(combined, "zidan") ||
               ContainsToken(combined, "shell")) {
      m.category = LootCategory::Ammo;
    } else if (ContainsToken(combined, "m4a1") ||
               ContainsToken(combined, "akm") ||
               ContainsToken(combined, "ar15") ||
               ContainsToken(combined, "acr") ||
               ContainsToken(combined, "an94") ||
               ContainsToken(combined, "aug") ||
               ContainsToken(combined, "qbz") ||
               ContainsToken(combined, "qbu88") ||
               ContainsToken(combined, "scar") ||
               ContainsToken(combined, "awm") ||
               ContainsToken(combined, "barrett") ||
               ContainsToken(combined, "m110") ||
               ContainsToken(combined, "svd") ||
               ContainsToken(combined, "m14ebr") ||
               ContainsToken(combined, "m249") ||
               ContainsToken(combined, "thompson") ||
               ContainsToken(combined, "pp19") ||
               ContainsToken(combined, "mp7") ||
               ContainsToken(combined, "p90") ||
               ContainsToken(combined, "vector") ||
               ContainsToken(combined, "m870") ||
               ContainsToken(combined, "m1887") ||
               ContainsToken(combined, "aa12") ||
               ContainsToken(combined, "wro") ||
               ContainsToken(combined, "rpg") ||
               ContainsToken(combined, "weapon/") ||
               ContainsToken(combined, "rifle") ||
               ContainsToken(combined, "sniper") ||
               ContainsToken(combined, "shotgun") ||
               ContainsToken(combined, "smg") ||
               ContainsToken(combined, "pistol") ||
               ContainsToken(combined, "/bq/") ||
               ContainsToken(combined, "/jjq/") ||
               ContainsToken(combined, "/cfq/") ||
               ContainsToken(combined, "/sdq/")) {
      m.category = LootCategory::Weapon;
      if (m.tier < 2)
        m.tier = 2;
    }
  }

  // 4. Fallback by ROS propId ranges & numeric propType
  if (m.category == LootCategory::Unknown && propId > 0)
    m.category = ClassifyLootByPropId(propId);

  if (m.category == LootCategory::Unknown && propType > 0) {
    if (propType == 1 || propType == 2)
      m.category = LootCategory::Weapon;
    else if (propType == 3)
      m.category = LootCategory::Ammo;
    else if (propType == 4 || propType == 5)
      m.category = LootCategory::Armor;
    else if (propType == 6)
      m.category = LootCategory::Medical;
    else if (propType == 7 || propType == 8)
      m.category = LootCategory::ScopeAttach;
  }

  // Promote tier from known ROS propId when strings didn't carry a tier tag.
  if (rawName.empty() && rawHint.empty() && propId > 0) {
    const int idTier = FallbackLootTierById(propId);
    if (idTier > m.tier)
      m.tier = idTier;
  }

  // 5. Label resolution: ALWAYS preserve real game name verbatim when
  // available!
  if (hasRealName) {
    m.label = rawName;
    return m;
  }

  // Synthesize canonical label from model/icon hints when rawName was absent
  if (m.category == LootCategory::Medical) {
    if (ContainsToken(combined, "medkit") ||
        ContainsToken(combined, "med_kit") || ContainsToken(combined, "yiliao"))
      m.label = "Medkit";
    else if (ContainsToken(combined, "firstaid") ||
             ContainsToken(combined, "first_aid") ||
             ContainsToken(combined, "first aid") ||
             ContainsToken(combined, "yaobao"))
      m.label = "First Aid";
    else if (ContainsToken(combined, "bandage") ||
             ContainsToken(combined, "bengdai"))
      m.label = "Bandage";
    else if (ContainsToken(combined, "drink") ||
             ContainsToken(combined, "yinliao"))
      m.label = "Sports Drink";
    else if (ContainsToken(combined, "syringe") ||
             ContainsToken(combined, "adrenaline"))
      m.label = "Adrenaline";
  } else if (m.category == LootCategory::Armor) {
    if (ContainsToken(combined, "ghillie") || ContainsToken(combined, "jili"))
      m.label = "Ghillie Suit";
    else if (ContainsToken(combined, "helmet") ||
             ContainsToken(combined, "toukui"))
      m.label = "Helmet Lv." + std::to_string(m.tier);
    else if (ContainsToken(combined, "armor") ||
             ContainsToken(combined, "vest") ||
             ContainsToken(combined, "fangdanyi") ||
             ContainsToken(combined, "hujia"))
      m.label = "Armor Lv." + std::to_string(m.tier);
    else if (ContainsToken(combined, "backpack") ||
             ContainsToken(combined, "beibao") ||
             ContainsToken(combined, "bag_"))
      m.label = "Backpack Lv." + std::to_string(m.tier);
  } else if (m.category == LootCategory::ScopeAttach) {
    if (ContainsToken(combined, "15x"))
      m.label = "15x Scope";
    else if (ContainsToken(combined, "8x"))
      m.label = "8x Scope";
    else if (ContainsToken(combined, "4x"))
      m.label = "4x Scope";
    else if (ContainsToken(combined, "2x"))
      m.label = "2x Scope";
    else if (ContainsToken(combined, "holo"))
      m.label = "Holo Sight";
    else if (ContainsToken(combined, "reddot") ||
             ContainsToken(combined, "red dot"))
      m.label = "Red Dot";
    else if (ContainsToken(combined, "silencer") ||
             ContainsToken(combined, "suppressor") ||
             ContainsToken(combined, "/xsq/"))
      m.label = "Suppressor";
    else if (ContainsToken(combined, "compensator"))
      m.label = "Compensator";
    else if (ContainsToken(combined, "grip") || ContainsToken(combined, "/wb/"))
      m.label = "Foregrip";
    else if (ContainsToken(combined, "mag") || ContainsToken(combined, "/dj/"))
      m.label = "Extended Mag";
    else if (ContainsToken(combined, "stock") ||
             ContainsToken(combined, "/qt/"))
      m.label = "Stock";
  } else if (m.category == LootCategory::Throwable) {
    if (ContainsToken(combined, "smoke") || ContainsToken(combined, "yanwu"))
      m.label = "Smoke Grenade";
    else if (ContainsToken(combined, "flash") || ContainsToken(combined, "stun"))
      m.label = "Flashbang";
    else if (ContainsToken(combined, "molotov"))
      m.label = "Molotov";
    else
      m.label = "Frag Grenade";
  } else if (m.category == LootCategory::Ammo) {
    if (ContainsToken(combined, "sniper") ||
        ContainsToken(combined, "jjq"))
      m.label = "Sniper Ammo";
    else if (ContainsToken(combined, "rifle") || ContainsToken(combined, "bq"))
      m.label = "Rifle Ammo";
    else if (ContainsToken(combined, "smg") || ContainsToken(combined, "cfq"))
      m.label = "SMG Ammo";
    else if (ContainsToken(combined, "shotgun") ||
             ContainsToken(combined, "sdq"))
      m.label = "Shotgun Ammo";
    else if (ContainsToken(combined, "pistol"))
      m.label = "Pistol Ammo";
  }

  if (m.label.empty()) {
    if (const char *byId = FallbackLootLabelById(propId)) {
      m.label = byId;
    } else {
      const std::string cleaned = CleanLootBasename(rawHint);
      if (IsUsableLootDisplayName(cleaned))
        m.label = cleaned;
      else if (propId > 0)
        m.label = "Item #" + std::to_string(propId);
      else
        m.label = "Loot";
    }
  }
  return m;
}

inline bool IsHighTierLootMeta(const LootMeta &meta) {
  return meta.category == LootCategory::AirdropCrate || meta.tier >= 3;
}

inline bool IsLv3Loot(int propId, const std::string &label) {
  if (propId == 3 || propId == 7 || propId == 10)
    return true;
  if (label.empty())
    return false;
  const std::string low = ToLowerAsciiStr(label);
  if (ContainsToken(low, "lv 3") || ContainsToken(low, "lv.3") ||
      ContainsToken(low, "lv. 3") || ContainsToken(low, "lv3") ||
      ContainsToken(low, "lv_3") || ContainsToken(low, "level 3") ||
      ContainsToken(low, "level3"))
    return true;
  const size_t pos = low.find(" iii");
  if (pos != std::string::npos) {
    const size_t end = pos + 4;
    if (end == low.size() || low[end] == ' ' || low[end] == '-' ||
        low[end] == ')')
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Customizable Loot Filter (categories, individual item picks, strict whitelist)
// ---------------------------------------------------------------------------
enum class LootFilterMode : int {
  CategoriesOnly = 0,
  CategoriesAndItems = 1,
  SelectedItemsOnly = 2
};

struct LootCategoryFlags {
  bool weapons = true;
  bool armor = true;
  bool medical = true;
  bool scopes = true;
  bool ammo = false;
  bool throwables = true;
  bool crates = true;
  bool unknown = false;
};

struct BuiltInLootCatalogEntry {
  const char *displayName;
  LootCategory category;
  int tier;
  int propId;
  const char *matchTokens; // '|' separated normalized phrases
};

struct LootDisplayDecision {
  bool show = false;
  bool matchedCustomItem = false;
};

inline const char *LootCategoryShortName(LootCategory cat) {
  switch (cat) {
  case LootCategory::Weapon:
    return "Gun";
  case LootCategory::Armor:
    return "Armor";
  case LootCategory::Medical:
    return "Med";
  case LootCategory::ScopeAttach:
    return "Scope";
  case LootCategory::Ammo:
    return "Ammo";
  case LootCategory::Throwable:
    return "Nade";
  case LootCategory::AirdropCrate:
    return "Crate";
  default:
    return "Item";
  }
}

// Lowercase, convert punctuation separators (._-/) to spaces, collapse whitespace.
inline std::string NormalizeLootKey(const std::string &raw) {
  std::string out;
  out.reserve(raw.size());
  bool prevSpace = true;
  for (unsigned char ch : raw) {
    if (ch >= 'A' && ch <= 'Z') {
      out.push_back(static_cast<char>(ch - 'A' + 'a'));
      prevSpace = false;
    } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
      out.push_back(static_cast<char>(ch));
      prevSpace = false;
    } else if (ch == ' ' || ch == '\t' || ch == '.' || ch == '_' ||
               ch == '-' || ch == '/' || ch == '\\') {
      if (!prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    }
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

// Word-boundary phrase match on already-normalized space-delimited strings.
inline bool ContainsNormalizedWordPhrase(const std::string &hayNorm,
                                         const std::string &needleNorm) {
  if (hayNorm.empty() || needleNorm.empty())
    return false;
  size_t pos = 0;
  while ((pos = hayNorm.find(needleNorm, pos)) != std::string::npos) {
    const bool leftOk = (pos == 0 || hayNorm[pos - 1] == ' ');
    const size_t end = pos + needleNorm.size();
    const bool rightOk = (end == hayNorm.size() || hayNorm[end] == ' ');
    if (leftOk && rightOk)
      return true;
    pos += 1;
  }
  return false;
}

inline const std::vector<BuiltInLootCatalogEntry> &GetBuiltInLootCatalog() {
  static const std::vector<BuiltInLootCatalogEntry> kCatalog = {
      // Weapons - Snipers / DMR / LMG / Special
      {"AWM", LootCategory::Weapon, 3, 1006, "awm"},
      {"Barrett", LootCategory::Weapon, 3, 0, "barrett"},
      {"M249", LootCategory::Weapon, 3, 1004, "m249"},
      {"AUG", LootCategory::Weapon, 3, 0, "aug"},
      {"M110", LootCategory::Weapon, 3, 0, "m110"},
      {"Gatling", LootCategory::Weapon, 3, 0, "gatling"},
      {"RPG", LootCategory::Weapon, 3, 0, "rpg"},
      // Weapons - Rifles
      {"M4A1", LootCategory::Weapon, 2, 1001, "m4a1"},
      {"AKM", LootCategory::Weapon, 2, 1002, "akm"},
      {"M14EBR", LootCategory::Weapon, 2, 1003, "m14ebr|m14 ebr"},
      {"AR15", LootCategory::Weapon, 2, 0, "ar15|ar 15"},
      {"ACR", LootCategory::Weapon, 2, 0, "acr"},
      {"AN94", LootCategory::Weapon, 2, 0, "an94|an 94"},
      {"QBZ", LootCategory::Weapon, 2, 0, "qbz"},
      {"QBU88", LootCategory::Weapon, 2, 0, "qbu88|qbu 88"},
      {"SCAR", LootCategory::Weapon, 2, 0, "scar"},
      {"SVD", LootCategory::Weapon, 2, 0, "svd"},
      // Weapons - SMGs & Shotguns
      {"MP7", LootCategory::Weapon, 2, 0, "mp7"},
      {"P90", LootCategory::Weapon, 2, 0, "p90"},
      {"Vector", LootCategory::Weapon, 2, 0, "vector"},
      {"Thompson", LootCategory::Weapon, 2, 0, "thompson"},
      {"PP19", LootCategory::Weapon, 2, 0, "pp19|pp 19"},
      {"M870", LootCategory::Weapon, 2, 0, "m870"},
      {"M1887", LootCategory::Weapon, 2, 0, "m1887"},
      {"AA12", LootCategory::Weapon, 2, 0, "aa12"},
      {"WRO", LootCategory::Weapon, 2, 0, "wro"},

      // Armor & Backpacks
      {"Lv.3 Helmet", LootCategory::Armor, 3, 3,
       "lv 3 helmet|lv3 helmet|level 3 helmet|helmet lv 3|helmet lv3|"
       "helmet iii|helmet 3"},
      {"Lv.3 Armor", LootCategory::Armor, 3, 7,
       "lv 3 armor|lv3 armor|level 3 armor|armor lv 3|armor lv3|"
       "lv 3 vest|vest lv 3|armor iii|vest iii"},
      {"Lv.3 Backpack", LootCategory::Armor, 3, 10,
       "lv 3 backpack|lv3 backpack|level 3 backpack|backpack lv 3|"
       "backpack lv3|backpack iii"},
      {"Ghillie Suit", LootCategory::Armor, 3, 0, "ghillie|grass guise"},
      {"Jetpack", LootCategory::Armor, 3, 0, "jetpack|jet pack"},
      {"Lv.2 Helmet", LootCategory::Armor, 2, 2,
       "lv 2 helmet|lv2 helmet|level 2 helmet|helmet lv 2|helmet lv2|"
       "helmet ii|helmet 2"},
      {"Lv.2 Armor", LootCategory::Armor, 2, 6,
       "lv 2 armor|lv2 armor|level 2 armor|armor lv 2|armor lv2|"
       "lv 2 vest|vest lv 2|armor ii|vest ii"},
      {"Lv.2 Backpack", LootCategory::Armor, 2, 9,
       "lv 2 backpack|lv2 backpack|level 2 backpack|backpack lv 2|"
       "backpack lv2|backpack ii"},
      {"Lv.1 Helmet", LootCategory::Armor, 1, 1,
       "lv 1 helmet|lv1 helmet|level 1 helmet|helmet lv 1|helmet lv1|"
       "helmet i|helmet 1"},
      {"Lv.1 Armor", LootCategory::Armor, 1, 4,
       "lv 1 armor|lv1 armor|level 1 armor|armor lv 1|armor lv1|"
       "lv 1 vest|vest lv 1|armor i|vest i"},
      {"Lv.1 Backpack", LootCategory::Armor, 1, 8,
       "lv 1 backpack|lv1 backpack|level 1 backpack|backpack lv 1|"
       "backpack lv1|backpack i"},

      // Medical
      {"First Aid Kit", LootCategory::Medical, 3, 103,
       "first aid kit|first aid"},
      {"Med Kit", LootCategory::Medical, 2, 102, "med kit|medkit"},
      {"Adrenaline", LootCategory::Medical, 2, 0, "adrenaline|syringe"},
      {"Painkiller", LootCategory::Medical, 1, 104, "painkiller"},
      {"Sports Drink", LootCategory::Medical, 1, 105, "sports drink|drink"},
      {"Bandage", LootCategory::Medical, 1, 101, "bandage"},

      // Scopes & Attachments
      {"8x Scope", LootCategory::ScopeAttach, 3, 0, "8x|8x scope"},
      {"4x Scope", LootCategory::ScopeAttach, 2, 0, "4x|4x scope"},
      {"2x Scope", LootCategory::ScopeAttach, 1, 1273, "2x|2x scope"},
      {"Holo Sight", LootCategory::ScopeAttach, 1, 0, "holo|holo sight"},
      {"Red Dot", LootCategory::ScopeAttach, 1, 0, "red dot|reddot"},
      {"Suppressor", LootCategory::ScopeAttach, 2, 0, "suppressor|silencer"},
      {"Compensator", LootCategory::ScopeAttach, 1, 0, "compensator"},
      {"Extended Mag", LootCategory::ScopeAttach, 1, 0,
       "extended mag|ex mag|ext mag|quickdraw|magazine"},
      {"Foregrip", LootCategory::ScopeAttach, 1, 0, "foregrip|grip"},
      {"Stock", LootCategory::ScopeAttach, 1, 0, "stock"},

      // Ammo
      {"Sniper Ammo", LootCategory::Ammo, 2, 1103,
       "sniper ammo|sniper bullet"},
      {"Rifle Ammo", LootCategory::Ammo, 1, 1102, "rifle ammo|rifle bullet"},
      {"SMG Ammo", LootCategory::Ammo, 1, 1104, "smg ammo|smg bullet"},
      {"Shotgun Ammo", LootCategory::Ammo, 1, 1101,
       "shotgun ammo|sg ammo|shotgun shell"},
      {"Pistol Ammo", LootCategory::Ammo, 1, 1105, "pistol ammo"},

      // Grenades & Throwables
      {"Frag Grenade", LootCategory::Throwable, 2, 0,
       "frag grenade|grenade|frag"},
      {"Smoke Grenade", LootCategory::Throwable, 2, 0, "smoke grenade|smoke"},
      {"Molotov", LootCategory::Throwable, 1, 0, "molotov"},
      {"Flashbang", LootCategory::Throwable, 1, 0,
       "flashbang|flash grenade|flash bomb|stun grenade"},

      // Airdrops & Crates
      {"Airdrop", LootCategory::AirdropCrate, 3, 0, "airdrop|kongtou"},
      {"Supply Crate", LootCategory::AirdropCrate, 3, 0,
       "supply crate|supply|heritage|crate"},
      {"Treasure Box", LootCategory::AirdropCrate, 3, 0, "treasure|treasure box"},
  };
  return kCatalog;
}

inline const BuiltInLootCatalogEntry *
FindBuiltInLootEntryBySelection(const std::string &selectedName) {
  const std::string normSel = NormalizeLootKey(selectedName);
  if (normSel.empty())
    return nullptr;
  for (const auto &entry : GetBuiltInLootCatalog()) {
    if (NormalizeLootKey(entry.displayName) == normSel)
      return &entry;
  }
  return nullptr;
}

inline bool LootItemMatchesBuiltInEntry(int propId, LootCategory itemCat,
                                        const std::string &normLabel,
                                        const BuiltInLootCatalogEntry &entry) {
  if (entry.propId > 0 && propId == entry.propId)
    return true;
  if (itemCat != LootCategory::Unknown && entry.category != itemCat)
    return false;
  if (normLabel.empty())
    return false;

  const std::string normDisp = NormalizeLootKey(entry.displayName);
  if (normLabel == normDisp)
    return true;

  if (!entry.matchTokens || !entry.matchTokens[0])
    return ContainsNormalizedWordPhrase(normLabel, normDisp);

  const char *p = entry.matchTokens;
  while (*p) {
    const char *bar = std::strchr(p, '|');
    const std::string tok =
        bar ? std::string(p, static_cast<size_t>(bar - p)) : std::string(p);
    if (!tok.empty() && ContainsNormalizedWordPhrase(normLabel, tok))
      return true;
    if (!bar)
      break;
    p = bar + 1;
  }
  return false;
}

inline bool LootItemMatchesSelection(int propId, LootCategory itemCat,
                                     const std::string &itemLabel,
                                     const std::string &selectedName) {
  const std::string normSel = NormalizeLootKey(selectedName);
  if (normSel.empty())
    return false;
  const std::string normLabel = NormalizeLootKey(itemLabel);
  if (!normLabel.empty() && normLabel == normSel)
    return true;

  if (const BuiltInLootCatalogEntry *builtin =
          FindBuiltInLootEntryBySelection(selectedName)) {
    return LootItemMatchesBuiltInEntry(propId, itemCat, normLabel, *builtin);
  }
  return !normLabel.empty() && ContainsNormalizedWordPhrase(normLabel, normSel);
}

inline bool
LootItemMatchesAnySelection(int propId, LootCategory itemCat,
                            const std::string &itemLabel,
                            const std::vector<std::string> &selectedItems) {
  for (const auto &sel : selectedItems) {
    if (LootItemMatchesSelection(propId, itemCat, itemLabel, sel))
      return true;
  }
  return false;
}

inline bool IsLootItemSelected(const std::vector<std::string> &selectedItems,
                               const std::string &itemName) {
  const std::string norm = NormalizeLootKey(itemName);
  if (norm.empty())
    return false;
  for (const auto &s : selectedItems) {
    if (NormalizeLootKey(s) == norm)
      return true;
  }
  return false;
}

inline std::string SanitizeLootSelectionName(const std::string &raw) {
  size_t a = 0;
  while (a < raw.size() && (raw[a] == ' ' || raw[a] == '\t' || raw[a] == '\r' ||
                            raw[a] == '\n'))
    ++a;
  size_t b = raw.size();
  while (b > a && (raw[b - 1] == ' ' || raw[b - 1] == '\t' ||
                   raw[b - 1] == '\r' || raw[b - 1] == '\n'))
    --b;
  if (b <= a)
    return std::string();
  std::string out;
  out.reserve((std::min)(b - a, static_cast<size_t>(48)));
  for (size_t i = a; i < b && out.size() < 48; ++i) {
    const unsigned char ch = static_cast<unsigned char>(raw[i]);
    if (ch >= 0x20 && ch <= 0x7E && ch != ',')
      out.push_back(static_cast<char>(ch));
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return NormalizeLootKey(out).empty() ? std::string() : out;
}

inline bool SetLootItemSelected(std::vector<std::string> &selectedItems,
                                const std::string &itemName,
                                bool wantSelected) {
  const std::string clean = SanitizeLootSelectionName(itemName);
  const std::string norm = NormalizeLootKey(clean);
  if (norm.empty())
    return false;

  for (auto it = selectedItems.begin(); it != selectedItems.end(); ++it) {
    if (NormalizeLootKey(*it) == norm) {
      if (!wantSelected) {
        selectedItems.erase(it);
        return true;
      }
      return false;
    }
  }
  if (wantSelected && selectedItems.size() < 256) {
    selectedItems.push_back(clean);
    return true;
  }
  return false;
}

inline void ParseLootSelectionCsv(const std::string &csv,
                                  std::vector<std::string> &out) {
  std::string cur;
  for (size_t i = 0; i <= csv.size(); ++i) {
    if (i == csv.size() || csv[i] == ',') {
      SetLootItemSelected(out, cur, true);
      cur.clear();
    } else {
      cur.push_back(csv[i]);
    }
  }
}

inline bool IsLootCategoryEnabled(const LootCategoryFlags &cats,
                                  LootCategory cat, bool isAirdrop) {
  if (isAirdrop || cat == LootCategory::AirdropCrate)
    return cats.crates;
  switch (cat) {
  case LootCategory::Weapon:
    return cats.weapons;
  case LootCategory::Armor:
    return cats.armor;
  case LootCategory::Medical:
    return cats.medical;
  case LootCategory::ScopeAttach:
    return cats.scopes;
  case LootCategory::Ammo:
    return cats.ammo;
  case LootCategory::Throwable:
    return cats.throwables;
  case LootCategory::Unknown:
  default:
    return cats.unknown;
  }
}

inline LootDisplayDecision
EvaluateLootFilter(LootFilterMode mode, const LootCategoryFlags &cats,
                   bool highTierOnly,
                   const std::vector<std::string> &selectedItems, int propId,
                   LootCategory itemCat, int itemTier, bool isAirdrop,
                   const std::string &itemLabel) {
  LootDisplayDecision d;
  const bool isCrate = (itemCat == LootCategory::AirdropCrate || isAirdrop);
  const bool customMatch =
      !selectedItems.empty() &&
      LootItemMatchesAnySelection(propId, itemCat, itemLabel, selectedItems);

  if (mode == LootFilterMode::SelectedItemsOnly) {
    d.show = customMatch;
    d.matchedCustomItem = customMatch;
    return d;
  }

  if (mode == LootFilterMode::CategoriesAndItems && customMatch) {
    d.show = true;
    d.matchedCustomItem = true;
    return d;
  }

  const bool catOk = IsLootCategoryEnabled(cats, itemCat, isAirdrop);
  if (!catOk)
    return d;
  if (highTierOnly && !isCrate && itemTier < 3)
    return d;

  d.show = true;
  return d;
}

// Unified loot filter rule: when specific items are selected, show ONLY those
// items; when no specific items are selected, show all enabled categories.
inline LootFilterMode
ResolveEffectiveLootFilterMode(const std::vector<std::string> &selectedItems) {
  return selectedItems.empty() ? LootFilterMode::CategoriesOnly
                               : LootFilterMode::SelectedItemsOnly;
}

// ---------------------------------------------------------------------------
// Smart Loot Priority & Inventory-Aware Filtering
// ---------------------------------------------------------------------------
enum class LootSubSlot : uint8_t {
  None = 0,
  PrimaryWeapon = 1,
  SecondaryPistol = 2,
  MeleeWeapon = 3,
  Helmet = 4,
  Vest = 5,
  Backpack = 6,
  SpecialGear = 7,
  Scope = 8,
  Muzzle = 9,
  Magazine = 10,
  Grip = 11,
  Stock = 12,
  AmmoStack = 13,
  HealFull = 14,
  HealBoost = 15,
  HealLight = 16,
  Frag = 17,
  Smoke = 18,
  Molotov = 19,
  Flash = 20,
  Crate = 21
};

enum class WeaponClass : uint8_t {
  Unknown = 0,
  Sniper = 1,
  LMG = 2,
  AssaultRifle = 3,
  DMR = 4,
  SMG = 5,
  Shotgun = 6,
  Pistol = 7,
  Melee = 8
};

enum class AmmoKind : uint8_t {
  Unknown = 0,
  Rifle = 1,
  Sniper = 2,
  SMG = 3,
  Shotgun = 4,
  Pistol = 5
};

enum class SmartLootPriority : int {
  Default = 0,
  Low = 1,
  Normal = 2,
  High = 3,
  MustHave = 4
};

struct LootItemProfile {
  LootCategory category = LootCategory::Unknown;
  LootSubSlot subSlot = LootSubSlot::None;
  WeaponClass weaponClass = WeaponClass::Unknown;
  AmmoKind ammoKind = AmmoKind::Unknown;
  int rank = 0; // Comparable within the same subSlot
  std::string canonicalKey;
};

struct EquippedWeaponInfo {
  int slotIndex = -1;
  int propId = 0;
  WeaponClass weaponClass = WeaponClass::Unknown;
  AmmoKind ammoKind = AmmoKind::Unknown;
  int weaponRank = 0;
  std::string canonicalKey;
  std::string displayName;
  int scopeRank = 0;  // 0=none, 1=RedDot, 2=Holo, 3=2x, 4=4x, 5=8x, 6=15x
  int muzzleRank = 0; // 0=none, 1=FlashHider/Choke, 2=Compensator, 3=Suppressor
  int magRank = 0;    // 0=none, 1=Quickdraw, 2=Extended, 3=ExtQuickdraw
  int gripRank = 0;   // 0=none, 1=Grip, 2=Advanced Grip
  int stockRank = 0;  // 0=none, 1=Stock, 2=Tactical Stock
};

struct PlayerInventoryState {
  bool valid = false;
  bool hasBackpackScan = false;
  int helmetLevel = 0;   // 0..3
  int vestLevel = 0;     // 0..3
  int backpackLevel = 0; // 0..3
  bool hasGhillie = false;
  bool hasJetpack = false;
  bool hasMelee = false;
  bool hasPistol = false;
  std::vector<EquippedWeaponInfo> primaryWeapons;
  std::vector<int> spareScopeRanks;
  int ammoRifle = 0;
  int ammoSniper = 0;
  int ammoSmg = 0;
  int ammoShotgun = 0;
  int ammoPistol = 0;
  int fullMeds = 0;
  int boosts = 0;
  int bandages = 0;
  int frags = 0;
  int smokes = 0;
  int molotovs = 0;
  int flashes = 0;
  float bagUsed = 0.0f;
  float bagMax = 0.0f;

  float BagFillRatio() const {
    if (bagMax <= 1.0e-3f)
      return -1.0f;
    return (std::max)(0.0f, (std::min)(1.5f, bagUsed / bagMax));
  }
  bool IsBagNearlyFull() const { return BagFillRatio() >= 0.88f; }
  bool IsBagFull() const { return BagFillRatio() >= 0.96f; }
};

struct SmartLootConfig {
  bool enabled = true;
  bool hideDowngrades = true;
  bool matchWeaponAmmo = true;
  bool respectCapacity = true;
  int targetRifleAmmo = 180;
  int targetSniperAmmo = 50;
  int targetSmgAmmo = 180;
  int targetShotgunAmmo = 36;
  int targetPistolAmmo = 60;
  int targetFullMeds = 4;
  int targetBoosts = 4;
  int targetBandages = 5;
  int targetFrags = 3;
  int targetSmokes = 3;
  int targetOtherThrowables = 2;
  // Keyed by NormalizeLootKey(itemName) -> static_cast<int>(SmartLootPriority)
  std::unordered_map<std::string, int> itemPriorities;
};

struct SmartLootDecision {
  bool show = true;
  bool isUpgrade = false;
  bool isPinned = false;
  int priorityBoost = 0;
  const char *reason = "ok";
};

inline const char *SmartLootPriorityLabel(SmartLootPriority p) {
  switch (p) {
  case SmartLootPriority::Low:
    return "Low";
  case SmartLootPriority::Normal:
    return "Med";
  case SmartLootPriority::High:
    return "High";
  case SmartLootPriority::MustHave:
    return "Pin";
  case SmartLootPriority::Default:
  default:
    return "Auto";
  }
}

inline SmartLootPriority ClampSmartLootPriority(int raw) {
  if (raw <= static_cast<int>(SmartLootPriority::Default))
    return SmartLootPriority::Default;
  if (raw >= static_cast<int>(SmartLootPriority::MustHave))
    return SmartLootPriority::MustHave;
  return static_cast<SmartLootPriority>(raw);
}

inline SmartLootPriority
GetSmartLootItemPriority(const std::unordered_map<std::string, int> &prioMap,
                         int propId, LootCategory itemCat,
                         const std::string &itemLabel) {
  if (prioMap.empty())
    return SmartLootPriority::Default;
  const std::string normLabel = NormalizeLootKey(itemLabel);
  if (!normLabel.empty()) {
    auto it = prioMap.find(normLabel);
    if (it != prioMap.end())
      return ClampSmartLootPriority(it->second);
  }
  for (const auto &kv : prioMap) {
    if (kv.second <= static_cast<int>(SmartLootPriority::Default))
      continue;
    if (LootItemMatchesSelection(propId, itemCat, itemLabel, kv.first))
      return ClampSmartLootPriority(kv.second);
  }
  return SmartLootPriority::Default;
}

inline void SetSmartLootItemPriority(std::unordered_map<std::string, int> &map,
                                     const std::string &itemName,
                                     SmartLootPriority prio) {
  const std::string key = NormalizeLootKey(itemName);
  if (key.empty())
    return;
  if (prio == SmartLootPriority::Default)
    map.erase(key);
  else
    map[key] = static_cast<int>(prio);
}

inline int DetectEquipmentLevel(int propId, const std::string &norm, int tier) {
  if (propId == 3 || propId == 7 || propId == 10)
    return 3;
  if (propId == 2 || propId == 6 || propId == 9)
    return 2;
  if (propId == 1 || propId == 4 || propId == 5 || propId == 8)
    return 1;
  if (ContainsNormalizedWordPhrase(norm, "lv 3") ||
      ContainsNormalizedWordPhrase(norm, "lv3") ||
      ContainsNormalizedWordPhrase(norm, "level 3") ||
      ContainsNormalizedWordPhrase(norm, "level3") ||
      ContainsNormalizedWordPhrase(norm, "iii"))
    return 3;
  if (ContainsNormalizedWordPhrase(norm, "lv 2") ||
      ContainsNormalizedWordPhrase(norm, "lv2") ||
      ContainsNormalizedWordPhrase(norm, "level 2") ||
      ContainsNormalizedWordPhrase(norm, "level2") ||
      ContainsNormalizedWordPhrase(norm, "ii"))
    return 2;
  if (ContainsNormalizedWordPhrase(norm, "lv 1") ||
      ContainsNormalizedWordPhrase(norm, "lv1") ||
      ContainsNormalizedWordPhrase(norm, "level 1") ||
      ContainsNormalizedWordPhrase(norm, "level1") ||
      ContainsNormalizedWordPhrase(norm, "i"))
    return 1;
  return (std::max)(1, (std::min)(3, tier));
}

inline bool IsAttachmentCompatibleWithWeapon(WeaponClass attachClass,
                                             WeaponClass weaponClass) {
  if (attachClass == WeaponClass::Unknown ||
      weaponClass == WeaponClass::Unknown)
    return true;
  if (attachClass == weaponClass)
    return true;
  if (attachClass == WeaponClass::AssaultRifle &&
      (weaponClass == WeaponClass::DMR || weaponClass == WeaponClass::LMG))
    return true;
  if (attachClass == WeaponClass::Sniper && weaponClass == WeaponClass::DMR)
    return true;
  return false;
}

inline LootItemProfile AnalyzeLootItem(int propId, LootCategory cat, int tier,
                                       const std::string &label,
                                       const std::string &hint = "") {
  LootItemProfile p;
  p.category = cat;
  const std::string norm = NormalizeLootKey(label + " " + hint);
  const std::string normLabel = NormalizeLootKey(label);

  if (cat == LootCategory::AirdropCrate) {
    p.subSlot = LootSubSlot::Crate;
    p.rank = 3;
    p.canonicalKey = normLabel;
    return p;
  }

  if (cat == LootCategory::Armor) {
    if (ContainsNormalizedWordPhrase(norm, "ghillie") ||
        ContainsNormalizedWordPhrase(norm, "grass guise")) {
      p.subSlot = LootSubSlot::SpecialGear;
      p.rank = 3;
      p.canonicalKey = "ghillie";
      return p;
    }
    if (ContainsNormalizedWordPhrase(norm, "jetpack") ||
        ContainsNormalizedWordPhrase(norm, "jet pack") ||
        ContainsToken(norm, "jetbag")) {
      p.subSlot = LootSubSlot::SpecialGear;
      p.rank = 3;
      p.canonicalKey = "jetpack";
      return p;
    }
    const int lv = DetectEquipmentLevel(propId, norm, tier);
    p.rank = lv;
    if (propId >= 1 && propId <= 3) {
      p.subSlot = LootSubSlot::Helmet;
    } else if (propId >= 4 && propId <= 7) {
      p.subSlot = LootSubSlot::Vest;
    } else if (propId >= 8 && propId <= 10) {
      p.subSlot = LootSubSlot::Backpack;
    } else if (ContainsToken(norm, "helmet") || ContainsToken(norm, "toukui")) {
      p.subSlot = LootSubSlot::Helmet;
    } else if (ContainsToken(norm, "backpack") ||
               ContainsToken(norm, "beibao") ||
               ContainsNormalizedWordPhrase(norm, "bag")) {
      p.subSlot = LootSubSlot::Backpack;
    } else if (ContainsToken(norm, "armor") || ContainsToken(norm, "vest") ||
               ContainsToken(norm, "fangdanyi") ||
               ContainsToken(norm, "hujia")) {
      p.subSlot = LootSubSlot::Vest;
    }
    p.canonicalKey = normLabel;
    return p;
  }

  if (cat == LootCategory::ScopeAttach) {
    // Compatibility class prefix (SMG / Rifle / Sniper / Shotgun / Pistol)
    if (ContainsNormalizedWordPhrase(norm, "smg"))
      p.weaponClass = WeaponClass::SMG;
    else if (ContainsNormalizedWordPhrase(norm, "sniper") ||
             ContainsNormalizedWordPhrase(norm, "sr"))
      p.weaponClass = WeaponClass::Sniper;
    else if (ContainsNormalizedWordPhrase(norm, "shotgun") ||
             ContainsNormalizedWordPhrase(norm, "sg") ||
             ContainsToken(norm, "choke"))
      p.weaponClass = WeaponClass::Shotgun;
    else if (ContainsNormalizedWordPhrase(norm, "pistol"))
      p.weaponClass = WeaponClass::Pistol;
    else if (ContainsNormalizedWordPhrase(norm, "rifle") ||
             ContainsNormalizedWordPhrase(norm, "ar"))
      p.weaponClass = WeaponClass::AssaultRifle;

    // Scope ranks: Red Dot(1) < Holo(2) < 2x(3) < 4x(4) < 8x(5) < 15x(6)
    if (ContainsNormalizedWordPhrase(norm, "15x")) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 6;
    } else if (ContainsNormalizedWordPhrase(norm, "8x")) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 5;
    } else if (ContainsNormalizedWordPhrase(norm, "4x")) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 4;
    } else if (ContainsNormalizedWordPhrase(norm, "2x") || propId == 1273) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 3;
    } else if (ContainsToken(norm, "holo")) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 2;
    } else if (ContainsNormalizedWordPhrase(norm, "red dot") ||
               ContainsToken(norm, "reddot") || ContainsToken(norm, "sight")) {
      p.subSlot = LootSubSlot::Scope;
      p.rank = 1;
    } else if (ContainsToken(norm, "suppressor") ||
               ContainsToken(norm, "silencer")) {
      p.subSlot = LootSubSlot::Muzzle;
      p.rank = 3;
    } else if (ContainsToken(norm, "compensator")) {
      p.subSlot = LootSubSlot::Muzzle;
      p.rank = 2;
    } else if (ContainsToken(norm, "flashhider") ||
               ContainsNormalizedWordPhrase(norm, "flash hider") ||
               ContainsToken(norm, "choke") || ContainsToken(norm, "muzzle")) {
      p.subSlot = LootSubSlot::Muzzle;
      p.rank = 1;
    } else if (ContainsToken(norm, "mag") || ContainsToken(norm, "quickdraw") ||
               propId == 1277) {
      p.subSlot = LootSubSlot::Magazine;
      const bool isExt = ContainsToken(norm, "ext") ||
                         ContainsNormalizedWordPhrase(norm, "ex mag") ||
                         ContainsToken(norm, "extended");
      const bool isQd = ContainsToken(norm, "quick") ||
                        ContainsNormalizedWordPhrase(norm, "qd");
      p.rank = (isExt && isQd) ? 3 : (isExt ? 2 : 1);
    } else if (ContainsToken(norm, "grip")) {
      p.subSlot = LootSubSlot::Grip;
      p.rank = (tier >= 2 || ContainsToken(norm, "vert") ||
                ContainsToken(norm, "adv"))
                   ? 2
                   : 1;
    } else if (ContainsToken(norm, "stock")) {
      p.subSlot = LootSubSlot::Stock;
      p.rank = (tier >= 2 || ContainsToken(norm, "tact") ||
                ContainsToken(norm, "cheek"))
                   ? 2
                   : 1;
    } else {
      p.subSlot = LootSubSlot::None;
      p.rank = (std::max)(1, tier);
    }
    p.canonicalKey = normLabel;
    return p;
  }

  if (cat == LootCategory::Weapon) {
    struct WeaponSpec {
      const char *token;
      const char *canon;
      LootSubSlot slot;
      WeaponClass wclass;
      AmmoKind ammo;
      int rank;
    };
    static const WeaponSpec kSpecs[] = {
        {"awm", "awm", LootSubSlot::PrimaryWeapon, WeaponClass::Sniper,
         AmmoKind::Sniper, 6},
        {"barrett", "barrett", LootSubSlot::PrimaryWeapon, WeaponClass::Sniper,
         AmmoKind::Sniper, 6},
        {"gatling", "gatling", LootSubSlot::PrimaryWeapon, WeaponClass::LMG,
         AmmoKind::Rifle, 6},
        {"rpg", "rpg", LootSubSlot::PrimaryWeapon, WeaponClass::Sniper,
         AmmoKind::Unknown, 6},
        {"m249", "m249", LootSubSlot::PrimaryWeapon, WeaponClass::LMG,
         AmmoKind::Rifle, 5},
        {"aug", "aug", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 5},
        {"m110", "m110", LootSubSlot::PrimaryWeapon, WeaponClass::Sniper,
         AmmoKind::Sniper, 5},
        {"svd", "svd", LootSubSlot::PrimaryWeapon, WeaponClass::Sniper,
         AmmoKind::Sniper, 5},
        {"as val", "as val", LootSubSlot::PrimaryWeapon,
         WeaponClass::AssaultRifle, AmmoKind::Rifle, 5},
        {"groza", "groza", LootSubSlot::PrimaryWeapon,
         WeaponClass::AssaultRifle, AmmoKind::Rifle, 5},
        {"m4a1", "m4a1", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"akm", "akm", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"scar", "scar", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"m14ebr", "m14ebr", LootSubSlot::PrimaryWeapon, WeaponClass::DMR,
         AmmoKind::Rifle, 4},
        {"m14 ebr", "m14ebr", LootSubSlot::PrimaryWeapon, WeaponClass::DMR,
         AmmoKind::Rifle, 4},
        {"ar15", "ar15", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"ar 15", "ar15", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"acr", "acr", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"an94", "an94", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"an 94", "an94", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"qbz", "qbz", LootSubSlot::PrimaryWeapon, WeaponClass::AssaultRifle,
         AmmoKind::Rifle, 4},
        {"qbu88", "qbu88", LootSubSlot::PrimaryWeapon, WeaponClass::DMR,
         AmmoKind::Rifle, 4},
        {"qbu 88", "qbu88", LootSubSlot::PrimaryWeapon, WeaponClass::DMR,
         AmmoKind::Rifle, 4},
        {"p90", "p90", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"mp7", "mp7", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"vector", "vector", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"thompson", "thompson", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"pp19", "pp19", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"pp 19", "pp19", LootSubSlot::PrimaryWeapon, WeaponClass::SMG,
         AmmoKind::SMG, 3},
        {"aa12", "aa12", LootSubSlot::PrimaryWeapon, WeaponClass::Shotgun,
         AmmoKind::Shotgun, 3},
        {"m1887", "m1887", LootSubSlot::PrimaryWeapon, WeaponClass::Shotgun,
         AmmoKind::Shotgun, 2},
        {"m870", "m870", LootSubSlot::PrimaryWeapon, WeaponClass::Shotgun,
         AmmoKind::Shotgun, 2},
        {"wro", "wro", LootSubSlot::PrimaryWeapon, WeaponClass::Shotgun,
         AmmoKind::Shotgun, 2},
        {"desert eagle", "deagle", LootSubSlot::SecondaryPistol,
         WeaponClass::Pistol, AmmoKind::Pistol, 1},
        {"deagle", "deagle", LootSubSlot::SecondaryPistol, WeaponClass::Pistol,
         AmmoKind::Pistol, 1},
        {"g18", "g18", LootSubSlot::SecondaryPistol, WeaponClass::Pistol,
         AmmoKind::Pistol, 1},
        {"p1911", "p1911", LootSubSlot::SecondaryPistol, WeaponClass::Pistol,
         AmmoKind::Pistol, 1},
        {"pistol", "pistol", LootSubSlot::SecondaryPistol, WeaponClass::Pistol,
         AmmoKind::Pistol, 1},
        {"rubber chicken", "melee", LootSubSlot::MeleeWeapon,
         WeaponClass::Melee, AmmoKind::Unknown, 1},
        {"crowbar", "melee", LootSubSlot::MeleeWeapon, WeaponClass::Melee,
         AmmoKind::Unknown, 1},
        {"katana", "melee", LootSubSlot::MeleeWeapon, WeaponClass::Melee,
         AmmoKind::Unknown, 1},
        {"pan", "melee", LootSubSlot::MeleeWeapon, WeaponClass::Melee,
         AmmoKind::Unknown, 1},
        {"knife", "melee", LootSubSlot::MeleeWeapon, WeaponClass::Melee,
         AmmoKind::Unknown, 1},
        {"coldweapon", "melee", LootSubSlot::MeleeWeapon, WeaponClass::Melee,
         AmmoKind::Unknown, 1},
    };
    for (const auto &spec : kSpecs) {
      if (ContainsNormalizedWordPhrase(norm, spec.token)) {
        p.subSlot = spec.slot;
        p.weaponClass = spec.wclass;
        p.ammoKind = spec.ammo;
        p.rank = spec.rank;
        p.canonicalKey = spec.canon;
        return p;
      }
    }
    // Generic fallback by weapon type keyword or propId
    p.subSlot = LootSubSlot::PrimaryWeapon;
    p.canonicalKey = normLabel;
    if (ContainsToken(norm, "sniper") || propId == 1006) {
      p.weaponClass = WeaponClass::Sniper;
      p.ammoKind = AmmoKind::Sniper;
      p.rank = (tier >= 3) ? 6 : 5;
    } else if (ContainsToken(norm, "rifle") || propId == 1001 ||
               propId == 1002) {
      p.weaponClass = WeaponClass::AssaultRifle;
      p.ammoKind = AmmoKind::Rifle;
      p.rank = (tier >= 3) ? 5 : 4;
    } else if (ContainsToken(norm, "smg")) {
      p.weaponClass = WeaponClass::SMG;
      p.ammoKind = AmmoKind::SMG;
      p.rank = 3;
    } else if (ContainsToken(norm, "shotgun")) {
      p.weaponClass = WeaponClass::Shotgun;
      p.ammoKind = AmmoKind::Shotgun;
      p.rank = 2;
    } else {
      p.rank = (tier >= 3) ? 5 : ((tier == 2) ? 4 : 2);
    }
    return p;
  }

  if (cat == LootCategory::Ammo) {
    p.subSlot = LootSubSlot::AmmoStack;
    p.rank = (std::max)(1, tier);
    if (propId == 1103 || ContainsToken(norm, "sniper") ||
        ContainsNormalizedWordPhrase(norm, "sr")) {
      p.ammoKind = AmmoKind::Sniper;
      p.canonicalKey = "sniper ammo";
    } else if (propId == 1102 || ContainsToken(norm, "rifle")) {
      p.ammoKind = AmmoKind::Rifle;
      p.canonicalKey = "rifle ammo";
    } else if (propId == 1104 || ContainsToken(norm, "smg")) {
      p.ammoKind = AmmoKind::SMG;
      p.canonicalKey = "smg ammo";
    } else if (propId == 1101 || ContainsToken(norm, "shotgun") ||
               ContainsNormalizedWordPhrase(norm, "sg")) {
      p.ammoKind = AmmoKind::Shotgun;
      p.canonicalKey = "shotgun ammo";
    } else if (propId == 1105 || ContainsToken(norm, "pistol")) {
      p.ammoKind = AmmoKind::Pistol;
      p.canonicalKey = "pistol ammo";
    } else {
      p.canonicalKey = normLabel;
    }
    return p;
  }

  if (cat == LootCategory::Medical) {
    if (propId == 101 || ContainsToken(norm, "bandage") ||
        ContainsToken(norm, "bengdai")) {
      p.subSlot = LootSubSlot::HealLight;
      p.rank = 1;
      p.canonicalKey = "bandage";
    } else if (propId == 103 || ContainsNormalizedWordPhrase(norm, "first aid") ||
               ContainsToken(norm, "firstaid")) {
      p.subSlot = LootSubSlot::HealFull;
      p.rank = 3;
      p.canonicalKey = "first aid kit";
    } else if (propId == 102 || ContainsNormalizedWordPhrase(norm, "med kit") ||
               ContainsToken(norm, "medkit")) {
      p.subSlot = LootSubSlot::HealFull;
      p.rank = 2;
      p.canonicalKey = "med kit";
    } else if (ContainsToken(norm, "adrenaline") ||
               ContainsToken(norm, "syringe")) {
      p.subSlot = LootSubSlot::HealBoost;
      p.rank = 3;
      p.canonicalKey = "adrenaline";
    } else if (propId == 104 || ContainsToken(norm, "painkiller")) {
      p.subSlot = LootSubSlot::HealBoost;
      p.rank = 2;
      p.canonicalKey = "painkiller";
    } else if (propId == 105 || ContainsToken(norm, "drink") ||
               ContainsToken(norm, "yinliao")) {
      p.subSlot = LootSubSlot::HealBoost;
      p.rank = 1;
      p.canonicalKey = "sports drink";
    } else {
      p.subSlot = LootSubSlot::HealFull;
      p.rank = (std::max)(1, tier);
      p.canonicalKey = normLabel;
    }
    return p;
  }

  if (cat == LootCategory::Throwable) {
    if (ContainsToken(norm, "smoke") || ContainsToken(norm, "yanwu")) {
      p.subSlot = LootSubSlot::Smoke;
      p.rank = 3;
      p.canonicalKey = "smoke grenade";
    } else if (ContainsToken(norm, "molotov")) {
      p.subSlot = LootSubSlot::Molotov;
      p.rank = 2;
      p.canonicalKey = "molotov";
    } else if (ContainsToken(norm, "flash") || ContainsToken(norm, "stun")) {
      p.subSlot = LootSubSlot::Flash;
      p.rank = 1;
      p.canonicalKey = "flashbang";
    } else {
      p.subSlot = LootSubSlot::Frag;
      p.rank = 3;
      p.canonicalKey = "frag grenade";
    }
    return p;
  }

  p.canonicalKey = normLabel;
  p.rank = (std::max)(1, tier);
  return p;
}

inline int GetInventoryAmmoCount(const PlayerInventoryState &inv,
                                 AmmoKind kind) {
  switch (kind) {
  case AmmoKind::Rifle:
    return inv.ammoRifle;
  case AmmoKind::Sniper:
    return inv.ammoSniper;
  case AmmoKind::SMG:
    return inv.ammoSmg;
  case AmmoKind::Shotgun:
    return inv.ammoShotgun;
  case AmmoKind::Pistol:
    return inv.ammoPistol;
  default:
    return 0;
  }
}

inline int GetSmartAmmoTarget(const SmartLootConfig &cfg, AmmoKind kind) {
  switch (kind) {
  case AmmoKind::Rifle:
    return cfg.targetRifleAmmo;
  case AmmoKind::Sniper:
    return cfg.targetSniperAmmo;
  case AmmoKind::SMG:
    return cfg.targetSmgAmmo;
  case AmmoKind::Shotgun:
    return cfg.targetShotgunAmmo;
  case AmmoKind::Pistol:
    return cfg.targetPistolAmmo;
  default:
    return 120;
  }
}

inline SmartLootDecision EvaluateSmartLoot(const SmartLootConfig &cfg,
                                           const PlayerInventoryState &inv,
                                           int propId, LootCategory itemCat,
                                           int itemTier,
                                           const std::string &itemLabel,
                                           const std::string &itemHint = "") {
  SmartLootDecision dec;
  const SmartLootPriority userPrio =
      GetSmartLootItemPriority(cfg.itemPriorities, propId, itemCat, itemLabel);

  if (itemCat == LootCategory::AirdropCrate) {
    dec.show = true;
    dec.priorityBoost = 25;
    dec.reason = "crate";
    return dec;
  }

  if (userPrio == SmartLootPriority::MustHave) {
    dec.show = true;
    dec.isPinned = true;
    dec.priorityBoost = 30;
    dec.reason = "pinned";
    return dec;
  }

  const int userBoost = (userPrio == SmartLootPriority::High)
                            ? 12
                            : ((userPrio == SmartLootPriority::Low) ? -8 : 0);

  if (!cfg.enabled || !inv.valid) {
    dec.show = true;
    dec.priorityBoost = userBoost;
    dec.reason = cfg.enabled ? "inv-pending" : "smart-off";
    return dec;
  }

  if (userPrio == SmartLootPriority::Low && cfg.respectCapacity &&
      inv.IsBagNearlyFull()) {
    dec.show = false;
    dec.reason = "low-bag-full";
    return dec;
  }

  const LootItemProfile prof =
      AnalyzeLootItem(propId, itemCat, itemTier, itemLabel, itemHint);

  switch (prof.subSlot) {
  case LootSubSlot::Helmet: {
    if (cfg.hideDowngrades && prof.rank <= inv.helmetLevel) {
      dec.show = false;
      dec.reason = "helmet-covered";
      return dec;
    }
    dec.isUpgrade = true;
    dec.priorityBoost = 14 + userBoost;
    dec.reason = "helmet-upgrade";
    return dec;
  }
  case LootSubSlot::Vest: {
    if (cfg.hideDowngrades && prof.rank <= inv.vestLevel) {
      dec.show = false;
      dec.reason = "vest-covered";
      return dec;
    }
    dec.isUpgrade = true;
    dec.priorityBoost = 14 + userBoost;
    dec.reason = "vest-upgrade";
    return dec;
  }
  case LootSubSlot::Backpack: {
    if (cfg.hideDowngrades && prof.rank <= inv.backpackLevel) {
      dec.show = false;
      dec.reason = "bag-covered";
      return dec;
    }
    dec.isUpgrade = true;
    dec.priorityBoost = 12 + userBoost;
    dec.reason = "bag-upgrade";
    return dec;
  }
  case LootSubSlot::SpecialGear: {
    const bool alreadyOwned =
        (prof.canonicalKey == "ghillie" && inv.hasGhillie) ||
        (prof.canonicalKey == "jetpack" && inv.hasJetpack);
    if (cfg.hideDowngrades && alreadyOwned) {
      dec.show = false;
      dec.reason = "gear-owned";
      return dec;
    }
    dec.isUpgrade = true;
    dec.priorityBoost = 18 + userBoost;
    dec.reason = "gear-upgrade";
    return dec;
  }
  case LootSubSlot::Scope: {
    // Build effective scope ranks across equipped primary slots (min 1 slot)
    // and assign spare bag scopes greedily to the lowest-ranked slots.
    const size_t slotCount =
        (std::max)(static_cast<size_t>(1), inv.primaryWeapons.size());
    std::vector<int> slotScopes(slotCount, 0);
    for (size_t i = 0; i < inv.primaryWeapons.size(); ++i)
      slotScopes[i] = inv.primaryWeapons[i].scopeRank;

    if (!inv.spareScopeRanks.empty()) {
      std::vector<int> spares = inv.spareScopeRanks;
      std::sort(spares.begin(), spares.end(), std::greater<int>());
      for (int sp : spares) {
        auto minIt = std::min_element(slotScopes.begin(), slotScopes.end());
        if (minIt != slotScopes.end() && sp > *minIt)
          *minIt = sp;
      }
    }

    const int minSlotScope =
        *std::min_element(slotScopes.begin(), slotScopes.end());
    if (cfg.hideDowngrades && prof.rank <= minSlotScope) {
      dec.show = false;
      dec.reason = "scope-covered";
      return dec;
    }
    dec.isUpgrade = (minSlotScope > 0 || prof.rank >= 4);
    dec.priorityBoost = ((prof.rank >= 5) ? 14 : ((prof.rank >= 4) ? 8 : 3)) +
                        userBoost;
    dec.reason = (minSlotScope == 0) ? "scope-needed" : "scope-upgrade";
    return dec;
  }
  case LootSubSlot::Muzzle:
  case LootSubSlot::Magazine:
  case LootSubSlot::Grip:
  case LootSubSlot::Stock: {
    auto getWeaponSlotRank = [&](const EquippedWeaponInfo &w) -> int {
      switch (prof.subSlot) {
      case LootSubSlot::Muzzle:
        return w.muzzleRank;
      case LootSubSlot::Magazine:
        return w.magRank;
      case LootSubSlot::Grip:
        return w.gripRank;
      case LootSubSlot::Stock:
        return w.stockRank;
      default:
        return 0;
      }
    };

    if (!inv.primaryWeapons.empty()) {
      bool anyCompatible = false;
      int minCompatRank = 99;
      for (const auto &w : inv.primaryWeapons) {
        if (!cfg.matchWeaponAmmo ||
            IsAttachmentCompatibleWithWeapon(prof.weaponClass, w.weaponClass)) {
          anyCompatible = true;
          minCompatRank = (std::min)(minCompatRank, getWeaponSlotRank(w));
        }
      }
      if (cfg.matchWeaponAmmo && !anyCompatible) {
        dec.show = false;
        dec.reason = "attach-incompat";
        return dec;
      }
      if (cfg.hideDowngrades && anyCompatible && prof.rank <= minCompatRank) {
        dec.show = false;
        dec.reason = "attach-covered";
        return dec;
      }
      dec.isUpgrade = (minCompatRank > 0 || prof.rank >= 3);
      dec.priorityBoost = (prof.rank >= 3 ? 10 : 4) + userBoost;
      dec.reason = "attach-upgrade";
      return dec;
    }

    if (cfg.respectCapacity && inv.IsBagNearlyFull() && prof.rank < 3) {
      dec.show = false;
      dec.reason = "attach-bag-full";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  case LootSubSlot::MeleeWeapon: {
    if (cfg.hideDowngrades && inv.hasMelee &&
        userPrio < SmartLootPriority::High) {
      dec.show = false;
      dec.reason = "melee-owned";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  case LootSubSlot::SecondaryPistol: {
    if (cfg.hideDowngrades &&
        (inv.hasPistol || !inv.primaryWeapons.empty()) &&
        userPrio < SmartLootPriority::High) {
      dec.show = false;
      dec.reason = "pistol-unneeded";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  case LootSubSlot::PrimaryWeapon: {
    bool isDup = false;
    int minRank = 99;
    for (const auto &w : inv.primaryWeapons) {
      if (!prof.canonicalKey.empty() && !w.canonicalKey.empty() &&
          prof.canonicalKey == w.canonicalKey)
        isDup = true;
      minRank = (std::min)(minRank, w.weaponRank);
    }

    if (inv.primaryWeapons.size() < 2) {
      if (cfg.hideDowngrades && isDup && userPrio < SmartLootPriority::High) {
        dec.show = false;
        dec.reason = "weapon-dup";
        return dec;
      }
      dec.isUpgrade = (prof.rank >= 5 || inv.primaryWeapons.empty());
      dec.priorityBoost = (prof.rank >= 5 ? 14 : 4) + userBoost;
      dec.reason = "weapon-slot-open";
      return dec;
    }

    // Both primary slots occupied: only show meaningful upgrades (no dupes)
    if (cfg.hideDowngrades) {
      if (isDup) {
        dec.show = false;
        dec.reason = "weapon-dup";
        return dec;
      }
      if (prof.rank <= minRank && userPrio < SmartLootPriority::High) {
        dec.show = false;
        dec.reason = "weapon-downgrade";
        return dec;
      }
    }
    dec.isUpgrade = (prof.rank > minRank);
    dec.priorityBoost = (dec.isUpgrade ? 16 : 2) + userBoost;
    dec.reason = dec.isUpgrade ? "weapon-upgrade" : "weapon-ok";
    return dec;
  }
  case LootSubSlot::AmmoStack: {
    if (cfg.matchWeaponAmmo && !inv.primaryWeapons.empty() &&
        prof.ammoKind != AmmoKind::Unknown) {
      bool usesAmmo = false;
      for (const auto &w : inv.primaryWeapons) {
        if (w.ammoKind == AmmoKind::Unknown || w.ammoKind == prof.ammoKind) {
          usesAmmo = true;
          break;
        }
      }
      if (!usesAmmo && prof.ammoKind == AmmoKind::Pistol && inv.hasPistol)
        usesAmmo = true;
      if (!usesAmmo) {
        dec.show = false;
        dec.reason = "ammo-unmatched";
        return dec;
      }
    }
    const int have = GetInventoryAmmoCount(inv, prof.ammoKind);
    const int target = GetSmartAmmoTarget(cfg, prof.ammoKind);
    if (target > 0 && have >= target) {
      dec.show = false;
      dec.reason = "ammo-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagNearlyFull() && have >= target / 3) {
      dec.show = false;
      dec.reason = "ammo-bag-full";
      return dec;
    }
    if (have < target / 3)
      dec.priorityBoost = 6 + userBoost;
    else
      dec.priorityBoost = userBoost;
    dec.reason = "ammo-needed";
    return dec;
  }
  case LootSubSlot::HealLight: {
    if (cfg.hideDowngrades && inv.fullMeds >= 2 &&
        userPrio < SmartLootPriority::High) {
      dec.show = false;
      dec.reason = "bandage-obsolete";
      return dec;
    }
    if (cfg.targetBandages > 0 && inv.bandages >= cfg.targetBandages) {
      dec.show = false;
      dec.reason = "bandage-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagNearlyFull()) {
      dec.show = false;
      dec.reason = "bandage-bag-full";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  case LootSubSlot::HealFull: {
    if (cfg.targetFullMeds > 0 && inv.fullMeds >= cfg.targetFullMeds) {
      dec.show = false;
      dec.reason = "med-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagFull() && inv.fullMeds >= 1) {
      dec.show = false;
      dec.reason = "med-bag-full";
      return dec;
    }
    if (inv.fullMeds == 0) {
      dec.isUpgrade = true;
      dec.priorityBoost = 10 + userBoost;
    } else {
      dec.priorityBoost = 4 + userBoost;
    }
    dec.reason = "med-needed";
    return dec;
  }
  case LootSubSlot::HealBoost: {
    if (cfg.targetBoosts > 0 && inv.boosts >= cfg.targetBoosts) {
      dec.show = false;
      dec.reason = "boost-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagNearlyFull() && prof.rank < 3) {
      dec.show = false;
      dec.reason = "boost-bag-full";
      return dec;
    }
    dec.priorityBoost = (prof.rank >= 3 ? 6 : 2) + userBoost;
    dec.reason = "boost-needed";
    return dec;
  }
  case LootSubSlot::Frag: {
    if (cfg.targetFrags > 0 && inv.frags >= cfg.targetFrags) {
      dec.show = false;
      dec.reason = "frag-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagFull()) {
      dec.show = false;
      dec.reason = "frag-bag-full";
      return dec;
    }
    dec.priorityBoost = 4 + userBoost;
    dec.reason = "frag-needed";
    return dec;
  }
  case LootSubSlot::Smoke: {
    if (cfg.targetSmokes > 0 && inv.smokes >= cfg.targetSmokes) {
      dec.show = false;
      dec.reason = "smoke-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagFull()) {
      dec.show = false;
      dec.reason = "smoke-bag-full";
      return dec;
    }
    dec.priorityBoost = 4 + userBoost;
    dec.reason = "smoke-needed";
    return dec;
  }
  case LootSubSlot::Molotov: {
    if (cfg.targetOtherThrowables > 0 &&
        inv.molotovs >= cfg.targetOtherThrowables) {
      dec.show = false;
      dec.reason = "molotov-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagNearlyFull()) {
      dec.show = false;
      dec.reason = "molotov-bag-full";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  case LootSubSlot::Flash: {
    if (cfg.targetOtherThrowables > 0 &&
        inv.flashes >= cfg.targetOtherThrowables) {
      dec.show = false;
      dec.reason = "flash-capped";
      return dec;
    }
    if (cfg.respectCapacity && inv.IsBagNearlyFull()) {
      dec.show = false;
      dec.reason = "flash-bag-full";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  default: {
    if (cfg.respectCapacity && inv.IsBagNearlyFull() &&
        userPrio < SmartLootPriority::High) {
      dec.show = false;
      dec.reason = "other-bag-full";
      return dec;
    }
    dec.priorityBoost = userBoost;
    return dec;
  }
  }
}

// ---------------------------------------------------------------------------
// Held weapon classification & display formatting (live entity gunData)
// ---------------------------------------------------------------------------
enum class HeldWeaponKind : uint8_t {
  Unknown = 0,
  Unarmed = 1,
  Gun = 2,
  Melee = 3,
  Throwable = 4
};

inline HeldWeaponKind ClassifyHeldWeaponKind(const std::string &gunDataType,
                                             const std::string &propTypeName) {
  const std::string gdt = ToLowerAsciiStr(gunDataType);
  const std::string pt = ToLowerAsciiStr(propTypeName);
  if (ContainsToken(gdt, "coldweapon") || ContainsToken(pt, "coldweapon"))
    return HeldWeaponKind::Melee;
  if (ContainsToken(gdt, "bombweapon") || ContainsToken(gdt, "grenade") ||
      ContainsToken(pt, "bombweapon"))
    return HeldWeaponKind::Throwable;
  if (ContainsToken(gdt, "gundata") || ContainsToken(pt, "proptypegun"))
    return HeldWeaponKind::Gun;
  return HeldWeaponKind::Unknown;
}

inline std::string ResolveHeldWeaponDisplay(
    int gunId, const std::string &gunDataType, bool isPutgun, int curWeaponSlot,
    const std::string &tableWeaponName, const std::string &tablePropTypeName,
    HeldWeaponKind &outKind) {
  outKind = HeldWeaponKind::Unknown;
  if (isPutgun || curWeaponSlot < 0) {
    outKind = HeldWeaponKind::Unarmed;
    return "Fists";
  }
  if (gunId <= 0 && gunDataType.empty()) {
    outKind = HeldWeaponKind::Unarmed;
    return "Fists";
  }
  outKind = ClassifyHeldWeaponKind(gunDataType, tablePropTypeName);
  if (IsUsableLootDisplayName(tableWeaponName)) {
    if (outKind == HeldWeaponKind::Unknown)
      outKind = HeldWeaponKind::Gun;
    return tableWeaponName;
  }
  if (gunId == 99000 || gunId == 21000) {
    outKind = HeldWeaponKind::Unarmed;
    return "Fists";
  }
  switch (outKind) {
  case HeldWeaponKind::Melee:
    return "Melee";
  case HeldWeaponKind::Throwable:
    return "Grenade";
  case HeldWeaponKind::Gun:
    return (gunId > 0) ? ("Gun #" + std::to_string(gunId)) : "Gun";
  default:
    return (gunId > 0) ? ("Weapon #" + std::to_string(gunId)) : std::string();
  }
}

// ---------------------------------------------------------------------------
// Enemy squad / team grouping (Union-Find over teamId, mate lists & vehicle)
// ---------------------------------------------------------------------------
struct SquadMemberInput {
  uint32_t entityId = 0;
  uint32_t teamId = 0;
  uint32_t vehicleEntId = 0;
  std::vector<uint32_t> mateIds;
};

struct SquadAssignment {
  uint64_t groupKey = 0; // 0 = ungrouped solo; nonzero = stable squad key
  int memberCount = 1;
};

inline std::unordered_map<uint32_t, SquadAssignment>
ComputeEnemySquadGroups(const std::vector<SquadMemberInput> &in) {
  std::unordered_map<uint32_t, SquadAssignment> out;
  const size_t n = in.size();
  if (n == 0)
    return out;

  std::vector<size_t> parent(n);
  for (size_t i = 0; i < n; ++i)
    parent[i] = i;

  auto findRoot = [&](size_t x) -> size_t {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  auto unite = [&](size_t a, size_t b) {
    a = findRoot(a);
    b = findRoot(b);
    if (a != b) {
      if (in[a].entityId < in[b].entityId)
        parent[b] = a;
      else
        parent[a] = b;
    }
  };

  std::unordered_map<uint32_t, size_t> idToIdx;
  idToIdx.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    if (in[i].entityId != 0)
      idToIdx[in[i].entityId] = i;
  }

  std::unordered_map<uint32_t, size_t> teamToFirst;
  std::unordered_map<uint32_t, size_t> vehToFirst;
  for (size_t i = 0; i < n; ++i) {
    if (in[i].teamId != 0) {
      auto it = teamToFirst.find(in[i].teamId);
      if (it == teamToFirst.end())
        teamToFirst[in[i].teamId] = i;
      else
        unite(it->second, i);
    }
    if (in[i].vehicleEntId != 0) {
      auto it = vehToFirst.find(in[i].vehicleEntId);
      if (it == vehToFirst.end())
        vehToFirst[in[i].vehicleEntId] = i;
      else
        unite(it->second, i);
    }
    for (uint32_t mateId : in[i].mateIds) {
      auto mit = idToIdx.find(mateId);
      if (mit != idToIdx.end())
        unite(i, mit->second);
    }
  }

  std::unordered_map<size_t, std::vector<size_t>> comps;
  for (size_t i = 0; i < n; ++i)
    comps[findRoot(i)].push_back(i);

  for (const auto &kv : comps) {
    const auto &members = kv.second;
    uint32_t minEntId = UINT32_MAX;
    uint32_t minTeamId = 0;
    for (size_t idx : members) {
      if (in[idx].entityId < minEntId)
        minEntId = in[idx].entityId;
      if (in[idx].teamId != 0 &&
          (minTeamId == 0 || in[idx].teamId < minTeamId))
        minTeamId = in[idx].teamId;
    }
    const int count = static_cast<int>(members.size());
    uint64_t gkey = 0;
    if (minTeamId != 0) {
      gkey = (1ull << 32) | static_cast<uint64_t>(minTeamId);
    } else if (count >= 2 && minEntId != UINT32_MAX) {
      gkey = (2ull << 32) | static_cast<uint64_t>(minEntId);
    }
    for (size_t idx : members) {
      out[in[idx].entityId] = {gkey, count};
    }
  }
  return out;
}

inline void SquadPaletteRgb(int squadNumber, uint8_t &r, uint8_t &g,
                            uint8_t &b) {
  static constexpr uint8_t kPal[12][3] = {
      {72, 224, 255},  // cyan
      {255, 118, 220}, // magenta
      {142, 245, 96},  // lime
      {255, 168, 76},  // amber
      {176, 132, 255}, // violet
      {255, 232, 92},  // lemon gold
      {92, 178, 255},  // sky blue
      {255, 138, 128}, // coral
      {96, 242, 186},  // mint
      {232, 146, 255}, // orchid
      {255, 200, 124}, // peach
      {128, 236, 224}, // aqua
  };
  const int idx = (squadNumber > 0) ? ((squadNumber - 1) % 12) : 0;
  r = kPal[idx][0];
  g = kPal[idx][1];
  b = kPal[idx][2];
}

// ---------------------------------------------------------------------------
// Persistent Match-Wide Enemy Squad Tracker (on-foot + vehicle + replicated)
// ---------------------------------------------------------------------------
struct SquadTrackInput {
  uint32_t entityId = 0;
  uint64_t teamToken = 0;
  uint32_t vehicleEntId = 0;
  std::vector<uint32_t> mateIds;
  float pos[3]{};
  float vel[3]{};
  float speed = 0.0f;
  float yaw = 0.0f;
  float pitch = 0.0f;
  float bodyHeight = 20.0f;
  bool deadInGame = false;
  bool isHealing = false;
  bool hasGunOut = false;
  int pose = 0;
  uint64_t lastHitMs = 0;
};

struct SquadTrackResult {
  int squadNumber = 0; // 0 = ungrouped solo; 1, 2, ... = stable match squad id
  int squadSize = 1;   // total known members in this squad (including off-screen)
  bool authoritative = false;
};

enum class SquadMatchMode : uint8_t {
  Unknown = 0,
  Solo = 1,
  TeamMatch = 2 // Duo / Squad / Fireteam
};

inline SquadMatchMode ResolveSquadMatchMode(int detectedTeamSizeHint,
                                            size_t localTeammateCount,
                                            bool localHasTeamId,
                                            bool anyMultiEnemyTeamSignal) {
  if (localTeammateCount >= 1)
    return SquadMatchMode::TeamMatch;
  if (detectedTeamSizeHint >= 2)
    return SquadMatchMode::TeamMatch;
  if (detectedTeamSizeHint == 1)
    return SquadMatchMode::Solo;
  if (localHasTeamId || anyMultiEnemyTeamSignal)
    return SquadMatchMode::TeamMatch;
  return SquadMatchMode::Solo;
}

inline uint64_t PackEntityPairKey(uint32_t a, uint32_t b) {
  const uint32_t lo = (a < b) ? a : b;
  const uint32_t hi = (a < b) ? b : a;
  return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
}

inline uint64_t HashTeamStringToken(const std::string &s) {
  if (s.empty())
    return 0;
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : s) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ull;
  }
  if (h == 0)
    h = 1;
  return (h & 0x3FFFFFFFFFFFFFFFull) | (1ull << 62);
}

class MatchSquadTracker {
public:
  static constexpr int kMaxSquadSize = 5;

  struct PairEvidence {
    float score = 0.0f;
    uint64_t lastSeenMs = 0;
    uint64_t hostileUntilMs = 0;
  };

  void Reset() {
    knownTeamToken_.clear();
    authoritativeEdges_.clear();
    inferredEdges_.clear();
    pairEvidence_.clear();
    entityToSquadNumber_.clear();
    nextSquadNum_ = 1;
    lastUpdateMs_ = 0;
  }

  size_t ActiveSquadCount() const {
    std::unordered_map<int, int> seen;
    for (const auto &kv : entityToSquadNumber_) {
      if (kv.second > 0)
        seen[kv.second]++;
    }
    return seen.size();
  }

  size_t AuthoritativeEdgeCount() const { return authoritativeEdges_.size(); }
  size_t InferredEdgeCount() const { return inferredEdges_.size(); }

  std::unordered_map<uint32_t, SquadTrackResult>
  Update(const std::vector<SquadTrackInput> &in, uint64_t nowMs,
         SquadMatchMode mode = SquadMatchMode::TeamMatch) {
    std::unordered_map<uint32_t, SquadTrackResult> out;
    if (in.empty() || mode != SquadMatchMode::TeamMatch)
      return out;

    float dtSec = 0.05f;
    if (lastUpdateMs_ != 0 && nowMs >= lastUpdateMs_) {
      dtSec = static_cast<float>(nowMs - lastUpdateMs_) * 0.001f;
      if (dtSec > 0.5f)
        dtSec = 0.5f;
    }
    lastUpdateMs_ = nowMs;

    // 1. Collect all authoritative signals (teamToken, mateIds, shared vehicle)
    std::unordered_map<uint64_t, uint32_t> tokenFirstEnt;
    for (const auto &kv : knownTeamToken_) {
      if (kv.second != 0 && tokenFirstEnt.find(kv.second) == tokenFirstEnt.end())
        tokenFirstEnt[kv.second] = kv.first;
    }

    std::unordered_map<uint32_t, uint32_t> vehFirstEnt;
    for (const auto &m : in) {
      if (m.entityId == 0)
        continue;
      if (m.teamToken != 0) {
        knownTeamToken_[m.entityId] = m.teamToken;
        auto it = tokenFirstEnt.find(m.teamToken);
        if (it == tokenFirstEnt.end()) {
          tokenFirstEnt[m.teamToken] = m.entityId;
        } else if (it->second != m.entityId) {
          AddAuthoritativeEdge(it->second, m.entityId);
        }
      }
      if (m.vehicleEntId != 0) {
        auto vit = vehFirstEnt.find(m.vehicleEntId);
        if (vit == vehFirstEnt.end()) {
          vehFirstEnt[m.vehicleEntId] = m.entityId;
        } else if (vit->second != m.entityId) {
          AddAuthoritativeEdge(vit->second, m.entityId);
        }
      }
      for (uint32_t mateId : m.mateIds) {
        if (mateId != 0 && mateId != m.entityId)
          AddAuthoritativeEdge(m.entityId, mateId);
      }
    }

    // 2. On-foot co-movement, revive/heal, and peaceful proximity evidence
    //    (links squadmates on foot even when remote team IDs are hidden)
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
      const auto &a = in[i];
      if (a.entityId == 0 || a.deadInGame)
        continue;
      for (size_t j = i + 1; j < n; ++j) {
        const auto &b = in[j];
        if (b.entityId == 0 || b.deadInGame || b.entityId == a.entityId)
          continue;

        const uint64_t pk = PackEntityPairKey(a.entityId, b.entityId);
        const bool alreadyAuth = (authoritativeEdges_.count(pk) != 0);
        if (alreadyAuth)
          continue;

        // If both carry different known authoritative team tokens, never link.
        const auto taIt = knownTeamToken_.find(a.entityId);
        const auto tbIt = knownTeamToken_.find(b.entityId);
        if (taIt != knownTeamToken_.end() && tbIt != knownTeamToken_.end() &&
            taIt->second != 0 && tbIt->second != 0 &&
            taIt->second != tbIt->second) {
          inferredEdges_.erase(pk);
          pairEvidence_.erase(pk);
          continue;
        }

        const float dx = b.pos[0] - a.pos[0];
        const float dy = b.pos[1] - a.pos[1];
        const float dz = b.pos[2] - a.pos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist) || dist > 550.0f)
          continue;

        const float angAB = ComputeThreatAngleDeg(a.pos, a.yaw, a.pitch,
                                                  a.bodyHeight, b.pos,
                                                  b.bodyHeight);
        const float angBA = ComputeThreatAngleDeg(b.pos, b.yaw, b.pitch,
                                                  b.bodyHeight, a.pos,
                                                  a.bodyHeight);

        const bool aimingAtEachOther =
            ((a.hasGunOut && angAB < 16.0f && dist < 450.0f) ||
             (b.hasGunOut && angBA < 16.0f && dist < 450.0f));
        const bool recentFight =
            ((a.lastHitMs != 0 && nowMs >= a.lastHitMs &&
              nowMs - a.lastHitMs < 3500 && angBA < 26.0f && dist < 500.0f) ||
             (b.lastHitMs != 0 && nowMs >= b.lastHitMs &&
              nowMs - b.lastHitMs < 3500 && angAB < 26.0f && dist < 500.0f));

        auto &ev = pairEvidence_[pk];
        ev.lastSeenMs = nowMs;

        if (aimingAtEachOther || recentFight) {
          ev.score = 0.0f;
          ev.hostileUntilMs = nowMs + 15000;
          inferredEdges_.erase(pk);
          continue;
        }

        if (nowMs < ev.hostileUntilMs)
          continue;

        if (inferredEdges_.count(pk) != 0)
          continue;

        const bool peacefulAim =
            (!a.hasGunOut || angAB >= 22.0f) &&
            (!b.hasGunOut || angBA >= 22.0f);

        float gain = 0.0f;

        // Signal A: Close revive / heal / downed assist within 4 m
        if (dist <= 40.0f && peacefulAim &&
            (a.isHealing || b.isHealing || a.pose != 0 || b.pose != 0 ||
             a.bodyHeight < 17.0f || b.bodyHeight < 17.0f)) {
          gain += 3.5f;
        }

        // Signal B: Parallel on-foot co-movement within 35 m
        if (dist <= 350.0f && peacefulAim && a.speed >= 12.0f &&
            b.speed >= 12.0f) {
          const float ha = std::sqrt(a.vel[0] * a.vel[0] + a.vel[2] * a.vel[2]);
          const float hb = std::sqrt(b.vel[0] * b.vel[0] + b.vel[2] * b.vel[2]);
          if (ha >= 10.0f && hb >= 10.0f) {
            const float cosSim =
                (a.vel[0] * b.vel[0] + a.vel[2] * b.vel[2]) / (ha * hb);
            if (cosSim >= 0.45f)
              gain += 2.6f;
          }
        }

        // Signal C: Peaceful close co-presence within 20 m (compound / looting)
        if (dist <= 200.0f &&
            (!a.hasGunOut || angAB >= 25.0f) &&
            (!b.hasGunOut || angBA >= 25.0f)) {
          gain += 1.3f;
          if (dist <= 100.0f)
            gain += 0.9f;
        }

        if (gain > 0.0f) {
          ev.score += gain * dtSec;
          if (ev.score >= 4.5f) {
            inferredEdges_.insert(pk);
          }
        }
      }
    }

    // Gentle decay & pruning for unconfirmed pair evidence
    for (auto it = pairEvidence_.begin(); it != pairEvidence_.end();) {
      if (inferredEdges_.count(it->first) != 0 ||
          authoritativeEdges_.count(it->first) != 0) {
        ++it;
        continue;
      }
      const uint64_t age =
          (nowMs >= it->second.lastSeenMs) ? (nowMs - it->second.lastSeenMs) : 0;
      if (age > 30000) {
        it = pairEvidence_.erase(it);
      } else {
        if (age > 2500 && it->second.score > 0.0f)
          it->second.score = (std::max)(0.0f, it->second.score - 0.5f * dtSec);
        ++it;
      }
    }

    // 3. Build persistent Union-Find across all known nodes & edges
    std::unordered_map<uint32_t, uint32_t> parent;
    std::unordered_map<uint32_t, int> compSize;
    std::unordered_map<uint32_t, bool> compAuth;

    auto ensureNode = [&](uint32_t id) {
      if (id == 0)
        return;
      if (parent.find(id) == parent.end()) {
        parent[id] = id;
        compSize[id] = 1;
        compAuth[id] = false;
      }
    };
    auto findRoot = [&](uint32_t x) -> uint32_t {
      uint32_t r = x;
      while (parent[r] != r)
        r = parent[r];
      while (parent[x] != r) {
        const uint32_t nxt = parent[x];
        parent[x] = r;
        x = nxt;
      }
      return r;
    };
    auto unite = [&](uint32_t a, uint32_t b, bool isAuth, bool enforceCap) {
      ensureNode(a);
      ensureNode(b);
      uint32_t ra = findRoot(a);
      uint32_t rb = findRoot(b);
      if (ra == rb) {
        if (isAuth)
          compAuth[ra] = true;
        return;
      }
      if (enforceCap && compSize[ra] + compSize[rb] > kMaxSquadSize)
        return;
      if (rb < ra)
        std::swap(ra, rb);
      parent[rb] = ra;
      compSize[ra] += compSize[rb];
      compAuth[ra] = compAuth[ra] || compAuth[rb] || isAuth;
    };

    for (const auto &m : in)
      ensureNode(m.entityId);
    for (const auto &kv : knownTeamToken_)
      ensureNode(kv.first);

    for (uint64_t pk : authoritativeEdges_) {
      const uint32_t a = static_cast<uint32_t>(pk >> 32);
      const uint32_t b = static_cast<uint32_t>(pk & 0xFFFFFFFFull);
      unite(a, b, true, false);
    }
    for (uint64_t pk : inferredEdges_) {
      const uint32_t a = static_cast<uint32_t>(pk >> 32);
      const uint32_t b = static_cast<uint32_t>(pk & 0xFFFFFFFFull);
      unite(a, b, false, true);
    }

    // Group all nodes by root so off-screen squadmates still count & preserve
    // stable squad numbers for visible survivors!
    std::unordered_map<uint32_t, std::vector<uint32_t>> comps;
    for (const auto &kv : parent) {
      comps[findRoot(kv.first)].push_back(kv.first);
    }

    std::unordered_map<uint32_t, SquadTrackResult> allResults;
    for (const auto &kv : comps) {
      const uint32_t root = kv.first;
      const auto &members = kv.second;
      const int totalMembers = static_cast<int>(members.size());
      bool hasTeamToken = false;
      for (uint32_t id : members) {
        auto tit = knownTeamToken_.find(id);
        if (tit != knownTeamToken_.end() && tit->second != 0) {
          hasTeamToken = true;
          break;
        }
      }
      if (totalMembers < 2 && !hasTeamToken)
        continue;

      // Preserve the lowest existing squad number assigned to any member so
      // labels [S1], [S2]... remain completely stable across the entire match.
      int assignedNum = 0;
      for (uint32_t id : members) {
        auto nit = entityToSquadNumber_.find(id);
        if (nit != entityToSquadNumber_.end() && nit->second > 0) {
          if (assignedNum == 0 || nit->second < assignedNum)
            assignedNum = nit->second;
        }
      }
      if (assignedNum == 0)
        assignedNum = nextSquadNum_++;

      const bool isAuth = compAuth[root] || hasTeamToken;
      for (uint32_t id : members) {
        entityToSquadNumber_[id] = assignedNum;
        allResults[id] = {assignedNum, totalMembers, isAuth};
      }
    }

    for (const auto &m : in) {
      auto it = allResults.find(m.entityId);
      if (it != allResults.end())
        out[m.entityId] = it->second;
    }
    return out;
  }

private:
  void AddAuthoritativeEdge(uint32_t a, uint32_t b) {
    if (a == 0 || b == 0 || a == b)
      return;
    const uint64_t pk = PackEntityPairKey(a, b);
    authoritativeEdges_.insert(pk);
    inferredEdges_.erase(pk);
  }

  std::unordered_map<uint32_t, uint64_t> knownTeamToken_;
  std::unordered_set<uint64_t> authoritativeEdges_;
  std::unordered_set<uint64_t> inferredEdges_;
  std::unordered_map<uint64_t, PairEvidence> pairEvidence_;
  std::unordered_map<uint32_t, int> entityToSquadNumber_;
  int nextSquadNum_ = 1;
  uint64_t lastUpdateMs_ = 0;
};

// ---------------------------------------------------------------------------
// Fast Drop (parachute / glider vertical speed helpers, verified live on
// ros64.exe: Character::getFallSpeed at base+0x81B770 XORs [cppChar+0x70]
// with *(uint32_t*)(*(cppChar+0x78)), and verticalVelocity is plain float at
// [cppChar+0x118]).
// ---------------------------------------------------------------------------

constexpr int kDropPoseFall = 5;
constexpr int kDropPoseParachute = 6;
constexpr int kMovePoseSwim = 7;
constexpr int kDropPoseHighSpeedGlide = 12;
constexpr int kDropPoseLowSpeedGlide = 14;
constexpr int kDropPoseOpenParagliding = 15;

inline bool IsFastDropAirPose(int pose) {
  return pose == kDropPoseFall || pose == kDropPoseParachute ||
         pose == kDropPoseHighSpeedGlide || pose == kDropPoseLowSpeedGlide ||
         pose == kDropPoseOpenParagliding;
}

inline const char *DropPoseName(int pose) {
  switch (pose) {
  case 0:
    return "Stand (0)";
  case 1:
    return "Squat (1)";
  case 2:
    return "Crawl (2)";
  case 3:
    return "Wounded (3)";
  case kDropPoseFall:
    return "Freefall (5)";
  case kDropPoseParachute:
    return "Parachute (6)";
  case kMovePoseSwim:
    return "Swim (7)";
  case kDropPoseHighSpeedGlide:
    return "High Glide (12)";
  case kDropPoseLowSpeedGlide:
    return "Low Glide (14)";
  case kDropPoseOpenParagliding:
    return "Paragliding (15)";
  default:
    return "Other";
  }
}

// Clamps requested canopy speed safely beneath each pose's verified const
// vertical top-speed ceiling (PARACHUTE/SKYDIVING: 757.9, HIGH_SPEED_GLIDE:
// 624.0, LOW_SPEED_GLIDE: 312.0), leaving headroom for forward dive pitch.
inline float ComputeFastDropTargetSpeed(int pose, float requestedSpeed,
                                        bool boostFreefall) {
  if (!std::isfinite(requestedSpeed))
    requestedSpeed = 550.0f;
  const float req = (std::max)(150.0f, (std::min)(680.0f, requestedSpeed));
  switch (pose) {
  case kDropPoseFall:
    if (!boostFreefall)
      return 0.0f;
    return (std::max)(450.0f, (std::min)(680.0f, req + 100.0f));
  case kDropPoseParachute:
  case kDropPoseOpenParagliding:
    return req;
  case kDropPoseHighSpeedGlide:
    return (std::min)(req, 560.0f);
  case kDropPoseLowSpeedGlide:
    return (std::min)(req, 290.0f);
  default:
    return 0.0f;
  }
}

inline float DefaultRestoreFallSpeedForPose(int pose, float savedSpeed) {
  if (!IsFastDropAirPose(pose))
    return 450.0f;
  if (std::isfinite(savedSpeed) && savedSpeed >= 30.0f && savedSpeed <= 460.0f)
    return savedSpeed;
  switch (pose) {
  case kDropPoseParachute:
  case kDropPoseOpenParagliding:
    return 96.0f;
  case kDropPoseHighSpeedGlide:
    return 240.0f;
  case kDropPoseLowSpeedGlide:
    return 80.0f;
  default:
    return 450.0f;
  }
}

inline uint32_t EncodeCharFallSpeed(float speed, uint32_t keyLo) {
  uint32_t bits = 0;
  std::memcpy(&bits, &speed, sizeof(bits));
  return bits ^ keyLo;
}

inline bool DecodeCharFallSpeed(uint32_t encoded, uint32_t keyLo,
                                float &outSpeed) {
  const uint32_t bits = encoded ^ keyLo;
  float f = 0.0f;
  std::memcpy(&f, &bits, sizeof(f));
  if (!std::isfinite(f))
    return false;
  outSpeed = f;
  return true;
}

// ---------------------------------------------------------------------------
// Ground movement walk-vector scaling (live-verified on ros64.exe:
// Character::setWalkDirection at base+0x81EDB0 stores plain float[3] at
// [cppChar+0x13C..+0x144]. Capped at 138.0 u/s beneath
// const.AVATAR_NORMAL_TOP_SPEED = 140.4 u/s so energy-boosted sprint cannot
// cross the server velocity ceiling).
// ---------------------------------------------------------------------------

constexpr float kGroundSpeedHardCap = 138.0f;
constexpr float kGroundSpeedMaxCap = 600.0f;
constexpr float kGroundSpeedMaxMult = 6.0f;

inline bool IsGroundMovePose(int pose) {
  return pose == 0 || pose == 1 || pose == 2;
}

inline bool IsSwimPose(int pose) { return pose == kMovePoseSwim; }

inline bool IsSpeedMovePose(int pose) {
  return IsGroundMovePose(pose) || IsSwimPose(pose);
}

inline bool ComputeScaledGroundWalk(float baseX, float baseZ, float mult,
                                    float &outX, float &outZ,
                                    float maxCap = kGroundSpeedHardCap) {
  outX = baseX;
  outZ = baseZ;
  if (!std::isfinite(baseX) || !std::isfinite(baseZ) || !std::isfinite(mult))
    return false;
  const float baseH = std::sqrt(baseX * baseX + baseZ * baseZ);
  if (baseH < 1.0f || baseH > 135.0f)
    return false;
  const float clampedMult =
      (std::max)(1.0f, (std::min)(kGroundSpeedMaxMult, mult));
  const float cap =
      (std::max)(baseH, (std::min)(kGroundSpeedMaxCap, maxCap));
  const float wantH = (std::min)(baseH * clampedMult, cap);
  const float scale = wantH / baseH;
  outX = baseX * scale;
  outZ = baseZ * scale;
  return true;
}

// ---------------------------------------------------------------------------
// Telekill positioning & 360-degree camera-to-target angle error helpers.
// ---------------------------------------------------------------------------

constexpr int kTelekillModeBehind = 0;
constexpr int kTelekillModeAbove = 1;
constexpr int kTelekillModeOrbit = 2;

inline bool ComputeTelekillBehindPos(const float enemyPos[3], float enemyYaw,
                                     float behindDist, float yOffset,
                                     float outPos[3]) {
  if (!std::isfinite(enemyPos[0]) || !std::isfinite(enemyPos[1]) ||
      !std::isfinite(enemyPos[2]))
    return false;
  const float dist = (std::max)(10.0f, (std::min)(60.0f, behindDist));
  const float yaw = std::isfinite(enemyYaw) ? enemyYaw : 0.0f;
  const float fx = std::sin(yaw);
  const float fz = std::cos(yaw);
  outPos[0] = enemyPos[0] - fx * dist;
  outPos[1] = enemyPos[1] + yOffset;
  outPos[2] = enemyPos[2] - fz * dist;
  return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) &&
         std::isfinite(outPos[2]);
}

// Unified Telekill target anchor with horizontal velocity lead and 3 modes:
//   0 = Behind (behindDist behind enemy yaw, yOffset above feet)
//   1 = Above  (hover slightly behind & directly above head, avoiding -90 gimbal)
//   2 = Orbit  (continuous circular strafe around enemy at orbitAngleRad)
inline bool ComputeTelekillPos(const float enemyPos[3], const float enemyVel[3],
                               float enemyYaw, int mode, float behindDist,
                               float yOffset, float orbitAngleRad,
                               float leadSec, float outPos[3]) {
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
  const float yOff = (std::max)(0.0f, (std::min)(35.0f, yOffset));
  const float yaw = std::isfinite(enemyYaw) ? enemyYaw : 0.0f;

  if (mode == kTelekillModeAbove) {
    const float fx = std::sin(yaw);
    const float fz = std::cos(yaw);
    outPos[0] = bx - fx * 6.0f;
    outPos[1] = by + (std::max)(22.0f, (std::min)(48.0f, 22.0f + yOff));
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
                                const float targetPos[3], float &outYawErrRad,
                                float &outPitchErrRad, float &outDotFwd) {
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

// Per-game-frame 360-degree camera snap step for Telekill (designed to run
// behind AimSampleGate so every command corresponds to one rendered frame).
inline void ComputeTelekillAimStep(float yawErrRad, float pitchErrRad,
                                   float dotFwd, bool onScreen, float errX,
                                   float errY, float aimGain, int &outMoveX,
                                   int &outMoveY) {
  outMoveX = 0;
  outMoveY = 0;
  if (dotFwd > 0.35f && onScreen && std::isfinite(errX) &&
      std::isfinite(errY)) {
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

// Validates that a camera-local direction vector for weapon ray redirection is
// finite, unit-length, and forward-facing (never fires behind the camera).
inline bool IsSilentAimLocalDirValid(const float localDir[3],
                                     float minForwardZ = 0.05f) {
  if (!localDir)
    return false;
  if (!std::isfinite(localDir[0]) || !std::isfinite(localDir[1]) ||
      !std::isfinite(localDir[2]))
    return false;
  if (localDir[2] <= minForwardZ)
    return false;
  const float lenSq = localDir[0] * localDir[0] + localDir[1] * localDir[1] +
                      localDir[2] * localDir[2];
  return std::isfinite(lenSq) && std::fabs(lenSq - 1.0f) < 0.02f;
}

// Projects a world-space aim point into the live camera's orthonormal local
// frame (right = basis[0..2], up = basis[3..5], forward = basis[6..8]).
// MechanicalEvaluator.getRayTrajectory computes `rot_quat * ZAxis`, where
// rot_quat maps local (1,0,0)->right, (0,1,0)->up, (0,0,1)->forward.
// Supplying outLocalDir as ZAxis aligns the fired ray onto targetPos without
// moving the rendered camera or crosshair.
inline bool ComputeSilentAimLocalDir(const float camEye[3],
                                     const float camBasis[9],
                                     const float targetPos[3],
                                     float outLocalDir[3],
                                     float minForwardZ = 0.05f) {
  outLocalDir[0] = 0.0f;
  outLocalDir[1] = 0.0f;
  outLocalDir[2] = 1.0f;
  if (!camEye || !camBasis || !targetPos)
    return false;
  const float dx = targetPos[0] - camEye[0];
  const float dy = targetPos[1] - camEye[1];
  const float dz = targetPos[2] - camEye[2];
  const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!std::isfinite(dist) || dist < 1.0e-3f)
    return false;
  const float wx = dx / dist;
  const float wy = dy / dist;
  const float wz = dz / dist;

  const float lx = wx * camBasis[0] + wy * camBasis[1] + wz * camBasis[2];
  const float ly = wx * camBasis[3] + wy * camBasis[4] + wz * camBasis[5];
  const float lz = wx * camBasis[6] + wy * camBasis[7] + wz * camBasis[8];
  if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz) ||
      lz <= minForwardZ)
    return false;

  const float llen = std::sqrt(lx * lx + ly * ly + lz * lz);
  if (!std::isfinite(llen) || llen < 1.0e-4f)
    return false;
  outLocalDir[0] = lx / llen;
  outLocalDir[1] = ly / llen;
  outLocalDir[2] = lz / llen;
  return IsSilentAimLocalDirValid(outLocalDir, minForwardZ);
}

// High-end "Unlimited" slider mapping helpers.
// Internally, range settings store 0 for unlimited (preserving existing config
// compatibility), while UI sliders put "Unlimited" at the far RIGHT (maxVal)
// so dragging higher smoothly transitions from bounded range to Unlimited.
inline int IntRangeSettingToSlider(int storedVal, int minVal, int maxVal) {
  if (storedVal <= 0 || storedVal >= maxVal)
    return maxVal;
  return (std::max)(minVal, (std::min)(maxVal - 1, storedVal));
}

inline int SliderToIntRangeSetting(int sliderVal, int minVal, int maxVal) {
  if (sliderVal >= maxVal)
    return 0;
  return (std::max)(minVal, sliderVal);
}

inline float FloatRangeSettingToSlider(float storedVal, float minVal,
                                       float maxVal) {
  if (!std::isfinite(storedVal) || storedVal <= 0.0f || storedVal >= maxVal)
    return maxVal;
  return (std::max)(minVal, storedVal);
}

inline float SliderToFloatRangeSetting(float sliderVal, float minVal,
                                       float maxVal) {
  if (!std::isfinite(sliderVal) || sliderVal >= maxVal - 0.5f)
    return 0.0f;
  return (std::max)(minVal, sliderVal);
}

constexpr float kMaxBoundedFovPx = 600.0f;

inline bool IsFovUnlimited(float fovPx, float maxFovPx = kMaxBoundedFovPx) {
  return !std::isfinite(fovPx) || fovPx <= 0.0f || fovPx >= maxFovPx - 0.5f;
}

inline float EffectiveFovRadiusPx(float fovPx,
                                  float maxFovPx = kMaxBoundedFovPx) {
  if (IsFovUnlimited(fovPx, maxFovPx))
    return 1.0e6f;
  return (std::max)(1.0f, fovPx);
}

} // namespace rosesp_logic
