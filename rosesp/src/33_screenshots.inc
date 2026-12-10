// ---------------------------------------------------------------------------
// Screenshots
//
// The game paints its own frame and the overlay is a separate layered window on
// top of it, so copying the desktop region is the only way to get both into one
// image. Three things decide whether that actually works:
//
//   CAPTUREBLT  BitBlt skips layered windows without it. That is the difference
//               between a screenshot of the game and a screenshot of the cheat.
//   affinity    Stream proof sets WDA_EXCLUDEFROMCAPTURE, which hides the window
//               from every capture path, GDI included. The window only has to be
//               capturable for the microseconds the blit takes, so it is dropped
//               to WDA_NONE for the grab and put straight back - a screenshot of
//               the menu still works on a stream-proof build.
//   flush       the blit reads the composed desktop, which lags the Present by a
//               frame. DwmFlush before the grab makes the captured frame the one
//               that was just drawn.
//
// A black result means exclusive fullscreen: DWM does not own the swap chain
// there, so there is nothing on the desktop to copy. Borderless works.
// ---------------------------------------------------------------------------

std::string ScreenshotDir()
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    p += "screenshots";
    CreateDirectoryA(p.c_str(), nullptr);
    return p;
}

// WIC keeps a PNG encoder behind COM. The overlay thread never initialised it,
// so this does it once, on first use, and tolerates a mode that is already set.
bool EnsureComForWic()
{
    static const bool ready = [] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }();
    return ready;
}

bool WritePng(const wchar_t* path, const uint8_t* bgra, UINT width, UINT height, UINT stride)
{
    if (!EnsureComForWic())
        return false;

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    bool ok = false;

    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) &&
        SUCCEEDED(frame->Initialize(props)) &&
        SUCCEEDED(frame->SetSize(width, height))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) && fmt == GUID_WICPixelFormat32bppBGRA)
            ok = SUCCEEDED(frame->WritePixels(height, stride, stride * height,
                                              const_cast<BYTE*>(bgra))) &&
                 SUCCEEDED(frame->Commit()) &&
                 SUCCEEDED(encoder->Commit());
    }

    if (props)   props->Release();
    if (frame)   frame->Release();
    if (encoder) encoder->Release();
    if (stream)  stream->Release();
    if (factory) factory->Release();
    return ok;
}

struct ShotResult {
    bool ok = false;
    bool black = false;
    std::string name;   // file name, for the confirmation toast
    std::string error;
};

// One timestamped file per capture, numbered on collision so two shots inside
// the same second both survive.
std::wstring NextScreenshotPath(std::string& nameOut)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const std::string dir = ScreenshotDir();

    for (int n = 1; n <= 99; ++n) {
        char name[64]{};
        if (n == 1)
            std::snprintf(name, sizeof(name), "rosesp_%04u%02u%02u_%02u%02u%02u.png",
                          static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                          static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                          static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond));
        else
            std::snprintf(name, sizeof(name), "rosesp_%04u%02u%02u_%02u%02u%02u_%d.png",
                          static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth),
                          static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                          static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond), n);

        const std::string full = dir + "\\" + name;
        if (GetFileAttributesA(full.c_str()) == INVALID_FILE_ATTRIBUTES) {
            nameOut = name;
            wchar_t wide[MAX_PATH * 2]{};
            MultiByteToWideChar(CP_UTF8, 0, full.c_str(), -1, wide, MAX_PATH * 2);
            return std::wstring(wide);
        }
    }
    return std::wstring();
}

ShotResult CaptureOverlayRegion(const RECT& rect, HWND overlay)
{
    ShotResult r;
    const int x = rect.left;
    const int y = rect.top;
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        r.error = "bad capture rect";
        return r;
    }

    // Stream proof hides this window from every capture path. Drop the affinity
    // for the blit, restore it after, whatever happens in between.
    DWORD affinity = WDA_NONE;
    bool haveAffinity = false;
    bool dropped = false;
    if (overlay && GetWindowDisplayAffinity(overlay, &affinity)) {
        haveAffinity = true;
        if (affinity != WDA_NONE &&
            SetWindowDisplayAffinity(overlay, WDA_NONE)) {
            dropped = true;
        }
    }

    HDC screen = GetDC(nullptr);
    HDC mem = screen ? CreateCompatibleDC(screen) : nullptr;
    void* bits = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old = nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;   // top-down, matching PNG row order
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    if (mem)
        dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib) {
        old = SelectObject(mem, dib);

        // A window minimized or on a locked session yields nothing; the blit
        // reports failure rather than writing a lie into the file.
        DwmFlush();   // a failed flush must not block the grab
        const bool copied = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) != FALSE;

        if (copied && bits) {
            // GDI leaves the alpha byte undefined; a PNG written with it zeroed
            // is fully transparent, so force it opaque.
            const UINT stride = static_cast<UINT>(w) * 4u;
            uint8_t* px = static_cast<uint8_t*>(bits);
            size_t dark = 0;
            size_t sampled = 0;
            for (UINT row = 0; row < static_cast<UINT>(h); ++row) {
                uint8_t* line = px + static_cast<size_t>(row) * stride;
                for (int col = 0; col < w; ++col) {
                    uint8_t* p = line + static_cast<size_t>(col) * 4u;
                    if (((col | static_cast<int>(row)) & 15) == 0) {
                        ++sampled;
                        if ((p[0] | p[1] | p[2]) == 0)
                            ++dark;
                    }
                    p[3] = 0xFF;
                }
            }
            r.black = sampled > 0 && dark * 100 >= sampled * 98;

            std::string name;
            const std::wstring path = NextScreenshotPath(name);
            if (path.empty()) {
                r.error = "no free file name";
            } else if (WritePng(path.c_str(), px, static_cast<UINT>(w), static_cast<UINT>(h), stride)) {
                r.ok = true;
                r.name = name;
            } else {
                r.error = "png encode failed";
            }
        } else {
            r.error = "screen copy failed";
        }
    } else {
        r.error = "could not allocate the capture surface";
    }

    if (old) SelectObject(mem, old);
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);

    if (dropped && haveAffinity) {
        SetWindowDisplayAffinity(overlay, affinity);
        DWORD restored = WDA_NONE;
        if (GetWindowDisplayAffinity(overlay, &restored))
            g_streamProofAffinity = restored;
    }
    return r;
}

// Runs after the frame that carries the menu has been presented. The overlay
// window is exactly the game's client rect, so its screen rect is the capture
// rect: game pixels, ESP, and menu in one image.
void RunPendingScreenshot(Overlay& ov, bool restoreMenu)
{
    g_screenshotPending = false;

    ShotResult r;
    RECT rect{};
    if (ov.hwnd && GetWindowRect(ov.hwnd, &rect))
        r = CaptureOverlayRegion(rect, ov.hwnd);
    else
        r.error = "no overlay window";

    // The menu was opened only for this frame. Close it and hand the window back
    // its click-through styles so play resumes exactly as it was.
    if (restoreMenu) {
        g_menuOpen = false;
        g_screenshotForcedMenu = false;
        LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE,
                          ex | static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));
    }

    if (r.ok) {
        if (r.black) {
            std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                          "Saved %s - frame is black, run the game borderless", r.name.c_str());
        } else {
            std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                          "Screenshot saved: %s", r.name.c_str());
        }
        WriteStatusLog("shot: %s", r.name.c_str());
    } else {
        std::snprintf(g_screenshotToast, sizeof(g_screenshotToast),
                      "Screenshot failed: %s", r.error.c_str());
        WriteStatusLog("shot: failed (%s)", r.error.c_str());
    }
    g_screenshotToastUntilMs = GetTickCount64() + 3200;
}

struct HighResTimerGuard {
    using FnTimePeriod = UINT(WINAPI*)(UINT);
    HMODULE hWinmm = nullptr;
    FnTimePeriod pEnd = nullptr;
    bool active = false;

    HighResTimerGuard() {
        hWinmm = LoadLibraryW(L"winmm.dll");
        if (hWinmm) {
            auto pBegin = reinterpret_cast<FnTimePeriod>(GetProcAddress(hWinmm, "timeBeginPeriod"));
            pEnd = reinterpret_cast<FnTimePeriod>(GetProcAddress(hWinmm, "timeEndPeriod"));
            if (pBegin && pEnd && pBegin(1) == 0)
                active = true;
        }
    }
    ~HighResTimerGuard() {
        if (active && pEnd) pEnd(1);
        if (hWinmm) FreeLibrary(hWinmm);
    }
};

// ---------------------------------------------------------------------------
// Frame pacer
// ---------------------------------------------------------------------------
// The old loop slept in whole milliseconds and then spun on SwitchToThread
// until the target QPC time. On a 120 Hz target that spin was most of a frame's
// idle time burning a core, which is exactly the wrong thing on a café box.
// A high-resolution waitable timer (Win10 1803+) sleeps the whole wait and
// leaves only a 300 us spin to land precisely.
struct FramePacer
{
    HANDLE timer = nullptr;
    bool   hiRes = false;

    ~FramePacer()
    {
        if (timer)
            CloseHandle(timer);
    }

    void ensure()
    {
        if (timer)
            return;
        timer = CreateWaitableTimerExW(nullptr, nullptr,
                                       CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);
        if (timer) {
            hiRes = true;
        } else {
            // Older Windows: a plain timer still beats spinning, at the cost of
            // the 1 ms system tick floor.
            timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }

    void waitUntil(double targetSec)
    {
        ensure();
        for (;;) {
            const double rem = targetSec - QpcSec();
            if (rem <= 0.0)
                return;
            if (rem <= 0.0003) {
                SwitchToThread();
                continue;
            }
            if (!timer) {
                Sleep(rem > 0.002 ? static_cast<DWORD>(rem * 1000.0) - 1 : 1);
                continue;
            }
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(rem * 10000000.0);
            if (due.QuadPart >= 0)
                due.QuadPart = -1;
            if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                Sleep(1);
                continue;
            }
            WaitForSingleObject(timer, static_cast<DWORD>(rem * 1000.0) + 3);
        }
    }
};
