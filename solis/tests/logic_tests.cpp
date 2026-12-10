// Self-contained tests for the pure helpers in rosesp_logic.hpp.
// No framework, no game, no memory reads. Build with build-tests.ps1.

#include "../rosesp_logic.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool cond, const char *name) {
  ++g_checks;
  if (!cond) {
    ++g_failed;
    std::printf("FAIL  %s\n", name);
  }
}

bool Near(float a, float b, float eps = 1.0e-4f) {
  return std::fabs(a - b) <= eps;
}

void TestForward() {
  float f[3]{};
  rosesp_logic::ForwardFromYawPitch(0.0f, 0.0f, f);
  Check(Near(f[0], 0.0f) && Near(f[1], 0.0f) && Near(f[2], 1.0f),
        "forward yaw0 pitch0 = +Z");

  rosesp_logic::ForwardFromYawPitch(rosesp_logic::kPi / 2.0f, 0.0f, f);
  Check(Near(f[0], 1.0f) && Near(f[1], 0.0f) && Near(f[2], 0.0f),
        "forward yaw90 = +X");

  rosesp_logic::ForwardFromYawPitch(0.0f, 0.5f, f);
  Check(Near(f[1], -std::sin(0.5f)), "pitch up maps to negative Y (ROS sign)");

  rosesp_logic::ForwardFromYawPitch(0.0f, 0.3f, f);
  Check(Near(std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]), 1.0f),
        "forward is unit length");
}

void TestThreat() {
  const float enemy[3] = {0.0f, 0.0f, 0.0f};
  // +2 on Y cancels the 0.85 vs 0.75 height fractions: both eyes land at 17.
  const float ahead[3] = {0.0f, 2.0f, 10.0f};
  const float behind[3] = {0.0f, 2.0f, -10.0f};

  Check(Near(rosesp_logic::ComputeThreatAngleDeg(enemy, 0.0f, 0.0f, 20.0f,
                                                 ahead, 20.0f), 0.0f, 0.5f),
        "threat 0deg when enemy faces target");
  Check(Near(rosesp_logic::ComputeThreatAngleDeg(enemy, 0.0f, 0.0f, 20.0f,
                                                 behind, 20.0f), 180.0f, 0.5f),
        "threat 180deg when target behind");
  const float sameEye[3] = {0.0f, 2.0f, 0.0f};
  Check(Near(rosesp_logic::ComputeThreatAngleDeg(enemy, 0.0f, 0.0f, 20.0f,
                                                 sameEye, 20.0f), 180.0f),
        "threat degenerate returns 180");

  float bad[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
  Check(Near(rosesp_logic::ComputeThreatAngleDeg(bad, 0.0f, 0.0f, 20.0f,
                                                 ahead, 20.0f), 180.0f),
        "threat invalid position returns 180");
}

void TestBearing() {
  // Camera basis: right +X, forward +Z.
  const float rx = 1.0f, rz = 0.0f, fx = 0.0f, fz = 1.0f;
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, 0, 10)) ==
            "FRONT", "bearing front");
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, 10, 0)) ==
            "RIGHT", "bearing right");
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, 0, -10)) ==
            "BACK", "bearing back");
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, -10, 0)) ==
            "LEFT", "bearing left");
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, 1, 1)) ==
            "FRONT-R", "bearing front-right diagonal");
  Check(std::string(rosesp_logic::RelativeBearingLabel(rx, rz, fx, fz, 0, 0)) ==
            "HERE", "bearing degenerate = HERE");
}

void TestRadarFacing() {
  float sx = -99.0f, sy = -99.0f;
  Check(rosesp_logic::RadarFacingDir(0.0f, 1.0f, 0.0f, 0.0f, 1.0f, sx, sy),
        "radar yaw0 valid");
  Check(Near(sx, 0.0f) && Near(sy, -1.0f), "radar yaw0 points up");

  Check(rosesp_logic::RadarFacingDir(rosesp_logic::kPi / 2.0f, 1.0f, 0.0f,
                                     0.0f, 1.0f, sx, sy),
        "radar yaw90 valid");
  Check(Near(sx, 1.0f) && Near(sy, 0.0f), "radar yaw90 points right");

  Check(!rosesp_logic::RadarFacingDir(std::numeric_limits<float>::quiet_NaN(),
                                      1.0f, 0.0f, 0.0f, 1.0f, sx, sy),
        "radar rejects NaN yaw");
}

void TestBallistics() {
  const float base[3] = {0.0f, 0.0f, 0.0f};
  const float vel[3] = {10.0f, 2.0f, 0.0f};
  float out[3]{};

  rosesp_logic::ApplyBallisticLeadAndDrop(base, vel, 100.0f, 0.0f, 0.0f, 0.0f,
                                          out);
  Check(Near(out[0], 0.0f) && Near(out[1], 0.0f) && Near(out[2], 0.0f),
        "no projection speed = no lead");

  rosesp_logic::ApplyBallisticLeadAndDrop(base, vel, 100.0f, 1000.0f, 0.0f,
                                          0.0f, out);
  Check(Near(out[0], 1.0f) && Near(out[1], 0.2f), "lead = velocity * flight");

  rosesp_logic::ApplyBallisticLeadAndDrop(base, vel, 100.0f, 1000.0f, 0.0f,
                                          100.0f, out);
  Check(out[1] > 0.2f, "gravity adds upward compensation drop");

  rosesp_logic::ApplyBallisticLeadAndDrop(base, vel, 100000.0f, 10.0f, 0.0f,
                                          0.0f, out);
  Check(Near(out[0], 7.5f), "lead clamped to 0.75s");
}

void TestPriority() {
  Check(rosesp_logic::TargetPriorityScore(0, 9.0f, true, 50.0f, 100.0f, false) ==
            9.0f,
        "priority 0 = screen distance");
  Check(rosesp_logic::TargetPriorityScore(1, 1.0f, true, 20.0f, 1.0f, false) <
            rosesp_logic::TargetPriorityScore(1, 1.0f, false, 0.0f, 1.0f, false),
        "priority 1 known HP beats unknown");
  Check(rosesp_logic::TargetPriorityScore(2, 1.0f, true, 20.0f, 5.0f, false) <
            rosesp_logic::TargetPriorityScore(2, 1.0f, true, 20.0f, 50.0f, false),
        "priority 2 = world distance");
  Check(rosesp_logic::TargetPriorityScore(3, 9.0f, true, 20.0f, 1.0f, true) <
            rosesp_logic::TargetPriorityScore(3, 1.0f, true, 20.0f, 1.0f, false),
        "priority 3 threat first");
}

void TestRecoil() {
  float rx = 0.0f, ry = 0.0f;
  int dx = -1, dy = -1;
  rosesp_logic::StepRecoilComp(10.0f, 0.0f, 0.0f, rx, ry, dx, dy);
  Check(dx == 0 && dy == 0, "recoil zero dt does nothing");

  rosesp_logic::StepRecoilComp(10.0f, 0.0f, 0.05f, rx, ry, dx, dy);
  Check(dx == 1 && Near(rx, -0.5f), "recoil rounds and keeps residual");

  rosesp_logic::StepRecoilComp(10.0f, 0.0f, 1.0f, rx, ry, dx, dy);
  Check(dx == 0 && Near(rx, 0.0f), "clamped dt plus residual cancels");

  rosesp_logic::StepRecoilComp(10.0f, 0.0f, 1.0f, rx, ry, dx, dy);
  Check(dx == 1, "recoil clamps dt to 50ms");

  rosesp_logic::StepRecoilComp(10.0f, 0.0f, -1.0f, rx, ry, dx, dy);
  Check(dx == 0, "recoil negative dt does nothing");
}

void TestAimLoop() {
  rosesp_logic::AimLoopState st;
  int dx = 0, dy = 0;

  // High gains are capped at kMaxAimCountsPerPx (2.25 counts/px) rather than
  // running away, while still honoring gain > 1 for lower in-game sensitivity.
  rosesp_logic::AimLoopStep(st, 40.0f, -25.0f, 6.0f, 1.0f, 1.0f, 0.016f, 1.0f,
                            260.0f, dx, dy);
  Check(dx == 90 && dy == -56, "aim step caps cleanly at kMaxAimCountsPerPx");

  // A sign flip with nothing commanded behind it is the target crossing the
  // crosshair, not the loop overshooting.
  rosesp_logic::AimLoopIdle(st);
  st.guardX = 1.0f;
  st.hasPrev = true;
  st.prevErrX = 30.0f;
  st.lastDx = 0;
  rosesp_logic::AimLoopStep(st, -30.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.016f, 1.0f,
                            260.0f, dx, dy);
  Check(Near(st.guardX, 1.0f), "flip without a command leaves the guard alone");

  // Tiny head micro-crossings (<= kAimOvershootMinPx) must not halve the guard.
  rosesp_logic::AimLoopIdle(st);
  st.guardX = 1.0f;
  st.hasPrev = true;
  st.prevErrX = 3.0f;
  st.lastDx = 3;
  rosesp_logic::AimLoopStep(st, -3.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.016f, 1.0f,
                            260.0f, dx, dy);
  Check(Near(st.guardX, 1.0f), "micro head crossing leaves the guard intact");

  // A large flip after a real command is an overshoot, and it halves the guard.
  rosesp_logic::AimLoopIdle(st);
  st.guardX = 1.0f;
  st.hasPrev = true;
  st.prevErrX = 30.0f;
  st.lastDx = 30;
  rosesp_logic::AimLoopStep(st, -30.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.016f, 1.0f,
                            260.0f, dx, dy);
  Check(Near(st.guardX, 0.5f), "flip after a command halves the guard");

  // ... and it never falls below the floor that keeps the loop sticky.
  for (int i = 0; i < 16; ++i) {
    st.hasPrev = true;
    st.prevErrX = (i % 2 == 0) ? 40.0f : -40.0f;
    st.lastDx = 20;
    rosesp_logic::AimLoopStep(st, st.prevErrX > 0.0f ? -40.0f : 40.0f, 0.0f,
                              3.0f, 1.0f, 1.0f, 0.016f, 1.0f, 260.0f, dx, dy);
  }
  Check(st.guardX >= rosesp_logic::kMinAimGuard - 1.0e-4f &&
            st.guardX <= rosesp_logic::kMinAimGuard + 1.0e-3f,
        "guard floors at kMinAimGuard, never lower");

  // 60 FPS frame-rate stability: smooth=0.50 at dt=1/60 must yield 0.50*err
  // (not inflated to 0.75*err by a 120 Hz exponent).
  rosesp_logic::AimLoopState st60;
  rosesp_logic::AimLoopStep(st60, 40.0f, 0.0f, 1.0f, 0.50f, 1.0f, 1.0f / 60.0f,
                            1.0f, 260.0f, dx, dy);
  Check(dx == 20 && dy == 0,
        "60 FPS aim step honors configured smooth without overshoot inflation");

  // Scoped zoom scaling: hipfire=1.0, 4x/8x stay responsive (>= 0.75) rather
  // than starving scoped tracking.
  const float hipScale = rosesp_logic::ComputeScopeZoomScale(1.73f, true);
  const float x4Scale = rosesp_logic::ComputeScopeZoomScale(7.60f, true);
  const float x8Scale = rosesp_logic::ComputeScopeZoomScale(15.2f, true);
  const float offScale = rosesp_logic::ComputeScopeZoomScale(15.2f, false);
  Check(Near(hipScale, 1.0f) && Near(offScale, 1.0f),
        "scope zoom scale is 1.0 at hipfire or when disabled");
  Check(x4Scale >= 0.75f && x4Scale < 1.0f && x8Scale >= 0.75f &&
            x8Scale <= x4Scale,
        "4x and 8x scope zoom scales stay gently damped without stalling");

  // Character & mouse keybind VK validation
  Check(rosesp_logic::NormalizeBindVirtualKey('F') == 'F' &&
            rosesp_logic::NormalizeBindVirtualKey('V') == 'V' &&
            rosesp_logic::NormalizeBindVirtualKey('0') == '0' &&
            rosesp_logic::NormalizeBindVirtualKey(0x05) == 0x05 &&
            rosesp_logic::NormalizeBindVirtualKey(0xA0) == 0xA0 &&
            rosesp_logic::NormalizeBindVirtualKey(0xBA) == 0xBA,
        "keybind validator accepts character, digit, OEM, mouse, and modifier keys");
  Check(rosesp_logic::NormalizeBindVirtualKey(0x1B) == 0 &&
            rosesp_logic::NormalizeBindVirtualKey(0x5B) == 0 &&
            rosesp_logic::NormalizeBindVirtualKey(0xE7) == 0 &&
            rosesp_logic::NormalizeBindVirtualKey(0x3A) == 0,
        "keybind validator rejects Escape, Win, VK_PACKET, and unassigned codes");
}

void TestAimSampleGate() {
  rosesp_logic::AimSampleGate g;
  float view[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

  Check(g.Accept(view, 12, 1000, 40, true), "gate admits the first sample");
  Check(!g.Accept(view, 12, 1004, 40, true),
        "gate holds a repeat of the same camera sample");
  Check(!g.Accept(view, 12, 1004, 40, true),
        "gate keeps holding while the view is unchanged");

  view[7] = 9.5f;
  Check(g.Accept(view, 12, 1008, 40, true),
        "gate admits a changed camera sample");
  Check(!g.Accept(view, 12, 1010, 40, false),
        "gate admits nothing when no step is wanted");

  // The stall path is what keeps a swallowed command from stalling the aim for
  // the rest of the match.
  rosesp_logic::AimSampleGate s;
  float v[3] = {0.0f, 0.0f, 0.0f};
  Check(s.Accept(v, 3, 0, 40, true), "gate admits the first sample at t=0");
  Check(!s.Accept(v, 3, 20, 40, true), "gate holds inside the stall window");
  Check(s.Accept(v, 3, 45, 40, true), "gate retries after the stall window");
  Check(s.lastWasStall, "retry is flagged as a stall");
  Check(s.stalls == 1 && s.accepts == 1, "gate counts stalls separately");
}

void TestConfigHelpers() {
  Check(rosesp_logic::SanitizePresetName("ab c!@#_-") == "abc_-",
        "preset strips invalid chars");
  Check(rosesp_logic::SanitizePresetName("ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890")
            .size() == 32,
        "preset capped at 32");

  std::string k, v;
  Check(rosesp_logic::ParseConfigLine("  aim_fov   111.000  ", k, v) &&
            k == "aim_fov" && v == "111.000",
        "config line splits key and value");
  Check(!rosesp_logic::ParseConfigLine("   # comment", k, v),
        "config comment ignored");
  Check(!rosesp_logic::ParseConfigLine("", k, v), "config empty ignored");
  Check(rosesp_logic::ParseConfigLine("friend_list", k, v) && k == "friend_list" &&
            v.empty(),
        "empty value does not consume next line");

  Check(rosesp_logic::IsCombatRelevantKey("HP"), "combat key HP");
  Check(rosesp_logic::IsCombatRelevantKey("deadInGame"), "combat key dead");
  Check(!rosesp_logic::IsCombatRelevantKey("nickname"), "nickname not combat");
}

void TestCharacterClassification() {
  rosesp_logic::CharacterClassInput player;
  player.isMonModel = true;
  Check(rosesp_logic::ClassifyCharacterEntity(player),
        "mon* model is character even at rest");

  rosesp_logic::CharacterClassInput planeEntity;
  planeEntity.bodyHeight = 0.0f;
  planeEntity.moved = true;
  planeEntity.yawPlayerLike = true;
  Check(!rosesp_logic::ClassifyCharacterEntity(planeEntity),
        "moving 0-height non-mon entity without player state rejected");

  rosesp_logic::CharacterClassInput prop15;
  prop15.bodyHeight = 15.0f;
  prop15.moved = true;
  prop15.hasPlayerDictState = true;
  Check(!rosesp_logic::ClassifyCharacterEntity(prop15),
        "15u scenery/vehicle height rejected");

  rosesp_logic::CharacterClassInput fallbackPlayer;
  fallbackPlayer.bodyHeight = 20.0f;
  fallbackPlayer.moved = true;
  Check(rosesp_logic::ClassifyCharacterEntity(fallbackPlayer),
        "20u moving entity without descriptor still qualifies");

  rosesp_logic::CharacterClassInput crouchPlayer;
  crouchPlayer.bodyHeight = 14.0f;
  crouchPlayer.moved = true;
  Check(rosesp_logic::ClassifyCharacterEntity(crouchPlayer),
        "14u crouched entity without descriptor still qualifies");

  rosesp_logic::CharacterClassInput dictPlayer;
  dictPlayer.bodyHeight = 0.0f;
  dictPlayer.hasPlayerDictState = true;
  Check(rosesp_logic::ClassifyCharacterEntity(dictPlayer),
        "0u entity with player dict state qualifies");

  rosesp_logic::CharacterClassInput mountedUnknown;
  mountedUnknown.bodyHeight = 20.0f;
  mountedUnknown.mounted = true;
  mountedUnknown.moved = true;
  Check(!rosesp_logic::ClassifyCharacterEntity(mountedUnknown),
        "mounted non-mon entity rejected");
}

void TestLootClassifier() {
  using namespace rosesp_logic;
  const auto m4 = ClassifyLootItem(1001, 1, "M4A1", "weapon/bq/m4a1.gim");
  Check(m4.category == LootCategory::Weapon && m4.label == "M4A1",
        "loot classifies M4A1 as weapon");

  const auto awm = ClassifyLootItem(1002, 1, "AWM", "weapon/jjq/awm.gim");
  Check(awm.category == LootCategory::Weapon && awm.tier == 3,
        "loot marks AWM as tier 3 weapon");

  const auto h3 = ClassifyLootItem(2003, 0, "", "item/helmet_lv3_dimian.gim");
  Check(h3.category == LootCategory::Armor && h3.tier == 3 &&
            h3.label == "Helmet Lv.3",
        "loot classifies Lv.3 helmet from model hint");

  const auto med = ClassifyLootItem(3001, 0, "", "item/medkit_icon.png");
  Check(med.category == LootCategory::Medical && med.label == "Medkit",
        "loot classifies Medkit");

  const auto sc8 = ClassifyLootItem(4008, 0, "8x Scope", "");
  Check(sc8.category == LootCategory::ScopeAttach && sc8.tier == 3,
        "loot classifies 8x Scope as tier 3 attachment");

  const auto drop = ClassifyLootItem(0, 0, "DtsPlayerHeritage", "airdrop");
  Check(drop.category == LootCategory::AirdropCrate && drop.tier == 3,
        "loot classifies Airdrop crate");

  const auto fb = ClassifyLootItem(99123, 0, "", "");
  Check(fb.category == LootCategory::Unknown && fb.label == "Item #99123",
        "loot falls back cleanly to Item #ID");

  const auto idAwm = ClassifyLootItem(1006, 0, "", "");
  Check(idAwm.category == LootCategory::Weapon && idAwm.label == "AWM SR" &&
            idAwm.tier == 3 && IsHighTierLootMeta(idAwm),
        "loot resolves ROS propId 1006 as tier 3 AWM SR");

  const auto idH3 = ClassifyLootItem(3, 0, "", "");
  Check(idH3.category == LootCategory::Armor && idH3.label == "Lv 3 Helmet" &&
            idH3.tier == 3,
        "loot resolves ROS propId 3 as tier 3 Lv 3 Helmet");

  const auto idMag = ClassifyLootItem(1277, 0, "", "");
  Check(idMag.category == LootCategory::ScopeAttach &&
            idMag.label == "SMG EX-Mag",
        "loot resolves ROS propId 1277 as SMG EX-Mag");

  const auto liveName =
      ClassifyLootItem(1277, 0, "SMG EX-Mag", "model/pk_weapon_dj01.gim",
                       "PropTypeGunComponentNumeric");
  Check(liveName.category == LootCategory::ScopeAttach &&
            liveName.label == "SMG EX-Mag",
        "loot preserves live game name verbatim");

  const auto noArchetype = ClassifyLootItem(99123, 0, "", "DtsProp");
  Check(noArchetype.label == "Item #99123",
        "loot never displays raw archetype DtsProp as label");

  const auto cosmetic =
      ClassifyLootItem(50001, 0, "Cool Helmet Skin", "", "PropTypeAppearance");
  Check(cosmetic.category == LootCategory::Unknown,
        "loot keeps PropTypeAppearance cosmetics filtered as Unknown");

  const auto pyCls = ClassifyLootItem(5001, 0, "", "", "PropTypeGun");
  Check(pyCls.category == LootCategory::Weapon,
        "loot resolves CPython PROP_TYPE class name PropTypeGun");

  const auto pyScope = ClassifyLootItem(5002, 0, "", "", "GunComponent");
  Check(pyScope.category == LootCategory::ScopeAttach,
        "loot resolves CPython PROP_TYPE class name GunComponent");

  Check(IsLootArchetypeModel("DtsProp") &&
            IsLootArchetypeModel("DtsPlayerHeritage") &&
            !IsLootArchetypeModel("DtsZipLine") &&
            !IsLootArchetypeModel("DtsPaintEntity") &&
            !IsLootArchetypeModel("isplay") &&
            !IsLootArchetypeModel("monWing"),
        "loot archetype model filter distinguishes loot from scenery");

  Check(IsLv3Loot(3, "Lv 3 Helmet") && IsLv3Loot(7, "Lv 3 Armor") &&
            IsLv3Loot(10, "Lv 3 Backpack") &&
            IsLv3Loot(0, "Bulletproof Helmet III") &&
            !IsLv3Loot(2, "Lv 2 Helmet") && !IsLv3Loot(1001, "M4A1 Rifle"),
        "loot identifies Lv.3 items cleanly for yellow highlight");
}

void TestHeldWeaponResolver() {
  using namespace rosesp_logic;
  HeldWeaponKind k = HeldWeaponKind::Unknown;

  const std::string gun = ResolveHeldWeaponDisplay(
      20001, "GunData", false, 0, "M4A1 Rifle", "PropTypeGun", k);
  Check(gun == "M4A1 Rifle" && k == HeldWeaponKind::Gun,
        "held weapon resolves live GunData + table name");

  const std::string melee = ResolveHeldWeaponDisplay(
      21003, "ColdWeaponData", false, 3, "Crowbar", "PropTypeColdWeapon", k);
  Check(melee == "Crowbar" && k == HeldWeaponKind::Melee,
        "held weapon resolves live ColdWeaponData melee");

  const std::string nade = ResolveHeldWeaponDisplay(
      99281, "BombWeaponData", false, 4, "Enhanced Grenade",
      "PropTypeBombWeapon", k);
  Check(nade == "Enhanced Grenade" && k == HeldWeaponKind::Throwable,
        "held weapon resolves BombWeaponData throwable");

  const std::string holstered = ResolveHeldWeaponDisplay(
      20001, "GunData", true, 0, "M4A1 Rifle", "PropTypeGun", k);
  Check(holstered == "Fists" && k == HeldWeaponKind::Unarmed,
        "held weapon reports Fists when isPutgun is set");

  const std::string unarmedSlot = ResolveHeldWeaponDisplay(
      0, "", false, -1, "", "", k);
  Check(unarmedSlot == "Fists" && k == HeldWeaponKind::Unarmed,
        "held weapon reports Fists when dtsCurWeapon < 0");

  const std::string fallbackMelee = ResolveHeldWeaponDisplay(
      21099, "ColdWeaponData", false, 3, "", "", k);
  Check(fallbackMelee == "Melee" && k == HeldWeaponKind::Melee,
        "held weapon falls back cleanly to Melee for unknown cold weapon id");
}

void TestEnemySquadGrouping() {
  using namespace rosesp_logic;
  std::vector<SquadMemberInput> in;

  // Squad A: linked by shared teamId 500
  in.push_back({101, 500, 0, {}});
  in.push_back({102, 500, 0, {}});
  // Squad B: linked transitively by mateIds + vehicle without teamId
  in.push_back({201, 0, 9001, {}});
  in.push_back({202, 0, 9001, {203}});
  in.push_back({203, 0, 0, {}});
  // Lone player in solo (teamId 0, no mates) -> groupKey 0
  in.push_back({301, 0, 0, {}});
  // Lone survivor of a squad (nonzero teamId 777) -> valid groupKey
  in.push_back({401, 777, 0, {}});

  const auto res = ComputeEnemySquadGroups(in);
  Check(res.at(101).groupKey != 0 &&
            res.at(101).groupKey == res.at(102).groupKey &&
            res.at(101).memberCount == 2,
        "squad grouping links enemies sharing teamId");
  Check(res.at(201).groupKey != 0 &&
            res.at(201).groupKey == res.at(202).groupKey &&
            res.at(202).groupKey == res.at(203).groupKey &&
            res.at(201).memberCount == 3,
        "squad grouping links enemies transitively via vehicle and mateIds");
  Check(res.at(101).groupKey != res.at(201).groupKey,
        "distinct enemy squads receive distinct groupKeys");
  Check(res.at(301).groupKey == 0 && res.at(301).memberCount == 1,
        "solo enemy with no teamId/mates stays ungrouped");
  Check(res.at(401).groupKey != 0 && res.at(401).memberCount == 1,
        "lone squad survivor with nonzero teamId keeps a squad groupKey");

  uint8_t r1 = 0, g1 = 0, b1 = 0, r2 = 0, g2 = 0, b2 = 0;
  SquadPaletteRgb(1, r1, g1, b1);
  SquadPaletteRgb(2, r2, g2, b2);
  Check((r1 != r2 || g1 != g2 || b1 != b2) && (r1 + g1 + b1 > 0),
        "squad palette produces distinct vibrant colors");
}

void TestCustomLootFilter() {
  using namespace rosesp_logic;

  // Normalization & word-boundary matching
  Check(NormalizeLootKey("  Lv.3_Helmet ") == "lv 3 helmet",
        "normalize loot key collapses punctuation and spaces");
  Check(ContainsNormalizedWordPhrase("m4a1 rifle", "m4a1") &&
            !ContainsNormalizedWordPhrase("ar15 rifle", "ar"),
        "normalized word phrase enforces word boundaries");

  // Selection management deduplicates by normalized key
  std::vector<std::string> picks;
  Check(SetLootItemSelected(picks, "AWM", true), "select AWM adds item");
  Check(!SetLootItemSelected(picks, " awm ", true),
        "duplicate AWM ignored case-insensitively");
  Check(SetLootItemSelected(picks, "Lv.3 Helmet", true),
        "select Lv.3 Helmet adds item");
  Check(IsLootItemSelected(picks, "lv 3 helmet"),
        "selected check normalizes punctuation");
  Check(SetLootItemSelected(picks, "AWM", false) && picks.size() == 1,
        "deselect AWM removes item");

  // CSV parsing + sanitization
  picks.clear();
  ParseLootSelectionCsv("AWM, 8x Scope, Lv.3 Helmet, First Aid Kit, awm",
                        picks);
  Check(picks.size() == 4, "csv parser trims and deduplicates selections");

  // Built-in alias & category-scoped matching
  Check(LootItemMatchesSelection(1006, LootCategory::Weapon, "AWM SR", "AWM"),
        "AWM selection matches AWM SR");
  Check(LootItemMatchesSelection(3, LootCategory::Armor, "Helmet Lv.3",
                                 "Lv.3 Helmet"),
        "Lv.3 Helmet selection matches Helmet Lv.3 and propId 3");
  Check(LootItemMatchesSelection(0, LootCategory::Armor,
                                 "Bulletproof Helmet III", "Lv.3 Helmet"),
        "Lv.3 Helmet selection matches Roman numeral III variant");
  Check(!LootItemMatchesSelection(0, LootCategory::ScopeAttach, "M4A1 Silencer",
                                  "M4A1"),
        "M4A1 weapon selection does not leak onto ScopeAttach");
  Check(!LootItemMatchesSelection(0, LootCategory::ScopeAttach, "2x Scope",
                                  "8x Scope"),
        "8x Scope selection does not match 2x Scope");

  // Mode 2: SelectedItemsOnly hides everything not explicitly picked
  LootCategoryFlags allOn{true, true, true, true, true, true, true, false};
  const auto dAwm =
      EvaluateLootFilter(LootFilterMode::SelectedItemsOnly, allOn, false, picks,
                         1006, LootCategory::Weapon, 3, false, "AWM SR");
  Check(dAwm.show && dAwm.matchedCustomItem,
        "SelectedItemsOnly shows picked AWM");
  const auto dAkm =
      EvaluateLootFilter(LootFilterMode::SelectedItemsOnly, allOn, false, picks,
                         1002, LootCategory::Weapon, 2, false, "AKM Rifle");
  Check(!dAkm.show,
        "SelectedItemsOnly hides unpicked AKM even when Weapons category is on");
  const auto dBandage =
      EvaluateLootFilter(LootFilterMode::SelectedItemsOnly, allOn, false, picks,
                         101, LootCategory::Medical, 1, false, "Bandage");
  Check(!dBandage.show, "SelectedItemsOnly hides unpicked Bandage");

  // Mode 1: CategoriesAndItems shows enabled categories + pinned custom items
  LootCategoryFlags onlyMed{false, false, true, false, false, false, false,
                            false};
  const auto dHybridMed =
      EvaluateLootFilter(LootFilterMode::CategoriesAndItems, onlyMed, false,
                         picks, 101, LootCategory::Medical, 1, false, "Bandage");
  Check(dHybridMed.show && !dHybridMed.matchedCustomItem,
        "CategoriesAndItems shows item from enabled category");
  const auto dHybridAwm =
      EvaluateLootFilter(LootFilterMode::CategoriesAndItems, onlyMed, false,
                         picks, 1006, LootCategory::Weapon, 3, false, "AWM SR");
  Check(dHybridAwm.show && dHybridAwm.matchedCustomItem,
        "CategoriesAndItems shows picked AWM even with Weapons category off");
  const auto dHybridAkm =
      EvaluateLootFilter(LootFilterMode::CategoriesAndItems, onlyMed, false,
                         picks, 1002, LootCategory::Weapon, 2, false,
                         "AKM Rifle");
  Check(!dHybridAkm.show,
        "CategoriesAndItems hides unpicked item in disabled category");

  // Mode 0: CategoriesOnly ignores custom picks and respects highTierOnly
  const auto dCatAwmOff =
      EvaluateLootFilter(LootFilterMode::CategoriesOnly, onlyMed, false, picks,
                         1006, LootCategory::Weapon, 3, false, "AWM SR");
  Check(!dCatAwmOff.show,
        "CategoriesOnly hides picked AWM when Weapons category is off");
  const auto dCatHighTier =
      EvaluateLootFilter(LootFilterMode::CategoriesOnly, onlyMed, true, picks,
                         101, LootCategory::Medical, 1, false, "Bandage");
  Check(!dCatHighTier.show,
        "CategoriesOnly + highTierOnly hides tier-1 Bandage");

  // Unified auto-mode: empty picks -> CategoriesOnly (all enabled loot);
  // non-empty picks -> SelectedItemsOnly (only picked items).
  std::vector<std::string> noPicks;
  Check(ResolveEffectiveLootFilterMode(noPicks) ==
            LootFilterMode::CategoriesOnly,
        "Empty item selection uses CategoriesOnly (all enabled loot)");
  Check(ResolveEffectiveLootFilterMode(picks) ==
            LootFilterMode::SelectedItemsOnly,
        "Non-empty item selection isolates to SelectedItemsOnly");
}

void TestSmartLootAndThrowables() {
  using namespace rosesp_logic;

  // 1. Throwable category separation & category audit fixes
  const auto frag = ClassifyLootItem(1301, 0, "Frag Grenade", "",
                                     "PropTypeBombWeapon");
  Check(frag.category == LootCategory::Throwable,
        "Frag Grenade / PropTypeBombWeapon classifies as Throwable (not Ammo)");

  const auto smoke = ClassifyLootItem(1302, 0, "Smoke Grenade", "");
  Check(smoke.category == LootCategory::Throwable,
        "Smoke Grenade classifies as Throwable");

  const auto flash = ClassifyLootItem(1303, 0, "Flashbang", "");
  Check(flash.category == LootCategory::Throwable,
        "Flashbang classifies as Throwable");

  const auto molotov = ClassifyLootItem(1304, 0, "Molotov", "");
  Check(molotov.category == LootCategory::Throwable,
        "Molotov classifies as Throwable");

  const auto flashHider = ClassifyLootItem(1250, 0, "Rifle Flash Hider", "");
  Check(flashHider.category == LootCategory::ScopeAttach,
        "Flash Hider stays in ScopeAttach (does not misclassify as Flashbang)");

  const auto melee = ClassifyLootItem(0, 0, "Crowbar", "", "PropTypeColdWeapon");
  Check(melee.category == LootCategory::Weapon,
        "PropTypeColdWeapon classifies as Weapon (not Ammo)");

  const auto fuel = ClassifyLootItem(0, 0, "Fuel Can", "", "PropTypeFuelTank");
  Check(fuel.category == LootCategory::Unknown,
        "PropTypeFuelTank does not pollute Ammo");

  const auto rifleAmmo = ClassifyLootItem(1102, 0, "Rifle Ammo", "",
                                          "PropTypeBullet");
  Check(rifleAmmo.category == LootCategory::Ammo,
        "Pure Rifle Ammo remains in Ammo category");

  // Category filter respects Throwables independently of Ammo
  LootCategoryFlags nadesOnly{false, false, false, false, false, true, false,
                              false};
  const auto dNade = EvaluateLootFilter(
      LootFilterMode::CategoriesOnly, nadesOnly, false, {}, 1301,
      LootCategory::Throwable, 2, false, "Frag Grenade");
  const auto dAmmoOff = EvaluateLootFilter(
      LootFilterMode::CategoriesOnly, nadesOnly, false, {}, 1102,
      LootCategory::Ammo, 1, false, "Rifle Ammo");
  Check(dNade.show && !dAmmoOff.show,
        "Throwable filter toggles independently from Ammo");

  // 2. Scope smart priority: 1 weapon with 8x hides 2x/4x/duplicate 8x
  SmartLootConfig cfg;
  PlayerInventoryState inv;
  inv.valid = true;
  EquippedWeaponInfo gun1;
  gun1.slotIndex = 0;
  gun1.weaponClass = WeaponClass::AssaultRifle;
  gun1.ammoKind = AmmoKind::Rifle;
  gun1.weaponRank = 4;
  gun1.canonicalKey = "m4a1";
  gun1.scopeRank = 5; // 8x Scope mounted
  gun1.muzzleRank = 2; // Compensator mounted
  inv.primaryWeapons.push_back(gun1);

  Check(!EvaluateSmartLoot(cfg, inv, 1273, LootCategory::ScopeAttach, 1,
                           "2x Scope")
             .show,
        "smart loot hides 2x Scope when player holds 8x on their only weapon");
  Check(!EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 2,
                           "4x Scope")
             .show,
        "smart loot hides 4x Scope when player holds 8x on their only weapon");
  Check(!EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 3,
                           "8x Scope")
             .show,
        "smart loot hides duplicate 8x Scope when single weapon already has 8x");
  Check(EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 3,
                          "15x Scope")
            .show,
        "smart loot shows 15x Scope upgrade over 8x");

  // 3. Second weapon without scope -> 2x/4x become useful again!
  EquippedWeaponInfo gun2;
  gun2.slotIndex = 1;
  gun2.weaponClass = WeaponClass::Sniper;
  gun2.ammoKind = AmmoKind::Sniper;
  gun2.weaponRank = 6;
  gun2.canonicalKey = "awm";
  gun2.scopeRank = 0; // No scope yet on 2nd weapon
  inv.primaryWeapons.push_back(gun2);

  Check(EvaluateSmartLoot(cfg, inv, 1273, LootCategory::ScopeAttach, 1,
                          "2x Scope")
            .show,
        "smart loot allows 2x Scope when second primary weapon has no scope");
  Check(EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 2,
                          "4x Scope")
            .show,
        "smart loot allows 4x Scope for unscoped second weapon");

  // Once 2nd weapon gets a 4x, 2x & 4x are suppressed, 8x is shown as upgrade
  inv.primaryWeapons[1].scopeRank = 4;
  Check(!EvaluateSmartLoot(cfg, inv, 1273, LootCategory::ScopeAttach, 1,
                           "2x Scope")
             .show,
        "smart loot hides 2x Scope when weapons have 8x and 4x");
  Check(EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 3,
                          "8x Scope")
            .show,
        "smart loot shows 8x Scope to upgrade 4x on second weapon");

  // 4. Attachments: weapon-class compatibility & slot upgrades
  Check(!EvaluateSmartLoot(cfg, inv, 1277, LootCategory::ScopeAttach, 1,
                           "SMG EX-Mag")
             .show,
        "smart loot hides SMG EX-Mag when holding M4A1 + AWM");
  Check(EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 2,
                          "Rifle Suppressor")
            .show,
        "smart loot shows Rifle Suppressor upgrade over Compensator");
  Check(!EvaluateSmartLoot(cfg, inv, 0, LootCategory::ScopeAttach, 1,
                           "Rifle Flash Hider")
             .show,
        "smart loot hides Rifle Flash Hider downgrade below Compensator");

  // 5. Armor / Helmet / Backpack upgrades vs downgrades
  inv.helmetLevel = 2;
  inv.vestLevel = 3;
  inv.backpackLevel = 2;
  Check(!EvaluateSmartLoot(cfg, inv, 1, LootCategory::Armor, 1, "Lv.1 Helmet")
             .show,
        "smart loot hides Lv.1 Helmet when wearing Lv.2");
  Check(!EvaluateSmartLoot(cfg, inv, 2, LootCategory::Armor, 2, "Lv.2 Helmet")
             .show,
        "smart loot hides duplicate Lv.2 Helmet");
  const auto h3Dec =
      EvaluateSmartLoot(cfg, inv, 3, LootCategory::Armor, 3, "Lv.3 Helmet");
  Check(h3Dec.show && h3Dec.isUpgrade,
        "smart loot shows Lv.3 Helmet as upgrade over Lv.2");
  Check(!EvaluateSmartLoot(cfg, inv, 7, LootCategory::Armor, 3, "Lv.3 Armor")
             .show,
        "smart loot hides Lv.3 Armor when already wearing Lv.3 Vest");
  Check(EvaluateSmartLoot(cfg, inv, 10, LootCategory::Armor, 3, "Lv.3 Backpack")
            .show,
        "smart loot shows Lv.3 Backpack upgrade over Lv.2");

  // 6. Weapons: 2 full slots (M4A1 rank 4 + AWM rank 6)
  Check(!EvaluateSmartLoot(cfg, inv, 0, LootCategory::Weapon, 2, "MP7").show,
        "smart loot hides SMG downgrade when holding M4A1 + AWM");
  Check(!EvaluateSmartLoot(cfg, inv, 1001, LootCategory::Weapon, 2, "M4A1")
             .show,
        "smart loot hides duplicate M4A1");
  const auto augDec =
      EvaluateSmartLoot(cfg, inv, 0, LootCategory::Weapon, 3, "AUG");
  Check(augDec.show && augDec.isUpgrade,
        "smart loot shows AUG upgrade (rank 5) over M4A1 (rank 4)");

  // 7. Ammo: weapon match + target cap + capacity awareness
  inv.ammoRifle = 120;
  inv.ammoSniper = 60; // above targetSniperAmmo (50)
  Check(EvaluateSmartLoot(cfg, inv, 1102, LootCategory::Ammo, 1, "Rifle Ammo")
            .show,
        "smart loot shows Rifle Ammo when under cap and holding M4A1");
  Check(!EvaluateSmartLoot(cfg, inv, 1103, LootCategory::Ammo, 2, "Sniper Ammo")
             .show,
        "smart loot hides Sniper Ammo once sniper ammo cap is reached");
  Check(!EvaluateSmartLoot(cfg, inv, 1104, LootCategory::Ammo, 1, "SMG Ammo")
             .show,
        "smart loot hides SMG Ammo when holding M4A1 + AWM");

  // 8. Medical & Throwables + bag capacity awareness
  inv.fullMeds = 2;
  inv.bandages = 2;
  inv.frags = 3; // at targetFrags
  inv.smokes = 1;
  inv.bagUsed = 92.0f;
  inv.bagMax = 100.0f; // 92% full -> IsBagNearlyFull() == true
  Check(!EvaluateSmartLoot(cfg, inv, 101, LootCategory::Medical, 1, "Bandage")
             .show,
        "smart loot hides Bandage when holding >= 2 full meds / nearly full bag");
  Check(EvaluateSmartLoot(cfg, inv, 103, LootCategory::Medical, 3,
                          "First Aid Kit")
            .show,
        "smart loot keeps First Aid Kit visible below target cap");
  Check(!EvaluateSmartLoot(cfg, inv, 1301, LootCategory::Throwable, 2,
                           "Frag Grenade")
             .show,
        "smart loot hides Frag Grenade at target cap");
  Check(EvaluateSmartLoot(cfg, inv, 1302, LootCategory::Throwable, 2,
                          "Smoke Grenade")
            .show,
        "smart loot shows Smoke Grenade below target cap");
  Check(!EvaluateSmartLoot(cfg, inv, 1303, LootCategory::Throwable, 1,
                           "Flashbang")
             .show,
        "smart loot suppresses Flashbang when bag is nearly full");

  // 9. User MustHave priority override bypasses smart suppression
  SetSmartLootItemPriority(cfg.itemPriorities, "2x Scope",
                           SmartLootPriority::MustHave);
  const auto pinDec =
      EvaluateSmartLoot(cfg, inv, 1273, LootCategory::ScopeAttach, 1,
                        "2x Scope");
  Check(pinDec.show && pinDec.isPinned,
        "user MustHave priority forces 2x Scope visible despite 8x + 4x");
}

void TestPersistentSquadTracker() {
  using namespace rosesp_logic;

  MatchSquadTracker tracker;
  uint64_t t = 1000;

  // 1. Vehicle exit persistence: A & B share a vehicle, then dismount & split
  {
    SquadTrackInput a;
    a.entityId = 1001;
    a.vehicleEntId = 9001;
    a.pos[0] = 0.0f;
    SquadTrackInput b;
    b.entityId = 1002;
    b.vehicleEntId = 9001;
    b.pos[0] = 5.0f;

    const auto r1 = tracker.Update({a, b}, t);
    Check(r1.count(1001) && r1.count(1002) &&
              r1.at(1001).squadNumber > 0 &&
              r1.at(1001).squadNumber == r1.at(1002).squadNumber,
          "squad tracker links vehicle riders");

    const int sNum = r1.at(1001).squadNumber;

    // Now BOTH exit vehicle and separate 200 m apart on foot
    a.vehicleEntId = 0;
    b.vehicleEntId = 0;
    b.pos[0] = 2000.0f;
    t += 500;
    const auto r2 = tracker.Update({a, b}, t);
    Check(r2.count(1001) && r2.count(1002) &&
              r2.at(1001).squadNumber == sNum &&
              r2.at(1002).squadNumber == sNum,
          "squad tracker preserves squad tags on foot after exiting vehicle");

    // Even if 1002 leaves render distance, 1001 retains its squad badge
    t += 500;
    const auto r3 = tracker.Update({a}, t);
    Check(r3.count(1001) && r3.at(1001).squadNumber == sNum,
          "squad tracker retains squad tag when squadmate walks out of range");
  }

  // 2. On-foot co-movement without teamId or vehicle -> detects squad on foot
  {
    SquadTrackInput c;
    c.entityId = 2001;
    c.pos[0] = 100.0f;
    c.pos[2] = 0.0f;
    c.vel[2] = 50.0f;
    c.speed = 50.0f;
    c.yaw = 0.0f; // looking +Z (not at D)
    c.hasGunOut = true;

    SquadTrackInput d;
    d.entityId = 2002;
    d.pos[0] = 180.0f; // 8 m beside C
    d.pos[2] = 0.0f;
    d.vel[2] = 50.0f;
    d.speed = 50.0f;
    d.yaw = 0.0f; // looking +Z (parallel)
    d.hasGunOut = true;

    std::unordered_map<uint32_t, SquadTrackResult> res;
    for (int step = 0; step < 8; ++step) {
      t += 300;
      c.pos[2] += 15.0f;
      d.pos[2] += 15.0f;
      res = tracker.Update({c, d}, t);
    }
    Check(res.count(2001) && res.count(2002) &&
              res.at(2001).squadNumber > 0 &&
              res.at(2001).squadNumber == res.at(2002).squadNumber,
          "squad tracker detects on-foot squadmates moving together without vehicle");

    // Once detected, splitting apart on foot preserves the squad number
    const int footSquad = res.at(2001).squadNumber;
    c.speed = 0.0f;
    d.speed = 0.0f;
    d.pos[0] = 1500.0f;
    t += 500;
    const auto afterSplit = tracker.Update({c, d}, t);
    Check(afterSplit.count(2001) && afterSplit.count(2002) &&
              afterSplit.at(2001).squadNumber == footSquad &&
              afterSplit.at(2002).squadNumber == footSquad,
          "on-foot detected squad persists after members spread out");
  }

  // 3. Hostility guard: two enemies aiming guns at each other NEVER group
  {
    SquadTrackInput g;
    g.entityId = 3001;
    g.pos[0] = 0.0f;
    g.pos[2] = 0.0f;
    g.yaw = 0.0f; // looking directly at +Z (towards H)
    g.hasGunOut = true;

    SquadTrackInput h;
    h.entityId = 3002;
    h.pos[0] = 0.0f;
    h.pos[2] = 100.0f; // 10 m ahead of G
    h.yaw = kPi;       // looking directly at -Z (towards G)
    h.hasGunOut = true;

    std::unordered_map<uint32_t, SquadTrackResult> res;
    for (int step = 0; step < 15; ++step) {
      t += 300;
      res = tracker.Update({g, h}, t);
    }
    Check(res.count(3001) == 0 && res.count(3002) == 0,
          "hostility guard prevents grouping enemies aiming guns at each other");
  }

  // 4. Hashed string team tokens link on-foot players immediately
  {
    const uint64_t tok = HashTeamStringToken("team_alpha_99");
    SquadTrackInput p1;
    p1.entityId = 4001;
    p1.teamToken = tok;
    p1.pos[0] = 0.0f;

    SquadTrackInput p2;
    p2.entityId = 4002;
    p2.teamToken = tok;
    p2.pos[0] = 3000.0f; // 300 m apart on foot

    t += 200;
    const auto res = tracker.Update({p1, p2}, t);
    Check(res.count(4001) && res.count(4002) &&
              res.at(4001).squadNumber > 0 &&
              res.at(4001).squadNumber == res.at(4002).squadNumber &&
              res.at(4001).authoritative,
          "string team token links distant on-foot squadmates immediately");
  }

  // 5. Solo vs Duo-Fireteam match mode gating
  {
    Check(ResolveSquadMatchMode(0, 0, false, false) == SquadMatchMode::Solo,
          "no team signals defaults safely to Solo (squad tracker off)");
    Check(ResolveSquadMatchMode(1, 0, true, false) == SquadMatchMode::Solo,
          "explicit Solo hint disables squad tracker");
    Check(ResolveSquadMatchMode(0, 1, false, false) ==
              SquadMatchMode::TeamMatch,
          "having >= 1 local teammate enables Duo-Fireteam squad tracking");
    Check(ResolveSquadMatchMode(2, 0, false, false) ==
              SquadMatchMode::TeamMatch,
          "explicit Duo/Squad/Fireteam size hint enables squad tracking");
    Check(ResolveSquadMatchMode(0, 0, true, false) == SquadMatchMode::TeamMatch,
          "nonzero local battleGroundTeamID enables squad tracking");
    Check(ResolveSquadMatchMode(0, 0, false, true) == SquadMatchMode::TeamMatch,
          "multi-enemy shared team signal enables squad tracking");

    MatchSquadTracker soloTracker;
    SquadTrackInput s1;
    s1.entityId = 5001;
    s1.vehicleEntId = 9999;
    SquadTrackInput s2;
    s2.entityId = 5002;
    s2.vehicleEntId = 9999;
    const auto soloRes =
        soloTracker.Update({s1, s2}, 5000, SquadMatchMode::Solo);
    Check(soloRes.empty() && soloTracker.ActiveSquadCount() == 0,
          "Solo mode emits zero squad tags even when players share proximity/vehicle");
  }
}

void TestOverlayStabilityHelpers() {
  using namespace rosesp_logic;

  // 1. Camera basis normalization tolerates slight vehicle/shake scale drift
  //    [0.80..1.25] and rejects wild/corrupt matrices.
  float shakeBasis[9] = {1.08f, 0.0f, 0.0f,  0.0f, 0.92f, 0.0f,
                         0.0f,  0.0f, 1.12f};
  Check(NormalizeCameraBasis(shakeBasis) && Near(shakeBasis[0], 1.0f) &&
            Near(shakeBasis[4], 1.0f) && Near(shakeBasis[8], 1.0f),
        "NormalizeCameraBasis normalizes slight vehicle/shake scale drift");

  float badBasis[9] = {0.2f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  Check(!NormalizeCameraBasis(badBasis),
        "NormalizeCameraBasis rejects degenerate camera basis");

  // 2. Origin/out-of-world ghost rejection
  const float zeroPos[3] = {0.0f, 0.0f, 0.0f};
  const float skyGhost[3] = {100.0f, 30000.0f, 200.0f};
  const float validPos[3] = {-5400.0f, -793.0f, -4000.0f};
  Check(!IsEntityWorldPosValid(zeroPos) && !IsEntityWorldPosValid(skyGhost) &&
            IsEntityWorldPosValid(validPos),
        "IsEntityWorldPosValid drops (0,0,0) and out-of-world ghost entities");

  // 3. Tightened bone plausibility prevents 4-5m floating boxes
  const float entPos[3] = {100.0f, 0.0f, 100.0f};
  const float nearBone[3] = {100.0f, 18.0f, 100.0f};
  const float floatingBone[3] = {100.0f, 40.0f, 100.0f};
  Check(IsBonePlausibleForEntity(nearBone, entPos) &&
            !IsBonePlausibleForEntity(floatingBone, entPos),
        "IsBonePlausibleForEntity rejects 4m floating stale bone transforms");

  // 4. Local vehicle suppression (driver, passenger, or frozen local pawn)
  Check(ShouldSuppressLocalVehicleRider(5001, 0, 0, 65.0f, true, 1001, 0,
                                        false, false),
        "suppresses synthetic rider on moving car under camera when local pawn froze at boarding");
  Check(!ShouldSuppressLocalVehicleRider(5001, 2002, 0, 280.0f, true, 1001, 0,
                                         false, true),
        "allows synthetic rider on distant moving enemy vehicle");
  Check(ShouldSuppressLocalVehicleRider(5001, 1001, 0, 50.0f, true, 1001, 0,
                                        false, true),
        "suppresses synthetic rider when local player is driver");

  // 5. Prone/knocked/custom-skin players with live Avatar dict still classify
  CharacterClassInput pronePlayer;
  pronePlayer.bodyHeight = 5.0f; // prone capsule height (not 20 or 14)
  pronePlayer.hasPlayerDictState = true;
  Check(ClassifyCharacterEntity(pronePlayer),
        "prone/knocked player with Avatar dict classifies as character");

  // 6. ROS Reborn match reset triggers even when localPlayerId (1073741825)
  //    is reused across matches, via changed localObjVa or loading gap.
  Check(!ShouldResetMatchCaches(1073741825, 0x11110000, 0x22220000, 1073741825,
                                0x11110000, 0x22220000, false),
        "same match keeps caches active");
  Check(ShouldResetMatchCaches(1073741825, 0x33330000, 0x22220000, 1073741825,
                               0x11110000, 0x22220000, false),
        "ROS Reborn reused localPlayerId with new localObjVa resets caches");
  Check(ShouldResetMatchCaches(1073741825, 0x11110000, 0x22220000, 1073741825,
                               0x11110000, 0x22220000, true),
        "loading gap forces match cache reset");

  // 7. ROS Reborn 2.0 frozen skybox / out-of-AOI ghost rejection without
  //    hiding real campers inside active AOI or real falling parachuters.
  {
    StaleAoiInput skyFrozen;
    skyFrozen.distance = 10400.0f;
    skyFrozen.altAboveLocal = 5000.0f;
    skyFrozen.hasLocalPos = true;
    skyFrozen.hasSkeleton = false;
    skyFrozen.posFrozenMs = 2000;
    Check(IsStaleAoiGhost(skyFrozen),
          "filters frozen skybox drop-plane ghost");

    StaleAoiInput farOutOfAoi;
    farOutOfAoi.distance = 6520.0f;
    farOutOfAoi.altAboveLocal = 20.0f;
    farOutOfAoi.hasLocalPos = true;
    farOutOfAoi.hasSkeleton = false;
    farOutOfAoi.posFrozenMs = 1000;
    Check(IsStaleAoiGhost(farOutOfAoi),
          "filters frozen 652m out-of-AOI ghost");

    StaleAoiInput fallingChute;
    fallingChute.distance = 2500.0f;
    fallingChute.altAboveLocal = 3000.0f;
    fallingChute.hasLocalPos = true;
    fallingChute.hasSkeleton = false;
    fallingChute.posFrozenMs = 0;
    Check(!IsStaleAoiGhost(fallingChute),
          "keeps live falling parachuter");

    StaleAoiInput aoiCamper;
    aoiCamper.distance = 3500.0f;
    aoiCamper.altAboveLocal = 50.0f;
    aoiCamper.hasLocalPos = true;
    aoiCamper.hasSkeleton = false;
    aoiCamper.posFrozenMs = 60000;
    aoiCamper.yawFrozenMs = 60000;
    Check(!IsStaleAoiGhost(aoiCamper),
          "keeps real stationary camper inside 500m AOI");

    StaleAoiInput explicitFlag;
    explicitFlag.distance = 800.0f;
    explicitFlag.explicitOutOfAoi = true;
    Check(IsStaleAoiGhost(explicitFlag),
          "filters entity with explicit destroyed/leave-AOI flag");

    StaleAoiInput movingCar;
    movingCar.distance = 7200.0f;
    movingCar.hasLocalPos = true;
    movingCar.hasSkeleton = false;
    movingCar.ridingOrSynthetic = true;
    movingCar.posFrozenMs = 0;
    movingCar.yawFrozenMs = 2000;
    Check(!IsStaleAoiGhost(movingCar),
          "keeps live enemy riding moving vehicle within 900m");
  }

  // 8. Universal FPS Booster scheduling & pacing helpers (Legacy & Reborn 2.0)
  {
    Check(ComputeOverlayAffinityMask(0x3u) == 0u,
          "2-core CPU leaves overlay affinity unrestricted");
    Check(ComputeOverlayAffinityMask(0xFu) == 0x8u,
          "4-core CPU pins overlay to highest 1 core (CPU 3)");
    Check(ComputeOverlayAffinityMask(0xFFu) == 0xC0u,
          "8-core CPU pins overlay to highest 2 cores (CPU 6-7)");
    Check(ComputeOverlayAffinityMask(0xFFFFu) == 0xC000u,
          "16-core CPU pins overlay to highest 2 cores (CPU 14-15)");

    Check(ComputeEffectiveOverlayFpsCap(false, 0, false, false) == 240,
          "unboosted auto cap stays 240 FPS");
    Check(ComputeEffectiveOverlayFpsCap(true, 0, false, false) == 90,
          "boosted auto cap defaults to 90 FPS");
    Check(ComputeEffectiveOverlayFpsCap(true, 60, false, false) == 60,
          "boosted explicit 60 FPS cap respected");
    Check(ComputeEffectiveOverlayFpsCap(true, 144, false, true) == 60,
          "idle lobby without menu drops to 60 FPS");

    Check(Near(ComputeEffectiveSkelDistanceCap(10000.0f, true, true, false),
               3500.0f),
          "boosted low-overhead caps distant bone reads to 350m");
    Check(Near(ComputeEffectiveSkelDistanceCap(10000.0f, true, true, true),
               4500.0f),
          "boosted low-overhead raises bone cap to 450m while targeting");
    Check(Near(ComputeEffectiveSkelDistanceCap(2500.0f, true, true, false),
               2500.0f),
          "shorter user distance cap is preserved under FPS booster");

    Check(!ShouldUseSpinWaitPacing(true, true, false),
          "boosted low-overhead replaces spin-wait with clean sleep pacing");
    Check(ShouldUseSpinWaitPacing(true, true, true),
          "keeps crisp spin pacing only while targeting key is held");
    Check(ShouldUseSpinWaitPacing(false, true, false),
          "booster off preserves standard pacing");
  }
}

void TestFastDropHelpers() {
  using namespace rosesp_logic;

  // 1. Air pose gating excludes ground poses (checked by RC2) and includes all
  //    5 drop/glider poses.
  Check(!IsFastDropAirPose(0) && !IsFastDropAirPose(1) && !IsFastDropAirPose(2),
        "Fast Drop rejects ground poses STAND/SQUAT/CRAWL");
  Check(IsFastDropAirPose(kDropPoseFall) &&
            IsFastDropAirPose(kDropPoseParachute) &&
            IsFastDropAirPose(kDropPoseHighSpeedGlide) &&
            IsFastDropAirPose(kDropPoseLowSpeedGlide) &&
            IsFastDropAirPose(kDropPoseOpenParagliding),
        "Fast Drop accepts all 5 parachute/glider air poses");

  // 2. Per-pose vertical ceiling clamps keep every pose below const top speeds.
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseParachute, 550.0f, true),
             550.0f),
        "Parachute target honors requested speed up to 680");
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseParachute, 999.0f, true),
             680.0f),
        "Parachute target clamps above 680 under 757.9 server cap");
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseHighSpeedGlide, 650.0f, true),
             560.0f),
        "High-speed glider clamps to 560 under 624.0 cap");
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseLowSpeedGlide, 550.0f, true),
             290.0f),
        "Low-speed glider clamps to 290 under 312.0 cap");
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseFall, 550.0f, false), 0.0f),
        "Freefall boost respects opt-out toggle");
  Check(Near(ComputeFastDropTargetSpeed(kDropPoseFall, 550.0f, true), 650.0f),
        "Freefall boost adds +100 capped at 680");
  Check(Near(ComputeFastDropTargetSpeed(0, 550.0f, true), 0.0f),
        "Ground pose always yields 0 target speed");

  // 3. Restore defaults & live-verified XOR float codec (ros64.exe capture:
  //    0x4624746C ^ 0x05C5746C == 0x43E10000 == 450.0f).
  Check(Near(DefaultRestoreFallSpeedForPose(0, 96.0f), 450.0f),
        "Landing restores stock 450.0 ground fallSpeed");
  Check(Near(DefaultRestoreFallSpeedForPose(kDropPoseParachute, 60.0f), 60.0f),
        "In-chute release restores saved parachute fallSpeed");
  float decoded = 0.0f;
  Check(DecodeCharFallSpeed(0x4624746Cu, 0x05C5746Cu, decoded) &&
            Near(decoded, 450.0f),
        "DecodeCharFallSpeed matches live ros64.exe XOR capture (450.0)");
  const uint32_t enc = EncodeCharFallSpeed(550.0f, 0x05C5746Cu);
  Check(DecodeCharFallSpeed(enc, 0x05C5746Cu, decoded) && Near(decoded, 550.0f),
        "EncodeCharFallSpeed/DecodeCharFallSpeed round-trips 550.0 cleanly");

  // 4. Ground walk-vector scaling & 138.0 u/s ceiling clamp (under 140.4 cap)
  Check(IsGroundMovePose(0) && IsGroundMovePose(1) && IsGroundMovePose(2) &&
            !IsGroundMovePose(kDropPoseParachute) && !IsGroundMovePose(9),
        "IsGroundMovePose accepts STAND/SQUAT/CRAWL and excludes air/vehicle");
  Check(IsSwimPose(kMovePoseSwim) && !IsSwimPose(0) &&
            IsSpeedMovePose(0) && IsSpeedMovePose(1) && IsSpeedMovePose(2) &&
            IsSpeedMovePose(kMovePoseSwim) && !IsSpeedMovePose(3) &&
            !IsSpeedMovePose(kDropPoseParachute) && !IsSpeedMovePose(9),
        "IsSpeedMovePose accepts STAND/SQUAT/CRAWL/SWIM and excludes wounded/air/vehicle");
  Check(std::strcmp(DropPoseName(kMovePoseSwim), "Swim (7)") == 0,
        "DropPoseName formats pose 7 as Swim (7)");
  float wx = 0.0f, wz = 0.0f;
  Check(ComputeScaledGroundWalk(36.0f, 0.0f, 2.5f, wx, wz,
                                kGroundSpeedMaxCap) &&
            Near(wx, 90.0f) && Near(wz, 0.0f),
        "ComputeScaledGroundWalk scales stock swim walk vector cleanly");
  Check(ComputeScaledGroundWalk(68.1f, 0.0f, 1.5f, wx, wz) &&
            Near(wx, 102.15f) && Near(wz, 0.0f),
        "ComputeScaledGroundWalk scales stock 68.1 sprint by 1.5x to 102.15");
  Check(ComputeScaledGroundWalk(80.0f, 0.0f, 2.0f, wx, wz) &&
            Near(wx, 138.0f),
        "ComputeScaledGroundWalk clamps energy-boosted sprint at 138.0 u/s");
  Check(ComputeScaledGroundWalk(68.1f, 0.0f, 4.0f, wx, wz,
                                kGroundSpeedMaxCap) &&
            Near(wx, 272.4f, 0.1f) && Near(wz, 0.0f),
        "ComputeScaledGroundWalk uncapped scales 68.1 sprint by 4.0x to 272.4");
  Check(ComputeScaledGroundWalk(68.1f, 0.0f, 9.0f, wx, wz,
                                kGroundSpeedMaxCap) &&
            Near(wx, 68.1f * kGroundSpeedMaxMult, 0.2f),
        "ComputeScaledGroundWalk clamps multiplier at 6.0x");
  Check(!ComputeScaledGroundWalk(0.2f, 0.0f, 1.5f, wx, wz),
        "ComputeScaledGroundWalk rejects near-zero idle walk vector");

  // 5. Telekill behind-enemy offset & 360-degree camera aim angles
  const float enemyP[3] = {100.0f, 50.0f, 200.0f};
  float tp[3]{};
  Check(ComputeTelekillBehindPos(enemyP, 0.0f, 22.0f, 10.0f, tp) &&
            Near(tp[0], 100.0f) && Near(tp[1], 60.0f) && Near(tp[2], 178.0f),
        "ComputeTelekillBehindPos places player 22u behind enemy facing +Z");
  Check(ComputeTelekillBehindPos(enemyP, kPi * 0.5f, 20.0f, 10.0f, tp) &&
            Near(tp[0], 80.0f, 0.05f) && Near(tp[2], 200.0f, 0.05f),
        "ComputeTelekillBehindPos places player behind enemy facing +X");

  const float eye[3] = {0.0f, 0.0f, 0.0f};
  const float basis[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  float yErr = 0.0f, pErr = 0.0f, dotF = 0.0f;
  const float tRight[3] = {10.0f, 0.0f, 0.0f};
  Check(Compute360AimAngles(eye, basis, tRight, yErr, pErr, dotF) &&
            Near(yErr, kPi * 0.5f, 0.01f) && Near(pErr, 0.0f, 0.01f),
        "Compute360AimAngles returns +pi/2 yaw for target directly right");
  const float tBehind[3] = {0.0f, 0.0f, -10.0f};
  Check(Compute360AimAngles(eye, basis, tBehind, yErr, pErr, dotF) &&
            Near(std::fabs(yErr), kPi, 0.01f) && dotF < -0.99f,
        "Compute360AimAngles returns pi yaw for target directly behind");

  // 6. Telekill v2: position modes, velocity lead clamping, and gated aim step
  const float velFast[3] = {100.0f, 0.0f, 0.0f};
  Check(ComputeTelekillPos(enemyP, velFast, 0.0f, kTelekillModeBehind, 22.0f,
                           4.0f, 0.0f, 0.05f, tp) &&
            Near(tp[0], 105.0f, 0.05f) && Near(tp[1], 54.0f, 0.05f) &&
            Near(tp[2], 178.0f, 0.05f),
        "ComputeTelekillPos leads horizontal enemy velocity in Behind mode");

  const float velInsane[3] = {1000.0f, 0.0f, 0.0f};
  Check(ComputeTelekillPos(enemyP, velInsane, 0.0f, kTelekillModeBehind, 22.0f,
                           4.0f, 0.0f, 0.10f, tp) &&
            Near(tp[0], 115.0f, 0.05f),
        "ComputeTelekillPos clamps extreme enemy velocity lead at 150 u/s");

  Check(ComputeTelekillPos(enemyP, nullptr, 0.0f, kTelekillModeAbove, 22.0f,
                           4.0f, 0.0f, 0.0f, tp) &&
            Near(tp[0], 100.0f, 0.05f) && Near(tp[1], 76.0f, 0.05f) &&
            Near(tp[2], 194.0f, 0.05f),
        "ComputeTelekillPos places player above & slightly behind in Above mode");

  Check(ComputeTelekillPos(enemyP, nullptr, 0.0f, kTelekillModeOrbit, 20.0f,
                           4.0f, kPi * 0.5f, 0.0f, tp) &&
            Near(tp[0], 100.0f, 0.05f) && Near(tp[1], 54.0f, 0.05f) &&
            Near(tp[2], 220.0f, 0.05f),
        "ComputeTelekillPos places player on circle in Orbit mode");

  int mx = 0, my = 0;
  ComputeTelekillAimStep(0.0f, 0.0f, 0.99f, true, 1.0f, -1.5f, 1.5f, mx, my);
  Check(mx == 0 && my == 0,
        "ComputeTelekillAimStep respects 2px on-screen deadzone");

  ComputeTelekillAimStep(0.0f, 0.0f, 0.95f, true, 100.0f, -50.0f, 1.5f, mx, my);
  Check(mx > 40 && mx <= 180 && my < -20 && my >= -140,
        "ComputeTelekillAimStep snaps proportionally toward on-screen error");

  ComputeTelekillAimStep(kPi, 0.0f, -1.0f, false, 0.0f, 0.0f, 1.5f, mx, my);
  Check(mx == 220 && my == 0,
        "ComputeTelekillAimStep clamps fast 180-deg behind turn cleanly");
}

void TestSilentAimHelpers() {
  using namespace rosesp_logic;
  const float eye[3] = {10.0f, 20.0f, 30.0f};
  // Identity orthonormal basis: right=(1,0,0), up=(0,1,0), fwd=(0,0,1)
  const float idBasis[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
                            1.0f};
  float out[3]{};

  // Straight ahead -> (0, 0, 1)
  const float ahead[3] = {10.0f, 20.0f, 130.0f};
  Check(ComputeSilentAimLocalDir(eye, idBasis, ahead, out) &&
            Near(out[0], 0.0f, 1e-4f) && Near(out[1], 0.0f, 1e-4f) &&
            Near(out[2], 1.0f, 1e-4f),
        "ComputeSilentAimLocalDir maps straight-ahead target to (0,0,1)");

  // Off-crosshair target (right + up + forward) -> exact normalized local dir
  const float offTarget[3] = {40.0f, 60.0f, 130.0f}; // d = (30, 40, 100)
  Check(ComputeSilentAimLocalDir(eye, idBasis, offTarget, out),
        "ComputeSilentAimLocalDir accepts off-crosshair forward target");
  const float dLen = std::sqrt(30.0f * 30.0f + 40.0f * 40.0f + 100.0f * 100.0f);
  Check(Near(out[0], 30.0f / dLen, 1e-4f) &&
            Near(out[1], 40.0f / dLen, 1e-4f) &&
            Near(out[2], 100.0f / dLen, 1e-4f),
        "ComputeSilentAimLocalDir computes exact camera-local direction");

  // Rotated camera basis (yaw 90 deg right: fwd=(1,0,0), right=(0,0,-1), up=(0,1,0))
  const float rotBasis[9] = {0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f,
                             0.0f};
  const float rotTarget[3] = {110.0f, 20.0f, 20.0f}; // d = (+100, 0, -10) -> +100 fwd, +10 right
  Check(ComputeSilentAimLocalDir(eye, rotBasis, rotTarget, out),
        "ComputeSilentAimLocalDir works with rotated camera basis");
  const float rLen = std::sqrt(100.0f * 100.0f + 10.0f * 10.0f);
  Check(Near(out[0], 10.0f / rLen, 1e-4f) && Near(out[1], 0.0f, 1e-4f) &&
            Near(out[2], 100.0f / rLen, 1e-4f),
        "ComputeSilentAimLocalDir projects rotated world delta accurately");
  // Reconstruct world dir = out[0]*right + out[1]*up + out[2]*fwd
  const float rwX = out[0] * rotBasis[0] + out[1] * rotBasis[3] + out[2] * rotBasis[6];
  const float rwY = out[0] * rotBasis[1] + out[1] * rotBasis[4] + out[2] * rotBasis[7];
  const float rwZ = out[0] * rotBasis[2] + out[1] * rotBasis[5] + out[2] * rotBasis[8];
  Check(Near(rwX, 100.0f / rLen, 1e-4f) && Near(rwY, 0.0f, 1e-4f) &&
            Near(rwZ, -10.0f / rLen, 1e-4f),
        "rot_quat * localDir reconstructs exact world target vector");

  // Target behind camera -> rejected and reset to (0, 0, 1)
  const float behind[3] = {10.0f, 20.0f, -50.0f};
  Check(!ComputeSilentAimLocalDir(eye, idBasis, behind, out) &&
            Near(out[0], 0.0f, 1e-4f) && Near(out[1], 0.0f, 1e-4f) &&
            Near(out[2], 1.0f, 1e-4f),
        "ComputeSilentAimLocalDir rejects targets behind the camera");

  // Degenerate zero-distance target -> rejected
  Check(!ComputeSilentAimLocalDir(eye, idBasis, eye, out),
        "ComputeSilentAimLocalDir rejects zero-distance target");

  // Validation helper rejects non-unit, NaN, and backward vectors
  const float badLen[3] = {0.0f, 0.0f, 2.5f};
  const float badBack[3] = {0.0f, 0.0f, -1.0f};
  const float badNan[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f};
  Check(!IsSilentAimLocalDirValid(badLen) && !IsSilentAimLocalDirValid(badBack) &&
            !IsSilentAimLocalDirValid(badNan),
        "IsSilentAimLocalDirValid rejects non-unit, backward, and NaN vectors");

  // High-end Unlimited slider helpers (max = Unlimited, stored as 0 for ranges)
  Check(IntRangeSettingToSlider(0, 100, 10000) == 10000,
        "IntRangeSettingToSlider maps 0 (unlimited) to maxVal on right");
  Check(IntRangeSettingToSlider(1200, 100, 10000) == 1200,
        "IntRangeSettingToSlider preserves bounded distance");
  Check(SliderToIntRangeSetting(10000, 100, 10000) == 0,
        "SliderToIntRangeSetting maps maxVal on right to 0 (unlimited)");
  Check(SliderToIntRangeSetting(800, 100, 10000) == 800,
        "SliderToIntRangeSetting preserves bounded slider distance");

  Check(Near(FloatRangeSettingToSlider(0.0f, 150.0f, 3500.0f), 3500.0f, 1e-3f),
        "FloatRangeSettingToSlider maps 0 (unlimited) to maxVal on right");
  Check(Near(SliderToFloatRangeSetting(3500.0f, 150.0f, 3500.0f), 0.0f, 1e-3f),
        "SliderToFloatRangeSetting maps maxVal on right to 0 (unlimited)");
  Check(Near(SliderToFloatRangeSetting(1200.0f, 150.0f, 3500.0f), 1200.0f, 1e-3f),
        "SliderToFloatRangeSetting preserves bounded float range");

  Check(IsFovUnlimited(600.0f) && EffectiveFovRadiusPx(600.0f) > 1.0e5f,
        "FOV slider at max (600px) becomes Unlimited full-screen radius");
  Check(!IsFovUnlimited(180.0f) && Near(EffectiveFovRadiusPx(180.0f), 180.0f, 1e-3f),
        "Bounded FOV slider preserves exact pixel radius");
}

} // namespace

int main() {
  TestForward();
  TestThreat();
  TestBearing();
  TestRadarFacing();
  TestBallistics();
  TestPriority();
  TestRecoil();
  TestAimLoop();
  TestAimSampleGate();
  TestConfigHelpers();
  TestCharacterClassification();
  TestLootClassifier();
  TestHeldWeaponResolver();
  TestEnemySquadGrouping();
  TestCustomLootFilter();
  TestSmartLootAndThrowables();
  TestPersistentSquadTracker();
  TestOverlayStabilityHelpers();
  TestFastDropHelpers();
  TestSilentAimHelpers();

  std::printf("\n%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
