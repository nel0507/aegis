// updater.hpp — Obelisk auto-update + license gate for rosesp.
// Call rosesp::updater::boot(argc, argv) as the first line of main().
// If an update was downloaded and relaunched, it returns true — exit immediately.

#pragma once

#include "keyauth.hpp"
#include <shlobj.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace rosesp::updater {

namespace fs = std::filesystem;

struct Config {
    std::string base_url;   // e.g. https://obelisk.vercel.app
    std::string key;        // license key
    std::string token;      // last session token (not persisted — rotates)
    bool        skip_update = false;
};

// ------------------------------------------------------------
// tiny json field reader (only used for config.json)
// ------------------------------------------------------------
inline std::string json_field(const std::string& raw, const std::string& k) {
    std::string n = "\"" + k + "\"";
    size_t p = raw.find(n);
    if (p == std::string::npos) return {};
    p = raw.find(':', p); if (p == std::string::npos) return {};
    p++;
    while (p < raw.size() && (raw[p]==' '||raw[p]=='\t')) p++;
    if (p >= raw.size()) return {};
    if (raw[p] == '"') {
        size_t q = p + 1;
        while (q < raw.size() && raw[q] != '"') { if (raw[q]=='\\') q++; q++; }
        return raw.substr(p + 1, q - p - 1);
    }
    size_t q = p;
    while (q < raw.size() && raw[q] != ',' && raw[q] != '}') q++;
    return raw.substr(p, q - p);
}

inline fs::path config_dir() {
    wchar_t* p = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) {
        base = p;
        CoTaskMemFree(p);
    } else base = fs::temp_directory_path();
    auto d = base / L"Obelisk";
    std::error_code ec;
    fs::create_directories(d, ec);
    return d;
}
inline fs::path config_path() { return config_dir() / L"config.json"; }

inline Config load_config() {
    Config c;
    std::ifstream f(config_path());
    if (!f) return c;
    std::stringstream ss; ss << f.rdbuf();
    auto raw = ss.str();
    c.base_url = json_field(raw, "base_url");
    c.key      = json_field(raw, "key");
    return c;
}
inline void save_config(const Config& c) {
    std::ofstream f(config_path(), std::ios::trunc);
    f << "{\n"
      << "  \"base_url\": \"" << c.base_url << "\",\n"
      << "  \"key\": \"" << c.key << "\"\n"
      << "}\n";
}

inline std::string trim(std::string s) {
    while (!s.empty() && (s.back()=='\n'||s.back()=='\r'||s.back()==' '||s.back()=='\t')) s.pop_back();
    size_t i = 0; while (i<s.size() && (s[i]==' '||s[i]=='\t')) i++;
    return s.substr(i);
}

inline Config prompt_for_missing(Config c) {
    if (c.base_url.empty()) {
        std::cout << "Obelisk server URL (e.g. https://obelisk.vercel.app): " << std::flush;
        std::string s; std::getline(std::cin, s);
        c.base_url = trim(s);
    }
    if (c.key.empty()) {
        std::cout << "License key: " << std::flush;
        std::string s; std::getline(std::cin, s);
        c.key = trim(s);
    }
    save_config(c);
    return c;
}

// ------------------------------------------------------------
// semver-ish compare: "1.10.0" > "1.9.0"
// ------------------------------------------------------------
inline std::vector<int> parse_ver(const std::string& v) {
    std::vector<int> o;
    size_t i = 0;
    while (i < v.size()) {
        size_t j = i;
        int n = 0;
        while (j < v.size() && v[j] >= '0' && v[j] <= '9') { n = n * 10 + (v[j]-'0'); j++; }
        if (j == i) break;
        o.push_back(n);
        if (j >= v.size() || v[j] != '.') break;
        i = j + 1;
    }
    while (o.size() < 3) o.push_back(0);
    return o;
}
inline bool newer(const std::string& a, const std::string& b) {
    auto A = parse_ver(a), B = parse_ver(b);
    for (size_t i = 0; i < (std::max)(A.size(), B.size()); i++) {
        int ai = i < A.size() ? A[i] : 0;
        int bi = i < B.size() ? B[i] : 0;
        if (ai != bi) return ai > bi;
    }
    return false;
}

// ------------------------------------------------------------
// current exe path + relaunch
// ------------------------------------------------------------
inline fs::path current_exe() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(std::wstring(buf, n));
}

inline bool spawn_and_exit(const fs::path& exe, int argc, char** argv) {
    // Build command line: "<exe>" <arg1> <arg2>...
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    for (int i = 1; i < argc; i++) {
        cmd += L" \"";
        cmd += obelisk::w(argv[i]);
        cmd += L"\"";
    }

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);

    if (!CreateProcessW(exe.wstring().c_str(), buf.data(), nullptr, nullptr,
                        FALSE, 0, nullptr,
                        exe.parent_path().wstring().c_str(),
                        &si, &pi)) {
        std::cerr << "[updater] CreateProcess failed: " << GetLastError() << "\n";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// ------------------------------------------------------------
// public entry — call at the top of main()
// returns true if a newer version was spawned and the caller MUST exit.
// ------------------------------------------------------------
inline bool boot(int argc, char** argv, const char* current_version) {
    // honor --no-update / --skip-update flags
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--no-update") || !std::strcmp(argv[i], "--skip-update")) {
            std::cout << "[updater] skipping update check (flag)\n";
            return false;
        }
    }

    Config cfg = load_config();
    cfg = prompt_for_missing(cfg);

    std::cout << "[obelisk] " << cfg.base_url
              << "  v" << current_version << "\n";

    obelisk::Client client(cfg.base_url);
    auto v = client.verify(cfg.key);
    if (!v.ok) {
        std::cerr << "\n[obelisk] license FAILED: " << v.code
                  << " — " << v.reason << "\n"
                  << "Edit " << config_path().string() << " and try again.\n";
        std::cout << "Press Enter to quit...";
        std::string s; std::getline(std::cin, s);
        std::exit(2);
    }
    std::cout << "[obelisk] license OK  tier=" << v.tier
              << "  hwid=" << client.hwid_value().substr(0, 8) << "...\n";

    // heartbeat runs for the life of the process; leaks on std::exit is fine.
    static obelisk::Client* hb_owner = new obelisk::Client(cfg.base_url);
    hb_owner->start_heartbeat(v.token, std::chrono::seconds(60));

    auto lr = client.latest("client");
    if (lr.version.empty()) {
        std::cout << "[updater] no published client — continuing with current build.\n";
        return false;
    }
    std::cout << "[updater] latest = v" << lr.version << "\n";
    if (!newer(lr.version, current_version)) {
        std::cout << "[updater] up to date.\n";
        return false;
    }

    // Download next to the current exe with a stable, versioned name.
    auto exe = current_exe();
    auto dir = exe.parent_path();
    std::wstring new_name = L"rosesp_" + obelisk::w(lr.version) + L".exe";
    auto new_exe = dir / new_name;

    std::cout << "[updater] downloading v" << lr.version
              << " (" << lr.size << " bytes) ...\n";

    bool ok = client.download_verified(lr, new_exe.wstring(),
        [](uint64_t p, uint64_t t) {
            if (t) {
                int pct = (int)((p * 100) / t);
                std::cout << "\r[updater] " << pct << "%  " << p << "/" << t << std::flush;
            }
            return true;
        });
    std::cout << "\n";
    if (!ok) {
        std::cerr << "[updater] download / hash verification failed — continuing with current build.\n";
        return false;
    }

    std::cout << "[updater] relaunching " << new_exe.string() << "\n";
    if (!spawn_and_exit(new_exe, argc, argv)) return false;
    return true;
}

} // namespace rosesp::updater
