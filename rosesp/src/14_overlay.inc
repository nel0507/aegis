// ---------------------------------------------------------------------------
// Overlay
// ---------------------------------------------------------------------------

struct WindowSearch {
    DWORD pid = 0;
    HWND best = nullptr;
    LONG area = 0;
};

BOOL CALLBACK FindGameWindow(HWND hwnd, LPARAM lp)
{
    auto* ws = reinterpret_cast<WindowSearch*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ws->pid || !IsWindowVisible(hwnd))
        return TRUE;

    RECT r{};
    if (!GetClientRect(hwnd, &r))
        return TRUE;
    const LONG w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0)
        return TRUE;
    if (w * h > ws->area) {
        ws->area = w * h;
        ws->best = hwnd;
    }
    return TRUE;
}

// The overlay renders through Direct3D 11 so Dear ImGui can drive it. GDI was
// fine for drawing six rectangles and it is hopeless for a menu: no scrollbars,
// no sliders, no font scaling. The swap chain stays on the bitblt model
// (DXGI_SWAP_EFFECT_DISCARD, one buffer) because a flip-model chain cannot be
// colour-keyed, and the colour key is what makes the window transparent.
struct Overlay {
    HWND hwnd = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain* swap = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    int width = 0;
    int height = 0;
    bool imgui = false;
};

constexpr wchar_t kOverlayClass[] = L"RosEspOverlay";

// The menu is the only thing that ever needs the mouse, so the window is
// click-through and unfocusable until it opens.
bool g_menuOpen = false;
std::atomic<bool> g_requestExit{ false };
bool g_menuKeyHeld = false;
char g_attachStatus[64] = "Starting...";
bool g_exitKeyHeld = false;
bool g_espToggleKeyHeld = false;
bool g_espHoldDown = false;
bool g_silentToggled = false;
bool g_silentKeyPrev = false;

// Fast Drop runtime. Drives the NeoX collision.character physics controller via
// .data PyMethodDef / PyGetSetDef hooks (setWalkDirection, setFallSpeed,
// setGravity, verticalVelocity setter) with optional mouse+W dive assist.
enum : uint32_t {
    kFastDropSlotWalk   = 1u << 0,
    kFastDropSlotFall   = 1u << 1,
    kFastDropSlotGrav   = 1u << 2,
    kFastDropSlotVVel   = 1u << 3,
    kFastDropSlotVelInt = 1u << 4,
    kFastDropSlotAll    = kFastDropSlotWalk | kFastDropSlotFall |
                          kFastDropSlotGrav | kFastDropSlotVVel |
                          kFastDropSlotVelInt,
};

bool     g_fastDropKeyHeld = false;
bool     g_fastDropActive = false;      // Character physics boost or dive input active
bool     g_fastDropAnyWrite = false;    // at least one physics boost or dive input went out
float    g_fastDropBaseRate = 0.0f;     // m/s at the moment the drop engaged
float    g_fastDropPeakRate = 0.0f;     // m/s, highest reading while dropping
int      g_fastDropWrites = 0;          // dive input frames pushed
char     g_fastDropStatus[192] = "off";
char     g_fastDropHookStatus[128] = "idle";
uint32_t g_fastDropHookMask = 0;
uint32_t g_fastDropWalkCalls = 0;
uint32_t g_fastDropWalkMods = 0;
uint32_t g_fastDropFallCalls = 0;
uint32_t g_fastDropFallMods = 0;
uint32_t g_fastDropGravCalls = 0;
uint32_t g_fastDropGravMods = 0;
uint32_t g_fastDropVVelCalls = 0;
uint32_t g_fastDropVVelMods = 0;
uint32_t g_fastDropRestores = 0;
uint32_t g_fastDropDistSkips = 0;
float    g_fastDropLastOrigFall = 0.0f;
float    g_fastDropLastAppliedFall = 0.0f;
float    g_fastDropLastOrigGrav = 0.0f;
float    g_fastDropLastOrigWalkY = 0.0f;
float    g_fastDropLastOrigVVel = 0.0f;

// Resolves local airborne phase using live Character fallSpeed telemetry as
// a canopy fallback: ros64.exe keeps fallPhase > 0 even after the parachute
// opens (where fallSpeed drops to 60..96 vs ~570 in freefall).
inline int EffectiveFastDropAirPhase(int entityAirPhase)
{
    if (entityAirPhase == 2 &&
        g_fastDropLastOrigFall > 0.5f && g_fastDropLastOrigFall < 220.0f)
        return 3;
    return entityAirPhase;
}

int   g_fastDropSign = 1;             // +1 = positive mouse dy looks down
float g_fastDropLastStepDeg = 0.0f;   // "down" degrees the last push asked for
float g_fastDropPrevPitchDeg = 0.0f;  // pitch read back after that push
bool  g_fastDropHavePrevPitch = false;
int   g_fastDropWrongWay = 0;         // consecutive pushes that moved the wrong way
bool  g_fastDropSignLogged = false;
bool  g_fastDropWCtrl = false;        // W is down because we put it down
int   g_fastDropLastPhase = -1;       // phase of the previous frame, for the log
ULONGLONG g_fastDropLogMs = 0;

struct Settings;
void FastDropReleaseInputs(const char* why);
void DisarmFastDropHook(const Settings& s);
void ShutdownFastDropHook();

// Fast Speed runtime (strictly isolated horizontal movement multiplier).
bool      g_fastSpeedKeyHeld = false;
bool      g_fastSpeedActive = false;
char      g_fastSpeedStatus[160] = "off";
uint32_t  g_fastSpeedCalls = 0;
uint32_t  g_fastSpeedMods = 0;
uint32_t  g_fastSpeedVelIntCalls = 0;
uint32_t  g_fastSpeedRestores = 0;
uint32_t  g_fastSpeedNoFallClamps = 0;
bool      g_fastSpeedNoFallActive = false;
float     g_fastSpeedOrigMps = 0.0f;
float     g_fastSpeedAppliedMps = 0.0f;
bool      g_fastSpeedPrevActive = false;
float     g_fastSpeedPrevMult = 1.0f;
ULONGLONG g_fastSpeedLogMs = 0;
void DisarmFastSpeed(const Settings& s);
