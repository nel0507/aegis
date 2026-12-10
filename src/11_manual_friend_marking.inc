// ---------------------------------------------------------------------------
// Manual friend marking
//
// Point at a team-mate and press the mark key to flag his entity id for the
// rest of the match. Cleared on match transition since entity ids are reused.
//
// Main thread only: CollectEntities reads it, the key handler writes it.
// ---------------------------------------------------------------------------
std::unordered_set<uint32_t> g_manualFriends;

bool IsManualFriend(uint32_t id)
{
    return g_manualFriends.count(id) != 0;
}

void ToggleManualFriend(uint32_t id)
{
    if (!id)
        return;
    if (g_manualFriends.erase(id)) {
        std::printf("friend unmarked: %u  (%zu marked)\n", id, g_manualFriends.size());
        return;
    }
    if (g_manualFriends.size() >= 128)
        return;
    g_manualFriends.insert(id);
    std::printf("friend marked: %u  (%zu marked)\n", id, g_manualFriends.size());
}

size_t ManualFriendCount()
{
    return g_manualFriends.size();
}

size_t NameCount()
{
    std::lock_guard<std::mutex> lock(g_nameMutex);
    return g_names.size();
}

bool PlausibleDataAddress(uint64_t p)
{
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull;
}

std::string ReadPyTypeNameFromPtr(uint64_t tp)
{
    if (!PlausiblePointer(tp))
        return {};

    auto cached = g_pyTypeNames.find(tp);
    if (cached != g_pyTypeNames.end())
        return cached->second;

    uint64_t nmPtr = 0;
    if (!Read(tp + kPyTypeName, nmPtr) || !PlausibleDataAddress(nmPtr))
        return {};

    char nm[48]{};
    SIZE_T got = 0;
    if (!g_proc || !ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(nmPtr),
                                      nm, sizeof(nm) - 1, &got) || got < 2)
        return {};
    nm[got] = '\0';

    size_t len = 0;
    while (len < got && nm[len] != '\0') {
        const uint8_t ch = static_cast<uint8_t>(nm[len]);
        if (ch < 0x20 || ch >= 0x7F)
            return {};
        ++len;
    }
    if (len == 0)
        return {};

    std::string out(nm, len);
    if (g_pyTypeNames.size() < 512)
        g_pyTypeNames.emplace(tp, out);
    return out;
}

std::string ReadPyTypeName(uint64_t obj)
{
    if (!PlausiblePointer(obj))
        return {};
    uint64_t tp = 0;
    if (!Read(obj + kPyObType, tp) || !PlausiblePointer(tp))
        return {};
    return ReadPyTypeNameFromPtr(tp);
}

std::string SanitizeNickname(const std::string& raw)
{
    std::string clean;
    clean.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 0x20 || ch == 0x7F)
            continue;
        clean.push_back(static_cast<char>(ch));
    }
    const size_t a = clean.find_first_not_of(' ');
    if (a == std::string::npos)
        return {};
    const size_t b = clean.find_last_not_of(' ');
    clean = clean.substr(a, b - a + 1);
    if (clean.size() > 48) {
        size_t cut = 48;
        while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0) == 0x80)
            --cut;
        clean.resize(cut);
    }
    return clean;
}

std::string ReadPyStringObject(uint64_t obj)
{
    const std::string tp = ReadPyTypeName(obj);
    if (tp == "str") {
        uint64_t sz = 0;
        if (!Read(obj + kPyStrSize, sz) || sz == 0 || sz > 96)
            return {};
        char buf[97]{};
        if (!ReadMem(obj + kPyStrData, buf, static_cast<size_t>(sz)))
            return {};
        buf[sz] = '\0';
        return SanitizeNickname(std::string(buf, static_cast<size_t>(sz)));
    }
    if (tp == "unicode") {
        uint64_t sz = 0, ptr = 0;
        if (!Read(obj + kPyUnicodeLen, sz) || !Read(obj + kPyUnicodePtr, ptr))
            return {};
        if (sz == 0 || sz > 64 || !PlausibleDataAddress(ptr) || (ptr & 1) != 0)
            return {};
        std::vector<wchar_t> w(static_cast<size_t>(sz) + 1, 0);
        if (!ReadMem(ptr, w.data(), static_cast<size_t>(sz) * sizeof(wchar_t)))
            return {};
        char out[192]{};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(sz),
                                          out, static_cast<int>(sizeof(out)) - 1,
                                          nullptr, nullptr);
        if (n <= 0)
            return {};
        return SanitizeNickname(std::string(out, static_cast<size_t>(n)));
    }
    return {};
}

struct PyDictEntry {
    int64_t  hash;
    uint64_t key;
    uint64_t val;
};

struct PyDictView {
    uint64_t fill = 0;
    uint64_t used = 0;
    uint64_t mask = 0;
    uint64_t table = 0;
    size_t   entryCount = 0;
    bool     valid = false;
};

// NeoX CPython 2.7 uses a compact dict layout: ma_table (+0x28) holds `ma_fill`
// (+0x10) contiguous PyDictEntry records, while `ma_mask` (+0x20) sizes the
// separate hash-index table. Reading `mask + 1` entries overruns into adjacent
// entities' dicts on the heap and corrupts names/hp/team; reading `fill` stops
// cleanly at the exact end of this entity's entries.
PyDictView OpenPyDict(uint64_t dictObj)
{
    PyDictView v;
    if (!PlausiblePointer(dictObj))
        return v;
    uint8_t hdr[0x30]{};
    if (!ReadMem(dictObj, hdr, sizeof(hdr)))
        return v;
    uint64_t obType = 0;
    std::memcpy(&obType, hdr + kPyObType, sizeof(obType));
    if (ReadPyTypeNameFromPtr(obType) != "dict")
        return v;
    std::memcpy(&v.fill,  hdr + kPyDictFill,  sizeof(v.fill));
    std::memcpy(&v.used,  hdr + kPyDictUsed,  sizeof(v.used));
    std::memcpy(&v.mask,  hdr + kPyDictMask,  sizeof(v.mask));
    std::memcpy(&v.table, hdr + kPyDictTable, sizeof(v.table));
    if (v.used == 0 || !PlausiblePointer(v.table) || v.mask == 0 || v.mask > 16384 ||
        ((v.mask + 1) & v.mask) != 0)
        return v;
    const uint64_t count = (v.fill >= v.used && v.fill <= v.mask + 1)
        ? v.fill
        : (std::min)(v.used, v.mask + 1);
    if (count == 0 || count > 4096)
        return v;
    v.entryCount = static_cast<size_t>(count);
    v.valid = true;
    return v;
}

// Reusable scratch buffer for single-read Python dict scans (zero per-frame allocs).
std::vector<PyDictEntry> g_dictBuf;

// One-time scan of an avatar's __dict__ table entries to discover and cache
// interned key pointers for all live avatar attributes.
void DiscoverPyKeysFromEntries(const std::vector<PyDictEntry>& ents)
{
    for (const auto& en : ents) {
        if (!PlausiblePointer(en.key) || !PlausiblePointer(en.val))
            continue;
        const std::string ks = ReadPyStringObject(en.key);
        if (ks.empty())
            continue;
        for (int i = 0; i < PYK_COUNT; ++i) {
            if (!g_pyKeys[i].keyPtr && ks == g_pyKeys[i].name) {
                g_pyKeys[i].keyPtr = en.key;
                g_pyKeys[i].hash = en.hash;
                break;
            }
        }
    }
}

// Scans an already-loaded PyDictEntry table in local RAM (zero extra RPM calls)
// and populates outVals[attr] for every cached key pointer present in the dict.
// Exact interned keyPtr matches take priority to avoid Win64 32-bit hash collisions.
void ExtractPyDictValues(const std::vector<PyDictEntry>& ents, uint64_t outVals[PYK_COUNT])
{
    std::memset(outVals, 0, sizeof(uint64_t) * PYK_COUNT);
    for (const auto& en : ents) {
        if (!en.key || !PlausiblePointer(en.val))
            continue;
        for (int i = 0; i < PYK_COUNT; ++i) {
            if (!outVals[i] && g_pyKeys[i].keyPtr && en.key == g_pyKeys[i].keyPtr) {
                outVals[i] = en.val;
                break;
            }
        }
    }
}

// On Win64 (LLP64), CPython 2.7 PyIntObject stores a 32-bit signed C long
// at +0x10 (upper 32 bits of the qword are uninitialized heap padding).
bool ReadPyInt32(uint64_t obj, int32_t& out)
{
    if (!PlausiblePointer(obj))
        return false;
    const std::string tp = ReadPyTypeName(obj);
    if (tp != "int" && tp != "bool")
        return false;
    return Read(obj + 0x10, out);
}

// Reads CPython 2.7 PyIntObject, PyBoolObject, PyFloatObject (IEEE double at
// +0x10), or PyLongObject (ob_size at +0x10, 15-bit uint16 limbs at +0x18).
bool ReadPyNumberInt32(uint64_t obj, int32_t& out)
{
    if (!PlausiblePointer(obj))
        return false;
    const std::string tp = ReadPyTypeName(obj);
    if (tp == "int" || tp == "bool")
        return Read(obj + 0x10, out);
    if (tp == "float") {
        double dv = 0.0;
        if (!Read(obj + 0x10, dv) || !std::isfinite(dv))
            return false;
        out = static_cast<int32_t>(std::lround(dv));
        return true;
    }
    if (tp == "long") {
        int64_t sz = 0;
        if (!Read(obj + 0x10, sz))
            return false;
        if (sz == 0) {
            out = 0;
            return true;
        }
        const bool neg = sz < 0;
        const int64_t n = neg ? -sz : sz;
        if (n > 3)
            return false;
        uint16_t limbs[3]{};
        if (!ReadMem(obj + 0x18, limbs, static_cast<size_t>(n) * sizeof(uint16_t)))
            return false;
        int64_t acc = 0;
        for (int64_t i = n - 1; i >= 0; --i)
            acc = (acc << 15) | static_cast<int64_t>(limbs[i] & 0x7FFFu);
        if (neg)
            acc = -acc;
        out = static_cast<int32_t>(acc);
        return true;
    }
    return false;
}

// Infers armor/shield cap from live equipped helmet & vest tiers when the server
// replicates shieldHp > 0 on an AoI-entered enemy while leaving maxShieldHp == 0.
// Verified against live ros64.exe avatars:
//   H1(80) + V7(250) = 330, H2(150) + V5(200) = 350, H3(230) + V5(200) = 430,
//   H3(230) + V7(250) = 480.
inline int32_t GearInferredMaxShield(int32_t helmet, int32_t vest)
{
    int32_t h = 0;
    if (helmet == 1)      h = 80;
    else if (helmet == 2) h = 150;
    else if (helmet == 3) h = 230;
    else if (helmet >= 4) h = 250;

    int32_t v = 0;
    if (vest >= 1 && vest <= 4) v = 150;
    else if (vest == 5)         v = 200;
    else if (vest == 6)         v = 220;
    else if (vest == 7)         v = 250;
    else if (vest >= 8)         v = 280;
    return h + v;
}

void ReadPyIntListIntoSet(uint64_t listObj, std::unordered_set<uint32_t>& outSet)
{
    if (!PlausiblePointer(listObj))
        return;
    const std::string tp = ReadPyTypeName(listObj);
    if (tp != "list" && tp != "tuple")
        return;
    uint64_t sz = 0;
    if (!Read(listObj + 0x10, sz) || sz == 0 || sz > 64)
        return;
    uint64_t itemsPtr = 0;
    if (tp == "list") {
        if (!Read(listObj + 0x18, itemsPtr) || !PlausiblePointer(itemsPtr))
            return;
    } else {
        itemsPtr = listObj + 0x18;
    }
    std::vector<uint64_t> items(static_cast<size_t>(sz));
    if (!ReadMem(itemsPtr, items.data(), items.size() * sizeof(uint64_t)))
        return;
    for (uint64_t it : items) {
        int32_t v = 0;
        if (ReadPyInt32(it, v) && v > 0)
            outSet.insert(static_cast<uint32_t>(v));
    }
}

void ReadPyIntDictKeysIntoSet(uint64_t dictObj, std::unordered_set<uint32_t>& outSet)
{
    const PyDictView dv = OpenPyDict(dictObj);
    if (!dv.valid || dv.entryCount > 256)
        return;
    std::vector<PyDictEntry> ents(dv.entryCount);
    if (!ReadMem(dv.table, ents.data(), ents.size() * sizeof(PyDictEntry)))
        return;
    for (const auto& en : ents) {
        if (!PlausiblePointer(en.key) || !PlausiblePointer(en.val))
            continue;
        int32_t v = 0;
        if (ReadPyInt32(en.key, v) && v > 0)
            outSet.insert(static_cast<uint32_t>(v));
    }
}

uint8_t ParseSeatIndex(const std::string& sock)
{
    if (sock.empty())
        return 0;
    for (size_t i = sock.size(); i > 0; --i) {
        const char c = sock[i - 1];
        if (c >= '0' && c <= '9')
            return static_cast<uint8_t>(c - '0');
    }
    return 0;
}

// Reads live per-frame avatar attributes (team, health/dead/downed/observer,
// vehicle attachment & seat socket, parachute/plane state, and nickname) from
// entity+0x1B0 in a single table read per avatar using cached interned keys.
void ReadAvatarLiveState(Entity& e, uint64_t obj)
{
    const std::string cls = ReadPyTypeName(obj);
    if (cls.empty() || cls.find("Space") != std::string::npos)
        return;

    const bool isLocalCls = (cls == "PlayerBattleGroundAvatar");
    const bool isAvatarCls = isLocalCls || (cls.find("Avatar") != std::string::npos);
    if (!isAvatarCls)
        return;

    e.isLocalAvatar = isLocalCls;

    uint64_t dictObj = 0;
    if (!Read(obj + kEntityPyDict, dictObj) || !PlausiblePointer(dictObj))
        return;
    const PyDictView dv = OpenPyDict(dictObj);
    if (!dv.valid)
        return;

    g_dictBuf.resize(dv.entryCount);
    if (!ReadMem(dv.table, g_dictBuf.data(), g_dictBuf.size() * sizeof(PyDictEntry)))
        return;

    if (!g_pyKeysScannedBase) {
        const ULONGLONG nowMs = GetTickCount64();
        if (g_lastPyKeyRescanMs == 0 || nowMs - g_lastPyKeyRescanMs >= 250) {
            g_lastPyKeyRescanMs = nowMs;
            DiscoverPyKeysFromEntries(g_dictBuf);
            if (g_pyKeys[PYK_NICKNAME].keyPtr &&
                g_pyKeys[PYK_HP].keyPtr &&
                g_pyKeys[PYK_MAX_HP].keyPtr &&
                g_pyKeys[PYK_SHIELD_HP].keyPtr &&
                g_pyKeys[PYK_MAX_SHIELD_HP].keyPtr &&
                g_pyKeys[PYK_DTS_HELMET].keyPtr &&
                g_pyKeys[PYK_DTS_VEST].keyPtr &&
                g_pyKeys[PYK_IS_HEALING].keyPtr &&
                g_pyKeys[PYK_DEAD].keyPtr &&
                g_pyKeys[PYK_KNOCKED].keyPtr)
                g_pyKeysScannedBase = true;
        }
    }
    if (isLocalCls && !g_pyKeysScannedLocal) {
        DiscoverPyKeysFromEntries(g_dictBuf);
        g_pyKeysScannedLocal = true;
    }

    uint64_t vals[PYK_COUNT]{};
    ExtractPyDictValues(g_dictBuf, vals);

    // Nickname. A cached string is only reused when it belongs to the same
    // avatar object AND the same Python string object; anything else means the
    // id was recycled or the value changed, so it gets re-read.
    {
        const uint64_t nickPtr = vals[PYK_NICKNAME];
        bool reused = false;
        {
            std::lock_guard<std::mutex> lock(g_nameMutex);
            auto it = g_names.find(e.id);
            if (it != g_names.end() && nickPtr &&
                g_nameOwner[e.id] == obj && g_nameValue[e.id] == nickPtr) {
                e.name = it->second;
                reused = true;
            }
        }
        if (!reused) {
            const ULONGLONG nowMs = GetTickCount64();
            NameProbeState& st = g_nameProbe[e.id];
            if (nowMs >= st.nextRetryMs) {
                std::string nick;
                uint64_t srcPtr = 0;
                if (vals[PYK_NICKNAME]) {
                    nick = ReadPyStringObject(vals[PYK_NICKNAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_NICKNAME];
                }
                if (nick.empty() && vals[PYK_BASE_NICKNAME]) {
                    nick = ReadPyStringObject(vals[PYK_BASE_NICKNAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_BASE_NICKNAME];
                }
                if (nick.empty() && vals[PYK_PLAYER_NAME]) {
                    nick = ReadPyStringObject(vals[PYK_PLAYER_NAME]);
                    if (!nick.empty())
                        srcPtr = vals[PYK_PLAYER_NAME];
                }
                if (nick.empty()) {
                    uint64_t altObj = 0;
                    if (Read(obj + kEntityPyDictAlt, altObj) && PlausiblePointer(altObj) &&
                        altObj != dictObj) {
                        const PyDictView altDv = OpenPyDict(altObj);
                        if (altDv.valid) {
                            std::vector<PyDictEntry> altEnts(altDv.entryCount);
                            if (ReadMem(altDv.table, altEnts.data(),
                                        altEnts.size() * sizeof(PyDictEntry))) {
                                uint64_t altVals[PYK_COUNT]{};
                                ExtractPyDictValues(altEnts, altVals);
                                if (altVals[PYK_NICKNAME]) {
                                    nick = ReadPyStringObject(altVals[PYK_NICKNAME]);
                                    if (!nick.empty())
                                        srcPtr = altVals[PYK_NICKNAME];
                                }
                            }
                        }
                    }
                }
                if (!nick.empty()) {
                    {
                        std::lock_guard<std::mutex> lock(g_nameMutex);
                        if (g_names.size() < 1024) {
                            g_names[e.id] = nick;
                            g_nameOwner[e.id] = obj;
                            g_nameValue[e.id] = srcPtr;
                        }
                    }
                    e.name = std::move(nick);
                    g_nameProbe.erase(e.id);
                } else {
                    // Retry cleanly at 1 Hz without giving up permanently so
                    // players whose nickname populates after island/plane still resolve.
                    if (st.attempts < 255)
                        ++st.attempts;
                    st.nextRetryMs = nowMs + (st.attempts < 10 ? 500 : 1000);
                }
            } else {
                // Retry window still closed: keep the previous label if there is
                // one instead of blanking the name for a frame.
                std::lock_guard<std::mutex> lock(g_nameMutex);
                auto it = g_names.find(e.id);
                if (it != g_names.end())
                    e.name = it->second;
            }
        }
    }

    // Bot flag. The [BOT] prefix is authoritative. The 8xxxxxx id block is only
    // consulted when no nickname resolved at all: real accounts can and do fall
    // inside that range, and flagging a named player as a bot both mislabelled
    // his box and hid him from the aim when the bot filter was on.
    e.isBot = (!e.name.empty() && e.name.rfind("[BOT]", 0) == 0) ||
              (e.name.empty() && e.id >= 8000000u && e.id < 9000000u);

    auto getInt = [&](PyAttrKey attr, int32_t& out) -> bool {
        return vals[attr] && ReadPyInt32(vals[attr], out);
    };

    // Team id & local teammate roster refresh.
    int32_t v = 0;
    if (getInt(PYK_TEAM_ID, v))
        e.teamId = v;

    if (isLocalCls) {
        if (e.teamId > 0)
            g_localTeamId = e.teamId;
        const ULONGLONG nowMs = GetTickCount64();
        if (g_lastTeamRefreshMs == 0 || nowMs - g_lastTeamRefreshMs >= 1000) {
            g_lastTeamRefreshMs = nowMs;
            g_teammateIds.clear();
            if (vals[PYK_TEAM_ENT_IDS])
                ReadPyIntListIntoSet(vals[PYK_TEAM_ENT_IDS], g_teammateIds);
            if (vals[PYK_FIXED_MATES])
                ReadPyIntListIntoSet(vals[PYK_FIXED_MATES], g_teammateIds);
            if (vals[PYK_CLIENT_MATES])
                ReadPyIntDictKeysIntoSet(vals[PYK_CLIENT_MATES], g_teammateIds);
        }
    }

    // Life / shield / gear / healing / observer / downed state.
    if (vals[PYK_HP] && ReadPyNumberInt32(vals[PYK_HP], v)) {
        e.hp = v;
        e.hasHpField = true;
    }
    if (vals[PYK_MAX_HP] && ReadPyNumberInt32(vals[PYK_MAX_HP], v))
        e.maxHp = v;
    if (vals[PYK_TMP_HP] && ReadPyNumberInt32(vals[PYK_TMP_HP], v) && v > 0)
        e.tmpHp = v;
    if (vals[PYK_ACTUAL_HP] && ReadPyNumberInt32(vals[PYK_ACTUAL_HP], v) && v > 0)
        e.actualHp = v;
    if (vals[PYK_DTS_HELMET] && ReadPyNumberInt32(vals[PYK_DTS_HELMET], v) && v > 0)
        e.dtsHelmet = v;
    if (vals[PYK_DTS_VEST] && ReadPyNumberInt32(vals[PYK_DTS_VEST], v) && v > 0)
        e.dtsVest = v;
    if (vals[PYK_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_SHIELD_HP], v)) {
        e.shieldHp = v;
        e.hasShieldField = true;
    }
    if (vals[PYK_MAX_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_MAX_SHIELD_HP], v))
        e.maxShieldHp = v;
    if (vals[PYK_MAX_TEMP_SHIELD_HP] && ReadPyNumberInt32(vals[PYK_MAX_TEMP_SHIELD_HP], v) && v > 0)
        e.maxTempShieldHp = v;

    // Record peak shield capacity even when the server sends shieldHp > 0 with
    // maxShieldHp == 0 on AoI-entered enemies (verified live on ros64.exe).
    {
        const int32_t reportedMax = (e.maxShieldHp > 0 ? e.maxShieldHp : 0) +
                                    (e.maxTempShieldHp > 0 ? e.maxTempShieldHp : 0);
        const int32_t gearMax = (e.shieldHp > 0 || reportedMax > 0)
            ? GearInferredMaxShield(e.dtsHelmet, e.dtsVest)
            : 0;
        const int32_t candidatePeak = (std::max)((std::max)(reportedMax, gearMax),
                                                 (std::max)(0, e.shieldHp));
        if (candidatePeak > 0) {
            auto& peak = g_peakShield[e.id];
            if (candidatePeak > peak)
                peak = candidatePeak;
        }
    }

    int32_t healFlag = 0;
    if (getInt(PYK_IS_HEALING, healFlag) && healFlag != 0)
        e.isHealing = true;
    int32_t healEnt = 0;
    if (getInt(PYK_HEAL_ENTITY_ID, healEnt) && healEnt != 0)
        e.isHealing = true;
    int32_t reloadFlag = 0;
    if (getInt(PYK_RELOADING, reloadFlag) && reloadFlag != 0)
        e.isReloading = true;
    int32_t deadFlag = 0;
    if (getInt(PYK_DEAD, deadFlag) && deadFlag != 0)
        e.isDead = true;
    if (e.hasHpField && e.maxHp > 0 && e.hp <= 0)
        e.isDead = true;

    int32_t obsFlag = 0;
    if (getInt(PYK_OBSERVER, obsFlag) && obsFlag != 0)
        e.isObserver = true;

    int32_t knockFlag = 0;
    if (getInt(PYK_KNOCKED, knockFlag) && knockFlag != 0)
        e.isDowned = true;

    // Live vehicle attachment state.
    int32_t vehId = 0, hangId = 0, inVeh = 0, inLand = 0;
    getInt(PYK_VEH_ENT_ID, vehId);
    getInt(PYK_HANG_CAR_ID, hangId);
    getInt(PYK_IN_VEHICLE, inVeh);
    getInt(PYK_IN_LAND_VEH, inLand);
    if (vehId > 0)
        e.vehicleEntId = static_cast<uint32_t>(vehId);
    else if (hangId > 0)
        e.vehicleEntId = static_cast<uint32_t>(hangId);

    // Live attachment flags.
    e.dictInVehicleStrict = (inVeh != 0) || (inLand != 0);
    e.dictInVehicle = e.dictInVehicleStrict || (vehId > 0) || (hangId > 0);

    e.seatSocket = false;
    if (vals[PYK_SOCK_ON_CAR]) {
        const std::string sock = ReadPyStringObject(vals[PYK_SOCK_ON_CAR]);
        e.seatSocket = !sock.empty() && sock.size() < 64;
        if (e.dictInVehicle && e.seatSocket)
            e.seatIndex = ParseSeatIndex(sock);
    }

    // Live parachute / skydiving / drop-plane state.
    int32_t planeId = 0, glide = 0, fall = 0, para = 0;
    getInt(PYK_PLANE_ID, planeId);
    getInt(PYK_GLIDE_PHASE, glide);
    getInt(PYK_FALL_PHASE, fall);
    getInt(PYK_PARAGLIDING, para);
    e.parachuting = (glide > 0) || (fall > 0) || (para > 0);
    e.inPlane = (planeId > 0) && !e.parachuting;

    // glidePhase / fallPhase / dtsParaglidingInUse are three different phases
    // of the same jump, not three flags for one state: a player in freefall
    // reads fallPhase, a player under the canopy reads glidePhase or the
    // paraglider flag. Order matters - the canopy phase has to win, because the
    // freefall counter keeps its last value for a beat after the chute opens.
    e.airPhase = e.inPlane ? 1
               : (para > 0 || glide > 0) ? 3
               : (fall > 0) ? 2
               : 0;
}
