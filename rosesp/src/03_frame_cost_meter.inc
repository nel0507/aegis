// ---------------------------------------------------------------------------
// Frame cost meter
// ---------------------------------------------------------------------------
// Most of this process's CPU goes into ReadProcessMemory pointer walks, so
// "the overlay feels heavy" has to be split per stage or every optimisation is
// a guess. Six QPC reads and one print a second cost less than the printf.
enum PerfSlot : int {
    PERF_ENT = 0,   // camera resolve + entity collection
    PERF_SKEL,      // scene skeleton walk
    PERF_RIDE,      // rider / seat resolution
    PERF_TICK,      // silent aim + aimbot + render + present
    PERF_TOTAL,     // whole frame body
    PERF_SLOT_COUNT
};

double g_perfAcc[PERF_SLOT_COUNT]{};
double g_perfMax[PERF_SLOT_COUNT]{};
int    g_perfFrames = 0;
double g_perfWinStart = 0.0;
double g_perfCpuStart = 0.0;
double g_qpcInvFreq = 0.0;

inline double QpcSec()
{
    if (g_qpcInvFreq <= 0.0) {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        g_qpcInvFreq = f.QuadPart > 0 ? 1.0 / static_cast<double>(f.QuadPart) : 1e-7;
    }
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * g_qpcInvFreq;
}

inline void PerfAddSlot(int slot, double sec)
{
    g_perfAcc[slot] += sec;
    if (sec > g_perfMax[slot])
        g_perfMax[slot] = sec;
}

// Kernel + user time of this process, in seconds. GetProcessTimes is cheap and
// reports 100 ns units, which is finer than the one-second window it feeds.
double ProcessCpuSeconds()
{
    FILETIME created{}, exited{}, kern{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kern, &user))
        return 0.0;
    auto ft = [](const FILETIME& t) {
        ULARGE_INTEGER v{};
        v.LowPart = t.dwLowDateTime;
        v.HighPart = t.dwHighDateTime;
        return static_cast<double>(v.QuadPart) * 1e-7;
    };
    return ft(kern) + ft(user);
}

bool PlausiblePointer(uint64_t p)
{
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFull && (p & 3) == 0;
}

// The entity pointer is stored obfuscated. The game computes it identically in
// ClientApp::enterEntity (0x1401AAB80) and in BigWorld::entitiesInCamera
// (0x1401C6C80), so there is exactly one correct inverse:
//
//   obf = ((((~v << 1) ^ (v >> 1)) & 0x5555555555555555) ^ (~v << 1)) ^ key
//
// with v the slot value and key the node's key. Note the masks operate on the
// pre-shift value; reproducing the shift order matters, a reordered version
// produces plausible-looking pointers that read as garbage.
uint64_t DeobfuscatePointer(uint64_t v, uint64_t key)
{
    const uint64_t doubled = ~v << 1;
    const uint64_t mixed   = ((doubled ^ (v >> 1)) & 0x5555555555555555ull) ^ doubled;
    return mixed ^ key;
}
