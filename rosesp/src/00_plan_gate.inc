// ---------------------------------------------------------------------------
// Subscription plan gate + menu identity.
//
// The plan is never read from disk. It arrives as an ECDSA P-256 claim inside
// the launch ticket Aegis.exe hands over the named pipe, and every heartbeat
// re-verifies it against the server (aegis_guard::IsVipPlan). A session that
// is not an authorised VIP session resolves to Standard - the check is
// fail-closed, so a missing ticket, a replayed ticket or a broken signature
// all land on the smaller feature set.
//
//   Standard  Aimbot, Silent Aim, Player ESP, HUD & Radar, Players & Squad,
//             Color Theme, Healer Speed, Settings, Configs
//   VIP       all of the above plus Fast Drop, Telekill and Skin Changer
//
// Locked features are refused three times over: the tabs are not drawn, the
// toggles are cleared on every frame by EnforcePlanLocks(), and the hotkey is
// dead. Clearing on every frame is the part that matters - a Standard user
// who edits rosesp.ini, or drops in a VIP config from another machine, gets
// the feature switched back off before any physics path can read the flag.
// ---------------------------------------------------------------------------

enum AegisFeature : int {
    kFeatAimbot = 0,
    kFeatSilentAim,
    kFeatPlayerEsp,
    kFeatRadar,
    kFeatHealerSpeed,
    kFeatStreamProof,
    kFeatConfigs,
    kFeatFastDrop,
    kFeatTelekill,
    kFeatSkinChanger
};

// The three the Standard plan does not include.
inline bool IsVipOnlyFeature(AegisFeature f) {
    return f == kFeatFastDrop || f == kFeatTelekill || f == kFeatSkinChanger;
}

inline bool FeatureAllowed(AegisFeature f) {
    if (!IsVipOnlyFeature(f)) return true;
    return aegis_guard::IsVipPlan();
}

// Menu footer identity. Display only - nothing in the gate reads it, so a
// missing or stale value costs a blank line and never a feature.
struct AegisIdentity {
    std::string holder;            // account name as typed at sign-in
    std::string licence;           // "14d 6h left" | "Lifetime" | "Expired" | ""
    ULONGLONG   deadlineTickMs = 0;  // monotonic; 0 = unknown
    bool        lifetime = false;
};

inline AegisIdentity& Identity() {
    static AegisIdentity id{};
    return id;
}

inline void RefreshLicenceText();

// Reads the two display values the loader wrote into the inherited environment
// block and scrubs them in the same pass, exactly like the pipe name and key.
// AEGIS_HOLDER is the account name; AEGIS_LIC_REMAIN is whole seconds left, or
// -1 for a lifetime licence.
inline void LoadIdentityFromLoader() {
    auto& id = Identity();

    const std::wstring holderW = aegis_guard::detail::ReadAndScrubEnvVar(
        aegis_guard::detail::Utf8ToWide(AEGIS_XOR("AEGIS_HOLDER")));
    const std::wstring remainW = aegis_guard::detail::ReadAndScrubEnvVar(
        aegis_guard::detail::Utf8ToWide(AEGIS_XOR("AEGIS_LIC_REMAIN")));

    if (!holderW.empty()) {
        std::string holder = aegis_guard::detail::WideToUtf8(holderW);
        while (!holder.empty() && (holder.back() == '\r' || holder.back() == '\n'))
            holder.pop_back();
        id.holder = std::move(holder);
    }

    if (!remainW.empty()) {
        const bool negative = (remainW.front() == L'-');
        size_t i = negative ? 1 : 0;
        long long remain = 0;
        bool parsed = (i < remainW.size());
        for (; i < remainW.size(); ++i) {
            const wchar_t ch = remainW[i];
            if (ch < L'0' || ch > L'9') { parsed = false; break; }
            remain = remain * 10 + static_cast<long long>(ch - L'0');
            // 40 years is far past any real licence; cap so a corrupt value
            // can never overflow the tick arithmetic below.
            if (remain > 40LL * 365LL * 86400LL) remain = 40LL * 365LL * 86400LL;
        }
        if (parsed && negative) {
            id.lifetime = true;
            id.licence = "Lifetime";
        } else if (parsed) {
            id.deadlineTickMs = GetTickCount64() + static_cast<ULONGLONG>(remain) * 1000ULL;
        }
    }

    RefreshLicenceText();
}

// Re-formats the countdown at most once a second. Cheap enough to call from
// the frame loop every tick; the monotonic clock means a wall-clock change or
// a timezone move cannot move the deadline under the user.
inline void RefreshLicenceText() {
    auto& id = Identity();
    if (id.lifetime || id.deadlineTickMs == 0) return;

    static ULONGLONG lastSecond = ~0ULL;
    const ULONGLONG nowMs = GetTickCount64();
    const ULONGLONG second = nowMs / 1000ULL;
    if (second == lastSecond) return;
    lastSecond = second;

    if (nowMs >= id.deadlineTickMs) {
        id.licence = "Expired";
        return;
    }

    const long long left = static_cast<long long>((id.deadlineTickMs - nowMs) / 1000ULL);
    const long long days = left / 86400;
    const long long hours = (left % 86400) / 3600;
    const long long mins = (left % 3600) / 60;

    char buf[48]{};
    if (days > 0)       std::snprintf(buf, sizeof(buf), "%lldd %lldh left", days, hours);
    else if (hours > 0) std::snprintf(buf, sizeof(buf), "%lldh %lldm left", hours, mins);
    else                std::snprintf(buf, sizeof(buf), "%lldm left", mins > 0 ? mins : 1);
    id.licence = buf;
}
