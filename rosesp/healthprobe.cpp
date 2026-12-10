// ---------------------------------------------------------------------------
// healthprobe - differential field finder for ROS Legacy entity structs.
//
// The ESP can see everything except health, because health was hunted by
// guessing offsets one at a time and the guess that got tried (entity+0x00)
// turned out to be a tag. This tool stops guessing.
//
// It re-resolves the local player every tick through the same entity map the
// ESP uses, snapshots the first 0x400 bytes of the entity, and reports every
// 4-byte aligned slot whose value changes. Position, velocity and the two aim
// angles are filtered out by name because they churn every frame by design;
// everything else that changes is a candidate. Take damage, read the log, and
// the field names itself with the exact before and after values.
//
// F8 drops a marker line in the log so a damage event can be located in a long
// run. F9 forces a full snapshot of every plausible small value right now.
//
// Read-only. It never calls WriteProcessMemory.
// ---------------------------------------------------------------------------

#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <map>
#include <algorithm>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "psapi.lib")

namespace {

// ---------------------------------------------------------------------------
// Offsets. Identical to rosesp.cpp - copied, not re-derived, so a probe run and
// an ESP run are looking at the same addresses.
// ---------------------------------------------------------------------------

constexpr uint64_t kMainAppRva   = 0x31F53C0;
constexpr uint64_t kRegistryRva  = 0x3202B70;

constexpr uint64_t kMainAppClient   = 0x18;
constexpr uint64_t kClientEntityMap = 0xFC0;
constexpr uint64_t kMapSentinel     = 0x08;
constexpr uint64_t kMapCount        = 0x10;
constexpr uint64_t kNodeNext        = 0x00;
constexpr uint64_t kNodeId          = 0x10;
constexpr uint64_t kNodeKey         = 0x18;
constexpr uint64_t kNodeSlot        = 0x20;

constexpr uint64_t kEntityPosition = 0x1C;
constexpr uint64_t kEntityYaw      = 0x44;
constexpr uint64_t kEntityPitch    = 0x48;
constexpr uint64_t kEntityHeight   = 0x1A4;
constexpr uint64_t kEntityChild    = 0x08;   // node -> the object it describes

constexpr uint64_t kRegistrySpace    = 0x10;
constexpr uint64_t kSpaceCamera      = 0x900;
constexpr uint64_t kCameraFromSpace  = 0x18;
constexpr uint64_t kHolderFromCamera = 0x38;
constexpr uint64_t kHolderEye        = 0xC8;

// How far into the entity to diff. Health on this layout is not past 0x400;
// the verified fields stop at 0x1A8 and the block runs to the descriptor
// cluster beyond that.
constexpr uint64_t kScanLen = 0x400;
constexpr int      kSlots   = static_cast<int>(kScanLen / 4);
constexpr int      kMaxEntities = 4096;

HANDLE   g_proc  = nullptr;
uint64_t g_base  = 0;
int      g_runSeconds = 0;
bool     g_consensus = false;
bool     g_whole     = false;

// ---------------------------------------------------------------------------
// Memory access - read only on purpose
// ---------------------------------------------------------------------------

bool ReadMem(uint64_t va, void* out, size_t len)
{
    if (!g_proc || !va)
        return false;
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(va), out, len, &got))
        return false;
    return got == len;
}

template <typename T>
bool Read(uint64_t va, T& out)
{
    return ReadMem(va, &out, sizeof(T));
}

bool PlausiblePointer(uint64_t p)
{
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull && (p & 3) == 0;
}

uint64_t DeobfuscatePointer(uint64_t v, uint64_t key)
{
    const uint64_t doubled = ~v << 1;
    const uint64_t mixed   = ((doubled ^ (v >> 1)) & 0x5555555555555555ull) ^ doubled;
    return mixed ^ key;
}

// ---------------------------------------------------------------------------
// Process setup
// ---------------------------------------------------------------------------

bool EnableDebugPrivilege()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;

    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        CloseHandle(token);
        return false;
    }

    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(token);
    return ok && err == ERROR_SUCCESS;
}

DWORD FindProcessId(const wchar_t* name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

uint64_t ModuleBase(DWORD pid, const wchar_t* name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    uint64_t base = 0;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, name) == 0) {
                base = reinterpret_cast<uint64_t>(me.modBaseAddr);
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return base;
}

// ---------------------------------------------------------------------------
// Entity map walk - the same three hops the ESP makes
// ---------------------------------------------------------------------------

struct Ent {
    uint32_t id   = 0;
    uint64_t addr = 0;
};

bool WalkEntities(std::vector<Ent>& out)
{
    out.clear();

    uint64_t clientApp = 0;
    if (!Read(g_base + kMainAppRva + kMainAppClient, clientApp) || !PlausiblePointer(clientApp))
        return false;

    uint64_t sentinel = 0;
    if (!Read(clientApp + kClientEntityMap + kMapSentinel, sentinel) || !PlausiblePointer(sentinel))
        return false;

    uint64_t node = 0;
    if (!Read(sentinel, node) || !PlausiblePointer(node))
        return true;

    for (int guard = 0; guard < kMaxEntities; ++guard) {
        if (!node || node == sentinel || !PlausiblePointer(node))
            break;

        uint64_t next = 0, key = 0, slotPtr = 0;
        uint32_t id = 0;
        if (!Read(node + kNodeNext, next) || !Read(node + kNodeId, id) ||
            !Read(node + kNodeKey, key) || !Read(node + kNodeSlot, slotPtr))
            break;

        if (PlausiblePointer(slotPtr)) {
            uint64_t slot = 0;
            if (Read(slotPtr, slot) && slot) {
                const uint64_t obj = DeobfuscatePointer(slot, key);
                if (PlausiblePointer(obj)) {
                    Ent e;
                    e.id = id;
                    e.addr = obj;
                    out.push_back(e);
                }
            }
        }
        node = next;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Camera eye - needed only to pick the local player by proximity, which is how
// the ESP does it: a third-person camera sits 30-40 units behind the body and
// nothing else is that close.
// ---------------------------------------------------------------------------

bool ResolveEye(float eye[3])
{
    uint64_t reg = 0, space = 0, camera = 0, holder = 0;
    if (!Read(g_base + kRegistryRva, reg) || !PlausiblePointer(reg))
        return false;
    if (!Read(reg + kRegistrySpace, space) || !PlausiblePointer(space))
        return false;

    uint64_t inner = 0;
    if (!Read(space + kSpaceCamera, inner) || !PlausiblePointer(inner))
        return false;
    if (!Read(inner + kCameraFromSpace, camera) || !PlausiblePointer(camera))
        return false;
    if (!Read(camera + kHolderFromCamera, holder) || !PlausiblePointer(holder))
        return false;

    return ReadMem(holder + kHolderEye, eye, sizeof(float) * 3);
}

// ---------------------------------------------------------------------------
// Candidate guitar
// ---------------------------------------------------------------------------

struct SlotState {
    bool     printed  = false;
    int      changes  = 0;
    uint32_t lastInt  = 0;
};

// Slots that churn by design and must not be reported as findings.
bool SlotIsKnownNoise(int slot)
{
    const uint64_t off = static_cast<uint64_t>(slot) * 4;
    if (off >= 0x1C && off < 0x34)   return true;  // position + velocity
    if (off == kEntityPosition)      return true;
    if (off == kEntityYaw)           return true;
    if (off == kEntityPitch)         return true;
    if (off == 0x00)                 return true;  // tag, flips on state changes
    return false;
}

float AsFloat(const uint8_t* p, int slot)
{
    float f = 0.0f;
    std::memcpy(&f, p + static_cast<uint64_t>(slot) * 4, sizeof(f));
    return f;
}

uint32_t AsU32(const uint8_t* p, int slot)
{
    uint32_t v = 0;
    std::memcpy(&v, p + static_cast<uint64_t>(slot) * 4, sizeof(v));
    return v;
}

// Byte-offset variants, for the whole-memory walk where the address is the
// index and there is no slot numbering.
float SlotFloat(const uint8_t* p, size_t off)
{
    float f = 0.0f;
    std::memcpy(&f, p + off, sizeof(f));
    return f;
}

uint32_t SlotU32(const uint8_t* p, size_t off)
{
    uint32_t v = 0;
    std::memcpy(&v, p + off, sizeof(v));
    return v;
}

void PrintCandidates(const uint8_t* buf, const char* tag)
{
    int shown = 0;
    for (int s = 1; s < kSlots; ++s) {
        if (SlotIsKnownNoise(s))
            continue;
        const float f = AsFloat(buf, s);
        const uint32_t u = AsU32(buf, s);

        const bool plausibleFloat =
            std::isfinite(f) && f > 0.0f && f <= 400.0f &&
            std::fabs(f - std::round(f)) < 0.001f;
        const bool plausibleInt = u > 0 && u <= 400;

        if (!plausibleFloat && !plausibleInt)
            continue;

        std::printf("cand %-8s +0x%03X  f %10.3f   i %u\n",
                    tag, static_cast<unsigned>(static_cast<uint64_t>(s) * 4),
                    static_cast<double>(f), u);
        ++shown;
    }
    if (!shown)
        std::printf("cand %-8s none in [0,400]\n", tag);
}

// ---------------------------------------------------------------------------
// Consensus scan
//
// The differential hunt found nothing on the local player's node or on the
// object it points at, which means one of two things: health is not there, or a
// single body is not enough signal to find it in. This is the second instrument.
//
// Every character in the world is at full health most of the time, so a health
// field has a loud signature: the same value, in a small range, present at the
// same offset on most characters simultaneously. Position and model data do not
// do that. The scan counts, per 4-byte slot, how many characters agree on one
// value between 1 and 200, and prints the slots where the agreement is a
// majority. Then it names the local player's value at those slots, so the one
// that belongs to *him* is obvious the moment he is hurt.
// ---------------------------------------------------------------------------

struct Vote {
    int      slot      = 0;
    int      hitsFloat = 0;
    int      hitsInt   = 0;
    float    fval      = 0.0f;
    uint32_t ival      = 0;
    float    localF    = 0.0f;
    uint32_t localI    = 0;
};

// One contiguous readable block, and where it lives inside the flat blob that
// gets voted on.
struct Region {
    uint64_t addr = 0;
    uint32_t len  = 0;
    uint32_t slot = 0;     // first 4-byte slot of this region in the flat blob
    const char* tag = "";
};

// Layout of the flat per-character blob. The node alone is 0x800, the object it
// points at another 0x800, then up to four objects those point at, 0x400 each.
// A health field that is not on either of the first two levels has to be on one
// of the rest, and this covers all of them in one pass instead of one restart
// per guess.
constexpr uint32_t kDeepNode    = 0x800;
constexpr uint32_t kDeepChild   = 0x800;
constexpr uint32_t kDeepGrand   = 0x400;
constexpr int      kMaxGrand    = 4;
constexpr uint32_t kDeepTotal   = kDeepNode + kDeepChild + kDeepGrand * kMaxGrand;
constexpr int      kDeepSlots   = static_cast<int>(kDeepTotal / 4);
constexpr uint32_t kHealthMax   = 1000;

void ScoreBlobs(const std::vector<std::vector<uint8_t>>& blobs,
                const std::vector<uint32_t>& ids,
                const std::vector<Region>& layout, uint32_t localId)
{
    const int n = static_cast<int>(blobs.size());
    if (n < 3) {
        std::printf("consensus: only %d readable\n", n);
        return;
    }

    const int threshold = (std::max)(3, (n * 6) / 10);
    std::vector<Vote> votes;

    for (int s = 1; s < kDeepSlots; ++s) {
        std::map<float, int> fcounts;
        std::map<uint32_t, int> icounts;

        for (int i = 0; i < n; ++i) {
            const float f = AsFloat(blobs[i].data(), s);
            if (std::isfinite(f) && f >= 1.0f && f <= static_cast<float>(kHealthMax))
                ++fcounts[f];

            const uint32_t u = AsU32(blobs[i].data(), s);
            if (u >= 1 && u <= kHealthMax)
                ++icounts[u];
        }

        Vote best;
        best.slot = s;
        for (const auto& kv : fcounts) {
            if (kv.second > best.hitsFloat) {
                best.hitsFloat = kv.second;
                best.fval = kv.first;
            }
        }
        for (const auto& kv : icounts) {
            if (kv.second > best.hitsInt) {
                best.hitsInt = kv.second;
                best.ival = kv.first;
            }
        }

        if (best.hitsFloat < threshold)
            continue;

        for (int i = 0; i < n; ++i) {
            if (localId && ids[i] != localId)
                continue;
            best.localF = AsFloat(blobs[i].data(), s);
            best.localI = AsU32(blobs[i].data(), s);
            break;
        }

        votes.push_back(best);
    }

    std::sort(votes.begin(), votes.end(), [](const Vote& a, const Vote& b) {
        if (a.hitsFloat != b.hitsFloat)
            return a.hitsFloat > b.hitsFloat;
        return a.slot < b.slot;
    });

    std::printf("consensus   %d/%d agreement, %zu voting floats\n",
                threshold, n, votes.size());
    std::printf("%-6s %-10s %-22s %-14s %s\n",
                "region", "offset", "float (votes)", "local f", "local i");

    int shown = 0;
    for (const auto& v : votes) {
        if (shown++ >= 60)
            break;

        const Region* home = &layout.front();
        for (const auto& r : layout) {
            if (static_cast<uint32_t>(v.slot) >= r.slot &&
                static_cast<uint32_t>(v.slot) < r.slot + r.len / 4)
                home = &r;
        }
        const uint64_t rel =
            static_cast<uint64_t>(v.slot - static_cast<int>(home->slot)) * 4;

        std::printf("%-6s +0x%03X     %10.3f x %-9d   %10.3f     %u\n",
                    home->tag,
                    static_cast<unsigned>(rel),
                    static_cast<double>(v.fval), v.hitsFloat,
                    static_cast<double>(v.localF), v.localI);
    }
    if (!shown)
        std::printf("(none - nothing holds a shared value in [1,%u] on a majority)\n",
                    static_cast<unsigned>(kHealthMax));
    std::printf("\n");
}

void ConsensusScan(const std::vector<Ent>& ents, uint32_t localId)
{
    struct Char {
        uint32_t id;
        uint64_t addr;
    };
    std::vector<Char> chars;
    for (const auto& e : ents) {
        float h = 0.0f;
        if (!Read(e.addr + kEntityHeight, h))
            continue;
        if (!(h >= 5.0f && h <= 40.0f))
            continue;
        chars.push_back({e.id, e.addr});
        if (chars.size() >= 96)
            break;
    }

    std::printf("consensus: %zu candidate entities\n", chars.size());
    if (chars.size() < 3) {
        std::printf("consensus: need at least 3, try again in a match\n");
        return;
    }

    std::vector<std::vector<uint8_t>> blobs;
    std::vector<uint32_t> ids;

    for (const auto& c : chars) {
        std::vector<Region> layout;
        std::vector<uint8_t> flat(static_cast<size_t>(kDeepTotal), 0);

        // Level 1: the replication node.
        uint32_t cursor = 0;
        if (!ReadMem(c.addr, flat.data() + cursor, kDeepNode))
            continue;
        layout.push_back({c.addr, kDeepNode, cursor / 4, "node"});
        cursor += kDeepNode;

        // Level 2: the object the node points at from +0x08.
        uint64_t child = 0;
        if (!Read(c.addr + kEntityChild, child) || !PlausiblePointer(child))
            continue;
        if (!ReadMem(child, flat.data() + cursor, kDeepChild))
            continue;
        layout.push_back({child, kDeepChild, cursor / 4, "obj"});
        cursor += kDeepChild;

        // Level 3: up to four objects that object points at, found by scanning
        // its first 0x200 for pointers. BigWorld keeps component and property
        // tables behind exactly this kind of hop.
        int taken = 0;
        for (uint32_t probe = 0; probe < 0x200 && taken < kMaxGrand; probe += 8) {
            uint64_t p = 0;
            if (!Read(child + probe, p) || !PlausiblePointer(p))
                continue;
            if (p == c.addr || p == child)
                continue;

            bool dup = false;
            for (const auto& r : layout) {
                if (r.addr == p) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;

            if (!ReadMem(p, flat.data() + cursor, kDeepGrand))
                continue;
            layout.push_back({p, kDeepGrand, cursor / 4, "sub"});
            cursor += kDeepGrand;
            ++taken;
        }

        blobs.push_back(std::move(flat));
        ids.push_back(c.id);
        if (blobs.size() == 1) {
            // One layout describes every character only if the hop chain is
            // stable. Print it so a mismatch is visible rather than silent.
            std::printf("consensus layout:");
            for (const auto& r : layout)
                std::printf("  %s@0x%llX", r.tag,
                            static_cast<unsigned long long>(r.addr));
            std::printf("\n");
        }
    }

    // The layout of the first character is the reporting map. Offsets are
    // relative to whatever region they landed in, so the same physical field
    // prints the same number across characters as long as the chain holds.
    std::vector<Region> report = {
        {0, kDeepNode,  0,                        "node"},
        {0, kDeepChild, kDeepNode / 4,            "obj"},
        {0, kDeepGrand, (kDeepNode + kDeepChild) / 4 + 0, "sub0"},
        {0, kDeepGrand, (kDeepNode + kDeepChild) / 4 + kDeepGrand / 4, "sub1"},
        {0, kDeepGrand, (kDeepNode + kDeepChild) / 4 + 2 * (kDeepGrand / 4), "sub2"},
        {0, kDeepGrand, (kDeepNode + kDeepChild) / 4 + 3 * (kDeepGrand / 4), "sub3"},
    };

    ScoreBlobs(blobs, ids, report, localId);
}

// ---------------------------------------------------------------------------
// Whole-memory damage diff
//
// Neither the node nor anything it points at holds health, so the struct - level
// hunt is done. This is the instrument that does not care about the struct.
//
// F8 once at full health: snapshot every writable committed region in the
// process. Take damage. F8 again: re-read the same regions and report every
// 4-byte slot whose float fell, inside a sane health range. Each slot is read
// twice a quarter second apart and kept only if both reads agree, which throws
// out clocks, animation blend weights and anything else that is still moving.
//
// Nothing here needs an offset, a struct layout or a guess. It needs one clean
// damage event.
// ---------------------------------------------------------------------------

struct MemRegion {
    uint64_t              base = 0;
    size_t                size = 0;
    std::vector<uint8_t>  bytes;
};

constexpr size_t kMaxRegion     = 128ull * 1024ull * 1024ull;
constexpr size_t kMaxTotalRead  = 1536ull * 1024ull * 1024ull;
constexpr size_t kMaxHits       = 400;

void MapWritable(std::vector<MemRegion>& out)
{
    out.clear();
    size_t total = 0;
    uint64_t addr = 0x10000;

    MEMORY_BASIC_INFORMATION mbi{};
    while (VirtualQueryEx(g_proc, reinterpret_cast<LPCVOID>(addr), &mbi,
                          sizeof(mbi)) == sizeof(mbi)) {
        const uint64_t base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        const size_t   size = static_cast<size_t>(mbi.RegionSize);

        if (mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) &&
            (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)) &&
            size <= kMaxRegion) {
            if (total + size <= kMaxTotalRead) {
                MemRegion r;
                r.base = base;
                r.size = size & ~static_cast<size_t>(3);
                out.push_back(std::move(r));
                total += r.size;
            }
        }

        const uint64_t next = base + mbi.RegionSize;
        if (next <= addr)
            break;
        addr = next;
        if (addr < 0x10000)
            break;
    }

    std::printf("whole: %zu writable regions, %.1f MB\n", out.size(),
                static_cast<double>(total) / (1024.0 * 1024.0));
}

bool WholeCapture(std::vector<MemRegion>& regions)
{
    MapWritable(regions);
    if (regions.empty()) {
        std::printf("whole: no readable regions\n");
        return false;
    }

    size_t ok = 0;
    for (auto& r : regions) {
        r.bytes.assign(r.size, 0);
        if (ReadMem(r.base, r.bytes.data(), r.size))
            ++ok;
        else
            r.size = 0;
    }
    std::printf("whole: baseline %zu/%zu regions captured\n", ok, regions.size());
    return ok != 0;
}

bool WholeCompare(const std::vector<MemRegion>& regions)
{
    struct Hit {
        uint64_t addr;
        float    before;
        float    after;
        uint32_t ibefore;
        uint32_t iafter;
    };

    std::vector<Hit> hits;
    std::vector<uint8_t> a, b;
    size_t compared = 0;

    for (const auto& r : regions) {
        if (!r.size)
            continue;

        a.assign(r.size, 0);
        if (!ReadMem(r.base, a.data(), r.size))
            continue;
        Sleep(250);
        b.assign(r.size, 0);
        if (!ReadMem(r.base, b.data(), r.size))
            continue;
        ++compared;

        for (size_t off = 0; off + 4 <= r.size; off += 4) {
            // Settled: both fresh reads agree, so this is not animating.
            if (std::memcmp(a.data() + off, b.data() + off, 4) != 0)
                continue;

            const float before = SlotFloat(r.bytes.data(), off);
            const float after  = SlotFloat(a.data(), off);

            if (!std::isfinite(before) || !std::isfinite(after))
                continue;
            if (before < 1.0f || before > 1000.0f)
                continue;
            if (after < 0.0f || after > 1000.0f)
                continue;
            if (after >= before - 0.001f)
                continue;

            Hit h;
            h.addr    = r.base + off;
            h.before  = before;
            h.after   = after;
            h.ibefore = SlotU32(r.bytes.data(), off);
            h.iafter  = SlotU32(a.data(), off);
            hits.push_back(h);

            if (hits.size() >= kMaxHits * 4)
                break;
        }
    }

    std::printf("whole: compared %zu regions, %zu candidates\n", compared, hits.size());

    // A health field is one address, and a lot of unrelated counters also fall.
    // Sorting by proportional drop puts a full bar losing a chunk near the top.
    std::sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) {
        const float xr = (x.before - x.after) / (x.before > 0 ? x.before : 1.0f);
        const float yr = (y.before - y.after) / (y.before > 0 ? y.before : 1.0f);
        return xr > yr;
    });

    std::printf("%-16s %11s %11s %9s   %s\n",
                "address", "before", "after", "drop", "ints");

    size_t shown = 0;
    for (const auto& h : hits) {
        if (shown++ >= kMaxHits)
            break;
        std::printf("hit 0x%012llX  %11.3f %11.3f %9.3f   %u -> %u\n",
                    static_cast<unsigned long long>(h.addr),
                    static_cast<double>(h.before),
                    static_cast<double>(h.after),
                    static_cast<double>(h.before - h.after),
                    h.ibefore, h.iafter);
    }
    if (!shown)
        std::printf("(none - nothing settled and fell in [1,1000])\n");
    return !hits.empty();
}

// Diff one region against its previous snapshot and report every slot that
// moved. noiseFilter is only true for the entity itself, where position,
// velocity and the two aim angles churn by design.
uint32_t DiffRegion(const char* tag, const std::vector<uint8_t>& prev,
                    const std::vector<uint8_t>& cur, std::vector<SlotState>& st,
                    bool noiseFilter, double t)
{
    uint32_t printed = 0;
    for (int s = 1; s < kSlots; ++s) {
        const uint64_t off = static_cast<uint64_t>(s) * 4;
        if (std::memcmp(prev.data() + off, cur.data() + off, 4) == 0)
            continue;

        const float of = AsFloat(prev.data(), s);
        const float nf = AsFloat(cur.data(), s);
        const uint32_t ou = AsU32(prev.data(), s);
        const uint32_t nu = AsU32(cur.data(), s);

        ++st[s].changes;

        if (noiseFilter && SlotIsKnownNoise(s))
            continue;
        if (st[s].changes > 6)
            continue;

        std::printf("chg  %s+0x%03X  f %12.3f -> %12.3f   i %u -> %u   t=%.2fs%s\n",
                    tag,
                    static_cast<unsigned>(off),
                    static_cast<double>(of), static_cast<double>(nf),
                    ou, nu, t,
                    st[s].changes == 1 ? "   <-- first change" : "");
        ++printed;
    }
    return printed;
}

void Usage()
{
    std::printf(
        "\nhealthprobe - differential health finder for ROS Legacy  (v4)\n\n"
        "  healthprobe [process] [--seconds N] [--id N] [--consensus] [--whole]\n\n"
        "  default process is ros64.exe. --id forces the entity id to watch\n"
        "  instead of picking the nearest body to the camera.\n\n"
        "  --consensus  one-shot: list every slot where most characters share\n"
        "               the same small value, with the local player's value.\n\n"
        "  --whole      damage diff without any struct knowledge. F8 baselines\n"
        "               the whole process at full health, F9 after damage prints\n"
        "               every settled float that fell.\n\n"
        "  F8   whole mode: capture baseline at full health\n"
        "  F9   whole mode: compare to baseline, list what fell\n"
        "  F12  quit\n\n"
        "Read-only. Needs elevation with SeDebugPrivilege.\n\n");
}

int Run(const wchar_t* processName, uint32_t forcedId)
{
    // Unbuffered: the whole point is that a run interrupted by a kill still has
    // every line that reached the log.
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    if (!EnableDebugPrivilege()) {
        std::printf("SeDebugPrivilege could not be enabled - run elevated\n");
        return 1;
    }

    const DWORD pid = FindProcessId(processName);
    if (!pid) {
        std::printf("%ls is not running\n", processName);
        return 1;
    }

    g_proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE,
                         FALSE, pid);
    if (!g_proc) {
        std::printf("OpenProcess failed: %lu\n", GetLastError());
        return 1;
    }
    g_base = ModuleBase(pid, processName);
    if (!g_base) {
        std::printf("module base unresolved\n");
        return 1;
    }

    float eye[3]{};
    const bool haveEye = ResolveEye(eye);
    std::printf("healthprobe  pid %lu  base 0x%llX  eye %s\n", pid,
                static_cast<unsigned long long>(g_base),
                haveEye ? "ok" : "unresolved");
    if (haveEye)
        std::printf("eye (%.2f %.2f %.2f)\n",
                    static_cast<double>(eye[0]), static_cast<double>(eye[1]),
                    static_cast<double>(eye[2]));

    std::vector<Ent> ents;

    if (g_whole) {
        // Two keys, one job each. F8 is always "this is the before". F9 is
        // always "compare to that". No hidden state, so a death and requeue
        // costs one extra F8 instead of a wrong baseline nobody can see.
        std::vector<MemRegion> regions;
        std::printf("whole: ready. F8 = baseline at full health, F9 = compare "
                    "after damage, F12 = quit.\n");

        const ULONGLONG wstart = GetTickCount64();
        ULONGLONG lastKey = 0;
        bool haveBaseline = false;

        while (true) {
            const ULONGLONG now = GetTickCount64();
            if (g_runSeconds > 0 &&
                now - wstart > static_cast<ULONGLONG>(g_runSeconds) * 1000ULL) {
                std::printf("run time limit reached\n");
                break;
            }
            if ((GetAsyncKeyState(VK_F12) & 0x8000) && now - lastKey > 250) {
                lastKey = now;
                std::printf("F12 quit\n");
                break;
            }

            if ((GetAsyncKeyState(VK_F8) & 0x8000) && now - lastKey > 400) {
                lastKey = now;
                std::printf("==== F8 baseline  t=%.2fs\n",
                            static_cast<double>(now - wstart) / 1000.0);
                if (!WholeCapture(regions)) {
                    std::printf("whole: capture failed\n");
                    break;
                }
                haveBaseline = true;
                std::printf("whole: baseline held. take damage, then F9.\n");
            }

            if ((GetAsyncKeyState(VK_F9) & 0x8000) && now - lastKey > 400) {
                lastKey = now;
                std::printf("==== F9 compare  t=%.2fs\n",
                            static_cast<double>(now - wstart) / 1000.0);
                if (!haveBaseline) {
                    std::printf("whole: no baseline yet - press F8 at full "
                                "health first\n");
                } else {
                    WholeCompare(regions);
                }
            }

            Sleep(80);
        }
        CloseHandle(g_proc);
        return 0;
    }

    if (!WalkEntities(ents)) {
        std::printf("entity map unresolved - is a world loaded?\n");
        return 1;
    }
    std::printf("entities %zu\n", ents.size());

    uint32_t targetId = forcedId;
    uint64_t targetAddr = 0;

    std::vector<uint8_t> prev(kScanLen, 0);
    std::vector<uint8_t> cur(kScanLen, 0);
    std::vector<SlotState> state(kSlots);
    bool havePrev = false;

    // The entity node is the replication record, not the whole character. A
    // health value that does not live on the node will live on the object it
    // points at from +0x08, so that region is diffed too. Pointers and engine
    // bookkeeping churn there, so the noise filter is off and the per-slot
    // print cap does the limiting.
    std::vector<uint8_t> prevHeap(kScanLen, 0);
    std::vector<uint8_t> curHeap(kScanLen, 0);
    std::vector<SlotState> heapState(kSlots);
    uint64_t heapAddr = 0;
    bool haveHeapPrev = false;

    const ULONGLONG start = GetTickCount64();
    ULONGLONG lastHeartbeat = start;
    ULONGLONG lastPick = 0;
    ULONGLONG lastScan = 0;
    ULONGLONG lastF8 = 0, lastF9 = 0, lastF12 = 0;
    uint32_t printedTotal = 0;
    uint64_t tick = 0;

    while (true) {
        const ULONGLONG now = GetTickCount64();
        if (g_runSeconds > 0 && now - start > static_cast<ULONGLONG>(g_runSeconds) * 1000ULL) {
            std::printf("run time limit reached\n");
            break;
        }

        if ((GetAsyncKeyState(VK_F12) & 0x8000) && now - lastF12 > 250) {
            lastF12 = now;
            std::printf("F12 quit\n");
            break;
        }

        if (!WalkEntities(ents)) {
            std::printf("walk failed - world may have unloaded\n");
            Sleep(250);
            continue;
        }

        // Pick the target if it is missing. Re-pick at most once a second so a
        // body that died and respawned gets followed instead of watched forever.
        bool found = false;
        for (const auto& e : ents) {
            if (e.id == targetId) {
                found = true;
                if (e.addr != targetAddr) {
                    targetAddr = e.addr;
                    std::printf("target id %u rebased 0x%llX\n", targetId,
                                static_cast<unsigned long long>(targetAddr));
                    havePrev = false;
                }
                break;
            }
        }

        if ((!found || !targetId) && now - lastPick > 1000) {
            lastPick = now;
            float best = 1.0e9f;
            float bestHeight = 0.0f;
            uint32_t bestId = 0;
            uint64_t bestAddr = 0;
            bool bestIsChar = false;
            for (const auto& e : ents) {
                float pos[3]{};
                if (!ReadMem(e.addr + kEntityPosition, pos, sizeof(pos)))
                    continue;
                float h = 0.0f;
                if (!Read(e.addr + kEntityHeight, h))
                    continue;
                if (!(h >= 5.0f && h <= 40.0f))
                    continue;
                // A character is 20 units tall, some 14; scenery and vehicles sit
                // at 15. The camera parks behind whatever body it belongs to, so
                // "nearest" alone can hand back a vehicle the player is standing
                // next to. Prefer anything character-shaped.
                const bool isChar = (h >= 17.0f && h <= 22.0f) || (h >= 13.0f && h < 16.0f);
                if (bestIsChar && !isChar)
                    continue;
                float d = 0.0f;
                if (haveEye) {
                    const float dx = pos[0] - eye[0];
                    const float dy = pos[1] - eye[1];
                    const float dz = pos[2] - eye[2];
                    d = std::sqrt(dx * dx + dy * dy + dz * dz);
                }
                if (!bestIsChar && isChar)
                    best = 1.0e9f;
                if (d < best) {
                    best = d;
                    bestId = e.id;
                    bestAddr = e.addr;
                    bestHeight = h;
                    bestIsChar = isChar;
                }
            }
            if (bestId && bestId != targetId) {
                targetId = bestId;
                targetAddr = bestAddr;
                havePrev = false;
                std::printf("target picked id %u  addr 0x%llX  height %.1f  dist %.1fu%s\n",
                            targetId, static_cast<unsigned long long>(targetAddr),
                            static_cast<double>(bestHeight),
                            static_cast<double>(best > 1.0e8f ? -1.0f : best),
                            bestIsChar ? "  char" : "  non-char");
            }
        }

        // --consensus is a one-shot instrument: it needs a populated world and
        // the local player's id, then it prints and exits.
        if (g_consensus && targetId) {
            ConsensusScan(ents, targetId);
            break;
        }

        if (!targetId || !targetAddr) {
            // Silent waiting looks identical to a hung process when the log is
            // the only view, so say once every few seconds that the map is up
            // but nothing has been classified yet.
            if (now - lastHeartbeat > 3000) {
                lastHeartbeat = now;
                std::printf("waiting: entities %zu, no character with a plausible height yet\n",
                            ents.size());
            }
            Sleep(200);
            continue;
        }

        if (!ReadMem(targetAddr, cur.data(), kScanLen)) {
            std::printf("target read failed\n");
            Sleep(200);
            continue;
        }

        const double t = (now - start) / 1000.0;

        if (!havePrev) {
            prev = cur;
            havePrev = true;
            std::printf("baseline captured for id %u  node 0x%llX\n", targetId,
                        static_cast<unsigned long long>(targetAddr));
            lastScan = 0;
        } else {
            printedTotal += DiffRegion("E", prev, cur, state, true, t);
            prev = cur;
        }

        // Second region: whatever the node points at from +0x08. On this layout
        // that is the object the replication record describes, and it is where
        // anything the node does not carry - health included - would live.
        uint64_t child = 0;
        if (Read(targetAddr + kEntityChild, child) && PlausiblePointer(child)) {
            if (child != heapAddr) {
                heapAddr = child;
                haveHeapPrev = false;
                std::printf("heap child 0x%llX  t=%.2fs\n",
                            static_cast<unsigned long long>(heapAddr), t);
            }
            if (ReadMem(heapAddr, curHeap.data(), kScanLen)) {
                if (!haveHeapPrev) {
                    prevHeap = curHeap;
                    haveHeapPrev = true;
                } else {
                    printedTotal += DiffRegion("H", prevHeap, curHeap, heapState, false, t);
                    prevHeap = curHeap;
                }
            }
        }

        // A periodic snapshot keeps the "what was it before" half of the
        // experiment recoverable even if nobody pressed F9.
        if (now - lastScan > 5000) {
            lastScan = now;
            std::printf("-- snapshot id %u  t=%.1fs\n", targetId, (now - start) / 1000.0);
            PrintCandidates(cur.data(), "id");
            if (haveHeapPrev)
                PrintCandidates(curHeap.data(), "heap");
        }

        if ((GetAsyncKeyState(VK_F8) & 0x8000) && now - lastF8 > 250) {
            lastF8 = now;
            std::printf("==== MARKER  t=%.2fs  id %u\n", (now - start) / 1000.0, targetId);
        }

        if ((GetAsyncKeyState(VK_F9) & 0x8000) && now - lastF9 > 250) {
            lastF9 = now;
            std::printf("==== F9 SNAPSHOT  t=%.2fs  id %u\n", (now - start) / 1000.0, targetId);
            PrintCandidates(cur.data(), "now");
        }

        if (now - lastHeartbeat > 2000) {
            lastHeartbeat = now;
            std::printf("tick %llu  id %u  node 0x%llX  child 0x%llX  entities %zu  findings %u  t=%.1fs\n",
                        static_cast<unsigned long long>(tick), targetId,
                        static_cast<unsigned long long>(targetAddr),
                        static_cast<unsigned long long>(heapAddr),
                        ents.size(), printedTotal, (now - start) / 1000.0);
        }

        ++tick;
        Sleep(80);
    }

    CloseHandle(g_proc);
    return 0;
}

}  // namespace

// Outside the anonymous namespace on purpose: an internal-linkage main is not
// the entry point, and the CRT reports it as an unresolved external.
int main(int argc, char** argv)
{
    wchar_t procBuf[128] = L"ros64.exe";
    uint32_t forcedId = 0;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            g_runSeconds = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--id") == 0 && i + 1 < argc) {
            forcedId = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--consensus") == 0) {
            g_consensus = true;
        } else if (std::strcmp(argv[i], "--whole") == 0) {
            g_whole = true;
        } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            Usage();
            return 0;
        } else if (argv[i][0] != '-') {
            MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, procBuf,
                                static_cast<int>(sizeof(procBuf) / sizeof(procBuf[0])));
        }
    }

    return Run(procBuf, forcedId);
}
