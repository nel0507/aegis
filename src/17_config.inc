// ---------------------------------------------------------------------------
// Config
//
// The overlay runs elevated from a scheduled task, so the working directory is
// not the one it was launched from. The path is resolved next to the binary
// instead, which is the only place guaranteed to be writable and stable.
// ---------------------------------------------------------------------------

std::string ConfigPath()
{
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n)
        return "rosesp.ini";
    std::wstring w(path, n);
    const size_t slash = w.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        w.resize(slash + 1);
    w += L"rosesp.ini";
    char narrow[MAX_PATH * 2]{};
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, narrow, sizeof(narrow), nullptr, nullptr);
    return std::string(narrow);
}

std::string ConfigSlotPath(int slot)
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    else
        p.clear();
    char name[32]{};
    std::snprintf(name, sizeof(name), "rosesp_slot%d.ini", (std::max)(1, (std::min)(3, slot)));
    p += name;
    return p;
}

bool ConfigSlotExists(int slot)
{
    const std::string p = ConfigSlotPath(slot);
    const DWORD attr = GetFileAttributesA(p.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

const char* ConfigPresetName(int preset)
{
    switch (preset) {
    case 0:  return "Best Config";
    case 1:  return "Legit";
    case 2:  return "Aggressive";
    case 3:  return "Performance";
    default: return "Custom";
    }
}

// Same folder as the config. The dump answers questions the screen cannot: what
// a mounted character's entity record actually contains, and whether it is in
// the list at all.
std::string DumpPath()
{
    std::string p = ConfigPath();
    const size_t slash = p.find_last_of("\\/");
    if (slash != std::string::npos)
        p.resize(slash + 1);
    p += "rosesp_entities.txt";
    return p;
}
