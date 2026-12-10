// keyauth.hpp — header-only Obelisk KeyAuth client (Windows, C++17)
// POST /api/keyauth/verify, /api/keyauth/heartbeat
// GET  /api/releases/latest, /api/releases/download
//
// deps: WinHTTP (winhttp.lib), WinCrypt (advapi32.lib, bcrypt.lib)
// link:  winhttp.lib advapi32.lib bcrypt.lib user32.lib
//
// usage:
//   obelisk::Client c("https://your-domain.vercel.app");
//   auto v = c.verify("XXXXX-XXXXX-XXXXX-XXXXX");
//   if (!v.ok) { show(v.reason); exit(1); }
//   c.start_heartbeat(v.token, std::chrono::seconds(60));
//   auto lr = c.latest("client");
//   c.download_verified(lr, L"C:\\path\\to\\client_runtime.exe");

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")

namespace obelisk {

// ---------- utf-8 / utf-16 ----------
inline std::wstring w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring o(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n);
    return o;
}
inline std::string u8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

// ---------- hex ----------
inline std::string to_hex(const unsigned char* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string o; o.resize(n * 2);
    for (size_t i = 0; i < n; i++) { o[i*2] = d[p[i]>>4]; o[i*2+1] = d[p[i]&15]; }
    return o;
}

// ---------- sha256 (bcrypt) ----------
struct Sha256 {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::vector<UCHAR> obj;
    DWORD hashLen = 0;
    bool ok = false;
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return;
        DWORD objLen = 0, cb = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) < 0) return;
        if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH,  (PUCHAR)&hashLen,sizeof(hashLen),&cb, 0) < 0) return;
        obj.resize(objLen);
        if (BCryptCreateHash(alg, &h, obj.data(), objLen, nullptr, 0, 0) < 0) return;
        ok = true;
    }
    ~Sha256() {
        if (h)   BCryptDestroyHash(h);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    void update(const void* p, size_t n) {
        if (ok) BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0);
    }
    std::string hex() {
        std::vector<UCHAR> out(hashLen);
        if (!ok || BCryptFinishHash(h, out.data(), hashLen, 0) < 0) return {};
        return to_hex(out.data(), out.size());
    }
};

inline std::string sha256_file(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    Sha256 h;
    char buf[1<<15];
    while (f.read(buf, sizeof(buf)) || f.gcount()) h.update(buf, (size_t)f.gcount());
    return h.hex();
}

// ---------- HWID ----------
inline std::string machine_guid() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography",
                      0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return {};
    wchar_t buf[128]; DWORD cb = sizeof(buf); DWORD type = 0;
    std::string out;
    if (RegQueryValueExW(k, L"MachineGuid", nullptr, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS
        && type == REG_SZ) {
        out = u8(std::wstring(buf, cb/sizeof(wchar_t) - 1));
    }
    RegCloseKey(k);
    return out;
}
inline uint32_t volume_serial(wchar_t drive = L'C') {
    wchar_t root[4] = { drive, L':', L'\\', 0 };
    DWORD sn = 0;
    if (!GetVolumeInformationW(root, nullptr, 0, &sn, nullptr, nullptr, nullptr, 0)) return 0;
    return sn;
}
// stable enough for license binding without hitting SMBIOS.
inline std::string hwid() {
    std::string g = machine_guid();
    uint32_t vs = volume_serial();
    Sha256 h;
    h.update(g.data(), g.size());
    h.update(&vs, sizeof(vs));
    auto hex = h.hex();
    return hex.substr(0, 32); // 128 bits is plenty
}

// ---------- tiny JSON reader (flat, strings + numbers + bool only) ----------
struct Json {
    std::string raw;
    static std::string unescape(const std::string& s) {
        std::string o; o.reserve(s.size());
        for (size_t i = 0; i < s.size(); i++) {
            char c = s[i];
            if (c == '\\' && i + 1 < s.size()) {
                char n = s[++i];
                switch (n) {
                    case 'n': o += '\n'; break;
                    case 't': o += '\t'; break;
                    case 'r': o += '\r'; break;
                    case '"': o += '"';  break;
                    case '\\':o += '\\'; break;
                    case '/': o += '/';  break;
                    default:  o += n;    break;
                }
            } else o += c;
        }
        return o;
    }
    // Finds "key" at any depth and returns raw value token. Naive — fine for our shapes.
    std::string val(const std::string& key) const {
        std::string needle = "\"" + key + "\"";
        size_t p = raw.find(needle);
        if (p == std::string::npos) return {};
        p = raw.find(':', p + needle.size());
        if (p == std::string::npos) return {};
        p++;
        while (p < raw.size() && (raw[p]==' '||raw[p]=='\t'||raw[p]=='\n'||raw[p]=='\r')) p++;
        if (p >= raw.size()) return {};
        if (raw[p] == '"') {
            size_t q = p + 1;
            while (q < raw.size()) {
                if (raw[q] == '\\') { q += 2; continue; }
                if (raw[q] == '"') break;
                q++;
            }
            return unescape(raw.substr(p + 1, q - p - 1));
        }
        size_t q = p;
        while (q < raw.size() && raw[q] != ',' && raw[q] != '}' && raw[q] != ']') q++;
        std::string v = raw.substr(p, q - p);
        while (!v.empty() && (v.back()==' '||v.back()=='\t'||v.back()=='\n'||v.back()=='\r')) v.pop_back();
        return v;
    }
    bool as_bool(const std::string& k) const {
        auto v = val(k);
        return v == "true" || v == "1";
    }
    long long as_i64(const std::string& k) const {
        auto v = val(k);
        if (v.empty()) return 0;
        try { return std::stoll(v); } catch (...) { return 0; }
    }
};

// ---------- WinHTTP ----------
struct HttpResult {
    bool   ok   = false;
    DWORD  code = 0;
    std::string body;
    std::wstring err;
};

struct Url {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 443;
    bool https = true;
    static Url parse(const std::string& u) {
        Url r;
        auto s = w(u);
        size_t p = 0;
        if (s.rfind(L"https://", 0) == 0) { r.https = true;  p = 8; r.port = 443; }
        else if (s.rfind(L"http://", 0) == 0) { r.https = false; p = 7; r.port = 80; }
        size_t slash = s.find(L'/', p);
        std::wstring hostport = (slash == std::wstring::npos) ? s.substr(p) : s.substr(p, slash - p);
        r.path = (slash == std::wstring::npos) ? L"/" : s.substr(slash);
        size_t colon = hostport.find(L':');
        if (colon != std::wstring::npos) {
            r.host = hostport.substr(0, colon);
            r.port = (INTERNET_PORT)_wtoi(hostport.substr(colon + 1).c_str());
        } else r.host = hostport;
        return r;
    }
};

inline HttpResult http_request(const std::string& base,
                               const std::wstring& verb,
                               const std::string& path,
                               const std::string& body,
                               const std::vector<std::wstring>& extra_headers,
                               std::function<bool(uint64_t, uint64_t)> on_progress = nullptr,
                               std::vector<unsigned char>* raw_out = nullptr) {
    HttpResult out;
    Url u = Url::parse(base);
    std::wstring full_path = u.path;
    if (full_path.size() && full_path.back() == L'/') full_path.pop_back();
    full_path += w(path);

    HINTERNET hS = WinHttpOpen(L"Obelisk-KeyAuth/1.0",
                               WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hS) { out.err = L"WinHttpOpen"; return out; }

    HINTERNET hC = WinHttpConnect(hS, u.host.c_str(), u.port, 0);
    if (!hC) { out.err = L"WinHttpConnect"; WinHttpCloseHandle(hS); return out; }

    DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hR = WinHttpOpenRequest(hC, verb.c_str(), full_path.c_str(),
                                      nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hR) { out.err = L"WinHttpOpenRequest"; WinHttpCloseHandle(hC); WinHttpCloseHandle(hS); return out; }

    // headers
    std::wstring hdrs;
    for (auto& h : extra_headers) hdrs += h + L"\r\n";
    if (!body.empty()) hdrs += L"Content-Type: application/json\r\n";

    BOOL sent = WinHttpSendRequest(hR,
        hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
        hdrs.empty() ? 0 : (DWORD)-1L,
        body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
        (DWORD)body.size(), (DWORD)body.size(), 0);
    if (!sent || !WinHttpReceiveResponse(hR, nullptr)) {
        out.err = L"Send/Receive"; goto done;
    }

    {
        DWORD status = 0, cb = sizeof(status);
        WinHttpQueryHeaders(hR, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &cb, WINHTTP_NO_HEADER_INDEX);
        out.code = status;

        uint64_t total = 0;
        DWORD clcb = sizeof(uint64_t);
        WinHttpQueryHeaders(hR, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER64,
                            WINHTTP_HEADER_NAME_BY_INDEX, &total, &clcb, WINHTTP_NO_HEADER_INDEX);

        uint64_t pulled = 0;
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hR, &avail) && avail) {
            std::vector<char> buf(avail);
            DWORD got = 0;
            if (!WinHttpReadData(hR, buf.data(), avail, &got)) break;
            if (raw_out) raw_out->insert(raw_out->end(), buf.begin(), buf.begin() + got);
            else         out.body.append(buf.data(), got);
            pulled += got;
            if (on_progress && !on_progress(pulled, total)) { out.err = L"aborted"; goto done; }
        }
        out.ok = (out.code >= 200 && out.code < 400);
    }

done:
    WinHttpCloseHandle(hR);
    WinHttpCloseHandle(hC);
    WinHttpCloseHandle(hS);
    return out;
}

// ---------- api wrappers ----------
struct VerifyResult {
    bool ok = false;
    std::string code;          // "ok" | "expired" | "banned" | ...
    std::string reason;
    std::string token;
    std::string tier;
    long long   expires_at = 0; // ms since epoch, 0 = lifetime
};
struct ReleaseInfo {
    std::string target;
    std::string version;
    long long   size = 0;
    std::string sha256;
    std::string url;
    std::string changelog;
};

class Client {
public:
    explicit Client(std::string base_url)
        : base_(std::move(base_url)), hwid_(hwid()) {}

    const std::string& hwid_value() const { return hwid_; }

    VerifyResult verify(const std::string& license_key) {
        std::string body = "{\"key\":\"" + json_escape(license_key)
                         + "\",\"hwid\":\"" + json_escape(hwid_) + "\"}";
        auto r = http_request(base_, L"POST", "/api/keyauth/verify", body, {});
        Json j{ r.body };
        VerifyResult v;
        v.ok = j.as_bool("ok");
        v.code = j.val("code");
        v.reason = j.val("reason");
        v.token = j.val("token");
        v.tier = j.val("tier");
        v.expires_at = j.as_i64("expiresAt");
        if (!r.ok && v.reason.empty()) v.reason = "network error (" + std::to_string(r.code) + ")";
        return v;
    }

    bool heartbeat(const std::string& token) {
        std::string body = "{\"token\":\"" + json_escape(token) + "\"}";
        auto r = http_request(base_, L"POST", "/api/keyauth/heartbeat", body, {});
        return r.ok && Json{r.body}.as_bool("ok");
    }

    void start_heartbeat(std::string token, std::chrono::seconds period = std::chrono::seconds(60)) {
        stop_heartbeat();
        running_ = true;
        hb_ = std::thread([this, token = std::move(token), period]() {
            while (running_) {
                heartbeat(token);
                for (int i = 0; i < (int)period.count() && running_; i++)
                    std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        });
    }
    void stop_heartbeat() {
        running_ = false;
        if (hb_.joinable()) hb_.join();
    }
    ~Client() { stop_heartbeat(); }

    ReleaseInfo latest(const std::string& target /* "loader" | "client" */) {
        auto r = http_request(base_, L"GET", "/api/releases/latest?target=" + target, "", {});
        Json j{ r.body };
        ReleaseInfo ri;
        ri.target = j.val("target");
        ri.version = j.val("version");
        ri.size = j.as_i64("size");
        ri.sha256 = j.val("sha256");
        ri.url = j.val("url");
        ri.changelog = j.val("changelog");
        return ri;
    }

    // Downloads `info.url` directly (Vercel Blob), verifies sha256, writes atomically.
    bool download_verified(const ReleaseInfo& info,
                           const std::wstring& out_path,
                           std::function<bool(uint64_t, uint64_t)> on_progress = nullptr) {
        if (info.url.empty() || info.sha256.empty()) return false;
        std::vector<unsigned char> blob;
        Url u = Url::parse(info.url);
        auto r = http_request(info.url, L"GET", "", "", {}, on_progress, &blob);
        if (!r.ok) return false;

        Sha256 h; h.update(blob.data(), blob.size());
        if (h.hex() != info.sha256) return false;

        std::wstring tmp = out_path + L".part";
        {
            std::ofstream of(tmp, std::ios::binary | std::ios::trunc);
            if (!of) return false;
            of.write((const char*)blob.data(), (std::streamsize)blob.size());
        }
        MoveFileExW(tmp.c_str(), out_path.c_str(), MOVEFILE_REPLACE_EXISTING);
        return true;
    }

private:
    static std::string json_escape(const std::string& s) {
        std::string o; o.reserve(s.size() + 2);
        for (char c : s) {
            if (c == '"' || c == '\\') { o += '\\'; o += c; }
            else if (c == '\n') o += "\\n";
            else if (c == '\r') o += "\\r";
            else if (c == '\t') o += "\\t";
            else o += c;
        }
        return o;
    }

    std::string base_;
    std::string hwid_;
    std::thread hb_;
    std::atomic<bool> running_{ false };
};

} // namespace obelisk
