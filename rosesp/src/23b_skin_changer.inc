// ---------------------------------------------------------------------------
// Skin changer (VIP Plan only)
//
// Repaints an entity archetype locally. The model a body draws with is chosen
// by the archetype descriptor the entity points at (entity+0x10, the same field
// ReadModelName scans), so changing the name or the pointer changes the model
// and nothing else: position, velocity, capsule height, collision and the
// network copy all live in different fields and are never touched here. The
// server keeps seeing the real item, everyone else keeps drawing the real item,
// and this machine draws whatever was picked.
//
// Two write paths, because the engine may honour either and only a live session
// answers which:
//
//   Name     the model-name bytes inside the descriptor are rewritten. The
//            descriptor is shared by every instance of that archetype, so a
//            ground weapon repainted this way keeps the skin after pickup and
//            every copy of that archetype draws it. Capsule height comes from a
//            different field, so the body does not change shape or size.
//
//   Pointer  entity+0x10 is pointed at another archetype's descriptor. Per body
//            rather than per archetype, and it changes what the engine builds
//            from, so it is refused across height classes - pointing a 20-unit
//            character at an 8-unit prop descriptor is how a skin changer turns
//            into a crash reporter.
//
// Every write is re-read straight afterwards and counted. A repaint that the
// engine rejected shows up as written=0 failed=N in g_skinStatus instead of
// being assumed to have worked, which is the difference between a probe and a
// claim. Originals are kept per slot and put back on disable, on a config
// change, and on match change; a restore only fires when the field still holds
// what this code wrote, so a descriptor the engine already re-streamed is left
// alone rather than clobbered with a stale value.
// ---------------------------------------------------------------------------

constexpr size_t    kSkinPaletteMax      = 512;
constexpr size_t    kSkinSlotMax         = 512;
constexpr uint32_t  kSkinNameScan        = 0x600;  // same window ReadModelName scans
constexpr uint32_t  kSkinNameCapMax      = 63;     // longer than this is not a model name
constexpr uint32_t  kSkinWriteBudget     = 200;    // per slot, then it stops trying
constexpr ULONGLONG kSkinWriteThrottleMs = 100;    // never fight the engine faster than this
constexpr float     kSkinHeightClass     = 6.0f;   // pointer swaps stay inside one class

char g_skinStatus[160] = "idle";

// One entry per archetype descriptor seen on a live entity. nameOff/nameCap are
// the position and byte capacity of the model name inside the descriptor; cap 0
// means the layout scan could not bound the string, and the name path refuses
// that archetype instead of writing into whatever follows it.
struct SkinPaletteEntry {
    uint64_t    descriptor = 0;
    uint32_t    nameOff = 0;
    uint32_t    nameCap = 0;
    std::string name;
    float       height = 0.0f;
    uint32_t    instances = 0;
    ULONGLONG   lastSeenMs = 0;
};

struct SkinSlot {
    int         mode = 0;          // 0 = name rewrite, 1 = pointer swap
    uint64_t    key = 0;           // descriptor (mode 0) or entity address (mode 1)
    uint32_t    nameOff = 0;       // mode 0
    uint32_t    nameCap = 0;       // mode 0
    std::string originalName;      // mode 0
    std::string writtenName;       // mode 0
    uint64_t    sourcePtr = 0;     // mode 1: descriptor the body started with
    uint64_t    targetPtr = 0;     // mode 1: descriptor written in its place
    uint32_t    writes = 0;
    ULONGLONG   lastWriteMs = 0;
};

std::unordered_map<uint64_t, SkinPaletteEntry> g_skinPalette;
std::unordered_map<uint64_t, SkinSlot>          g_skinSlots;

// What the slots currently reflect. Any change restores first and re-applies
// from scratch, so no slot can be left holding a half-swapped pair.
int         g_skinAppliedMode = -1;
std::string g_skinAppliedSource;
std::string g_skinAppliedTarget;

bool SkinNameEquals(const std::string& a, const char* b)
{
    if (!b || !b[0] || a.empty())
        return false;
    return _stricmp(a.c_str(), b) == 0;
}

// Finds where the model name lives inside a descriptor and how many bytes may be
// written there. Same acceptance rule ReadModelName uses, so the entry found here
// is the entry that name came from, but this one also needs a NUL terminator to
// bound the buffer. No terminator inside the cap means cap stays 0.
bool ReadDescriptorNameLayout(uint64_t descriptor, uint32_t& outOff, uint32_t& outCap)
{
    outOff = 0;
    outCap = 0;
    if (!descriptor)
        return false;

    uint8_t buf[kSkinNameScan]{};
    if (!ReadMem(descriptor, buf, sizeof(buf)))
        return false;

    for (size_t i = 0; i + 5 <= sizeof(buf); ) {
        if (buf[i] < 0x20 || buf[i] >= 0x7F) { ++i; continue; }

        size_t j = i;
        while (j < sizeof(buf) && buf[j] >= 0x20 && buf[j] < 0x7F) ++j;

        // A model name is letters, digits, underscore and dash. A run of
        // punctuation is a float bit pattern or an encrypted block.
        size_t good = 0;
        for (size_t k = i; k < j; ++k) {
            const uint8_t ch = buf[k];
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
                ++good;
        }
        if (j - i >= 5 && good * 10 >= (j - i) * 8) {
            size_t z = j;
            while (z < sizeof(buf) && buf[z] != 0) ++z;
            const size_t cap = z - i;
            if (cap >= 5 && cap <= kSkinNameCapMax) {
                outOff = static_cast<uint32_t>(i);
                outCap = static_cast<uint32_t>(cap);
                return true;
            }
        }
        i = j + 1;
    }
    return false;
}

// Called from the frame tick, so the palette only ever holds descriptors that
// were pointed at by a live entity. The name is taken from the entity pass
// (ReadModelName already cached it) and never refreshed - a name refreshed after
// a rewrite would read back the skin and forget what the archetype really is.
void HarvestSkinPalette(const EntityList& entities)
{
    const ULONGLONG now = GetTickCount64();

    for (const auto& e : entities.items) {
        if (!e.address)
            continue;

        uint64_t descriptor = 0;
        if (!Read(e.address + kEntityResource, descriptor) || !PlausiblePointer(descriptor))
            continue;

        auto it = g_skinPalette.find(descriptor);
        if (it != g_skinPalette.end()) {
            SkinPaletteEntry& p = it->second;
            if (e.bodyHeight > 0.0f)
                p.height = e.bodyHeight;
            if (p.instances < 0xFFFFFFFFu)
                ++p.instances;
            p.lastSeenMs = now;
            continue;
        }

        if (e.model.empty() || g_skinPalette.size() >= kSkinPaletteMax)
            continue;

        SkinPaletteEntry entry;
        entry.descriptor = descriptor;
        entry.name       = e.model;
        entry.height     = e.bodyHeight;
        entry.instances  = 1;
        entry.lastSeenMs = now;
        ReadDescriptorNameLayout(descriptor, entry.nameOff, entry.nameCap);
        g_skinPalette.emplace(descriptor, std::move(entry));
    }
}

// Characters read 20 standing and 14 crouched, so 8 separates a body from every
// prop and vehicle in the list without needing a per-model table.
bool SkinIsCharacterHeight(float height)
{
    return height >= 8.0f;
}

bool SkinScopeMatches(int scope, float height)
{
    if (scope == 2)
        return true;
    return scope == 0 ? SkinIsCharacterHeight(height) : !SkinIsCharacterHeight(height);
}

// Writes `text` NUL-padded across the whole original field. Padding the full
// capacity, not just the new name, is what stops the tail of a longer original
// name from surviving behind a shorter replacement.
bool WriteSkinName(uint64_t address, uint32_t cap, const std::string& text)
{
    if (!cap || text.size() > cap)
        return false;
    uint8_t out[64]{};
    std::memcpy(out, text.data(), text.size());
    return WriteMem(address, out, cap);
}

void ResetSkinChanger(bool restore)
{
    if (restore && !g_skinSlots.empty() && g_writeOk) {
        const bool prevAllow = g_allowWrites;
        g_allowWrites = true;

        for (auto& kv : g_skinSlots) {
            SkinSlot& slot = kv.second;

            if (slot.mode == 0) {
                if (!slot.nameCap || slot.originalName.empty())
                    continue;
                // Only put the original back if the field still holds the skin.
                // The engine re-streams a descriptor on its own schedule, and a
                // blind restore would overwrite whatever it built instead.
                uint8_t cur[64]{};
                if (!ReadMem(slot.key + slot.nameOff, cur, slot.nameCap))
                    continue;
                if (_strnicmp(reinterpret_cast<const char*>(cur),
                              slot.writtenName.c_str(), slot.nameCap) != 0)
                    continue;
                WriteSkinName(slot.key + slot.nameOff, slot.nameCap, slot.originalName);
            } else {
                if (!slot.sourcePtr || !slot.targetPtr)
                    continue;
                uint64_t cur = 0;
                if (!Read(slot.key + kEntityResource, cur) || cur != slot.targetPtr)
                    continue;
                WriteMem(slot.key + kEntityResource, &slot.sourcePtr, sizeof(slot.sourcePtr));
            }
        }

        g_allowWrites = prevAllow;
    }

    g_skinSlots.clear();
    g_skinAppliedMode = -1;
    g_skinAppliedSource.clear();
    g_skinAppliedTarget.clear();
}

// Drops every harvested archetype. Match-cache hygiene calls this after
// ResetSkinChanger has put the originals back: on the next match a descriptor
// address can be reused for a different archetype, and a stale entry would
// keep the old name, offset and capacity for the new one.
void ClearSkinPalette()
{
    g_skinPalette.clear();
}

// Descriptor the configured target name resolves to, or 0 when the palette has
// never seen that archetype. Bounded by the palette, which is already capped.
uint64_t FindSkinTargetDescriptor(const Settings& s, int scope, float sourceHeight)
{
    uint64_t best = 0;
    float bestDelta = 1e9f;

    for (const auto& kv : g_skinPalette) {
        const SkinPaletteEntry& p = kv.second;
        if (!SkinNameEquals(p.name, s.skinTarget))
            continue;
        if (!SkinScopeMatches(scope, p.height))
            continue;

        const float delta = std::fabs(p.height - sourceHeight);
        if (delta < bestDelta) {
            bestDelta = delta;
            best = p.descriptor;
        }
    }
    return best;
}

// Builds the picker contents straight off the palette, so the menus only ever
// offer a name the game has actually streamed this session. Strings are owned by
// g_skinPalette and stay alive for the frame the combo is drawn in.
void BuildSkinComboItems(int scope, std::vector<const char*>& out)
{
    out.clear();
    std::vector<const std::string*> names;
    names.reserve(g_skinPalette.size());

    for (const auto& kv : g_skinPalette) {
        const SkinPaletteEntry& p = kv.second;
        if (p.name.empty() || !SkinScopeMatches(scope, p.height))
            continue;
        names.push_back(&p.name);
    }

    std::sort(names.begin(), names.end(),
              [](const std::string* a, const std::string* b) { return *a < *b; });

    for (const std::string* n : names)
        out.push_back(n->c_str());
}

void ApplySkinChanger(const EntityList& entities, const Settings& s)
{
    HarvestSkinPalette(entities);

    const bool allowed    = aegis_guard::IsVipPlan() && s.skinChanger;
    const bool configured = s.skinSource[0] != '\0' && s.skinTarget[0] != '\0';

    if (!allowed || !configured) {
        ResetSkinChanger(true);
        std::snprintf(g_skinStatus, sizeof(g_skinStatus), "off  palette %zu  %s",
                      g_skinPalette.size(),
                      allowed ? "no model picked" : "locked");
        return;
    }

    // A changed source, target or mode invalidates every slot: the old writes
    // have to go back before the new ones land, or the descriptor ends up
    // holding a name that is neither the original nor the current pick.
    if (g_skinAppliedMode != s.skinMode ||
        g_skinAppliedSource != s.skinSource ||
        g_skinAppliedTarget != s.skinTarget) {
        ResetSkinChanger(true);
        g_skinAppliedMode   = s.skinMode;
        g_skinAppliedSource = s.skinSource;
        g_skinAppliedTarget = s.skinTarget;
    }

    const ULONGLONG now = GetTickCount64();
    const bool prevAllow = g_allowWrites;
    g_allowWrites = true;

    uint32_t written = 0, skipped = 0, failed = 0, noLayout = 0;
    const std::string targetName = s.skinTarget;

    if (s.skinMode == 0) {
        // Name rewrite: one write per matching archetype, shared by every body
        // wearing it, which is what carries a skin through a weapon pickup.
        for (auto& kv : g_skinPalette) {
            SkinPaletteEntry& p = kv.second;
            if (!SkinNameEquals(p.name, s.skinSource))
                continue;
            if (!SkinScopeMatches(s.skinScope, p.height))
                continue;
            if (!p.nameCap) { ++noLayout; continue; }
            if (targetName.size() > p.nameCap) { ++failed; continue; }

            auto it = g_skinSlots.find(p.descriptor);
            if (it == g_skinSlots.end()) {
                if (g_skinSlots.size() >= kSkinSlotMax) { ++failed; continue; }
                SkinSlot slot;
                slot.mode         = 0;
                slot.key          = p.descriptor;
                slot.nameOff      = p.nameOff;
                slot.nameCap      = p.nameCap;
                slot.originalName = p.name;
                slot.writtenName  = targetName;
                it = g_skinSlots.emplace(p.descriptor, std::move(slot)).first;
            }

            SkinSlot& slot = it->second;
            if (slot.writes >= kSkinWriteBudget) { ++failed; continue; }
            if (slot.lastWriteMs && now - slot.lastWriteMs < kSkinWriteThrottleMs)
                continue;

            if (WriteSkinName(p.descriptor + p.nameOff, slot.nameCap, targetName)) {
                ++slot.writes;
                slot.lastWriteMs = now;
                ++written;
            } else {
                ++failed;
            }
        }
    } else {
        // Pointer swap: per body, and only inside one height class. A character
        // that draws a prop descriptor is a skeleton the engine cannot build.
        for (const auto& e : entities.items) {
            if (!e.address)
                continue;
            if (!SkinNameEquals(e.model, s.skinSource))
                continue;

            uint64_t cur = 0;
            if (!Read(e.address + kEntityResource, cur) || !PlausiblePointer(cur))
                continue;

            auto srcIt = g_skinPalette.find(cur);
            if (srcIt == g_skinPalette.end())
                continue;
            const SkinPaletteEntry& src = srcIt->second;
            if (!SkinScopeMatches(s.skinScope, src.height))
                continue;

            const uint64_t target = FindSkinTargetDescriptor(s, s.skinScope, src.height);
            if (!target || target == cur) { ++skipped; continue; }

            auto tgtIt = g_skinPalette.find(target);
            if (tgtIt == g_skinPalette.end())
                continue;
            if (std::fabs(tgtIt->second.height - src.height) > kSkinHeightClass) {
                ++failed;
                continue;
            }

            auto it = g_skinSlots.find(e.address);
            if (it == g_skinSlots.end()) {
                if (g_skinSlots.size() >= kSkinSlotMax) { ++failed; continue; }
                SkinSlot slot;
                slot.mode      = 1;
                slot.key       = e.address;
                slot.sourcePtr = cur;
                slot.targetPtr = target;
                it = g_skinSlots.emplace(e.address, std::move(slot)).first;
            }

            SkinSlot& slot = it->second;
            slot.sourcePtr = cur;
            slot.targetPtr = target;

            // Already wearing the pick this frame. The engine rewrites +0x10
            // whenever it re-streams the body, so a mismatch is normal and gets
            // written again - inside the throttle and the budget, so a field the
            // engine owns outright cannot turn into a busy loop.
            if (cur == target) { ++skipped; continue; }
            if (slot.writes >= kSkinWriteBudget) { ++failed; continue; }
            if (slot.lastWriteMs && now - slot.lastWriteMs < kSkinWriteThrottleMs)
                continue;

            if (WriteMem(e.address + kEntityResource, &slot.targetPtr,
                         sizeof(slot.targetPtr))) {
                ++slot.writes;
                slot.lastWriteMs = now;
                ++written;
            } else {
                ++failed;
            }
        }
    }

    g_allowWrites = prevAllow;

    std::snprintf(g_skinStatus, sizeof(g_skinStatus),
                  "%s  %s -> %s  slots %zu  written %u  held %u  failed %u%s",
                  s.skinMode == 0 ? "name" : "pointer",
                  s.skinSource, s.skinTarget, g_skinSlots.size(),
                  written, skipped, failed,
                  noLayout ? "  (no bounded name field)" : "");
}
