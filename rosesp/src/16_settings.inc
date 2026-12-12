// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct Settings {
    // Out-of-the-box defaults match Preset 0 ("Best Config") so any fresh run
    // starts immediately in a tuned, ready-to-play configuration.
    bool enabled = true;           // master ESP toggle (ON by default; toggleable via Menu or F1)
    bool showAll = true;           // internal filter: players + vehicles only
    bool showHud = false;
    bool drawSelf = false;     // your own box; off unless asked for
    bool drawBox = true;
    bool drawSkeleton = true;
    float skeletonThickness = 1.6f;
    float skeletonColor[4] = { 1.00f, 0.92f, 0.25f, 1.00f };
    bool drawNames = true;
    bool drawLabel = true;
    bool drawVehicles = true;  // vehicles are named, not mistaken for players
    // The capsule in the descriptor sets the height per archetype, so these are
    // only the fallback for a model whose descriptor could not be read, plus a
    // trim for the cases where the capsule and the visible mesh disagree.
    float boxOffset = 0.0f;    // trim in world units; negative walks the box down
    float boxHeight = 20.0f;   // fallback only, used when no capsule is present
    float crouchScale = 0.78f; // visual height scale for crouched 14u capsule
    int maxDistance = 10000;   // world units (0 = unlimited, else max draw distance)

    // Airborne display. Both of these are read-only on purpose: the descent
    // number comes from UpdateAirTracking, which measures the position stream,
    // because this engine exposes no writable descent, gravity or move-speed
    // field at any offset that has been proven (OFFSETS.txt section 3 records
    // +0x1C rubber-banding and +0x28 as a constant, both tested).
    bool  airTags = true;        // phase + measured descent on every jumper
    bool  fastDropMeter = true;  // your own descent, drawn over the HUD
    // Fast Drop (Character physics hook + optional dive input assist).
    // Hooks the NeoX collision.character .data PyMethodDef / PyGetSetDef slots
    // to scale fallSpeed, gravity, verticalVelocity, and walkDirection.y while
    // airborne, with automatic ground/disarm restoration.
    bool  fastDropArmed = true;
    int   fastDropKey = VK_F7;        // F7 toggles (or holds) Fast Drop in game
    float fastDropSpeedMult = 2.5f;   // descent speed multiplier (1.0x .. 6.0x)
    bool  fastDropCanopy = true;      // also accelerate under parachute canopy
    bool  fastDropHoldMode = false;   // false = toggle key, true = hold key
    bool  fastDropDiveAssist = false; // optional SendInput mouse-down + W assist
    float fastDropPitchDeg = 75.0f;   // dive angle below horizon (assist mode)
    bool  fastDropHoldW = true;       // hold forward W (assist mode)

    // Fast Speed: independent horizontal movement multiplier (scales Character
    // walkDirection X/Z uniformly; supports both slow-down <1.0x and boost >1.0x).
    bool  fastSpeedEnabled = false;
    bool  fastSpeedHoldMode = false;  // false = toggle key, true = hold key
    float fastSpeedMult = 1.50f;      // horizontal speed multiplier (0.25x .. 5.00x)
    bool  fastSpeedNoFall = true;     // clamp downward fall speed while fast speed is active
    int   fastSpeedKey = VK_F10;      // F10 toggles (or holds) Fast Speed in game

    // Telekill (VIP Plan only — reused from Solis Character::syncTransform controller).
    bool  telekillEnabled = false;
    bool  telekillHoldMode = true;    // true = hold key, false = toggle key
    int   telekillKey = 'T';          // key to teleport to enemy
    bool  telekillUseAimbot = false;  // teleport to active aimbot target
    bool  telekillAutoShoot = true;   // auto-turn 360 + auto-fire while on target
    bool  telekillReturn = false;     // return to saved origin on key release
    bool  telekillAutoChain = true;   // automatically chain to next enemy on kill
    bool  telekillPredict = true;     // lead moving target horizontal velocity
    int   telekillMode = 0;           // 0 = Behind, 1 = Above, 2 = Orbit
    int   telekillPriority = 0;       // 0 = Closest, 1 = Crosshair, 2 = Lowest HP
    float telekillBehindDist = 22.0f; // offset distance in world units
    float telekillHeight = 4.0f;      // vertical offset in world units
    float telekillMaxRange = 3000.0f; // world units (0 = unlimited)
    // Landing watch. The damage itself is applied by the game's landing handler
    // and this client owns no field that suppresses it, so this arms
    // measurement, not immunity - see UpdateLandingWatch().
    bool  noFallDamage = true;
    float airMinFall = 0.0f;     // m/s; below this a jumper is not shown as falling
    float airSmooth = 0.55f;     // 0 = raw per-frame, 0.9 = almost static

    // Aimbot: bone-bound live targeting with scope-scaled FOV cone, target lock,
    // low-pass delta filtering, velocity prediction, frame-rate-independent
    // smoothing, hold/toggle activation, visibility/downed/team filtering.
    bool aimbot = true;
    int aimPreset = 4;             // 0 = Smooth, 1 = Legit, 2 = Snap, 3 = Blatant, 4 = Custom
    int aimKey = VK_SHIFT;         // Shift key by default; 0 means always on (or LMB-only if aimAlsoLmb is set)
    int aimToggleKey = VK_F8;      // F8 toggles Enable Aimbot master switch
    bool aimAlsoLmb = false;       // also engage aimbot while holding left mouse button (OFF by default)
    int aimMode = 0;               // 0 = mouse (SendInput), 1 = memory (auto-fallback)
    int aimActivation = 0;         // 0 = hold, 1 = toggle
    int aimBone = 0;               // 0 = crown, 1 = head, 2 = neck, 3 = chest, 4 = pelvis
    float aimCrownOffset = 1.35f;  // upward offset from biped head joint to skull center/crown (world units)
    float aimFovDeg = 6.0f;        // base hipfire angular FOV cone in degrees
    float aimSmoothFactor = 3.5f;  // 1.0 = instant, higher = slower (dt-normalized)
    float aimFilter = 0.75f;       // low-pass keep weight (0.75 -> prev*0.75 + new*0.25 at 60Hz)
    float aimGain = 1.35f;         // mouse counts per projected pixel
    float aimHead = 0.88f;         // fallback height fraction when rig unstreamed
    int aimMaxDistance = 10000;     // world units (0 = unlimited)
    bool aimVisCheck = false;      // optional rig render-frame freshness check
    bool aimSkipDowned = true;     // reject dead / downed / knocked targets
    bool teamFilter = true;        // exclude squadmates from ESP, radar, and targeting
    bool skipBots = false;         // optional bot exclusion alongside teammate/spectator filter
    bool aimHitscan = true;        // lock directly onto target bone (disable velocity lead)
    float aimProjSpeed = 8000.0f;  // world units/sec (~800 m/s rifle round)
    bool aimRcs = false;           // subtract live camera recoil/punch angle
    float aimRcsStrength = 1.0f;   // recoil compensation multiplier
    // Standalone recoil compensation. Independent of the aimbot: it runs on
    // the fire button alone, needs no target, and stands down on frames the
    // aimbot or telekill is steering. Strength is the counts-per-degree scale
    // (1.0 = the projection's own 1:1 conversion).
    bool  noRecoil = false;
    float noRecoilStrength = 1.0f;
    // Skin changer (VIP Plan only). Repaints an archetype descriptor locally:
    // 0 rewrites the model name inside the descriptor (shared by every instance,
    // so a ground weapon keeps the skin after pickup), 1 points a single body at
    // another descriptor. Names are picked from the live palette, so a value that
    // survives a restart still resolves to nothing until the game streams it.
    bool  skinChanger = false;
    int   skinMode = 0;            // 0 = name rewrite, 1 = pointer swap
    int   skinScope = 0;           // 0 = characters, 1 = props & vehicles, 2 = all
    char  skinSource[64] = "";     // archetype model name being replaced
    char  skinTarget[64] = "";     // model name to draw instead
    bool showFov = false;          // draw projected FOV cone circle (OFF by default)
    float fovColor[4] = { 1.00f, 0.35f, 0.35f, 0.85f };
    float aimLead = 0.00f;         // legacy config field (superseded by aimProjSpeed)

    // Vehicles are drawn as named boxes on their own switch. Hiding them is a
    // separate, harder switch: it drops them before anything is drawn at all,
    // including the model-name label, so a parked bike cannot leave a name
    // floating over nothing.
    bool hideVehicles = false;
    // Radar. A top-down picture of the same entity list the boxes come from,
    // rotated so the camera's forward points up. Every dot is a position that
    // was read this frame, so the radar and the boxes cannot disagree.
    bool showRadar = false;
    float radarRange = 600.0f;   // world units, 60 m
    float radarSize = 190.0f;    // diameter in pixels
    float radarColor[4] = { 0.20f, 0.85f, 0.45f, 1.00f };
    // Snaplines: one line from the bottom edge of the screen to the foot of each
    // box. At range the box is a few pixels and the label is unreadable, but the
    // angle of the line still says exactly where to turn.
    bool showSnaplines = false;
    float snaplineColor[4] = { 0.20f, 0.85f, 0.45f, 0.55f };
    // Off-screen arrows. An enemy outside the view is otherwise only a dot on
    // the radar; the arrow puts him on the edge of the screen, in the direction
    // the projection already computed.
    bool showOffscreen = true;
    float offscreenColor[4] = { 1.00f, 0.45f, 0.20f, 0.95f };
    float boxColor[4] = { 0.10f, 0.90f, 0.40f, 1.00f };
    float textColor[4] = { 0.95f, 0.95f, 0.95f, 1.00f };
    float localColor[4] = { 0.30f, 0.65f, 1.00f, 1.00f };
    float vehicleColor[4] = { 0.85f, 0.75f, 0.20f, 1.00f };
    uint32_t localPlayerId = 0;

    // Friend marking. There is no team field in this client - six hunts and a
    // string sweep found nothing keyed by team - so the account handle is the
    // only per-player identity it gives up that is stable for a whole match.
    // The list is comma separated and matched case-insensitively.
    char friendSpec[256] = "";
    bool friendSkipAim = true;   // keep the aim off a marked handle
    float friendColor[4] = { 0.35f, 0.72f, 1.00f, 1.00f };
    int friendKey = 0;           // unbound by default so F8 is dedicated to Aimbot toggle

    // Enhanced ESP visuals (Best Config tuned defaults).
    int   boxStyle = 1;                  // 0 = full, 1 = corner, 2 = 3d oriented
    bool  boxOutline = true;             // dark outline around box edges
    bool  boxAccent = false;             // non-occluding inner accent brackets
    bool  drawHealthBar = true;          // live HP bar from entity Python __dict__
    int   healthBarPos = 0;              // 0 = left side, 1 = bottom
    bool  drawHealthText = false;        // numeric HP readout when damaged
    bool  drawHeadDot = false;           // distance-scaled head circle & dot
    float headColor[4] = { 1.00f, 0.30f, 0.35f, 1.00f };
    bool  visColorSplit = true;          // visible vs occluded rig color split
    float visColor[4] = { 0.20f, 0.95f, 0.45f, 1.00f };
    float occColor[4] = { 0.95f, 0.34f, 0.25f, 1.00f };
    bool  drawEnemyLaser = false;        // enemy weapon muzzle / view ray
    float laserLength = 35.0f;           // world units (3.5m default)
    float laserColor[4] = { 1.00f, 0.38f, 0.25f, 1.00f };
    bool  lookingAtYouAlert = true;      // alert when enemy aims within cone of camera
    float lookingAtYouDeg = 12.0f;       // half-angle cone in degrees
    bool  drawBadges = true;             // DOWN / BOT / T# / PARA / VEH / AIMING badges
    bool  teamColorMode = false;         // deterministic per-squad color from teamId
    float downedColor[4] = { 0.65f, 0.65f, 0.75f, 1.00f };
    float botColor[4] = { 0.95f, 0.74f, 0.25f, 1.00f };
    bool  showThreatHud = true;          // top-center proximity & aiming alert banner
    float threatRadius = 500.0f;         // world units (50m default)
    bool  radarShowFacing = true;        // enemy facing chevron on radar
    bool  radarShowRings = true;         // meter labels on radar distance rings
    bool  offscreenShowDist = true;      // meter label & proximity scaling on off-screen arrows
    bool  dynamicEspFade = true;         // distance-based fade & clutter culling
    int   skeletonMaxDist = 10000;       // world units (1000m default — visible at all ranges)
    int   detailMaxDist = 5000;          // world units (500m default when dynamic fade is on)
    float fadeStartDist = 1500.0f;       // world units (150m default)
    int   menuKey = VK_INSERT;           // toggle/close menu hotkey (default INSERT)
    int   exitKey = VK_END;              // close cheat hotkey (default END)
    int   screenshotKey = VK_F6;         // capture key (game + overlay + menu)
    int   espToggleKey = VK_F1;          // toggles (or holds) Enable ESP
    bool  espHoldMode = false;           // false = toggle key, true = hold key
    bool  screenshotIncludeMenu = true;  // menu is drawn into the capture even when closed
    bool  showWatermark = true;          // top-right Aegis Crimson Obsidian watermark pill
    bool  streamProof = false;           // exclude overlay & menu from screen/stream capture
    // Café-box budget mode. Off by default so a normal machine keeps the exact
    // 120 Hz behaviour; on, the overlay paces at 60 Hz and refreshes the scene
    // rig list every other frame. Nothing is disabled - only the refresh rate
    // of work that is already a frame or two stale inside the game engine.
    bool  lowEndMode = false;
    bool  cameraFovOverride = false;     // adjust live camera vertical FOV via projection matrix
    float cameraFovDeg = 65.0f;          // target vertical FOV in degrees (game default ~50)
    bool  cameraFovSkipAds = true;       // auto-pause camera FOV override while scoped / ADS
    bool  silentAim = true;              // ray-redirect targeting ON by default
    int   silentAimKey = VK_LBUTTON;     // Left Click activation bind by default
    int   silentToggleKey = VK_F9;       // legacy INI compatibility
    int   silentAimActivation = 0;       // 0 = Hold, 1 = Toggle, 2 = Always on
    float silentAimFov = 8.0f;           // angular FOV cone in degrees (8 deg default)
    int   silentAimBone = 0;             // 0 = crown, 1 = head, 2 = neck, 3 = chest, 4 = pelvis
    bool  silentAimLmbOnly = true;       // only redirect rays while silentAimKey is held
    bool  silentAimRayHook = true;       // also redirect long forward scene_col.hit_by_ray queries
    bool  silentAimPredict = true;       // apply velocity lead prediction when projectile speed is active
    bool  silentAimDrawFov = false;      // draw FOV ring and locked target bone marker (OFF by default)
    int   silentAimHitChance = 100;      // per-shot probability (10..100%)
    int   silentAimMaxDist = 10000;      // world units, 0 = unlimited (own budget, not the aimbot's)
    bool  silentAimLockStick = true;     // hold the lock until a challenger is clearly closer
    float silentAimMinDot = 0.85f;       // stub gate: min dot(ray, camera forward) to redirect
    bool  silentAimBodyCone = true;      // count a body part in the cone, not just the aim point
    int   activeConfigPreset = 0;        // 0 = Best Config, 1 = Legit, 2 = Aggressive, 3 = Performance, 4 = Custom
};
