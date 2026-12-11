int main(int argc, char** argv)
{
    // Enable Per-Monitor V2 DPI awareness (with Win10/Vista fallback) so
    // GetClientRect, ClientToScreen, ESP projection, and SendInput aimbot stay
    // pixel-accurate on Windows 10 systems using 125% / 150% display scaling.
    {
        using FnSetDpiContext = BOOL(WINAPI*)(HANDLE);
        bool dpiSet = false;
        if (HMODULE hUser32 = GetModuleHandleW(L"user32.dll")) {
            auto pSetDpi =
                reinterpret_cast<FnSetDpiContext>(GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
            if (pSetDpi) {
                dpiSet = pSetDpi(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))) != FALSE;
            }
        }
        if (!dpiSet) {
            SetProcessDPIAware();
        }
    }

    if (argc > 1 && (std::strcmp(argv[1], "-h") == 0 || std::strcmp(argv[1], "--help") == 0)) {
        Usage();
        return 0;
    }

    // Mandatory cryptographic launch ticket & anti-debug gate.
    // Blocks standalone execution outside Aegis.exe and verifies server ECDSA P-256 signature.
    if (!aegis_guard::InitializeAndAuthorize()) {
        return 0xA3;
    }

    // Account name + licence countdown for the menu footer. Display only; the
    // feature gate reads the signed plan claim, never these two strings.
    LoadIdentityFromLoader();

    // Obelisk license + auto-update. Returns true when a newer build was
    // spawned; this process must exit so the child owns the tty and offsets.
    if (rosesp::updater::boot(argc, argv, ROSESP_VERSION_STR)) {
        aegis_guard::Shutdown();
        return 0;
    }

    wchar_t name[64] = L"ros64.exe";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            g_runSeconds = std::atoi(argv[++i]);
            continue;
        }
        if (std::strcmp(argv[i], "--no-update") == 0
            || std::strcmp(argv[i], "--skip-update") == 0) {
            continue;
        }
        if (std::strcmp(argv[i], "--force") == 0) {
            g_forceStart = true;
            continue;
        }
        if (std::strcmp(argv[i], "--pin") == 0) {
            g_pinOverlay = true;
            continue;
        }
        if (std::strcmp(argv[i], "--menu") == 0) {
            g_menuOpen = true;
            continue;
        }
        if (std::strcmp(argv[i], "--debug") == 0) {
            g_debugEntities = true;
            continue;
        }
        if (std::strcmp(argv[i], "--teamsnap") == 0) {
            g_teamSnap = true;
            continue;
        }
        MultiByteToWideChar(CP_ACP, 0, argv[i], -1, name, 64);
    }
    aegis_guard::StartWatchdog(&g_requestExit);
    const int rc = Run(name);
    aegis_guard::Shutdown();
    return rc;
}
