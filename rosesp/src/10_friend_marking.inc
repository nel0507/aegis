// ---------------------------------------------------------------------------
// Friend marking
//
// Matches player nicknames case-insensitively against a comma-separated friend
// list, alongside manual per-match entity id marking via hotkey.
// ---------------------------------------------------------------------------
std::vector<std::string> g_friendNames;

std::string LowerAscii(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);
    return out;
}

// Comma separated, spaces trimmed. Rebuilt only when the field is edited.
void SetFriendSpec(const char* spec)
{
    std::vector<std::string> list;
    std::string cur;
    for (const char* p = spec;; ++p) {
        if (*p == ',' || *p == '\0') {
            const size_t a = cur.find_first_not_of(" \t");
            const size_t b = cur.find_last_not_of(" \t");
            if (a != std::string::npos && b != std::string::npos)
                list.push_back(LowerAscii(cur.substr(a, b - a + 1)));
            cur.clear();
            if (*p == '\0')
                break;
            continue;
        }
        cur.push_back(*p);
    }
    std::lock_guard<std::mutex> lock(g_nameMutex);
    g_friendNames.swap(list);
}

bool IsFriendName(const std::string& name)
{
    if (name.empty())
        return false;

    // The list is empty unless friend_spec is filled in, which is the normal
    // case. Checking that before LowerAscii() turns a per-entity, per-frame
    // heap allocation into a map-size test.
    std::lock_guard<std::mutex> lock(g_nameMutex);
    if (g_friendNames.empty())
        return false;
    const std::string low = LowerAscii(name);
    for (const auto& f : g_friendNames)
        if (f == low)
            return true;
    return false;
}
