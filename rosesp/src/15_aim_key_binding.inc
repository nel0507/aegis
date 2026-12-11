// ---------------------------------------------------------------------------
// Aim key binding
//
// The old control was a raw VK slider, which meant knowing that 0x05 is mouse 4
// and 0x02 is the right button. This arms a capture instead: click bind, press
// whatever you want, and the overlay reads it out of the keyboard state. The
// armed flag is one-shot UI state, so it lives here rather than in Settings -
// nothing about it should survive a save.
// ---------------------------------------------------------------------------

bool g_bindArmed = false;
int  g_bindTarget = 0;        // 0 = aim key, 1 = trigger key
bool g_bindRelease = false;   // swallow the click that armed the capture
bool g_bindDown[256] = {};    // keys already held when the capture armed
ULONGLONG g_bindReadyAtMs = 0;

// Screenshot request state. The capture itself happens after the frame that
// contains the menu has been presented, so the pixels on screen are the pixels
// in the file.
bool      g_screenshotPending = false;
bool      g_screenshotKeyHeld = false;
bool      g_screenshotForcedMenu = false;   // menu drawn only for this capture
ULONGLONG g_screenshotToastUntilMs = 0;
char      g_screenshotToast[128] = {};

std::string ScreenshotDir();

void ArmKeyBind(int target)
{
    g_bindTarget = target;
    g_bindArmed = true;
    g_bindRelease = true;
    g_bindReadyAtMs = 0;

    // Anything already held is not the answer. Once a held key is released,
    // PollAimKeyBind clears its slot so it can be pressed intentionally (e.g. LMB).
    for (int vk = 0; vk < 256; ++vk)
        g_bindDown[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
}

const char* KeyName(int vk)
{
    switch (vk) {
    case 0x00:         return "none";
    case VK_LBUTTON:   return "left mouse";
    case VK_RBUTTON:   return "right mouse";
    case VK_MBUTTON:   return "middle mouse";
    case VK_XBUTTON1:  return "mouse 4";
    case VK_XBUTTON2:  return "mouse 5";
    case VK_SHIFT:     return "shift";
    case VK_CONTROL:   return "ctrl";
    case VK_MENU:      return "alt";
    case VK_LSHIFT:    return "left shift";
    case VK_RSHIFT:    return "right shift";
    case VK_LCONTROL:  return "left ctrl";
    case VK_RCONTROL:  return "right ctrl";
    case VK_LMENU:     return "left alt";
    case VK_RMENU:     return "right alt";
    case VK_SPACE:     return "space";
    case VK_TAB:       return "tab";
    case VK_CAPITAL:   return "caps lock";
    case VK_INSERT:    return "insert";
    case VK_DELETE:    return "delete";
    case VK_HOME:      return "home";
    case VK_END:       return "end";
    case VK_PRIOR:     return "page up";
    case VK_NEXT:      return "page down";
    default: break;
    }

    // One static buffer: every caller uses the string before calling again.
    static char buf[32];
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        std::snprintf(buf, sizeof(buf), "%c", static_cast<char>(vk));
    else if (vk >= VK_F1 && vk <= VK_F24)
        std::snprintf(buf, sizeof(buf), "F%d", vk - VK_F1 + 1);
    else
        std::snprintf(buf, sizeof(buf), "vk 0x%02X", vk);
    return buf;
}

// Called once per frame. Returns the VK that was pressed, or 0 if nothing was.
// Escape cancels without binding, which is the only way out other than picking
// a key.
int PollAimKeyBind()
{
    if (!g_bindArmed)
        return 0;

    // Wait for the click that armed the capture to come up, then clear LMB
    // from g_bindDown so a fresh left click can be bound cleanly.
    if (g_bindRelease) {
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
            return 0;
        g_bindDown[VK_LBUTTON] = false;
        g_bindRelease = false;
        g_bindReadyAtMs = GetTickCount64() + 100;
        return 0;
    }

    if (GetTickCount64() < g_bindReadyAtMs)
        return 0;

    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
        g_bindArmed = false;
        return 0;
    }

    for (int vk = 1; vk < 255; ++vk) {
        // Ignore reserved/IME/synthetic non-physical VK slots that some drivers hold high.
        if (vk == 0x07 || vk == 0x0A || vk == 0x0B || vk == 0x0E || vk == 0x0F ||
            (vk >= 0x15 && vk <= 0x1A) || (vk >= 0x1C && vk <= 0x1F) ||
            (vk >= 0x3A && vk <= 0x40) || vk == 0x5E || (vk >= 0x88 && vk <= 0x8F) ||
            vk == 0x9F || vk == 0xE7) {
            continue;
        }
        const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (!down) {
            g_bindDown[vk] = false;
            continue;
        }
        if (g_bindDown[vk])
            continue;   // still held from before capture armed
        g_bindArmed = false;
        return vk;
    }
    return 0;
}

void ReleaseTarget(Overlay& ov)
{
    if (ov.rtv) {
        ov.rtv->Release();
        ov.rtv = nullptr;
    }
}

bool CreateDevice(Overlay& ov)
{
    static const D3D_FEATURE_LEVEL want[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        want, static_cast<UINT>(sizeof(want) / sizeof(want[0])), D3D11_SDK_VERSION,
        &ov.device, &got, &ov.ctx);
    if (FAILED(hr) || !ov.device || !ov.ctx) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            want, static_cast<UINT>(sizeof(want) / sizeof(want[0])), D3D11_SDK_VERSION,
            &ov.device, &got, &ov.ctx);
    }
    return SUCCEEDED(hr) && ov.device && ov.ctx;
}

bool CreateTarget(Overlay& ov, int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (ov.swap && ov.rtv && ov.width == width && ov.height == height)
        return true;

    ReleaseTarget(ov);

    if (ov.swap) {
        if (FAILED(ov.swap->ResizeBuffers(0, static_cast<UINT>(width),
                                          static_cast<UINT>(height),
                                          DXGI_FORMAT_UNKNOWN, 0)))
            return false;
    } else {
        IDXGIDevice* dxgiDevice = nullptr;
        if (FAILED(ov.device->QueryInterface(__uuidof(IDXGIDevice),
                                             reinterpret_cast<void**>(&dxgiDevice))))
            return false;

        // Minimize GPU/DWM frame queuing delay from DXGI's default 3 frames down to 1.
        {
            IDXGIDevice1* dxgiDevice1 = nullptr;
            if (SUCCEEDED(dxgiDevice->QueryInterface(__uuidof(IDXGIDevice1),
                                                     reinterpret_cast<void**>(&dxgiDevice1))) &&
                dxgiDevice1) {
                dxgiDevice1->SetMaximumFrameLatency(1);
                dxgiDevice1->Release();
            }
        }
        IDXGIAdapter* adapter = nullptr;
        dxgiDevice->GetAdapter(&adapter);
        IDXGIFactory* factory = nullptr;
        if (adapter)
            adapter->GetParent(__uuidof(IDXGIFactory),
                               reinterpret_cast<void**>(&factory));

        bool ok = false;
        if (factory) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 1;
            sd.BufferDesc.Width = static_cast<UINT>(width);
            sd.BufferDesc.Height = static_cast<UINT>(height);
            sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.BufferDesc.RefreshRate.Numerator = 60;
            sd.BufferDesc.RefreshRate.Denominator = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = ov.hwnd;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            ok = SUCCEEDED(factory->CreateSwapChain(ov.device, &sd, &ov.swap));
            factory->Release();
        }
        if (adapter)
            adapter->Release();
        if (dxgiDevice)
            dxgiDevice->Release();
        if (!ok)
            return false;
    }

    ID3D11Texture2D* back = nullptr;
    if (FAILED(ov.swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                  reinterpret_cast<void**>(&back))) || !back)
        return false;
    const HRESULT hr = ov.device->CreateRenderTargetView(back, nullptr, &ov.rtv);
    back->Release();
    if (FAILED(hr))
        return false;

    ov.width = width;
    ov.height = height;
    return true;
}

void LoadOverlayLogoTexture(Overlay& ov)
{
    if (!ov.device || !ov.ctx || nl::g_state.logoSrv)
        return;

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) || !factory) {
        if (coHr == S_OK || coHr == S_FALSE)
            CoUninitialize();
        return;
    }

    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    do {
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory(
                const_cast<BYTE*>(reinterpret_cast<const BYTE*>(aegis_assets::kAegisLogoPng)),
                static_cast<DWORD>(aegis_assets::kAegisLogoPngSize)))) break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;
        if (FAILED(factory->CreateFormatConverter(&converter))) break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) break;

        UINT w = 0, h = 0;
        if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) break;
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
        if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data()))) break;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 0;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(ov.device->CreateTexture2D(&desc, nullptr, &tex)) && tex) {
            ov.ctx->UpdateSubresource(tex, 0, nullptr, pixels.data(), w * 4, 0);
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = desc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Texture2D.MipLevels = static_cast<UINT>(-1);
            if (SUCCEEDED(ov.device->CreateShaderResourceView(tex, &srvDesc, &nl::g_state.logoSrv)) &&
                nl::g_state.logoSrv) {
                ov.ctx->GenerateMips(nl::g_state.logoSrv);
            }
            tex->Release();
        }
    } while (false);

    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    factory->Release();
    if (coHr == S_OK || coHr == S_FALSE)
        CoUninitialize();
}

void DestroySurface(Overlay& ov)
{
    ShutdownSkeletonState();
    if (nl::g_state.logoSrv) {
        nl::g_state.logoSrv->Release();
        nl::g_state.logoSrv = nullptr;
    }
    if (ov.imgui) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        ov.imgui = false;
    }
    ReleaseTarget(ov);
    if (ov.swap) { ov.swap->Release(); ov.swap = nullptr; }
    if (ov.ctx) { ov.ctx->Release(); ov.ctx = nullptr; }
    if (ov.device) { ov.device->Release(); ov.device = nullptr; }
    ov.width = 0;
    ov.height = 0;
}

// True when the game window, or any window owned by the same process, has
// focus. Checking the exact HWND alone is not enough: the engine creates and
// focuses child windows of its own while the top-level one stays the parent.
bool IsGameForeground(HWND game)
{
    HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    if (fg == game)
        return true;

    DWORD fgPid = 0, gamePid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    GetWindowThreadProcessId(game, &gamePid);
    return fgPid && fgPid == gamePid;
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return 1;

    switch (msg) {
    case WM_NCHITTEST:
        // Click-through while the menu is shut, a normal client area while it
        // is open. Anything else and either the game loses clicks or the menu
        // cannot receive them.
        return g_menuOpen ? HTCLIENT : HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool CreateOverlay(Overlay& ov, HINSTANCE instance)
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOverlayClass;
    // Same shield the loader shows: resource 1 from rosesp.rc, copied from
    // loader\resources\aegis.ico. hIconSm matters for the small size Windows
    // picks on the taskbar and in alt-tab.
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    // WS_EX_TRANSPARENT makes the window click-through, WS_EX_NOACTIVATE keeps
    // the game focused, WS_EX_TOOLWINDOW keeps it out of the taskbar and out
    // of any alt-tab list the anti-cheat might walk.
    ov.hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kOverlayClass, L"AEGIS ESP", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
    if (!ov.hwnd)
        return false;

    // Both sizes, explicitly: the window class only seeds the icon, and anything
    // that asks the window (rather than the class) still gets the shield.
    if (wc.hIcon)
        SendMessageW(ov.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(wc.hIcon));
    if (wc.hIconSm)
        SendMessageW(ov.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(wc.hIconSm));

    // Use DWM per-pixel alpha composition (LWA_ALPHA + full-sheet DWM frame
    // extension). Works reliably across all Windows 10 & Windows 11 builds/GPUs
    // where LWA_COLORKEY with DX11 swapchains can render invisible.
    SetLayeredWindowAttributes(ov.hwnd, RGB(0, 0, 0), 255, LWA_ALPHA);
    const MARGINS margins = { -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(ov.hwnd, &margins);

    if (!CreateDevice(ov))
        return false;

    LoadOverlayLogoTexture(ov);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the config lives in our own file
    io.LogFilename = nullptr;
    nl::InitFontsAndStyle(io);

    if (!ImGui_ImplWin32_Init(ov.hwnd))
        return false;
    if (!ImGui_ImplDX11_Init(ov.device, ov.ctx))
        return false;
    ov.imgui = true;
    return true;
}

bool  g_streamProofApplied = false;
bool  g_streamProofInit = false;
DWORD g_streamProofAffinity = WDA_NONE;

// Applies DWM capture exclusion (WDA_EXCLUDEFROMCAPTURE on Windows 10 2004+ /
// Windows 11, with WDA_MONITOR fallback on older builds) so the overlay and
// menu stay visible on the local monitor while hidden from OBS, Discord,
// Twitch, YouTube, Kick, TikTok Live, Zoom, Teams, DXGI Desktop Duplication,
// Windows Graphics Capture, and BitBlt captures.
void SyncStreamProof(HWND hwnd, bool enable, bool forceVerify = false)
{
    if (!hwnd)
        return;
    if (g_streamProofInit && !forceVerify && enable == g_streamProofApplied)
        return;

    const DWORD want = enable ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
    if (g_streamProofInit && enable == g_streamProofApplied) {
        DWORD current = WDA_NONE;
        if (GetWindowDisplayAffinity(hwnd, &current) &&
            (current == want || (enable && current == WDA_MONITOR))) {
            g_streamProofAffinity = current;
            return;
        }
    }

    DWORD desired = want;
    BOOL ok = SetWindowDisplayAffinity(hwnd, desired);
    if (!ok && enable) {
        desired = WDA_MONITOR;
        ok = SetWindowDisplayAffinity(hwnd, desired);
    }

    DWORD verified = WDA_NONE;
    if (GetWindowDisplayAffinity(hwnd, &verified))
        g_streamProofAffinity = verified;
    else
        g_streamProofAffinity = ok ? desired : WDA_NONE;

    g_streamProofApplied = enable;
    g_streamProofInit = true;

    std::printf("stream proof %s (affinity 0x%02lX%s)\n",
                enable ? "ON" : "OFF",
                static_cast<unsigned long>(g_streamProofAffinity),
                !ok ? ", SetWindowDisplayAffinity failed" : "");
}
