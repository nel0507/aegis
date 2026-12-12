// ---------------------------------------------------------------------------
// Memory access
// ---------------------------------------------------------------------------

HANDLE g_proc = nullptr;
bool   g_writeOk = false;      // handle carries PROCESS_VM_WRITE
bool   g_allowWrites = false;  // silent aim is on this frame
uint64_t g_base = 0;
uint64_t g_imageLo = 0;
uint64_t g_imageHi = 0;

bool ReadMem(uint64_t va, void* out, size_t len)
{
    if (!g_proc || !va)
        return false;
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(va), out, len, &got))
        return false;
    return got == len;
}

// Two features write to the game, both narrow and both reversible: silent aim
// rewrites the local player's aim angles for the length of a single click and
// restores them immediately, and the skin changer rewrites an archetype's model
// name - or one body's descriptor pointer - and puts the original back on
// disable. Everything else reads.
//
// The gate is the feature switch, not the handle. Write rights are requested
// when the process is opened because a handle cannot be upgraded later, but this
// function refuses every write while both features are off - so a normal ESP run
// touches nothing, whatever rights the handle happens to carry.
bool WriteMem(uint64_t va, const void* src, size_t len)
{
    if (!g_proc || !g_writeOk || !g_allowWrites || !va)
        return false;
    SIZE_T put = 0;
    if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), src, len, &put))
        return false;
    return put == len;
}

template <typename T>
bool Read(uint64_t va, T& out)
{
    return ReadMem(va, &out, sizeof(T));
}

// A pointer that survives the range check is either inside the module image or
// somewhere in the process heap. Both are above 0x10000 and below the user
// address limit; anything else is corruption or a stale node.
// Set by --seconds; zero means run until the game exits or F12 is pressed.
int g_runSeconds = 0;

// --force means "start and stay up even without the game": it tolerates a
// failed SeDebugPrivilege and keeps the process alive in standby waiting for
// the game to appear. It is what launch.ps1 passes on every relaunch.
bool g_forceStart = false;

// --pin is the separate, deliberate "paint over every window" switch, for a
// verification run where a screenshot has to show the boxes while another
// window owns the foreground. It used to be the same flag as --force, which
// meant every launch silently disabled the foreground gate.
bool g_pinOverlay = false;

// --debug prints one line per classified character each second, so a wrong box
// can be traced back to the id, tag and signal that put it on the screen.
bool g_debugEntities = false;

// --teamsnap writes the raw record of every character twice, eight seconds
// apart, so a team field can be found by diffing instead of by guessing.
bool g_teamSnap = false;

// Heartbeat state: how many boxes went to the screen last frame, and when the
// last report line was written.
int g_lastOnScreen = 0;
ULONGLONG g_lastReport = 0;
ULONGLONG g_lastDiag = 0;
