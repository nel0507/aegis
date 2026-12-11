// ---------------------------------------------------------------------------
// Run loop
// ---------------------------------------------------------------------------

int Run(const wchar_t* processName)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TerminateOtherRosEspInstances();
    HighResTimerGuard highResTimer;

    bool privOk = EnableDebugPrivilege();
    WriteStatusLog("Start target=%ls privOk=%d force=%d pin=%d menu=%d",
                   processName, privOk ? 1 : 0, g_forceStart ? 1 : 0,
                   g_pinOverlay ? 1 : 0, g_menuOpen ? 1 : 0);
    if (!privOk && !g_forceStart) {
        std::printf("SeDebugPrivilege could not be enabled - run elevated\n");
        return 1;
    }

    Settings settings;
    LoadConfig(settings);

    // One line that proves which budget the run is on. Without it the ini value
    // and the overlay's actual cadence can disagree and nothing says so.
    std::printf("config: low_end=%d  esp=%d  aimbot=%d  silent=%d  esp_key=0x%02X "
                 " no_fall=%d  drop_key=0x%02X  drop_spd=%.1fx  drop_canopy=%d "
                  " drop_hold=%d  spd=%d  spd_mult=%.2fx  spd_key=0x%02X\n",
                settings.lowEndMode ? 1 : 0, settings.enabled ? 1 : 0,
                settings.aimbot ? 1 : 0, settings.silentAim ? 1 : 0,
                settings.espToggleKey, settings.noFallDamage ? 1 : 0,
                settings.fastDropKey, static_cast<double>(settings.fastDropSpeedMult),
                settings.fastDropCanopy ? 1 : 0, settings.fastDropHoldMode ? 1 : 0,
                settings.fastSpeedEnabled ? 1 : 0, static_cast<double>(settings.fastSpeedMult),
                settings.fastSpeedKey);

    Overlay ov{};
    bool ovCreated = false;
    auto ensureStandbyOverlay = [&](int& w, int& h) -> bool {
        if (!ovCreated) {
            if (!CreateOverlay(ov, GetModuleHandleW(nullptr))) return false;
            ovCreated = true;
        }
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);

        // No show, no activate here: this runs at startup while the user may be
        // in any other application, and visibility is owned by the standby
        // loop below, which only paints while the menu is open AND the overlay
        // itself owns the foreground. Showing topmost + SetForegroundWindow
        // here is what put a full-screen window over the desktop before attach.
        SetWindowPos(ov.hwnd, HWND_TOPMOST, 0, 0, w, h, SWP_NOACTIVATE);
        LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
        if (g_menuOpen) ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        else            ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
        SyncStreamProof(ov.hwnd, settings.streamProof, true);
        return true;
    };

    DWORD pid = 0;
    Camera cam{};
    EntityList standbyEntities;
    int standbyW = 0, standbyH = 0;
    ULONGLONG lastProbeMs = 0;
    bool everSawGame = false;
    ULONGLONG gameGoneSinceMs = 0;

    // The run window applies to standby as well. Without this a task launched
    // with --seconds N before the game existed never exited on its own, so every
    // later trigger hit a still-running instance and was silently refused.
    const ULONGLONG standbyDeadlineMs = g_runSeconds
        ? GetTickCount64() + static_cast<ULONGLONG>(g_runSeconds) * 1000ull
        : 0ull;

    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (standbyDeadlineMs && now >= standbyDeadlineMs) {
            std::printf("standby window elapsed without a match - exiting\n");
            return 0;
        }
        if (now - lastProbeMs >= 500) {
            lastProbeMs = now;
            if (!privOk) privOk = EnableDebugPrivilege();
            auto candidatePids = FindProcessIds(processName);
            bool attachedNow = false;
            if (!candidatePids.empty()) {
                everSawGame = true;
                gameGoneSinceMs = 0;
                for (DWORD candPid : candidatePids) {
                    DWORD access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION |
                                   PROCESS_VM_WRITE | PROCESS_VM_OPERATION | SYNCHRONIZE;
                    g_proc = OpenProcess(access, FALSE, candPid);
                    if (!g_proc) {
                        access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | SYNCHRONIZE;
                        g_proc = OpenProcess(access, FALSE, candPid);
                    }
                    if (!g_proc) {
                        access = PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
                        g_proc = OpenProcess(access, FALSE, candPid);
                    }
                    if (!g_proc) {
                        const DWORD openErr = GetLastError();
                        std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ACCESS DENIED (%lu)",
                                      openErr);
                        WriteStatusLog("OpenProcess failed pid=%lu err=%lu privOk=%d", candPid,
                                       openErr, privOk ? 1 : 0);
                        continue;
                    }

                    // Skip zombie / already-exited ghost processes so we never stick on a dead PID.
                    if (WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
                        CloseHandle(g_proc);
                        g_proc = nullptr;
                        continue;
                    }
                    pid = candPid;
                    g_writeOk = (access & PROCESS_VM_WRITE) != 0;
                    uint64_t imageSize = 0;
                    g_base = ModuleBase(pid, processName, &imageSize);
                    if (g_base) {
                        g_imageLo = g_base;
                        g_imageHi = g_base + imageSize;
                        DetectAndApplyBuildProfile(g_base, imageSize);
                        if (ResolveCamera(cam)) {
                            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ATTACHED (%s)",
                                          g_buildProfileName);
                            WriteStatusLog("Attached [%s] pid=%lu base=0x%llX size=0x%llX writeOk=%d",
                                           g_buildProfileName, pid,
                                           static_cast<unsigned long long>(g_base),
                                           static_cast<unsigned long long>(imageSize),
                                           g_writeOk ? 1 : 0);
                            std::printf("build %s  pid %lu  base 0x%llX  size 0x%llX\n",
                                        g_buildProfileName, pid,
                                        static_cast<unsigned long long>(g_base),
                                        static_cast<unsigned long long>(imageSize));
                            attachedNow = true;
                            break;
                        } else {
                            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "LOBBY (%s)",
                                          g_buildProfileName);
                            static uint64_t s_lastLobbyLogBase = 0;
                            if (s_lastLobbyLogBase != g_base) {
                                s_lastLobbyLogBase = g_base;
                                WriteStatusLog("Standby [%s] pid=%lu base=0x%llX"
                                                " size=0x%llX writeOk=%d (waiting match/camera)",
                                               g_buildProfileName, pid,
                                               static_cast<unsigned long long>(g_base),
                                               static_cast<unsigned long long>(imageSize),
                                               g_writeOk ? 1 : 0);
                            }
                        }
                    } else {
                        std::snprintf(g_attachStatus, sizeof(g_attachStatus),
                                      "MODULE WAIT (PID %lu)", pid);
                        static DWORD s_lastModFailPid = 0;
                        if (s_lastModFailPid != pid) {
                            s_lastModFailPid = pid;
                            WriteStatusLog("ModuleBase failed pid=%lu writeOk=%d [%s]", pid,
                                           g_writeOk ? 1 : 0, g_modBaseDiag);
                        }
                    }
                    CloseHandle(g_proc);
                    g_proc = nullptr;
                    g_base = 0;
                }
                if (attachedNow)
                    break;
            } else {
                pid = 0;
                std::snprintf(g_attachStatus, sizeof(g_attachStatus), "WAITING FOR GAME");
                if (everSawGame) {
                    if (!gameGoneSinceMs) gameGoneSinceMs = now;
                    else if (now - gameGoneSinceMs >= 2500) {
                        WriteStatusLog("Game process closed during standby - exiting cleanly");
                        return 0;
                    }
                }
            }
            if (!g_forceStart) {
                std::printf("%ls is not running or match not loaded\n", processName);
                return 1;
            }
            if (!ovCreated && !ensureStandbyOverlay(standbyW, standbyH)) {
                return 1;
            }
        }

        if (ovCreated) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) return 0;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            const int bound = PollAimKeyBind();
            if (bound) {
                if (g_bindTarget == 7) {
                    settings.silentToggleKey = bound;
                    g_silentToggleKeyHeld = true;
                }
                else if (g_bindTarget == 6) {
                    settings.aimToggleKey = bound;
                    g_aimToggleKeyHeld = true;
                }
                else if (g_bindTarget == 5) { settings.exitKey = bound; g_exitKeyHeld = true; }
                else if (g_bindTarget == 4) { settings.menuKey = bound; g_menuKeyHeld = true; }
                else if (g_bindTarget == 3) { settings.friendKey = bound; }
                else if (g_bindTarget == 1) {
                    settings.silentAimKey = bound;
                    settings.silentAimLmbOnly = true;
                }
                else if (g_bindTarget == 9) {
                    settings.espToggleKey = bound;
                    g_espToggleKeyHeld = true;
                }
                else if (g_bindTarget == 10) {
                    if (FeatureAllowed(kFeatFastDrop)) {
                        settings.fastDropKey = bound;
                        g_fastDropKeyHeld = true;
                    }
                }
                else if (g_bindTarget == 11) {
                    const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                       bound == settings.aimToggleKey ||
                                       bound == settings.silentToggleKey ||
                                       bound == settings.screenshotKey ||
                                       bound == settings.friendKey ||
                                       bound == settings.aimKey ||
                                       bound == settings.silentAimKey ||
                                       bound == settings.espToggleKey ||
                                       bound == settings.fastDropKey;
                    if (!taken) {
                        settings.fastSpeedKey = bound;
                        g_fastSpeedKeyHeld = true;
                    }
                }
                else if (g_bindTarget == 12) {
                    if (aegis_guard::IsVipPlan()) {
                        const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                           bound == settings.aimToggleKey ||
                                           bound == settings.silentToggleKey ||
                                           bound == settings.screenshotKey ||
                                           bound == settings.espToggleKey ||
                                           bound == settings.fastDropKey ||
                                           bound == settings.fastSpeedKey;
                        if (!taken) {
                            settings.telekillKey = bound;
                        }
                    }
                }
                else { settings.aimKey = bound; }
                SaveConfig(settings);
            }
            const bool aimTogDown = !g_bindArmed && settings.aimToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.aimToggleKey) & 0x8000) != 0);
            if (aimTogDown && !g_aimToggleKeyHeld) {
                settings.aimbot = !settings.aimbot;
                if (!settings.aimbot) {
                    g_aimToggled = false;
                    g_aimKeyPrev = false;
                    ResetAimRuntimeState();
                }
                SaveConfig(settings);
            }
            g_aimToggleKeyHeld = aimTogDown || g_bindArmed;

            const bool silTogDown = !g_bindArmed && settings.silentToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.silentToggleKey) & 0x8000) != 0);
            if (silTogDown && !g_silentToggleKeyHeld) {
                settings.silentAim = !settings.silentAim;
                if (!settings.silentAim)
                    DisarmSilentAim(settings);
                SaveConfig(settings);
            }
            g_silentToggleKeyHeld = silTogDown || g_bindArmed;
            const bool menuKeyDown = !g_bindArmed && (
                (settings.menuKey && ((GetAsyncKeyState(settings.menuKey) & 0x8000) != 0)) ||
                (settings.menuKey == VK_INSERT && ((GetAsyncKeyState(VK_F4) & 0x8000) != 0)));
            if (menuKeyDown && !g_menuKeyHeld) {
                g_menuOpen = !g_menuOpen;
                LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
                if (g_menuOpen) ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
                else            ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
                SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);

                // Standby has no game window to hang the menu on, so opening it
                // must take the foreground itself. That is also what the paint
                // gate below keys on: alt-tab away and the menu hides instead
                // of floating over the browser.
                if (g_menuOpen) {
                    // SetForegroundWindow alone is denied here: this process
                    // is not foreground and never received the keypress
                    // (polled via GetAsyncKeyState), so the foreground lock
                    // refuses it and the gate below hides the menu it just
                    // opened. A synthetic Alt tap from this thread satisfies
                    // the lock - verified live before this change.
                    INPUT altIn{};
                    altIn.type = INPUT_KEYBOARD;
                    altIn.ki.wVk = VK_MENU;
                    SendInput(1, &altIn, sizeof(INPUT));
                    altIn.ki.dwFlags = KEYEVENTF_KEYUP;
                    SendInput(1, &altIn, sizeof(INPUT));
                    Sleep(20);
                    SetForegroundWindow(ov.hwnd);
                }
            }
            g_menuKeyHeld = menuKeyDown || g_bindArmed;

            const bool exitKeyDown = !g_bindArmed && (
                (settings.exitKey && ((GetAsyncKeyState(settings.exitKey) & 0x8000) != 0)) ||
                (settings.exitKey == VK_END && ((GetAsyncKeyState(VK_F12) & 0x8000) != 0)));
            if ((exitKeyDown && !g_exitKeyHeld) || g_requestExit) return 0;
            g_exitKeyHeld = exitKeyDown || g_bindArmed;

            // Same foreground gate as the main loop. The previous form only
            // accepted the overlay itself as foreground, so clicking back into
            // the game hid the menu outright — and with the window hidden
            // there was no way to click it back. Accept the game process too
            // (any of its windows), keep the overlay's own foreground for
            // menu interaction, and hide over every other application.
            DWORD fgPidStandby = 0;
            const HWND fgStandby = GetForegroundWindow();
            if (fgStandby)
                GetWindowThreadProcessId(fgStandby, &fgPidStandby);
            if (g_menuOpen && (g_pinOverlay || fgStandby == ov.hwnd ||
                               (pid != 0 && fgPidStandby == pid))) {
                ShowWindow(ov.hwnd, SW_SHOW);
                RenderFrame(ov, settings, cam, standbyEntities, standbyW, standbyH);
            } else {
                ShowWindow(ov.hwnd, SW_HIDE);
            }

            // No match frame to copy in standby: drop the request instead of
            // firing it at whatever the player loads into later.
            g_screenshotPending = false;
            Sleep(16);
        } else {
            Sleep(50);
        }
    }

    if (!ovCreated && !CreateOverlay(ov, GetModuleHandleW(nullptr))) {
        std::printf("cannot create the overlay window\n");
        return 1;
    }

    WindowSearch ws;
    ws.pid = pid;

    // Hide before the wait below: standby may have shown the menu, and this
    // loop runs no message pump for up to 90 s, so a shown window would sit
    // frozen over whatever owns the desktop. The main loop re-shows it.
    ShowWindow(ov.hwnd, SW_HIDE);

    // A minimised game has a 0x0 client rect, so window discovery fails and the
    // whole run dies on a technicality. Waiting costs nothing and turns "try
    // again" into "it just works".
    for (int attempt = 0; attempt < 180 && !ws.best; ++attempt) {
        ws.area = 0;
        ws.best = nullptr;
        EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&ws));
        if (!ws.best) {
            if (attempt == 0)
                std::printf("waiting for the game window to be restored...\n");
            Sleep(500);
        }
    }
    if (!ws.best) {
        std::printf("game window not found\n");
        return 1;
    }
    g_gameHwnd = ws.best;
    SyncStreamProof(ov.hwnd, settings.streamProof, true);

    // Start hidden: the loop below is the only place allowed to show the
    // window, and only once the game (or the open menu) owns the foreground.
    ShowWindow(ov.hwnd, SW_HIDE);

    EntityList entities;
    Camera live = cam;
    int width = 0, height = 0;
    const ULONGLONG deadlineMs = g_runSeconds
        ? GetTickCount64() + static_cast<ULONGLONG>(g_runSeconds) * 1000ull
        : 0ull;

    bool prevMenuOpen = false;
    double frameNextTargetSec = NowSeconds();
    constexpr double kTargetFrameSec = 1.0 / 144.0;   // default cadence (144 Hz waitable timer)
    constexpr double kTargetFrameSlow = 1.0 / 60.0;   // low-end PC mode
    FramePacer pacer;
    g_perfWinStart = QpcSec();
    g_perfCpuStart = ProcessCpuSeconds();
    for (;;) {
        const double frameStartSec = NowSeconds();
        const double tFrame = QpcSec();
        double tStage = tFrame;
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // Configurable menu toggle/close key (default INSERT, plus F4 fallback
        // when INSERT is active). Ignored while a keybind capture is armed so
        // binding a new menu key never toggles the menu on the same press.
        const bool menuKeyDown = !g_bindArmed && (
            (settings.menuKey && ((GetAsyncKeyState(settings.menuKey) & 0x8000) != 0)) ||
            (settings.menuKey == VK_INSERT && ((GetAsyncKeyState(VK_F4) & 0x8000) != 0)));
        if (menuKeyDown && !g_menuKeyHeld)
            g_menuOpen = !g_menuOpen;
        g_menuKeyHeld = menuKeyDown || g_bindArmed;

        if (g_menuOpen != prevMenuOpen) {
            prevMenuOpen = g_menuOpen;
            std::printf("menu %s\n", g_menuOpen ? "open" : "closed");
            std::fflush(stdout);
            LONG_PTR ex = GetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE);
            if (g_menuOpen) {
                ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
                ResetTelekill(false, 0);
            }
            else
                ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
            SetWindowLongPtrW(ov.hwnd, GWL_EXSTYLE, ex);
            SyncStreamProof(ov.hwnd, settings.streamProof, true);
            if (!g_menuOpen && ws.best)
                SetForegroundWindow(ws.best);
        }

        // ESP master toggle. This used to be a hardcoded F1 poll with a 200 ms
        // Sleep that stalled the whole frame every press; it is now an
        // ini-backed key with edge detection, so holding it toggles exactly
        // once, config changes pick it up, and nothing blocks the loop.
        {
            const bool espKeyDown = !g_bindArmed && settings.espToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.espToggleKey) & 0x8000) != 0);
            if (espKeyDown && !g_espToggleKeyHeld) {
                settings.enabled = !settings.enabled;
                SaveConfig(settings);
                std::printf("esp %s (%s)\n", settings.enabled ? "ON" : "OFF",
                            KeyName(settings.espToggleKey));
            }
            g_espToggleKeyHeld = espKeyDown || g_bindArmed;
        }

        // Plan locks, once per frame and before any toggle or physics path
        // reads the flags. The claim is ECDSA-signed and re-verified on every
        // heartbeat, so a licence that drops from VIP to Standard mid-session
        // loses both features here instead of at the next restart - and a
        // rosesp.ini carrying a VIP config on a Standard account gets cleared
        // on its first frame without ever being saved back.
        {
            if (!FeatureAllowed(kFeatFastDrop) && settings.fastDropArmed) {
                settings.fastDropArmed = false;
                DisarmFastDropHook(settings);
                FastDropReleaseInputs("plan lock");
                g_fastDropActive = false;
                std::printf("fast drop locked (standard plan)\n");
            }
            if (!FeatureAllowed(kFeatTelekill) && settings.telekillEnabled) {
                settings.telekillEnabled = false;
                ResetTelekill(false, 0);
                std::printf("telekill locked (standard plan)\n");
            }
            RefreshLicenceText();
        }

        // Fast Drop toggle (default F7). Active only in Toggle mode; in Hold
        // mode the key drives ApplyForceDrop while physically held down.
        {
            const bool dropKeyDown = !g_bindArmed && !settings.fastDropHoldMode &&
                                     FeatureAllowed(kFeatFastDrop) &&
                                     settings.fastDropKey != 0 &&
                                     ((GetAsyncKeyState(settings.fastDropKey) & 0x8000) != 0);
            if (dropKeyDown && !g_fastDropKeyHeld) {
                settings.fastDropArmed = !settings.fastDropArmed;
                if (!settings.fastDropArmed) {
                    DisarmFastDropHook(settings);
                    FastDropReleaseInputs("disarmed");
                    g_fastDropActive = false;
                }
                SaveConfig(settings);
                std::printf("fast drop %s (%s)\n",
                            settings.fastDropArmed ? "ON" : "OFF",
                            KeyName(settings.fastDropKey));
            }
            g_fastDropKeyHeld = dropKeyDown || g_bindArmed;
        }

        // Fast Speed toggle hotkey (default F10). Edge-detected; ignored while binding.
        {
            const bool spdKeyDown = !g_bindArmed && settings.fastSpeedKey != 0 &&
                                    ((GetAsyncKeyState(settings.fastSpeedKey) & 0x8000) != 0);
            if (spdKeyDown && !g_fastSpeedKeyHeld) {
                settings.fastSpeedEnabled = !settings.fastSpeedEnabled;
                if (!settings.fastSpeedEnabled)
                    DisarmFastSpeed(settings);
                SaveConfig(settings);
                std::printf("healer speed %s (%s, %.2fx)\n",
                            settings.fastSpeedEnabled ? "ON" : "OFF",
                            KeyName(settings.fastSpeedKey),
                            static_cast<double>(settings.fastSpeedMult));
            }
            g_fastSpeedKeyHeld = spdKeyDown || g_bindArmed;
        }
        if (GetAsyncKeyState(VK_F3) & 0x8000) {
            settings.showHud = !settings.showHud;
            Sleep(200);
        }

        // Screenshot hotkey (default F6). Ignored while a bind capture is armed
        // so binding this key cannot fire a capture with the same press.
        {
            const bool shotKeyDown = !g_bindArmed && settings.screenshotKey != 0 &&
                                     ((GetAsyncKeyState(settings.screenshotKey) & 0x8000) != 0);
            if (shotKeyDown && !g_screenshotKeyHeld)
                g_screenshotPending = true;
            g_screenshotKeyHeld = shotKeyDown || g_bindArmed;
        }

        // Aimbot toggle hotkey (default F8) and Silent Aim toggle hotkey (default F9).
        {
            const bool aimTogDown = !g_bindArmed && settings.aimToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.aimToggleKey) & 0x8000) != 0);
            if (aimTogDown && !g_aimToggleKeyHeld) {
                settings.aimbot = !settings.aimbot;
                if (!settings.aimbot) {
                    if (g_bindArmed && g_bindTarget == 0)
                        g_bindArmed = false;
                    g_aimToggled = false;
                    g_aimKeyPrev = false;
                    ResetAimRuntimeState();
                }
                SaveConfig(settings);
                std::printf("aimbot %s (%s)\n", settings.aimbot ? "ON" : "OFF",
                            KeyName(settings.aimToggleKey));
            }
            g_aimToggleKeyHeld = aimTogDown || g_bindArmed;

            const bool silTogDown = !g_bindArmed && settings.silentToggleKey != 0 &&
                                    ((GetAsyncKeyState(settings.silentToggleKey) & 0x8000) != 0);
            if (silTogDown && !g_silentToggleKeyHeld) {
                settings.silentAim = !settings.silentAim;
                if (!settings.silentAim) {
                    if (g_bindArmed && g_bindTarget == 1)
                        g_bindArmed = false;
                    DisarmSilentAim(settings);
                }
                SaveConfig(settings);
                std::printf("silent aim %s (%s)\n", settings.silentAim ? "ON" : "OFF",
                            KeyName(settings.silentToggleKey));
            }
            g_silentToggleKeyHeld = silTogDown || g_bindArmed;
        }

        // Configurable close-cheat hotkey (default END; also F12 fallback when END is active).
        const bool exitKeyDown = !g_bindArmed && (
            (settings.exitKey && ((GetAsyncKeyState(settings.exitKey) & 0x8000) != 0)) ||
            (settings.exitKey == VK_END && ((GetAsyncKeyState(VK_F12) & 0x8000) != 0)));
        if ((exitKeyDown && !g_exitKeyHeld) || g_requestExit) {
            std::printf("exit requested\n");
            break;
        }
        g_exitKeyHeld = exitKeyDown || g_bindArmed;

        // The overlay is launched from a scheduled task, and a task instance
        // that never exits blocks every later run of the same task. Following
        // the game out the door keeps the launcher reusable.
        if (WaitForSingleObject(g_proc, 0) == WAIT_OBJECT_0) {
            std::printf("target exited\n");
            break;
        }
        if (deadlineMs && GetTickCount64() > deadlineMs) {
            std::printf("run time limit reached\n");
            break;
        }

        RECT client{};
        if (!IsWindow(ws.best) || !GetClientRect(ws.best, &client) ||
            (client.right - client.left) <= 0 || (client.bottom - client.top) <= 0) {
            ws.area = 0;
            ws.best = nullptr;
            EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&ws));
            if (!ws.best || !GetClientRect(ws.best, &client)) {
                // A minimised or destroyed game window leaves nothing to draw
                // on. The window used to be left exactly as it was here, which
                // is how a last frame of boxes survived an alt-tab out of an
                // exclusive-fullscreen game and stayed on top of the desktop.
                DisarmSilentAim(settings);
                DisarmFastDropHook(settings);
                DisarmFastSpeed(settings);
                FastDropReleaseInputs("window lost");
                ResetTelekill(false, 0);
                ShowWindow(ov.hwnd, SW_HIDE);
                Sleep(50);
                continue;
            }
            g_gameHwnd = ws.best;
        }

        const ULONGLONG now2 = GetTickCount64();

        // A topmost overlay paints over every window on the desktop, not just
        // the game, so goal one is deciding whether it is allowed to paint at
        // all this iteration - before any geometry write can put it back on
        // screen. GetForegroundWindow plus two GetWindowThreadProcessId calls
        // is a few microseconds, cheap enough to run at frame rate and far more
        // responsive than a foreground-event hook that can be missed while the
        // window is mid-transition.
        //
        // Three accepted states: the game (or any window of its process) owns
        // the foreground; the menu is open and the overlay itself owns it, so
        // the menu does not vanish the moment it is clicked; or --pin was asked
        // for by someone who wants boxes on top of everything on purpose.
        const bool focused = g_pinOverlay || IsGameForeground(ws.best) ||
                             (g_menuOpen && GetForegroundWindow() == ov.hwnd);
        static int s_focusLogged = -1;
        if (!focused) {
            DisarmSilentAim(settings);
            DisarmFastDropHook(settings);
            DisarmFastSpeed(settings);
            FastDropReleaseInputs("focus lost");
            ResetTelekill(false, 0);
            ShowWindow(ov.hwnd, SW_HIDE);

            // A screenshot key pressed in another app must not fire later,
            // when the game happens to regain focus (same rule as standby).
            g_screenshotPending = false;
            if (s_focusLogged != 0) {
                s_focusLogged = 0;
                WriteStatusLog("overlay: hidden (foreground is not the game)");
            }
            if (now2 - g_lastReport >= 5000) {
                g_lastReport = now2;
                std::printf("idle: game not in foreground\n");
            }
            Sleep(60);
            continue;
        }

        POINT origin{ 0, 0 };
        ClientToScreen(ws.best, &origin);
        const int cw = client.right - client.left;
        const int ch = client.bottom - client.top;

        // Only a real move or resize needs the window-manager round trip. At
        // 120 Hz the old unconditional SetWindowPos re-composited the whole
        // layered surface every frame; topmost is re-asserted twice a second in
        // case another topmost window climbed over the band.
        static int lastX = INT_MIN, lastY = INT_MIN, lastW = 0, lastH = 0;
        static ULONGLONG lastTopmostMs = 0;
        const bool geometryChanged = (origin.x != lastX || origin.y != lastY ||
                                      cw != lastW || ch != lastH);
        if (geometryChanged || now2 - lastTopmostMs >= 500) {
            lastX = origin.x;
            lastY = origin.y;
            lastW = cw;
            lastH = ch;
            lastTopmostMs = now2;
            width = cw;
            height = ch;
            SetWindowPos(ov.hwnd, HWND_TOPMOST, origin.x, origin.y, width, height,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }

        ShowWindow(ov.hwnd, SW_SHOWNOACTIVATE);
        SyncStreamProof(ov.hwnd, settings.streamProof);
        if (s_focusLogged != 1) {
            s_focusLogged = 1;
            WriteStatusLog("overlay: shown (game has focus)");
        }

        if (!ResolveCamera(live)) {
            DisarmSilentAim(settings);
            live.valid = false;
            entities.items.clear();
            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "LOBBY / LOADING");
            if (now2 - g_lastDiag >= 1000) {
                g_lastDiag = now2;
                std::printf("diag: camera chain does not resolve\n");
            }
            RenderFrame(ov, settings, live, entities, width, height);
            Sleep(16);
            continue;
        }

        // Prefer the engine's own matrix. Rebuilding it only when the camera
        // object is unreachable keeps the overlay usable in a menu without ever
        // overriding a live, scoped projection with a guess.
        live.projFromEngine = ReadEngineProjection(live, live.proj);
        if (!live.projFromEngine)
            BuildProjection(live, width, height);

        if (!CollectEntities(entities, live)) {
            DisarmSilentAim(settings);
            entities.items.clear();
            std::snprintf(g_attachStatus, sizeof(g_attachStatus), "ATTACHED (0 ENT)");
            if (now2 - g_lastDiag >= 1000) {
                g_lastDiag = now2;
                std::printf("diag: entity collection failed\n");
            }
            RenderFrame(ov, settings, live, entities, width, height);
            Sleep(16);
            continue;
        }
        std::snprintf(g_attachStatus, sizeof(g_attachStatus), "IN-GAME (%zu ENT)",
                      entities.items.size());
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_ENT, n - tStage);
            tStage = n;
        }

        // Authoritatively identify the local player from PlayerBattleGroundAvatar
        // whenever present so vehicle riding or parachuting never mis-picks self.
        for (const auto& e : entities.items) {
            if (e.isLocalAvatar) {
                settings.localPlayerId = e.id;
                break;
            }
        }

        // Feed the classifier before anything reads it.
        UpdateClassifier(entities, settings.localPlayerId);

        // Airborne: measurement plus telemetry, in one gated block. With both
        // airborne views off there is no map traffic and no entity scan - the
        // only cost left is the boolean that decides.
        if (settings.airTags || settings.fastDropMeter) {
            UpdateAirTracking(entities, settings.airSmooth);

            // One line per phase change on the local player, then one line a
            // second while he is off the ground - the same cadence the
            // silent-aim block already uses, so a jump leaves a readable trace
            // in rosesp_status.log instead of a number that only existed on
            // screen.
            static const char* const kPhase[4] = { "ground", "plane", "fall", "glide" };
            static int lastSelfPhase = -1;
            static ULONGLONG lastSelfAir = 0;
            int selfPhase = 0;
            float selfFall = 0.0f;
            for (const auto& e : entities.items) {
                if (e.id && e.id == settings.localPlayerId) {
                    selfPhase = e.airPhase;
                    selfFall = e.fallRate;
                    break;
                }
            }
            if (selfPhase < 0 || selfPhase > 3)
                selfPhase = 0;
            if (selfPhase != lastSelfPhase) {
                WriteStatusLog("air: local phase=%s fall=%.1f m/s",
                               kPhase[selfPhase], selfFall * 0.1f);
                lastSelfPhase = selfPhase;
                lastSelfAir = now2;
            } else if (selfPhase != 0 && now2 - lastSelfAir >= 1000) {
                lastSelfAir = now2;
                WriteStatusLog("air: local %s fall=%.1f m/s",
                               kPhase[selfPhase], selfFall * 0.1f);
            }

            // Aggregate proof for everyone else. Rate limited to one line per
            // five seconds and silent unless somebody is actually in the air,
            // so a lobby leaves no trace in the log.
            static ULONGLONG lastAirAgg = 0;
            if (settings.airTags && now2 - lastAirAgg >= 5000) {
                int nPlane = 0, nFall = 0, nGlide = 0;
                float maxFall = 0.0f, maxGlide = 0.0f;
                for (const auto& e : entities.items) {
                    if (e.airPhase == 1)      ++nPlane;
                    else if (e.airPhase == 2) {
                        ++nFall;
                        if (e.fallRate > maxFall)  maxFall  = e.fallRate;
                    }
                    else if (e.airPhase == 3) {
                        ++nGlide;
                        if (e.fallRate > maxGlide) maxGlide = e.fallRate;
                    }
                }
                if (nPlane + nFall + nGlide > 0) {
                    lastAirAgg = now2;
                    WriteStatusLog("air: plane=%d fall=%d glide=%d maxfall=%.1f maxglide=%.1f m/s",
                                   nPlane, nFall, nGlide, maxFall * 0.1f, maxGlide * 0.1f);
                }
            }
        }

        // Collect fresh live skeletal rigs BEFORE ResolveRiders so every entity
        // (on foot, in a vehicle, or parachuting) binds to ONE live transform
        // shared identically by box, skeleton, name, aimbot, triggerbot, and silent aim.
        const bool wantRigScan = live.valid &&
            ((settings.enabled
                && (settings.drawSkeleton || settings.drawBox || settings.drawNames)) ||
             settings.aimbot || settings.silentAim);
        if (wantRigScan) {
            // Low-end mode refreshes the rig list every other frame. The list is
            // a model->transform map; the bone poses the box and the aim read are
            // sampled per entity later, so half rate costs at most one frame of
            // staleness on the pairing and halves the deepest pointer walk.
            static unsigned rigScanParity = 0;
            ++rigScanParity;
            if (!settings.lowEndMode || (rigScanParity & 1u) == 0)
                CollectSceneSkeletons(g_frameSkeletons);
        } else {
            g_frameSkeletons.clear();
        }
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_SKEL, n - tStage);
            tStage = n;
        }

        const bool needMuzzle =
            settings.enabled && (settings.drawEnemyLaser || settings.lookingAtYouAlert);
        ResolveRiders(entities, live, settings.localPlayerId, needMuzzle);
        UpdateLandingWatch(entities, settings);
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_RIDE, n - tStage);
            tStage = n;
        }

        // Clear cached bone topology, names, tracks & local id when leaving a match
        // so stale pointers and reused entity ids never survive across transitions.
        {
            static bool hadEntities = false;
            if (!entities.items.empty()) {
                hadEntities = true;
            } else if (hadEntities) {
                hadEntities = false;
                settings.localPlayerId = 0;
                ClearAllMatchCaches();
            }
        }

        // Entity ids are reissued every match, so friend marks and cached
        // state are cleared whenever a new local player id appears.
        {
            static uint32_t matchLocalId = 0;
            if (settings.localPlayerId && settings.localPlayerId != matchLocalId) {
                matchLocalId = settings.localPlayerId;
                if (!g_manualFriends.empty()) {
                    std::printf("new match - %zu friend marks cleared\n",
                                g_manualFriends.size());
                    g_manualFriends.clear();
                }
                ClearAllMatchCaches();
            }
        }

        PruneStaleCaches(now2);

        // The local player is the nearest character to the eye: a third-person
        // camera parks 30-40 units behind the body and nothing else is that
        // close. Picking the nearest *entity* was wrong - a dropped item or a
        // map marker can sit closer than the player.
        //
        // The pick must also never re-run once it has landed, and that cost a
        // whole capture: the classifier briefly stopped vouching for the real
        // player, the pick moved to the vehicle he was riding - nearer the
        // camera, and it passes every character test - and the overlay then
        // drew a box on the player because he was no longer "self". The id is
        // held while that entity is still in the list, whatever the classifier
        // currently thinks of it.
        bool localPresent = false;
        if (settings.localPlayerId) {
            for (const auto& e : entities.items) {
                if (e.id == settings.localPlayerId) {
                    localPresent = true;
                    break;
                }
            }
        }
        if (entities.items.size() > 1 && !localPresent) {
            float best = 1e9f;
            uint32_t bestId = 0;
            for (const auto& e : entities.items) {
                if (e.distance >= best || e.distance > 120.0f)
                    continue;

                // A synthetic rider carries its vehicle's id, so it must never
                // win the local pick - that would make the car "self".
                if (e.synthetic)
                    continue;
                if (!IsCharacter(e, 0))
                    continue;
                auto it = g_tracks.find(e.id);
                if (it != g_tracks.end() && it->second.mounted)
                    continue;
                best = e.distance;
                bestId = e.id;
            }
            settings.localPlayerId = bestId;
        }

        // Poll the bind capture before the aimbot runs, so a key picked this
        // frame is already the key being held this frame.
        const int bound = PollAimKeyBind();
        if (bound) {
            if (g_bindTarget == 7) {
                settings.silentToggleKey = bound;
                g_silentToggleKeyHeld = true;
                std::printf("silent toggle key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 6) {
                settings.aimToggleKey = bound;
                g_aimToggleKeyHeld = true;
                std::printf("aimbot toggle key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 5) {
                settings.exitKey = bound;
                g_exitKeyHeld = true;
                std::printf("exit cheat key bound to %s (0x%02X) [session]\n",
                            KeyName(bound), bound);
            } else if (g_bindTarget == 4) {
                settings.menuKey = bound;
                g_menuKeyHeld = true;
                std::printf("menu key bound to %s (0x%02X) [session]\n",
                            KeyName(bound), bound);
            } else if (g_bindTarget == 3) {
                settings.friendKey = bound;
                std::printf("friend key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 1) {
                settings.silentAimKey = bound;
                settings.silentAimLmbOnly = true;
                std::printf("silent key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 8) {
                settings.screenshotKey = bound;
                g_screenshotKeyHeld = true;
                std::printf("screenshot key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            } else if (g_bindTarget == 9) {
                // One key, one job. A key already driving another hotkey is
                // refused rather than quietly producing two actions on one
                // press, which is the only way "no conflicts" can be true.
                const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                   bound == settings.aimToggleKey ||
                                   bound == settings.silentToggleKey ||
                                   bound == settings.screenshotKey ||
                                   bound == settings.friendKey ||
                                   bound == settings.aimKey ||
                                   bound == settings.silentAimKey ||
                                   bound == settings.fastDropKey ||
                                   bound == settings.fastSpeedKey;
                if (taken) {
                    std::printf("esp toggle key %s already drives another action - kept %s\n",
                                KeyName(bound), KeyName(settings.espToggleKey));
                } else {
                    settings.espToggleKey = bound;
                    g_espToggleKeyHeld = true;
                    std::printf("esp toggle key bound to %s (0x%02X)\n",
                                KeyName(bound), bound);
                    SaveConfig(settings);
                }
            } else if (g_bindTarget == 10) {
                if (FeatureAllowed(kFeatFastDrop)) {
                    // Same conflict rule as the ESP key. Also refuses the ESP key
                    // itself, so F1 cannot mean two switches at once.
                    const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                       bound == settings.aimToggleKey ||
                                       bound == settings.silentToggleKey ||
                                       bound == settings.screenshotKey ||
                                       bound == settings.friendKey ||
                                       bound == settings.aimKey ||
                                       bound == settings.silentAimKey ||
                                       bound == settings.espToggleKey ||
                                       bound == settings.fastSpeedKey;
                    if (taken) {
                        std::printf("force down key %s already drives another action - kept %s\n",
                                    KeyName(bound), KeyName(settings.fastDropKey));
                    } else {
                        settings.fastDropKey = bound;
                        g_fastDropKeyHeld = true;
                        std::printf("force down key bound to %s (0x%02X)\n",
                                    KeyName(bound), bound);
                        SaveConfig(settings);
                    }
                }
            } else if (g_bindTarget == 11) {
                const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                   bound == settings.aimToggleKey ||
                                   bound == settings.silentToggleKey ||
                                   bound == settings.screenshotKey ||
                                   bound == settings.friendKey ||
                                   bound == settings.aimKey ||
                                   bound == settings.silentAimKey ||
                                   bound == settings.espToggleKey ||
                                   bound == settings.fastDropKey;
                if (taken) {
                    std::printf("healer speed key %s already drives another action - kept %s\n",
                                KeyName(bound), KeyName(settings.fastSpeedKey));
                } else {
                    settings.fastSpeedKey = bound;
                    g_fastSpeedKeyHeld = true;
                    std::printf("healer speed key bound to %s (0x%02X)\n",
                                KeyName(bound), bound);
                    SaveConfig(settings);
                }
            } else if (g_bindTarget == 12) {
                if (aegis_guard::IsVipPlan()) {
                    const bool taken = bound == settings.menuKey || bound == settings.exitKey ||
                                       bound == settings.aimToggleKey ||
                                       bound == settings.silentToggleKey ||
                                       bound == settings.screenshotKey ||
                                       bound == settings.espToggleKey ||
                                       bound == settings.fastDropKey ||
                                       bound == settings.fastSpeedKey;
                    if (taken) {
                        std::printf("telekill key %s already drives another action - kept %s\n",
                                    KeyName(bound), KeyName(settings.telekillKey));
                    } else {
                        settings.telekillKey = bound;
                        std::printf("telekill key bound to %s (0x%02X)\n",
                                    KeyName(bound), bound);
                        SaveConfig(settings);
                    }
                }
            } else {
                settings.aimKey = bound;
                std::printf("aim key bound to %s (0x%02X)\n",
                            KeyName(bound), bound);
                SaveConfig(settings);
            }
        }

        // Manual friend marking. The nearest character to the crosshair inside
        // the aim fov is the one you are pointing at, which is the same rule the
        // aimbot uses - so "who gets marked" and "who the aim would have taken"
        // are the same answer.
        if (settings.friendKey && !g_menuOpen && live.valid) {
            static bool friendHeld = false;
            const bool down = (GetAsyncKeyState(settings.friendKey) & 0x8000) != 0;
            if (down && !friendHeld) {
                const float cx = width * 0.5f;
                const float cy = height * 0.5f;
                const float fovR = FovConeRadiusPx(live, settings.aimFovDeg, height);
                float best = fovR * fovR;
                uint32_t pick = 0;
                for (const auto& e : entities.items) {
                    if (e.id == settings.localPlayerId)
                        continue;
                    if (!IsCharacter(e, settings.localPlayerId))
                        continue;
                    float head[3] = { 0.0f, 0.0f, 0.0f };
                    AimPoint(e, settings, head);
                    const ScreenPoint sp = WorldToScreen(live, head);
                    if (sp.behind)
                        continue;
                    const float sx = (sp.x * 0.5f + 0.5f) * static_cast<float>(width);
                    const float sy = (0.5f - sp.y * 0.5f) * static_cast<float>(height);
                    const float d2 = (sx - cx) * (sx - cx) + (sy - cy) * (sy - cy);
                    if (d2 < best) {
                        best = d2;
                        pick = e.id;
                    }
                }
                if (pick)
                    ToggleManualFriend(pick);
            }
            friendHeld = down;
        }

        // SEH-guarded frame tick (calibration, targeting, fire, render).
        {
            DWORD sehCode = 0;
            if (!ExecuteGameFrameGuarded(&ov, &settings, &live, &entities, width, height, &sehCode)) {
                static ULONGLONG lastSehLogMs = 0;
                if (now2 - lastSehLogMs >= 2000) {
                    lastSehLogMs = now2;
                    std::printf("tick guard caught SEH 0x%08lX - frame skipped\n",
                                static_cast<unsigned long>(sehCode));
                }
                ResetAimRuntimeState();
                Sleep(16);
                continue;
            }
        }
        {
            const double n = QpcSec();
            PerfAddSlot(PERF_TICK, n - tStage);
            tStage = n;
        }

        // A heartbeat the launcher can read back. Without it a working run and
        // a run that resolved the camera but drew nothing look identical from
        // the outside, which is exactly the bug that hides for hours.
        const ULONGLONG now = GetTickCount64();
        if (now - g_lastReport >= 1000) {
            g_lastReport = now;

            // fovY is the number that has to move when the player scopes, and
            // the only one that proves the live projection read is doing its
            // job. Without it a correct box and a lucky one look identical in
            // a screenshot taken at range.
            const float fovY = live.proj[5] > 1e-6f
                ? 2.0f * std::atan(1.0f / live.proj[5]) * 57.29577951f
                : 0.0f;
            std::printf("frame %dx%d  entities %zu  onscreen %d  local %u  proj %s  "
                        "fovY %.2f  skel nodes %d models %d rigs %zu drawn %d\n",
                        width, height, entities.items.size(), g_lastOnScreen,
                        settings.localPlayerId,
                        live.projFromEngine ? "engine" : "built",
                        static_cast<double>(fovY),
                        g_lastSkelNodes, g_lastSkelModels,
                        g_frameSkeletons.size(), g_lastSkelDrawn);

            // Measured, not claimed: average and worst cost of each stage over
            // the last second, plus this process's share of one core. A café
            // box shows the truth here faster than any benchmark harness.
            {
                const double cpuSec = ProcessCpuSeconds() - g_perfCpuStart;
                const double wallSec = QpcSec() - g_perfWinStart;
                const int n = g_perfFrames > 0 ? g_perfFrames : 1;
                const double invN = 1.0 / static_cast<double>(n);
                std::printf("perf: fps %.0f  frame avg %.2fms max %.2f  "
                            "ent %.2f  skel %.2f  ride %.2f  tick %.2f  cpu %.1f%%\n",
                            wallSec > 1e-6 ? static_cast<double>(n) / wallSec : 0.0,
                            g_perfAcc[PERF_TOTAL] * 1000.0 * invN,
                            g_perfMax[PERF_TOTAL] * 1000.0,
                            g_perfAcc[PERF_ENT]  * 1000.0 * invN,
                            g_perfAcc[PERF_SKEL] * 1000.0 * invN,
                            g_perfAcc[PERF_RIDE] * 1000.0 * invN,
                            g_perfAcc[PERF_TICK] * 1000.0 * invN,
                            wallSec > 1e-6 ? cpuSec * 100.0 / wallSec : 0.0);
                g_perfCpuStart = ProcessCpuSeconds();
                g_perfWinStart = QpcSec();
                g_perfFrames = 0;
                for (int i = 0; i < PERF_SLOT_COUNT; ++i) {
                    g_perfAcc[i] = 0.0;
                    g_perfMax[i] = 0.0;
                }
            }

            // One line per second on the aimbot's own state. Without it "the
            // aimbot does nothing" is indistinguishable from "the key is not
            // held" and from "there was never a target in the fov".
            if (settings.aimbot) {
                const char* modeStr = (settings.aimMode == 0) ? "mouse"
                    : (g_aimMemStage == 0 ? "mem:holder"
                    : (g_aimMemStage == 1 ? "mem:pawn" : "mem->mouse"));
                std::printf("aim key 0x%02X (%s%s) mode %s bone %d held %d  cand %d  hit"
                             " %d  err %.2fdeg  "
                            "sent %d  fails %d  trim %.2f/%.2f  vis %d/%zu\n",
                            settings.aimKey, KeyName(settings.aimKey),
                            settings.aimAlsoLmb ? "+lmb" : "", modeStr,
                            settings.aimBone,
                            g_aimHeld, g_aimCand, g_aimHit, static_cast<double>(g_aimErr),
                            g_aimSent, g_aimFails, g_aimTrimYaw, g_aimTrimPitch,
                            g_lastSkelVisPass, g_frameSkeletons.size());
                WriteStatusLog("aim: mode %s bone %d held %d cand %d hit %d err %.2fdeg"
                                " sent %d fails %d trim %.2f/%.2f",
                               modeStr, settings.aimBone, g_aimHeld, g_aimCand, g_aimHit,
                               static_cast<double>(g_aimErr), g_aimSent, g_aimFails,
                               static_cast<double>(g_aimTrimYaw),
                               static_cast<double>(g_aimTrimPitch));
                g_aimSent = 0;
                g_aimFails = 0;
            }
            if (settings.silentAim) {
                std::printf("ray-redirect status=[%s]  lock #%u (%.2fdeg %.0fm)  armed %d  "
                            "s2w %u/%u  hbr %u/%u\n",
                            g_silentStatus, g_silentLockedId,
                            static_cast<double>(g_silentLockedConeDeg),
                            static_cast<double>(g_silentLockedDistM),
                            g_silentArmed ? 1 : 0,
                            g_silentS2wCalls, g_silentS2wRedirs,
                            g_silentHbrCalls, g_silentHbrRedirs);
            }

            // Team snap. Two rounds, eight seconds apart, so a field that is
            // stable per player can be told from one that merely happens to
            // match this instant. Written only on request.
            if (g_teamSnap) {
                static int snapRound = 0;
                static ULONGLONG snapNext = 0;
                if (snapRound < 2 && (snapNext == 0 || now >= snapNext)) {
                    if (settings.localPlayerId && g_characterCount >= 3) {
                        WriteTeamSnap(entities, settings.localPlayerId, snapRound);
                        std::printf("teamsnap round %d written\n", snapRound);
                        ++snapRound;
                        snapNext = now + 8000;
                    }
                }
            }

            // Full entity dump, twice a second, to a file next to the config.
            // A screenshot cannot answer "is the rider in the list, and where
            // does his record say he is" - and that is the whole of the mounted
            // character question. Reading the answer beats guessing at it.
            //
            // Written only when the list is non-empty. The dump used to be
            // overwritten unconditionally, so walking back to the lobby after a
            // match replaced the only snapshot worth reading with "n=0".
            {
                static ULONGLONG lastDump = 0;
                if (now - lastDump >= 500) {
                    lastDump = now;
                    if (!entities.items.empty()) {
                        if (FILE* f = std::fopen(DumpPath().c_str(), "w")) {
                            std::fprintf(f, "n=%zu local=%u\n",
                                         entities.items.size(), settings.localPlayerId);
                            for (const auto& e : entities.items) {
                                auto it = g_tracks.find(e.id);
                                const bool moved = it != g_tracks.end() && it->second.moved;
                                const bool mounted = it != g_tracks.end() && it->second.mounted;
                                std::fprintf(f,
                                    "%u  pos %10.2f %10.2f %10.2f  yaw %+.4f  h %5.2f  "
                                    "d %7.1f  char %d  moved %d  mounted %d  "
                                    "veh %d  prop %d  mate %d  hp %d/%d  sh %d/%d  hv %d/%d  "
                                    "model %s  name %s\n",
                                    e.id, static_cast<double>(e.pos[0]),
                                    static_cast<double>(e.pos[1]),
                                    static_cast<double>(e.pos[2]),
                                    static_cast<double>(e.yaw),
                                    static_cast<double>(e.bodyHeight),
                                    static_cast<double>(e.distance),
                                    LooksLikeCharacter(e) ? 1 : 0, moved ? 1 : 0,
                                    mounted ? 1 : 0, e.isVehicle ? 1 : 0,
                                    e.isProp ? 1 : 0, e.friendly ? 1 : 0,
                                    e.hp, e.maxHp, e.shieldHp, e.maxShieldHp,
                                    e.dtsHelmet, e.dtsVest,
                                    e.model.empty() ? "-" : e.model.c_str(),
                                    e.name.empty() ? "-" : e.name.c_str());
                            }
                            std::fclose(f);
                        }
                    }

                    // Every distinct archetype the game has spawned this session,
                    // appended as it is first seen. This is the list that says
                    // what loot looks like - a single snapshot cannot, because a
                    // pickup is only on the ground for as long as nobody took it.
                    static std::vector<std::string> seen;
                    std::string fresh;
                    for (const auto& e : entities.items) {
                        if (e.model.empty())
                            continue;
                        bool known = false;
                        for (const auto& s2 : seen) {
                            if (s2 == e.model) { known = true; break; }
                        }
                        if (!known) {
                            seen.push_back(e.model);
                            fresh += e.model;
                            fresh += '\n';
                        }
                    }
                    if (!fresh.empty()) {
                        std::string mp = DumpPath();
                        const size_t slash = mp.find_last_of("\\/");
                        if (slash != std::string::npos)
                            mp.resize(slash + 1);
                        mp += "rosesp_models.txt";
                        if (FILE* f = std::fopen(mp.c_str(), "a"))
                            std::fwrite(fresh.data(), 1, fresh.size(), f),
                            std::fclose(f);
                    }
                }
            }

            // The classifier is the gate in front of both the aimbot and the
            // player-only box filter. Zero characters here means every entity is
            // being rejected before either one ever sees it, and the box list is
            // only populated by the draw-everything fallback.
            {
                int yawNz = 0, movedN = 0, mountedN = 0, vehN = 0, propN = 0;
                int rideN = 0, synthN = 0, friendN = 0;
                int hpLiveN = 0, shActiveN = 0, shInferredN = 0;
                float nearestChar = -1.0f;
                for (const auto& e : entities.items) {
                    if (std::fabs(e.yaw) > 1e-4f) ++yawNz;
                    if (e.isVehicle) ++vehN;
                    if (e.isProp) ++propN;
                    if (e.riding) ++rideN;
                    if (e.synthetic) ++synthN;
                    if (e.friendly) ++friendN;
                    if (e.hasHpField) ++hpLiveN;
                    if (e.shieldHp > 0 || e.maxShieldHp > 0) ++shActiveN;
                    if (e.shieldHp > 0 && e.maxShieldHp == 0) ++shInferredN;
                    auto it = g_tracks.find(e.id);
                    if (it != g_tracks.end()) {
                        if (it->second.moved) ++movedN;
                        if (it->second.mounted) ++mountedN;
                    }

                    // How far the closest real character is. This is the number
                    // that decides whether "cand 0" means the filters are wrong
                    // or the aim range is simply shorter than the map.
                    if (e.id != settings.localPlayerId && IsCharacter(e, settings.localPlayerId)) {
                        if (nearestChar < 0.0f || e.distance < nearestChar)
                            nearestChar = e.distance;
                    }
                }
                std::printf("class chars %d  yawNonZero %d  moved %d  mounted %d  "
                            "veh %d  prop %d  riding %d  synthetic %d  tracked %zu  "
                            "names %zu  friends %d  vitals hp %d sh %d inf %d  "
                            "nearestChar %.1fu (%.0fm)  range %d  esp %d\n",
                            g_characterCount, yawNz, movedN, mountedN, vehN, propN,
                            rideN, synthN,
                            g_tracks.size(), NameCount(), friendN,
                            hpLiveN, shActiveN, shInferredN,
                            static_cast<double>(nearestChar),
                            static_cast<double>(nearestChar * 0.1f),
                            settings.aimMaxDistance, settings.maxDistance);

                // Whether the figure is actually animating cannot be read from
                // a screenshot at range, so it gets numbers: the nearest
                // character's measured speed, gait amplitude and phase. If amp
                // stays at zero while he runs, the gait never started; if phase
                // stands still, the clock is not advancing; if both move, the
                // figure is animating and the problem is proportion, not state.
                {
                    // `near` is a Windows macro. It has bitten this file before.
                    const Entity* closest = nullptr;
                    for (const auto& e : entities.items) {
                        if (e.id == settings.localPlayerId)
                            continue;
                        if (!IsCharacter(e, settings.localPlayerId))
                            continue;
                        if (!closest || e.distance < closest->distance)
                            closest = &e;
                    }
                    if (closest) {
                        auto it = g_motion.find(closest->id);
                        if (it != g_motion.end()) {
                            std::printf("motion id %u  dist %.0fu  speed %.1f  "
                                        "amp %.2f  phase %.2f  yaw %+.2f\n",
                                        closest->id,
                                        static_cast<double>(closest->distance),
                                        static_cast<double>(it->second.speed),
                                        static_cast<double>(it->second.amp),
                                        static_cast<double>(it->second.phase),
                                        static_cast<double>(closest->yaw));
                        }
                    }
                }
            }

            // One line per entity that the classifier would draw. Without it a
            // wrong box and a right box look the same from the outside: the
            // screenshot says "a box on that tree" and the log cannot say which
            // id put it there or why it qualified.
            if (g_debugEntities) {
                for (const auto& e : entities.items) {
                    auto it = g_tracks.find(e.id);
                    const bool chr = IsCharacter(e, settings.localPlayerId);
                    std::printf("  ent %u  tag 0x%X  type %u  f5C 0x%X  f60 0x%X  "
                                "%.0fm  yaw %+.4f  pitch %+.4f  spd %.1f  travel %.1f  "
                                "%s%s%s\n",
                                e.id, e.tag, e.type, e.flagA, e.flagB,
                                e.distance * 0.1f, e.yaw, e.pitch, e.speed,
                                it != g_tracks.end() ? it->second.travel : 0.0f,
                                chr ? "CHAR" : "    ",
                                (it != g_tracks.end() && it->second.moved) ? " MOVED" : "",
                                (it != g_tracks.end() && it->second.mounted) ? " MOUNTED" : "");
                }
            }
        }

        // Frame pacing: waitable timer, not a spin. The interval follows the
        // low-end switch, so a café box halves every per-frame cost at runtime.
        PerfAddSlot(PERF_TOTAL, QpcSec() - tFrame);
        ++g_perfFrames;
        frameNextTargetSec = (std::max)(
            frameNextTargetSec + (settings.lowEndMode ? kTargetFrameSlow : kTargetFrameSec),
            frameStartSec);
        pacer.waitUntil(frameNextTargetSec);
    }

done:
    ResetTelekill(false, 0);
    ShutdownFastDropHook();
    ShutdownSilentAim();
    DestroySurface(ov);
    if (ov.hwnd)
        DestroyWindow(ov.hwnd);
    FastDropReleaseInputs("overlay exit");
    if (g_proc)
        CloseHandle(g_proc);
    return 0;
}
