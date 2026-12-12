// ---------------------------------------------------------------------------
// Config files - save, presets, load
// ---------------------------------------------------------------------------

bool SaveConfigToPath(const Settings& s, const std::string& path)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "w") != 0 || !f)
        return false;
    std::fprintf(f, "config_preset %d\n", s.activeConfigPreset);
    std::fprintf(f, "enable_esp %d\n", s.enabled ? 1 : 0);
    std::fprintf(f, "enable_aimbot %d\n", s.aimbot ? 1 : 0);
    std::fprintf(f, "draw_box %d\n", s.drawBox ? 1 : 0);
    std::fprintf(f, "draw_skeleton %d\n", s.drawSkeleton ? 1 : 0);
    std::fprintf(f, "skeleton_thickness %.3f\n", static_cast<double>(s.skeletonThickness));
    std::fprintf(f, "skeleton_color %.3f %.3f %.3f\n",
                 s.skeletonColor[0], s.skeletonColor[1], s.skeletonColor[2]);
    std::fprintf(f, "draw_names %d\n", s.drawNames ? 1 : 0);
    std::fprintf(f, "draw_label %d\n", s.drawLabel ? 1 : 0);
    std::fprintf(f, "air_tags %d\n", s.airTags ? 1 : 0);
    std::fprintf(f, "fast_drop_meter %d\n", (FeatureAllowed(kFeatFastDrop) && s.fastDropMeter) ? 1 : 0);
    std::fprintf(f, "air_min_fall %.2f\n", s.airMinFall);
    std::fprintf(f, "air_smooth %.2f\n", s.airSmooth);
    std::fprintf(f, "draw_self %d\n", s.drawSelf ? 1 : 0);
    std::fprintf(f, "draw_vehicles %d\n", s.drawVehicles ? 1 : 0);
    std::fprintf(f, "show_hud %d\n", s.showHud ? 1 : 0);
    std::fprintf(f, "box_height %.3f\n", static_cast<double>(s.boxHeight));
    std::fprintf(f, "box_offset %.3f\n", static_cast<double>(s.boxOffset));
    std::fprintf(f, "crouch_scale %.3f\n", static_cast<double>(s.crouchScale));
    std::fprintf(f, "max_distance %d\n", s.maxDistance);
    std::fprintf(f, "aim_key %d\n", s.aimKey);
    std::fprintf(f, "aim_toggle_key %d\n", s.aimToggleKey);
    std::fprintf(f, "aim_also_lmb %d\n", s.aimAlsoLmb ? 1 : 0);
    std::fprintf(f, "aim_preset %d\n", s.aimPreset);
    std::fprintf(f, "aim_mode %d\n", s.aimMode);
    std::fprintf(f, "aim_activation %d\n", s.aimActivation);
    std::fprintf(f, "aim_bone %d\n", s.aimBone);
    std::fprintf(f, "aim_crown_offset %.3f\n", static_cast<double>(s.aimCrownOffset));
    std::fprintf(f, "aim_fov_deg %.3f\n", static_cast<double>(s.aimFovDeg));
    std::fprintf(f, "aim_smooth_factor %.3f\n", static_cast<double>(s.aimSmoothFactor));
    std::fprintf(f, "aim_filter %.3f\n", static_cast<double>(s.aimFilter));
    std::fprintf(f, "aim_gain %.3f\n", static_cast<double>(s.aimGain));
    std::fprintf(f, "aim_head %.3f\n", static_cast<double>(s.aimHead));
    std::fprintf(f, "aim_range %d\n", s.aimMaxDistance);
    std::fprintf(f, "aim_vis_check %d\n", s.aimVisCheck ? 1 : 0);
    std::fprintf(f, "aim_skip_downed %d\n", s.aimSkipDowned ? 1 : 0);
    std::fprintf(f, "team_filter %d\n", s.teamFilter ? 1 : 0);
    std::fprintf(f, "skip_bots %d\n", s.skipBots ? 1 : 0);
    std::fprintf(f, "aim_hitscan %d\n", s.aimHitscan ? 1 : 0);
    std::fprintf(f, "aim_proj_speed %.1f\n", static_cast<double>(s.aimProjSpeed));
    std::fprintf(f, "aim_rcs %d\n", s.aimRcs ? 1 : 0);
    std::fprintf(f, "aim_rcs_strength %.3f\n", static_cast<double>(s.aimRcsStrength));
    std::fprintf(f, "no_recoil %d\n", s.noRecoil ? 1 : 0);
    std::fprintf(f, "no_recoil_strength %.3f\n", static_cast<double>(s.noRecoilStrength));
    std::fprintf(f, "show_fov %d\n", s.showFov ? 1 : 0);
    std::fprintf(f, "fov_color %.3f %.3f %.3f\n",
                 s.fovColor[0], s.fovColor[1], s.fovColor[2]);
    std::fprintf(f, "hide_vehicles %d\n", s.hideVehicles ? 1 : 0);
    std::fprintf(f, "show_radar %d\n", s.showRadar ? 1 : 0);
    std::fprintf(f, "radar_range %.3f\n", static_cast<double>(s.radarRange));
    std::fprintf(f, "radar_size %.3f\n", static_cast<double>(s.radarSize));
    std::fprintf(f, "radar_color %.3f %.3f %.3f\n",
                 s.radarColor[0], s.radarColor[1], s.radarColor[2]);
    std::fprintf(f, "show_snaplines %d\n", s.showSnaplines ? 1 : 0);
    std::fprintf(f, "snapline_color %.3f %.3f %.3f %.3f\n",
                 s.snaplineColor[0], s.snaplineColor[1],
                 s.snaplineColor[2], s.snaplineColor[3]);
    std::fprintf(f, "show_offscreen %d\n", s.showOffscreen ? 1 : 0);
    std::fprintf(f, "offscreen_color %.3f %.3f %.3f\n",
                 s.offscreenColor[0], s.offscreenColor[1], s.offscreenColor[2]);
    std::fprintf(f, "box_color %.3f %.3f %.3f\n", s.boxColor[0], s.boxColor[1], s.boxColor[2]);
    std::fprintf(f, "text_color %.3f %.3f %.3f\n", s.textColor[0], s.textColor[1], s.textColor[2]);
    std::fprintf(f, "vehicle_color %.3f %.3f %.3f\n",
                 s.vehicleColor[0], s.vehicleColor[1], s.vehicleColor[2]);

    // One token on purpose: the reader below is a token scanner, and a handle
    // with a space in it would split the line. Commas survive, and the list is
    // rebuilt from them on load.
    {
        char flat[sizeof(s.friendSpec)]{};
        size_t w = 0;
        for (size_t r = 0; s.friendSpec[r] && w + 1 < sizeof(flat); ++r)
            if (s.friendSpec[r] != ' ' && s.friendSpec[r] != '\t')
                flat[w++] = s.friendSpec[r];
        std::fprintf(f, "friend_list %s\n", flat[0] ? flat : "-");
    }
    std::fprintf(f, "friend_skip_aim %d\n", s.friendSkipAim ? 1 : 0);
    std::fprintf(f, "friend_color %.3f %.3f %.3f\n",
                 s.friendColor[0], s.friendColor[1], s.friendColor[2]);
    std::fprintf(f, "friend_key %d\n", s.friendKey);
    std::fprintf(f, "box_style %d\n", s.boxStyle);
    std::fprintf(f, "box_outline %d\n", s.boxOutline ? 1 : 0);
    std::fprintf(f, "box_accent %d\n", s.boxAccent ? 1 : 0);
    std::fprintf(f, "draw_health_bar %d\n", s.drawHealthBar ? 1 : 0);
    std::fprintf(f, "health_bar_pos %d\n", s.healthBarPos);
    std::fprintf(f, "draw_health_text %d\n", s.drawHealthText ? 1 : 0);
    std::fprintf(f, "draw_head_dot %d\n", s.drawHeadDot ? 1 : 0);
    std::fprintf(f, "head_color %.3f %.3f %.3f\n", s.headColor[0], s.headColor[1], s.headColor[2]);
    std::fprintf(f, "vis_color_split %d\n", s.visColorSplit ? 1 : 0);
    std::fprintf(f, "vis_color %.3f %.3f %.3f\n", s.visColor[0], s.visColor[1], s.visColor[2]);
    std::fprintf(f, "occ_color %.3f %.3f %.3f\n", s.occColor[0], s.occColor[1], s.occColor[2]);
    std::fprintf(f, "draw_enemy_laser %d\n", s.drawEnemyLaser ? 1 : 0);
    std::fprintf(f, "laser_length %.3f\n", static_cast<double>(s.laserLength));
    std::fprintf(f, "laser_color %.3f %.3f %.3f\n", s.laserColor[0], s.laserColor[1],
                 s.laserColor[2]);
    std::fprintf(f, "looking_at_you_alert %d\n", s.lookingAtYouAlert ? 1 : 0);
    std::fprintf(f, "looking_at_you_deg %.3f\n", static_cast<double>(s.lookingAtYouDeg));
    std::fprintf(f, "draw_badges %d\n", s.drawBadges ? 1 : 0);
    std::fprintf(f, "team_color_mode %d\n", s.teamColorMode ? 1 : 0);
    std::fprintf(f, "downed_color %.3f %.3f %.3f\n", s.downedColor[0], s.downedColor[1],
                 s.downedColor[2]);
    std::fprintf(f, "bot_color %.3f %.3f %.3f\n", s.botColor[0], s.botColor[1], s.botColor[2]);
    std::fprintf(f, "show_threat_hud %d\n", s.showThreatHud ? 1 : 0);
    std::fprintf(f, "threat_radius %.3f\n", static_cast<double>(s.threatRadius));
    std::fprintf(f, "radar_show_facing %d\n", s.radarShowFacing ? 1 : 0);
    std::fprintf(f, "radar_show_rings %d\n", s.radarShowRings ? 1 : 0);
    std::fprintf(f, "offscreen_show_dist %d\n", s.offscreenShowDist ? 1 : 0);
    std::fprintf(f, "dynamic_esp_fade %d\n", s.dynamicEspFade ? 1 : 0);
    std::fprintf(f, "skeleton_max_dist %d\n", s.skeletonMaxDist);
    std::fprintf(f, "detail_max_dist %d\n", s.detailMaxDist);
    std::fprintf(f, "fade_start_dist %.3f\n", static_cast<double>(s.fadeStartDist));

    // Menu & close-cheat hotkeys are session-only: always store defaults (INSERT / END)
    // so closing and reopening the cheat always resets both binds to default.
    std::fprintf(f, "menu_key %d\n", VK_INSERT);
    std::fprintf(f, "exit_key %d\n", VK_END);
    std::fprintf(f, "screenshot_key %d\n", s.screenshotKey);
    std::fprintf(f, "esp_toggle_key %d\n", s.espToggleKey);
    std::fprintf(f, "esp_hold_mode %d\n", s.espHoldMode ? 1 : 0);
    std::fprintf(f, "no_fall_damage %d\n", (FeatureAllowed(kFeatFastDrop) && s.noFallDamage) ? 1 : 0);
    std::fprintf(f, "fast_drop_armed %d\n", (FeatureAllowed(kFeatFastDrop) && s.fastDropArmed) ? 1 : 0);
    std::fprintf(f, "fast_drop_key %d\n", s.fastDropKey);
    std::fprintf(f, "fast_drop_speed %.3f\n", static_cast<double>(s.fastDropSpeedMult));
    std::fprintf(f, "fast_drop_canopy %d\n", s.fastDropCanopy ? 1 : 0);
    std::fprintf(f, "fast_drop_hold_mode %d\n", s.fastDropHoldMode ? 1 : 0);
    std::fprintf(f, "fast_drop_dive_assist %d\n", s.fastDropDiveAssist ? 1 : 0);
    std::fprintf(f, "fast_drop_pitch %.3f\n", static_cast<double>(s.fastDropPitchDeg));
    std::fprintf(f, "fast_drop_hold_w %d\n", s.fastDropHoldW ? 1 : 0);
    std::fprintf(f, "fast_speed_enabled %d\n", s.fastSpeedEnabled ? 1 : 0);
    std::fprintf(f, "fast_speed_hold_mode %d\n", s.fastSpeedHoldMode ? 1 : 0);
    std::fprintf(f, "fast_speed_mult %.3f\n", static_cast<double>(s.fastSpeedMult));
    std::fprintf(f, "fast_speed_no_fall %d\n", s.fastSpeedNoFall ? 1 : 0);
    std::fprintf(f, "fast_speed_key %d\n", s.fastSpeedKey);
    std::fprintf(f, "telekill %d\n", (aegis_guard::IsVipPlan() && s.telekillEnabled) ? 1 : 0);
    std::fprintf(f, "telekill_hold_mode %d\n", s.telekillHoldMode ? 1 : 0);
    std::fprintf(f, "telekill_key %d\n", s.telekillKey);
    std::fprintf(f, "telekill_use_aimbot %d\n", s.telekillUseAimbot ? 1 : 0);
    std::fprintf(f, "telekill_auto_shoot %d\n", s.telekillAutoShoot ? 1 : 0);
    std::fprintf(f, "telekill_return %d\n", s.telekillReturn ? 1 : 0);
    std::fprintf(f, "telekill_auto_chain %d\n", s.telekillAutoChain ? 1 : 0);
    std::fprintf(f, "telekill_predict %d\n", s.telekillPredict ? 1 : 0);
    std::fprintf(f, "telekill_mode %d\n", s.telekillMode);
    std::fprintf(f, "telekill_priority %d\n", s.telekillPriority);
    std::fprintf(f, "telekill_behind_dist %.2f\n", static_cast<double>(s.telekillBehindDist));
    std::fprintf(f, "telekill_height %.2f\n", static_cast<double>(s.telekillHeight));
    std::fprintf(f, "telekill_max_range %.1f\n", static_cast<double>(s.telekillMaxRange));
    std::fprintf(f, "skin_changer %d\n", (aegis_guard::IsVipPlan() && s.skinChanger) ? 1 : 0);
    std::fprintf(f, "skin_mode %d\n", s.skinMode);
    std::fprintf(f, "skin_scope %d\n", s.skinScope);
    // A blank name is written as a single dash: an empty value leaves the line
    // with no token, and the reader's next fscanf would take the following key
    // as this one's value.
    std::fprintf(f, "skin_source %s\n", s.skinSource[0] ? s.skinSource : "-");
    std::fprintf(f, "skin_target %s\n", s.skinTarget[0] ? s.skinTarget : "-");
    std::fprintf(f, "screenshot_include_menu %d\n", s.screenshotIncludeMenu ? 1 : 0);
    std::fprintf(f, "show_watermark %d\n", s.showWatermark ? 1 : 0);
    std::fprintf(f, "stream_proof %d\n", s.streamProof ? 1 : 0);
    std::fprintf(f, "low_end_mode %d\n", s.lowEndMode ? 1 : 0);
    std::fprintf(f, "camera_fov_override %d\n", s.cameraFovOverride ? 1 : 0);
    std::fprintf(f, "camera_fov_deg %.3f\n", static_cast<double>(s.cameraFovDeg));
    std::fprintf(f, "camera_fov_skip_ads %d\n", s.cameraFovSkipAds ? 1 : 0);
    std::fprintf(f, "silent_aim %d\n", s.silentAim ? 1 : 0);
    std::fprintf(f, "silent_key %d\n", s.silentAimKey);
    std::fprintf(f, "silent_toggle_key %d\n", s.silentToggleKey);
    std::fprintf(f, "silent_fov %.3f\n", static_cast<double>(s.silentAimFov));
    std::fprintf(f, "silent_bone %d\n", s.silentAimBone);
    std::fprintf(f, "silent_activation %d\n", s.silentAimActivation);
    std::fprintf(f, "silent_lmb_only %d\n", (s.silentAimActivation != 2) ? 1 : 0);
    std::fprintf(f, "silent_ray_hook %d\n", s.silentAimRayHook ? 1 : 0);
    std::fprintf(f, "silent_predict %d\n", s.silentAimPredict ? 1 : 0);
    std::fprintf(f, "silent_draw_fov %d\n", s.silentAimDrawFov ? 1 : 0);
    std::fprintf(f, "silent_hit_chance %d\n", s.silentAimHitChance);
    std::fprintf(f, "silent_max_dist %d\n", s.silentAimMaxDist);
    std::fprintf(f, "silent_min_dot %.3f\n", static_cast<double>(s.silentAimMinDot));
    std::fprintf(f, "silent_body_cone %d\n", s.silentAimBodyCone ? 1 : 0);
    std::fprintf(f, "silent_lock_stick %d\n", s.silentAimLockStick ? 1 : 0);
    std::fclose(f);
    return true;
}

void SaveConfig(const Settings& s)
{
    SaveConfigToPath(s, ConfigPath());
}

// Built-in configuration presets so new users launch straight into a tuned
// setup and can switch profiles with one click in SYSTEM -> Configs / Settings.
//   0 = Best Config (Recommended)
//   1 = Legit / Low-Profile
//   2 = Aggressive
//   3 = Performance (Low-End PC)
void ApplyConfigPreset(Settings& s, int preset, bool preserveBindsAndFriends = true)
{
    const int clampedPreset = (preset >= 0 && preset <= 3) ? preset : 0;
    const uint32_t keepLocalId = s.localPlayerId;
    char keepFriends[sizeof(s.friendSpec)]{};
    std::memcpy(keepFriends, s.friendSpec, sizeof(keepFriends));
    const int keepAimKey      = s.aimKey;
    const int keepAimTogKey   = s.aimToggleKey;
    const int keepSilKey      = s.silentAimKey;
    const int keepSilTogKey   = s.silentToggleKey;
    const int keepEspTogKey   = s.espToggleKey;
    const bool keepEspHold     = s.espHoldMode;
    const int keepDropKey      = s.fastDropKey;
    const bool keepDropHold    = s.fastDropHoldMode;
    const int keepSpeedKey     = s.fastSpeedKey;
    const bool keepSpeedHold   = s.fastSpeedHoldMode;
    const int keepTelekillKey  = s.telekillKey;
    const bool keepTelekillHold = s.telekillHoldMode;
    const int keepFriendKey   = s.friendKey;
    const int keepShotKey     = s.screenshotKey;
    const int keepMenuKey     = s.menuKey;
    const int keepExitKey     = s.exitKey;
    const bool keepStreamPrf  = s.streamProof;

    s = Settings{};
    s.localPlayerId = keepLocalId;
    s.activeConfigPreset = clampedPreset;

    if (clampedPreset == 1) {
        // Legit / Low-Profile
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = false;
        s.drawSkeleton = false;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = false;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = false;
        s.showThreatHud = false;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = false;
        s.airTags = true;
        s.fastDropMeter = false;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 2000;
        s.detailMaxDist = 3000;
        s.fadeStartDist = 1200.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 1;
        s.aimFovDeg = 4.5f;
        s.aimSmoothFactor = 6.0f;
        s.aimFilter = 0.80f;
        s.aimGain = 1.20f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 5.0f;
        s.silentAimBone = 1;
        s.silentAimHitChance = 75;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.88f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 1.8f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = false;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.25f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    } else if (clampedPreset == 2) {
        // Aggressive
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = true;
        s.drawSkeleton = true;
        s.skeletonThickness = 1.8f;
        s.drawHeadDot = true;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = true;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = true;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = true;
        s.showOffscreen = true;
        s.offscreenShowDist = true;
        s.showThreatHud = true;
        s.threatRadius = 600.0f;
        s.showRadar = true;
        s.radarShowFacing = true;
        s.radarShowRings = true;
        s.drawEnemyLaser = true;
        s.lookingAtYouAlert = true;
        s.airTags = true;
        s.fastDropMeter = true;
        s.dynamicEspFade = false;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = true;
        s.aimBone = 0;
        s.aimFovDeg = 12.0f;
        s.aimSmoothFactor = 1.8f;
        s.aimFilter = 0.55f;
        s.aimGain = 1.40f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = true;

        s.silentAim = true;
        s.silentAimFov = 15.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.80f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 4.0f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = true;
        s.fastSpeedMult = 2.00f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    } else if (clampedPreset == 3) {
        // Performance (Low-End PC)
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = false;
        s.boxAccent = false;
        s.drawSkeleton = false;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = false;
        s.visColorSplit = false;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = false;
        s.showThreatHud = true;
        s.threatRadius = 450.0f;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = false;
        s.airTags = true;
        s.fastDropMeter = false;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 1500;
        s.detailMaxDist = 2500;
        s.fadeStartDist = 1200.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 0;
        s.aimFovDeg = 6.0f;
        s.aimSmoothFactor = 3.5f;
        s.aimFilter = 0.75f;
        s.aimGain = 1.35f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 8.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.85f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 2.5f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.50f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = true;
    } else {
        // 0: Best Config (Recommended) — matches Settings{} defaults explicitly
        s.enabled = true;
        s.drawBox = true;
        s.boxStyle = 1;
        s.boxOutline = true;
        s.boxAccent = false;
        s.drawSkeleton = true;
        s.skeletonThickness = 1.6f;
        s.drawHeadDot = false;
        s.drawHealthBar = true;
        s.healthBarPos = 0;
        s.drawHealthText = false;
        s.drawNames = true;
        s.drawLabel = true;
        s.drawBadges = true;
        s.visColorSplit = true;
        s.teamFilter = true;
        s.drawVehicles = true;
        s.hideVehicles = false;
        s.showSnaplines = false;
        s.showOffscreen = true;
        s.offscreenShowDist = true;
        s.showThreatHud = true;
        s.threatRadius = 500.0f;
        s.showRadar = false;
        s.showHud = false;
        s.drawEnemyLaser = false;
        s.lookingAtYouAlert = true;
        s.lookingAtYouDeg = 12.0f;
        s.airTags = true;
        s.fastDropMeter = true;
        s.dynamicEspFade = true;
        s.skeletonMaxDist = 10000;
        s.detailMaxDist = 5000;
        s.fadeStartDist = 1500.0f;

        s.aimbot = true;
        s.aimPreset = 4;
        s.aimMode = 0;
        s.aimActivation = 0;
        s.aimAlsoLmb = false;
        s.aimBone = 0;
        s.aimCrownOffset = 1.35f;
        s.aimFovDeg = 6.0f;
        s.aimSmoothFactor = 3.5f;
        s.aimFilter = 0.75f;
        s.aimGain = 1.35f;
        s.aimSkipDowned = true;
        s.aimHitscan = true;
        s.showFov = false;

        s.silentAim = true;
        s.silentAimFov = 8.0f;
        s.silentAimBone = 0;
        s.silentAimHitChance = 100;
        s.silentAimLmbOnly = true;
        s.silentAimRayHook = true;
        s.silentAimPredict = true;
        s.silentAimBodyCone = true;
        s.silentAimLockStick = true;
        s.silentAimMinDot = 0.85f;

        s.fastDropArmed = true;
        s.fastDropSpeedMult = 2.5f;
        s.fastDropCanopy = true;
        s.fastDropHoldMode = false;
        s.noFallDamage = true;
        s.fastSpeedEnabled = false;
        s.fastSpeedMult = 1.50f;
        s.fastSpeedNoFall = true;
        s.showWatermark = true;
        s.lowEndMode = false;
    }

    if (preserveBindsAndFriends) {
        std::memcpy(s.friendSpec, keepFriends, sizeof(s.friendSpec));
        SetFriendSpec(s.friendSpec);
        s.aimKey          = keepAimKey;
        s.aimToggleKey    = keepAimTogKey;
        s.silentAimKey    = keepSilKey;
        s.silentToggleKey = keepSilTogKey;
        s.espToggleKey    = keepEspTogKey;
        s.espHoldMode     = keepEspHold;
        s.fastDropKey     = keepDropKey;
        s.fastDropHoldMode = keepDropHold;
        s.fastSpeedKey    = keepSpeedKey;
        s.fastSpeedHoldMode = keepSpeedHold;
        s.telekillKey     = keepTelekillKey;
        s.telekillHoldMode = keepTelekillHold;
        s.friendKey       = keepFriendKey;
        s.screenshotKey   = keepShotKey;
        s.menuKey         = keepMenuKey;
        s.exitKey         = keepExitKey;
        s.streamProof     = keepStreamPrf;
    } else {
        SetFriendSpec(s.friendSpec);
    }

    s.silentAimLmbOnly = (s.silentAimActivation != 2);
    if (!FeatureAllowed(kFeatFastDrop)) {
        s.fastDropArmed = false;
        s.fastDropMeter = false;
    }
    if (!FeatureAllowed(kFeatTelekill))
        s.telekillEnabled = false;
    if (!FeatureAllowed(kFeatSkinChanger))
        s.skinChanger = false;
}

bool LoadConfigFromPath(Settings& s, const std::string& path, bool createDefaultIfMissing)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "r") != 0 || !f) {
        if (createDefaultIfMissing) {
            // First run: apply Best Config automatically and persist rosesp.ini.
            ApplyConfigPreset(s, 0, false);
            SaveConfigToPath(s, path);
        }
        return false;
    }
    const uint32_t keepLocalId = s.localPlayerId;
    s = Settings{};
    s.localPlayerId = keepLocalId;
    bool sawConfigPreset = false;
    bool sawEnableEsp = false;
    bool sawEnableAimbot = false;
    bool sawSilentAim = false;
    bool sawAimToggleKey = false;
    bool sawSilentActivation = false;
    char key[64]{};
    while (std::fscanf(f, "%63s", key) == 1) {
        // Parsed before the main chain and out of it on purpose: MSVC stops at
        // ~128 nested blocks (C1061) and every `else if` in that chain counts as
        // one. Two sibling statements add nothing to the depth; two more `else
        // if` entries were enough to break the build.
        if (std::strcmp(key, "config_preset") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.activeConfigPreset = (std::max)(0, (std::min)(4, v));
                sawConfigPreset = true;
            }
            continue;
        }
        if (std::strcmp(key, "no_recoil") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.noRecoil = v != 0;
            continue;
        }
        if (std::strcmp(key, "no_recoil_strength") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.noRecoilStrength = (std::max)(0.0f, (std::min)(2.5f, static_cast<float>(v)));
            continue;
        }
        if (std::strncmp(key, "skin_", 5) == 0) {
            if (std::strcmp(key, "skin_changer") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.skinChanger = (v != 0) && aegis_guard::IsVipPlan();
            } else if (std::strcmp(key, "skin_mode") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.skinMode = (std::max)(0, (std::min)(1, v));
            } else if (std::strcmp(key, "skin_scope") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.skinScope = (std::max)(0, (std::min)(2, v));
            } else if (std::strcmp(key, "skin_source") == 0 ||
                       std::strcmp(key, "skin_target") == 0) {
                char name[64]{};
                if (std::fscanf(f, "%63s", name) == 1) {
                    if (std::strcmp(name, "-") == 0)
                        name[0] = '\0';
                    char* dst = (key[5] == 's') ? s.skinSource : s.skinTarget;
                    std::memcpy(dst, name, sizeof(s.skinSource));
                    dst[sizeof(s.skinSource) - 1] = '\0';
                }
            } else {
                char rest[256]{};
                std::fgets(rest, sizeof(rest), f);
            }
            continue;
        }
        if (std::strncmp(key, "telekill", 8) == 0) {
            if (std::strcmp(key, "telekill") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.telekillEnabled = (v != 0) && aegis_guard::IsVipPlan();
            } else if (std::strcmp(key, "telekill_hold_mode") == 0) {
                int v = 1;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillHoldMode = v != 0;
            } else if (std::strcmp(key, "telekill_key") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1 && v >= 0 && v < 256) s.telekillKey = v;
            } else if (std::strcmp(key, "telekill_use_aimbot") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillUseAimbot = v != 0;
            } else if (std::strcmp(key, "telekill_auto_shoot") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillAutoShoot = v != 0;
            } else if (std::strcmp(key, "telekill_return") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillReturn = v != 0;
            } else if (std::strcmp(key, "telekill_auto_chain") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillAutoChain = v != 0;
            } else if (std::strcmp(key, "telekill_predict") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1) s.telekillPredict = v != 0;
            } else if (std::strcmp(key, "telekill_mode") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.telekillMode = (std::max)(0, (std::min)(2, v));
            } else if (std::strcmp(key, "telekill_priority") == 0) {
                int v = 0;
                if (std::fscanf(f, "%d", &v) == 1)
                    s.telekillPriority = (std::max)(0, (std::min)(2, v));
            } else if (std::strcmp(key, "telekill_behind_dist") == 0) {
                double v = 0;
                if (std::fscanf(f, "%lf", &v) == 1)
                    s.telekillBehindDist = (std::max)(10.0f, (std::min)(60.0f, static_cast<float>(v)));
            } else if (std::strcmp(key, "telekill_height") == 0) {
                double v = 0;
                if (std::fscanf(f, "%lf", &v) == 1)
                    s.telekillHeight = (std::max)(-5.0f, (std::min)(35.0f, static_cast<float>(v)));
            } else if (std::strcmp(key, "telekill_max_range") == 0) {
                double v = 0;
                if (std::fscanf(f, "%lf", &v) == 1)
                    s.telekillMaxRange = (std::max)(0.0f, (std::min)(10000.0f, static_cast<float>(v)));
            } else {
                char rest[256]{};
                std::fgets(rest, sizeof(rest), f);
            }
            continue;
        }
        if (std::strcmp(key, "esp_toggle_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.espToggleKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "esp_hold_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.espHoldMode = v != 0;
            continue;
        }
        if (std::strcmp(key, "silent_activation") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.silentAimActivation = (std::max)(0, (std::min)(2, v));
                s.silentAimLmbOnly = (s.silentAimActivation != 2);
                sawSilentActivation = true;
            }
            continue;
        }
        if (std::strcmp(key, "no_fall_damage") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.noFallDamage = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_armed") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropArmed = (v != 0) && FeatureAllowed(kFeatFastDrop);
            continue;
        }
        if (std::strcmp(key, "fast_drop_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_speed") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastDropSpeedMult = (std::max)(1.0f, (std::min)(6.0f, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_canopy") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropCanopy = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_hold_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropHoldMode = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_dive_assist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropDiveAssist = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_drop_pitch") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastDropPitchDeg = (std::max)(20.0f, (std::min)(85.0f, v));
            continue;
        }
        if (std::strcmp(key, "fast_drop_hold_w") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastDropHoldW = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_enabled") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedEnabled = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_hold_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedHoldMode = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_mult") == 0) {
            float v = 1.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.fastSpeedMult = (std::max)(0.25f, (std::min)(5.00f, v));
            continue;
        }
        if (std::strcmp(key, "fast_speed_no_fall") == 0) {
            int v = 1;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedNoFall = v != 0;
            continue;
        }
        if (std::strcmp(key, "fast_speed_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.fastSpeedKey = (std::max)(0, (std::min)(255, v));
            continue;
        }
        if (std::strcmp(key, "show_watermark") == 0) {
            int v = 1;
            if (std::fscanf(f, "%d", &v) == 1)
                s.showWatermark = v != 0;
            continue;
        }

        if (std::strcmp(key, "enable_esp") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.enabled = v != 0;
                sawEnableEsp = true;
            }
        }
        else if (std::strcmp(key, "enable_aimbot") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.aimbot = v != 0;
                sawEnableAimbot = true;
            }
        }
        else if (std::strcmp(key, "draw_box") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawBox = v != 0;
        }
        else if (std::strcmp(key, "draw_skeleton") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawSkeleton = v != 0;
        }
        else if (std::strcmp(key, "skeleton_thickness") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.skeletonThickness = (std::max)(1.0f, (std::min)(5.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "skeleton_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.skeletonColor[0], &s.skeletonColor[1],
                        &s.skeletonColor[2]);
        }
        else if (std::strcmp(key, "draw_names") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawNames = v != 0;
        }
        else if (std::strcmp(key, "draw_label") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawLabel = v != 0;
        }
        else if (std::strcmp(key, "air_tags") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.airTags = v != 0;
        }
        else if (std::strcmp(key, "fast_drop_meter") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.fastDropMeter = (v != 0) && FeatureAllowed(kFeatFastDrop);
        }
        else if (std::strcmp(key, "air_min_fall") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.airMinFall = (std::max)(0.0f, (std::min)(80.0f, v));
        }
        else if (std::strcmp(key, "air_smooth") == 0) {
            float v = 0.0f;
            if (std::fscanf(f, "%f", &v) == 1) s.airSmooth = (std::max)(0.0f, (std::min)(0.90f, v));
        }
        else if (std::strcmp(key, "draw_self") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawSelf = v != 0;
        }
        else if (std::strcmp(key, "draw_vehicles") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawVehicles = v != 0;
        }
        else if (std::strcmp(key, "players_only") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "show_hud") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showHud = v != 0;
        }
        else if (std::strcmp(key, "box_height") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.boxHeight = static_cast<float>(v);
        }
        else if (std::strcmp(key, "box_offset") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.boxOffset = static_cast<float>(v);
        }
        else if (std::strcmp(key, "crouch_scale") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.crouchScale = (std::max)(0.50f, (std::min)(1.00f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "max_distance") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.maxDistance = (std::max)(0, (std::min)(20000, v));
        }
        else if (std::strcmp(key, "aim_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimKey = (std::max)(0, (std::min)(255, v));
        }
        else if (std::strcmp(key, "aim_toggle_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.aimToggleKey = (std::max)(0, (std::min)(255, v));
                sawAimToggleKey = true;
            }
        }
        else if (std::strcmp(key, "aim_also_lmb") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimAlsoLmb = v != 0;
        }
        else if (std::strcmp(key, "aimbot") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.aimbot = v != 0;
                sawEnableAimbot = true;
            }
        }
        else if (std::strcmp(key, "aim_preset") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimPreset = (std::max)(0, (std::min)(4, v));
        }
        else if (std::strcmp(key, "aim_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimMode = (v == 1) ? 1 : 0;
        }
        else if (std::strcmp(key, "aim_activation") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimActivation = (v == 1) ? 1 : 0;
        }
        else if (std::strcmp(key, "aim_bone") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimBone = (std::max)(0, (std::min)(4, v));
        }
        else if (std::strcmp(key, "aim_crown_offset") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimCrownOffset = (std::max)(0.5f, (std::min)(3.5f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_fov_deg") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimFovDeg = (std::max)(1.0f, (std::min)(45.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_smooth_factor") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimSmoothFactor = (std::max)(1.0f, (std::min)(30.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_filter") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimFilter = (std::max)(0.0f, (std::min)(0.95f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_vis_check") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimVisCheck = v != 0;
        }
        else if (std::strcmp(key, "aim_skip_downed") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimSkipDowned = v != 0;
        }
        else if (std::strcmp(key, "team_filter") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.teamFilter = v != 0;
        }
        else if (std::strcmp(key, "skip_bots") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.skipBots = v != 0;
        }
        else if (std::strcmp(key, "aim_hitscan") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimHitscan = v != 0;
        }
        else if (std::strcmp(key, "aim_proj_speed") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimProjSpeed = (std::max)(1000.0f, (std::min)(25000.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_rcs") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.aimRcs = v != 0;
        }
        else if (std::strcmp(key, "aim_rcs_strength") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.aimRcsStrength = (std::max)(0.0f, (std::min)(1.5f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "aim_fov") == 0) { double v = 0; std::fscanf(f, "%lf", &v); }
        else if (std::strcmp(key, "aim_smooth") == 0) { double v = 0; std::fscanf(f, "%lf", &v); }
        else if (std::strcmp(key, "aim_gain") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.aimGain = static_cast<float>(v);
        }
        else if (std::strcmp(key, "aim_head") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.aimHead = static_cast<float>(v);
        }
        else if (std::strcmp(key, "aim_range") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.aimMaxDistance = (std::max)(0, (std::min)(20000, v));
        }
        else if (std::strcmp(key, "aim_lead") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.aimLead = static_cast<float>(v);
        }
        else if (std::strcmp(key, "triggerbot") == 0 || std::strcmp(key, "trigger_key") == 0 ||
                 std::strcmp(key, "trigger_mode") == 0 || std::strcmp(key, "trigger_delay") == 0 ||
                 std::strcmp(key, "trigger_hold_ms") == 0 ||
                 std::strcmp(key, "silent_mode") == 0) {
            int v = 0; std::fscanf(f, "%d", &v);
        }
        else if (std::strcmp(key, "trigger_radius") == 0) {
            double v = 0; std::fscanf(f, "%lf", &v);
        }
        else if (std::strcmp(key, "silent_aim") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) {
                s.silentAim = v != 0;
                sawSilentAim = true;
            }
        }
        else if (std::strcmp(key, "silent_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimKey = (std::max)(0, (std::min)(255, v));
        }
        else if (std::strcmp(key, "silent_toggle_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.silentToggleKey = (std::max)(0, (std::min)(255, v));
        }
        else if (std::strcmp(key, "silent_fov") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.silentAimFov = (std::max)(1.0f, (std::min)(45.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "silent_bone") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimBone = (std::max)(0, (std::min)(4, v));
        }
        else if (std::strcmp(key, "silent_lmb_only") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimLmbOnly = v != 0;
        }
        else if (std::strcmp(key, "silent_ray_hook") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimRayHook = v != 0;
        }
        else if (std::strcmp(key, "silent_predict") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimPredict = v != 0;
        }
        else if (std::strcmp(key, "silent_draw_fov") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimDrawFov = v != 0;
        }
        else if (std::strcmp(key, "silent_hit_chance") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.silentAimHitChance = (std::max)(10, (std::min)(100, v));
        }
        else if (std::strcmp(key, "silent_max_dist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.silentAimMaxDist = (std::max)(0, (std::min)(20000, v));
        }
        else if (std::strcmp(key, "silent_min_dot") == 0) {
            float v = 0.85f;
            if (std::fscanf(f, "%f", &v) == 1)
                s.silentAimMinDot = (std::max)(0.20f, (std::min)(0.995f, v));
        }
        else if (std::strcmp(key, "silent_body_cone") == 0) {
            int v = 1;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimBodyCone = v != 0;
        }
        else if (std::strcmp(key, "silent_lock_stick") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.silentAimLockStick = v != 0;
        }
        else if (std::strcmp(key, "silent_hold") == 0 || std::strcmp(key, "silent_return") == 0) {
            int v = 0;
            std::fscanf(f, "%d", &v);
        }
        else if (std::strcmp(key, "show_fov") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showFov = v != 0;
        }
        else if (std::strcmp(key, "fov_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.fovColor[0], &s.fovColor[1], &s.fovColor[2]);
        }
        else if (std::strcmp(key, "hide_vehicles") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.hideVehicles = v != 0;
        }
        else if (std::strcmp(key, "show_radar") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showRadar = v != 0;
        }
        else if (std::strcmp(key, "radar_range") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.radarRange = static_cast<float>(v);
        }
        else if (std::strcmp(key, "radar_size") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1) s.radarSize = static_cast<float>(v);
        }
        else if (std::strcmp(key, "radar_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.radarColor[0], &s.radarColor[1], &s.radarColor[2]);
        }
        else if (std::strcmp(key, "show_snaplines") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showSnaplines = v != 0;
        }
        else if (std::strcmp(key, "snapline_color") == 0) {
            std::fscanf(f, "%f %f %f %f", &s.snaplineColor[0], &s.snaplineColor[1],
                        &s.snaplineColor[2], &s.snaplineColor[3]);
        }
        else if (std::strcmp(key, "show_offscreen") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showOffscreen = v != 0;
        }
        else if (std::strcmp(key, "offscreen_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.offscreenColor[0], &s.offscreenColor[1],
                        &s.offscreenColor[2]);
        }
        else if (std::strcmp(key, "box_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.boxColor[0], &s.boxColor[1], &s.boxColor[2]);
        }
        else if (std::strcmp(key, "text_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.textColor[0], &s.textColor[1], &s.textColor[2]);
        }
        else if (std::strcmp(key, "vehicle_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.vehicleColor[0], &s.vehicleColor[1], &s.vehicleColor[2]);
        }
        else if (std::strcmp(key, "friend_list") == 0) {
            char v[sizeof(s.friendSpec)]{};
            if (std::fscanf(f, "%255s", v) == 1) {
                if (std::strcmp(v, "-") == 0 || std::strcmp(v, "friend_skip_aim") == 0)
                    s.friendSpec[0] = '\0';
                else
                    std::snprintf(s.friendSpec, sizeof(s.friendSpec), "%s", v);
                SetFriendSpec(s.friendSpec);
            }
        }
        else if (std::strcmp(key, "friend_skip_aim") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.friendSkipAim = v != 0;
        }
        else if (std::strcmp(key, "friend_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.friendColor[0], &s.friendColor[1], &s.friendColor[2]);
        }
        else if (std::strcmp(key, "friend_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.friendKey = v;
        }
        else if (std::strcmp(key, "box_style") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.boxStyle = (std::max)(0, (std::min)(2, v));
        }
        else if (std::strcmp(key, "box_outline") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.boxOutline = v != 0;
        }
        else if (std::strcmp(key, "box_accent") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.boxAccent = v != 0;
        }
        else if (std::strcmp(key, "draw_health_bar") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawHealthBar = v != 0;
        }
        else if (std::strcmp(key, "health_bar_pos") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.healthBarPos = (v == 1) ? 1 : 0;
        }
        else if (std::strcmp(key, "draw_health_text") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawHealthText = v != 0;
        }
        else if (std::strcmp(key, "draw_head_dot") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawHeadDot = v != 0;
        }
        else if (std::strcmp(key, "head_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.headColor[0], &s.headColor[1], &s.headColor[2]);
        }
        else if (std::strcmp(key, "vis_color_split") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.visColorSplit = v != 0;
        }
        else if (std::strcmp(key, "vis_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.visColor[0], &s.visColor[1], &s.visColor[2]);
        }
        else if (std::strcmp(key, "occ_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.occColor[0], &s.occColor[1], &s.occColor[2]);
        }
        else if (std::strcmp(key, "draw_enemy_laser") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawEnemyLaser = v != 0;
        }
        else if (std::strcmp(key, "laser_length") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.laserLength = (std::max)(10.0f, (std::min)(120.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "laser_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.laserColor[0], &s.laserColor[1], &s.laserColor[2]);
        }
        else if (std::strcmp(key, "looking_at_you_alert") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.lookingAtYouAlert = v != 0;
        }
        else if (std::strcmp(key, "looking_at_you_deg") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.lookingAtYouDeg = (std::max)(3.0f, (std::min)(30.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "draw_badges") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.drawBadges = v != 0;
        }
        else if (std::strcmp(key, "team_color_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.teamColorMode = v != 0;
        }
        else if (std::strcmp(key, "downed_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.downedColor[0], &s.downedColor[1], &s.downedColor[2]);
        }
        else if (std::strcmp(key, "bot_color") == 0) {
            std::fscanf(f, "%f %f %f", &s.botColor[0], &s.botColor[1], &s.botColor[2]);
        }
        else if (std::strcmp(key, "show_threat_hud") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.showThreatHud = v != 0;
        }
        else if (std::strcmp(key, "threat_radius") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.threatRadius = (std::max)(100.0f, (std::min)(2000.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "show_target_lock") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "radar_show_facing") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.radarShowFacing = v != 0;
        }
        else if (std::strcmp(key, "radar_show_rings") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.radarShowRings = v != 0;
        }
        else if (std::strcmp(key, "offscreen_show_dist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.offscreenShowDist = v != 0;
        }
        else if (std::strcmp(key, "dynamic_esp_fade") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.dynamicEspFade = v != 0;
        }
        else if (std::strcmp(key, "skeleton_max_dist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.skeletonMaxDist = (std::max)(100, (std::min)(10000, v));
        }
        else if (std::strcmp(key, "detail_max_dist") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1)
                s.detailMaxDist = (std::max)(100, (std::min)(10000, v));
        }
        else if (std::strcmp(key, "fade_start_dist") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.fadeStartDist = (std::max)(50.0f, (std::min)(8000.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "menu_key") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "exit_key") == 0) { int v = 0; std::fscanf(f, "%d", &v); }
        else if (std::strcmp(key, "screenshot_key") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.screenshotKey = v;
        }
        else if (std::strcmp(key, "screenshot_include_menu") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.screenshotIncludeMenu = v != 0;
        }
        else if (std::strcmp(key, "stream_proof") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.streamProof = v != 0;
        }
        else if (std::strcmp(key, "low_end_mode") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.lowEndMode = v != 0;
        }
        else if (std::strcmp(key, "camera_fov_override") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.cameraFovOverride = v != 0;
        }
        else if (std::strcmp(key, "camera_fov_deg") == 0) {
            double v = 0;
            if (std::fscanf(f, "%lf", &v) == 1)
                s.cameraFovDeg = (std::max)(40.0f, (std::min)(110.0f, static_cast<float>(v)));
        }
        else if (std::strcmp(key, "camera_fov_skip_ads") == 0) {
            int v = 0;
            if (std::fscanf(f, "%d", &v) == 1) s.cameraFovSkipAds = v != 0;
        }
        else { char rest[256]{}; std::fgets(rest, sizeof(rest), f); }
    }
    std::fclose(f);

    // Always default menu toggle and close-cheat hotkeys to INSERT / END on load.
    s.menuKey = VK_INSERT;
    s.exitKey = VK_END;

    // Free F8 if migrating from an older config that had friend_key on F8
    // before aim_toggle_key existed.
    if (!sawAimToggleKey && s.friendKey == s.aimToggleKey)
        s.friendKey = 0;

    // Migrate legacy Best Config 300m skeleton cutoff to full 1000m range so
    // long-distance skeletons are immediately visible without manual slider edits.
    if (s.activeConfigPreset == 0 && s.skeletonMaxDist == 3000)
        s.skeletonMaxDist = 10000;
    if (!sawConfigPreset)
        s.activeConfigPreset = 4; // legacy/manual file without preset tag -> Custom
    if (!sawEnableEsp)
        s.enabled = true;
    if (!sawEnableAimbot)
        s.aimbot = true;
    if (!sawSilentAim)
        s.silentAim = true;
    if (!sawSilentActivation)
        s.silentAimActivation = s.silentAimLmbOnly ? 0 : 2;
    s.silentAimLmbOnly = (s.silentAimActivation != 2);
    if (!FeatureAllowed(kFeatFastDrop)) {
        s.fastDropArmed = false;
        s.fastDropMeter = false;
    }
    if (!FeatureAllowed(kFeatTelekill))
        s.telekillEnabled = false;
    if (!FeatureAllowed(kFeatSkinChanger))
        s.skinChanger = false;
    return true;
}

void LoadConfig(Settings& s)
{
    LoadConfigFromPath(s, ConfigPath(), true);
}
