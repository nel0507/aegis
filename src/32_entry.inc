// ---------------------------------------------------------------------------
// Entry
// ---------------------------------------------------------------------------

void WriteStatusLog(const char* fmt, ...)
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos) p.resize(slash + 1);
    p += "rosesp_status.log";
    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "a") != 0 || !f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::fprintf(f, "[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}

void TerminateOtherRosEspInstances()
{
    const DWORD selfPid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == selfPid) continue;
            std::wstring exe = pe.szExeFile;
            for (auto& ch : exe) ch = static_cast<wchar_t>(towlower(ch));
            if (exe.find(L"rosesp") != std::wstring::npos) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (h) {
                    TerminateProcess(h, 0);
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}
