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

    // Present is not the same as enabled. The DACL on ros64.exe checks the
    // enabled state, so a process that merely holds the privilege still gets
    // ERROR_ACCESS_DENIED.
    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(token);
    return ok && err == ERROR_SUCCESS;
}

char g_modBaseDiag[160] = "";

std::vector<DWORD> FindProcessIds(const wchar_t* name)
{
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return pids;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0 && pe.cntThreads > 0) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

DWORD FindProcessId(const wchar_t* name)
{
    auto pids = FindProcessIds(name);
    return pids.empty() ? 0 : pids.front();
}

bool ValidatePeImageAt(uint64_t addr, uint64_t* sizeOut)
{
    if (!g_proc || addr < 0x10000ull)
        return false;
    uint16_t mz = 0;
    uint32_t e_lfanew = 0;
    uint32_t peSig = 0;
    uint32_t sizeOfImage = 0;
    SIZE_T got = 0;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr), &mz, sizeof(mz), &got) ||
        got != sizeof(mz) || mz != 0x5A4D)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + 0x3C), &e_lfanew,
                           sizeof(e_lfanew), &got) ||
        got != sizeof(e_lfanew) || e_lfanew < 0x40 || e_lfanew > 0x1000)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + e_lfanew), &peSig,
                           sizeof(peSig), &got) ||
        got != sizeof(peSig) || peSig != 0x00004550)
        return false;
    if (!ReadProcessMemory(g_proc, reinterpret_cast<LPCVOID>(addr + e_lfanew + 0x50), &sizeOfImage,
                           sizeof(sizeOfImage), &got) ||
        got != sizeof(sizeOfImage) || sizeOfImage < 0x10000)
        return false;
    if (sizeOut)
        *sizeOut = sizeOfImage;
    return true;
}

uint64_t ModuleBase(DWORD pid, const wchar_t* name, uint64_t* sizeOut)
{
    uint64_t base = 0;
    DWORD thErr = 0, psapiErr = 0, pebRpmErr = 0, directErr = 0;
    LONG ntStatus = 0;
    int vqImages = 0;

    // 1) Try Toolhelp first (with brief retries for ERROR_BAD_LENGTH /
    //    ERROR_PARTIAL_COPY on Win10).
    for (int attempt = 0; attempt < 3 && !base; ++attempt) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap == INVALID_HANDLE_VALUE) {
            thErr = GetLastError();
            Sleep(10);
            continue;
        }
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me)) {
            do {
                if (_wcsicmp(me.szModule, name) == 0) {
                    base = reinterpret_cast<uint64_t>(me.modBaseAddr);
                    if (sizeOut)
                        *sizeOut = me.modBaseSize;
                    break;
                }
            } while (Module32NextW(snap, &me));
        } else {
            thErr = GetLastError();
        }
        CloseHandle(snap);
    }

    // 2) Fallback via PSAPI EnumProcessModulesEx (1024 slots; falls back to
    //    mods[0] if name lookup fails).
    if (!base && g_proc) {
        HMODULE mods[1024]{};
        DWORD needed = 0;
        if (EnumProcessModulesEx(g_proc, mods, sizeof(mods), &needed, LIST_MODULES_64BIT)) {
            const DWORD count = (std::min)(static_cast<DWORD>(sizeof(mods) / sizeof(mods[0])),
                                           needed / static_cast<DWORD>(sizeof(HMODULE)));
            for (DWORD i = 0; i < count; ++i) {
                wchar_t modName[MAX_PATH]{};
                if (GetModuleBaseNameW(g_proc, mods[i], modName, MAX_PATH) &&
                    _wcsicmp(modName, name) == 0) {
                    MODULEINFO mi{};
                    if (GetModuleInformation(g_proc, mods[i], &mi, sizeof(mi))) {
                        base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                        if (sizeOut)
                            *sizeOut = mi.SizeOfImage;
                    } else {
                        base = reinterpret_cast<uint64_t>(mods[i]);
                    }
                    break;
                }
            }
            if (!base && count > 0 && mods[0]) {
                MODULEINFO mi{};
                if (GetModuleInformation(g_proc, mods[0], &mi, sizeof(mi))) {
                    base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
                    if (sizeOut)
                        *sizeOut = mi.SizeOfImage;
                } else {
                    base = reinterpret_cast<uint64_t>(mods[0]);
                    if (sizeOut) {
                        uint64_t peSz = 0;
                        *sizeOut = ValidatePeImageAt(base, &peSz) ? peSz : 0x6000000ull;
                    }
                }
            }
        } else {
            psapiErr = GetLastError();
        }
    }

    // 3) Fallback: PEB->ImageBaseAddress via NtQueryInformationProcess.
    if (!base && g_proc) {
        using FnNtQueryInfo = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
        auto nt = reinterpret_cast<FnNtQueryInfo>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
        if (nt) {
            struct PebBasicInfo {
                PVOID Reserved1;
                PVOID PebBaseAddress;
                PVOID Reserved2[2];
                ULONG_PTR UniqueProcessId;
                PVOID Reserved3;
            } pbi{};
            ntStatus = nt(g_proc, 0, &pbi, sizeof(pbi), nullptr);
            if (ntStatus >= 0 && pbi.PebBaseAddress) {
                uint64_t imgBase = 0;
                SIZE_T got = 0;
                const auto pebImgAddr = reinterpret_cast<LPCVOID>(
                    reinterpret_cast<uintptr_t>(pbi.PebBaseAddress) + 0x10);
                if (ReadProcessMemory(g_proc, pebImgAddr, &imgBase, sizeof(imgBase), &got) &&
                    got == sizeof(imgBase) && imgBase >= 0x10000ull) {
                    base = imgBase;
                    if (sizeOut) {
                        uint64_t peSz = 0;
                        *sizeOut = ValidatePeImageAt(base, &peSz) ? peSz : 0x6000000ull;
                    }
                } else {
                    pebRpmErr = GetLastError();
                }
            }
        }
    }

    // 4) Fallback: direct preferred base (0x140000000) PE header probe.
    if (!base && g_proc) {
        uint64_t peSz = 0;
        if (ValidatePeImageAt(0x140000000ull, &peSz) && peSz >= 0x1000000ull) {
            base = 0x140000000ull;
            if (sizeOut) *sizeOut = peSz;
        } else {
            directErr = GetLastError();
        }
    }

    // 5) Fallback: VirtualQueryEx scan for MEM_IMAGE matching target filename or >48 MB PE image.
    if (!base && g_proc) {
        uintptr_t cursor = 0x10000;
        MEMORY_BASIC_INFORMATION mbi{};
        while (cursor < 0x00007FFFFFFFFFFFull &&
               VirtualQueryEx(g_proc, reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) == sizeof(mbi)) {
            if (mbi.State == MEM_COMMIT
                && mbi.Type == MEM_IMAGE
                && mbi.AllocationBase == mbi.BaseAddress) {
                ++vqImages;
                const uint64_t cand = reinterpret_cast<uint64_t>(mbi.BaseAddress);
                wchar_t mappedPath[MAX_PATH]{};
                bool nameMatch = false;
                if (GetMappedFileNameW(g_proc, mbi.BaseAddress, mappedPath, MAX_PATH) > 0) {
                    const wchar_t* slash = std::wcsrchr(mappedPath, L'\\');
                    const wchar_t* fileOnly = slash ? (slash + 1) : mappedPath;
                    if (_wcsicmp(fileOnly, name) == 0)
                        nameMatch = true;
                }
                uint64_t peSz = 0;
                if (nameMatch) {
                    base = cand;
                    if (sizeOut)
                        *sizeOut = ValidatePeImageAt(cand, &peSz) ? peSz : 0x6000000ull;
                    break;
                }
                if (ValidatePeImageAt(cand, &peSz) && peSz >= 0x3000000ull) {
                    base = cand;
                    if (sizeOut) *sizeOut = peSz;
                    break;
                }
            }
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (next <= cursor) break;
            cursor = next;
        }
    }

    if (!base) {
        std::snprintf(g_modBaseDiag, sizeof(g_modBaseDiag),
                      "th=%lu psapi=%lu nt=0x%lX pebRpm=%lu dir=%lu vqImg=%d",
                      static_cast<unsigned long>(thErr),
                      static_cast<unsigned long>(psapiErr),
                      static_cast<unsigned long>(ntStatus),
                      static_cast<unsigned long>(pebRpmErr),
                      static_cast<unsigned long>(directErr),
                      vqImages);
    }
    return base;
}
