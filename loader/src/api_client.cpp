// projects/AegisPlatform/loader/src/api_client.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include "aegis_security.hpp"
#include "api_client.h"
#include "hwid.h"
#include "json_mini.h"

#include <algorithm>
#include <fstream>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace aegis {

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

struct ParsedUrl {
    bool valid = false;
    bool isHttps = false;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTP_PORT;
    std::wstring basePath;
};

ParsedUrl ParseBaseUrl(const std::string& urlUtf8) {
    ParsedUrl result{};
    std::wstring wurl = Utf8ToWide(urlUtf8);
    URL_COMPONENTS comps{};
    comps.dwStructSize = sizeof(comps);

    wchar_t hostBuf[256] = {};
    wchar_t pathBuf[512] = {};
    comps.lpszHostName = hostBuf;
    comps.dwHostNameLength = _countof(hostBuf);
    comps.lpszUrlPath = pathBuf;
    comps.dwUrlPathLength = _countof(pathBuf);

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &comps)) {
        return result;
    }

    result.valid = true;
    result.isHttps = (comps.nScheme == INTERNET_SCHEME_HTTPS);
    result.host.assign(comps.lpszHostName, comps.dwHostNameLength);
    result.port = comps.nPort;
    result.basePath.assign(comps.lpszUrlPath, comps.dwUrlPathLength);
    while (!result.basePath.empty() && result.basePath.back() == L'/') {
        result.basePath.pop_back();
    }
    return result;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
};

ReleaseInfo ParseReleaseObject(const json_mini::Value* obj) {
    ReleaseInfo r{};
    if (!obj || !obj->IsObject()) return r;
    r.available = obj->GetBool("available", false);
    r.mandatory = obj->GetBool("mandatory", false);
    r.releaseId = obj->GetInt("releaseId", obj->GetInt("id", 0));
    r.version = obj->GetString("version");
    r.channel = obj->GetString("channel", "stable");
    r.changelog = obj->GetString("changelog");
    r.fileName = obj->GetString("fileName");
    r.fileSize = obj->GetInt("fileSize", 0);
    r.sha256 = obj->GetString("sha256");
    r.downloadUrl = obj->GetString("downloadUrl");
    return r;
}

} // namespace

ApiClient::ApiClient(std::string baseUrl) : baseUrl_(std::move(baseUrl)) {}

void ApiClient::SetBaseUrl(const std::string& baseUrl) {
    baseUrl_ = baseUrl;
}

ApiClient::HttpResponse ApiClient::SendJsonRequest(
    const wchar_t* method,
    const std::string& pathAndQuery,
    const std::string& jsonBody,
    const std::string& bearerToken) const {
    HttpResponse resp{};
    ParsedUrl parsed = ParseBaseUrl(baseUrl_);
    if (!parsed.valid) {
        resp.error = "Invalid server URL configuration.";
        return resp;
    }
#ifdef NDEBUG
    if (!parsed.isHttps) {
        resp.error = "Insecure server transport rejected.";
        return resp;
    }
#endif

    // Direct connection only (WINHTTP_ACCESS_TYPE_NO_PROXY) so local MITM proxies
    // like Fiddler/Charles/mitmproxy cannot intercept license traffic.
    DWORD lastErr = 0;
    {
        const std::wstring ua = Utf8ToWide(AEGIS_XOR("AegisLoader/1.6.9"));
        WinHttpHandle hSession(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!hSession.h) {
            lastErr = GetLastError();
            resp.error = "Cannot initialize secure transport (code " + std::to_string(lastErr) + ").";
            return resp;
        }

        WinHttpSetTimeouts(hSession.h, 10000, 12000, 15000, 25000);
        if (parsed.isHttps) {
            DWORD secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
            if (!WinHttpSetOption(hSession.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags))) {
                secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
                WinHttpSetOption(hSession.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags));
            }
        }

        WinHttpHandle hConnect(WinHttpConnect(hSession.h, parsed.host.c_str(), parsed.port, 0));
        if (!hConnect.h) {
            lastErr = GetLastError();
            resp.error = "Cannot reach authentication server (code " + std::to_string(lastErr) + ").";
            return resp;
        }

        std::wstring fullPath = parsed.basePath + Utf8ToWide(pathAndQuery);
        DWORD reqFlags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
        WinHttpHandle hRequest(WinHttpOpenRequest(hConnect.h, method, fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
        if (!hRequest.h) {
            lastErr = GetLastError();
            resp.error = "Cannot create secure request (code " + std::to_string(lastErr) + ").";
            return resp;
        }

        std::wstring headers = L"Accept: application/json\r\n";
        if (!jsonBody.empty()) {
            headers += L"Content-Type: application/json\r\n";
        }
        if (!bearerToken.empty()) {
            headers += L"Authorization: Bearer " + Utf8ToWide(bearerToken) + L"\r\n";
        }

        BOOL sent = WinHttpSendRequest(
            hRequest.h,
            headers.c_str(),
            static_cast<DWORD>(headers.size()),
            jsonBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(jsonBody.data()),
            static_cast<DWORD>(jsonBody.size()),
            static_cast<DWORD>(jsonBody.size()),
            0);

        if (!sent || !WinHttpReceiveResponse(hRequest.h, nullptr)) {
            lastErr = GetLastError();
            resp.error = "Cannot reach authentication server (code " + std::to_string(lastErr) + ").";
            return resp;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
        resp.statusCode = static_cast<int>(statusCode);
        resp.transportOk = true;

        std::string body;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest.h, &avail) || avail == 0) break;
            std::vector<char> chunk(avail);
            DWORD readBytes = 0;
            if (!WinHttpReadData(hRequest.h, chunk.data(), avail, &readBytes) || readBytes == 0) break;
            body.append(chunk.data(), readBytes);
        }
        resp.body = std::move(body);
        return resp;
    }
}

ServerStatusInfo ApiClient::FetchServerStatus() const {
    ServerStatusInfo info{};
    const std::string nonce = aegis_sec::GenerateNonceHex(16);
    const std::string path = AEGIS_XOR("/api/v1/license/status") +
                             (nonce.empty() ? std::string() : ("?nonce=" + nonce));
    HttpResponse resp{};
    for (int attempt = 0; attempt < 2; ++attempt) {
        resp = SendJsonRequest(L"GET", path, "", "");
        if (resp.transportOk && resp.statusCode == 200) break;
        if (attempt == 0) Sleep(500);
    }
    if (!resp.transportOk) {
        info.error = resp.error;
        return info;
    }
    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        info.error = "Invalid status response from server.";
        return info;
    }
    info.online = root.GetBool("online", false);
    info.loaderVersion = root.GetString("loaderVersion");
    info.loaderSha256 = root.GetString("loaderSha256");
    info.loaderSize = root.GetInt("loaderSize", 0);
    info.loaderDownloadUrl = root.GetString("loaderDownloadUrl", "/api/v1/public/download-loader");
    if (const auto* maint = root.Get("maintenance")) {
        info.maintenance = maint->GetBool("enabled", false);
        info.maintenanceMessage = maint->GetString("message");
    }

    // Verify ECDSA P-256 signature on loader auto-update manifest so a MITM can never inject a fake loader
    const std::string respNonce = root.GetString("nonce");
    const std::string sig = root.GetString("sig");
    const std::string serverTime = root.GetString("serverTime");
    if (!nonce.empty() && respNonce == nonce && !sig.empty()) {
        const std::string canon =
            "STATUS|" + nonce + "|" + serverTime + "|" + info.loaderVersion + "|" +
            info.loaderSha256 + "|" + std::to_string(info.loaderSize);
        info.signatureVerified = aegis_sec::VerifyServerSignatureP256(canon, sig);
    }
    return info;
}

bool ApiClient::DownloadLoaderUpdate(
    const std::string& downloadUrl,
    const std::string& expectedSha256,
    int64_t expectedSize,
    const std::wstring& destPath,
    const std::function<void(size_t downloaded, size_t total)>& onProgress,
    std::string& outError) const {
    ParsedUrl parsed = ParseBaseUrl(baseUrl_);
    if (!parsed.valid || downloadUrl.empty() || expectedSha256.size() != 64) {
        outError = "Invalid loader update manifest.";
        return false;
    }
#ifdef NDEBUG
    if (!parsed.isHttps) {
        outError = "Insecure update transport rejected.";
        return false;
    }
#endif

    WinHttpHandle hSession;
    WinHttpHandle hConnect;
    WinHttpHandle hRequest;
    bool responseOk = false;

    {
        const std::wstring ua = Utf8ToWide(AEGIS_XOR("AegisLoader/1.6.9"));
        WinHttpHandle s(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (s.h) {
            WinHttpSetTimeouts(s.h, 10000, 15000, 20000, 90000);
            if (parsed.isHttps) {
                DWORD secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
                if (!WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags))) {
                    secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
                    WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags));
                }
            }
            WinHttpHandle c(WinHttpConnect(s.h, parsed.host.c_str(), parsed.port, 0));
            if (c.h) {
                std::wstring fullPath = parsed.basePath + Utf8ToWide(downloadUrl);
                DWORD reqFlags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
                WinHttpHandle r(WinHttpOpenRequest(c.h, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
                if (r.h && WinHttpSendRequest(r.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(r.h, nullptr)) {
                    hSession.h = s.h; s.h = nullptr;
                    hConnect.h = c.h; c.h = nullptr;
                    hRequest.h = r.h; r.h = nullptr;
                    responseOk = true;
                }
            }
        }
    }

    if (!responseOk) {
        outError = "Loader update download interrupted.";
        return false;
    }

    DWORD statusCode = 0, statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 200) {
        outError = "Loader update rejected by server (HTTP " + std::to_string(statusCode) + ").";
        return false;
    }

    DWORD contentLen = 0, lenSize = sizeof(contentLen);
    WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &contentLen, &lenSize, WINHTTP_NO_HEADER_INDEX);
    const size_t totalExpected = contentLen > 0 ? static_cast<size_t>(contentLen) : static_cast<size_t>(std::max<int64_t>(0, expectedSize));

    std::vector<uint8_t> buf;
    if (totalExpected > 0) buf.reserve(totalExpected);
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.h, &avail) || avail == 0) break;
        std::vector<uint8_t> chunk(avail);
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest.h, chunk.data(), avail, &readBytes) || readBytes == 0) break;
        buf.insert(buf.end(), chunk.begin(), chunk.begin() + readBytes);
        if (onProgress) onProgress(buf.size(), totalExpected);
    }

    // Verify PE signature + exact ECDSA-signed SHA-256 digest before writing to disk
    if (buf.size() < 256 || buf[0] != 'M' || buf[1] != 'Z') {
        outError = "Downloaded loader update is not a valid Windows executable.";
        return false;
    }
    const std::string actualSha = ComputeSha256Hex(buf.data(), buf.size());
    if (actualSha != expectedSha256) {
        outError = "Loader update SHA-256 integrity check failed.";
        return false;
    }

    std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        outError = "Unable to write loader update to disk (err " + std::to_string(GetLastError()) + ").";
        return false;
    }
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    out.flush();
    out.close();
    if (!out) {
        DeleteFileW(destPath.c_str());
        outError = "Disk write error while staging loader update.";
        return false;
    }
    return true;
}

AuthResult ApiClient::VerifyLicense(
    const std::string& licenseKey,
    const std::string& hwid,
    const std::string& currentProductVersion) const {
    AuthResult result{};
    const std::string nonce = aegis_sec::GenerateNonceHex(16);
    if (nonce.size() < 32) {
        result.error = "Cryptographic RNG failure.";
        result.errorCode = "CRYPTO_ERROR";
        return result;
    }

    std::string payload = "{\"licenseKey\":\"" + json_mini::Escape(licenseKey) +
                          "\",\"hwid\":\"" + json_mini::Escape(hwid) +
                          "\",\"clientVersion\":\"" + json_mini::Escape(currentProductVersion) +
                          "\",\"nonce\":\"" + nonce + "\"}";

    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/license/verify"), payload, "");
    return ParseVerifyResponse(resp, nonce, hwid);
}

AuthResult ApiClient::ParseVerifyResponse(const HttpResponse& resp, const std::string& nonce, const std::string& hwid) {
    AuthResult result{};
    result.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        result.error = resp.error;
        result.errorCode = "NETWORK_ERROR";
        return result;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        result.error = "Unexpected server response.";
        return result;
    }

    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        result.error = root.GetString("error", "Authentication rejected.");
        result.errorCode = root.GetString("code", "AUTH_FAILED");
        return result;
    }

    const std::string respNonce = root.GetString("nonce");
    const std::string sig = root.GetString("sig");
    const std::string serverTime = root.GetString("serverTime");
    const std::string sessionId = root.GetString("sessionId");
    const auto* lic = root.Get("license");
    const std::string expiresAt = lic ? lic->GetString("expiresAt") : "";
    const ReleaseInfo rel = ParseReleaseObject(root.Get("update"));

    // Mandatory ECDSA P-256 signature verification against embedded public key
    const std::string canonical =
        "VERIFY|" + nonce + "|" + serverTime + "|" + sessionId + "|" + hwid + "|" +
        (expiresAt.empty() ? std::string("LIFETIME") : expiresAt) + "|" + rel.sha256;
    if (respNonce != nonce || !aegis_sec::VerifyServerSignatureP256(canonical, sig)) {
        result.error = "Server response signature verification failed.";
        result.errorCode = "SIGNATURE_INVALID";
        return result;
    }

    result.ok = true;
    result.token = root.GetString("token");
    result.sessionId = sessionId;
    result.serverTime = serverTime;
    result.heartbeatIntervalSec = static_cast<int>(root.GetInt("heartbeatIntervalSec", 45));

    if (lic) {
        result.username = lic->GetString("username", "Licensed User");
        result.tier = lic->GetString("tier", "Standard");
        const std::string rawPlan = lic->GetString("plan");
        if (rawPlan == "vip" || rawPlan == "standard") {
            result.plan = rawPlan;
        } else {
            result.plan = aegis_sec::IsVipPlanString(result.tier) ? "vip" : "standard";
        }
        result.productSlug = lic->GetString("productSlug");
        result.productName = lic->GetString("productName");
        result.expiresAt = expiresAt;
        result.lifetime = lic->GetBool("lifetime", false);
    }

    result.latestUpdate = rel;
    return result;
}

AccountAuthResult ApiClient::LoginAccount(const std::string& identifier, const std::string& password) const {
    AccountAuthResult out{};
    const std::string payload =
        "{\"identifier\":\"" + json_mini::Escape(identifier) +
        "\",\"password\":\"" + json_mini::Escape(password) + "\"}";

    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/auth/login"), payload, "");
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Unexpected server response.";
        return out;
    }

    // Success is the status code plus a token on the body. The old check also
    // demanded an "ok": true flag the server never sent, which turned every
    // valid sign-in into "Sign-in rejected." - the status and the token are the
    // contract, so that is what is read.
    const std::string loginToken = root.GetString("token");
    if (resp.statusCode != 200 || loginToken.empty()) {
        out.error = root.GetString("error", "Sign-in rejected.");
        out.errorCode = root.GetString("code", "AUTH_FAILED");
        return out;
    }

    out.ok = true;
    out.token = loginToken;
    if (const auto* user = root.Get("user")) {
        out.username = user->GetString("username");
        out.mustChangePassword = user->GetBool("mustChangePassword", false);
    }
    return out;
}

AccountAuthResult ApiClient::RegisterAccount(const std::string& username,
                                              const std::string& password,
                                              const std::string& licenseKey) const {
    AccountAuthResult out{};
    // The key rides on the same request as the account: the server validates it
    // before writing the user row, so a typo cannot leave an account that owns
    // nothing and cannot be signed into.
    const std::string payload =
        "{\"username\":\"" + json_mini::Escape(username) +
        "\",\"password\":\"" + json_mini::Escape(password) +
        "\",\"licenseKey\":\"" + json_mini::Escape(licenseKey) + "\"}";

    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/auth/register"), payload, "");
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Unexpected server response.";
        return out;
    }

    // Same contract as sign-in: 201 plus a token means the account exists and
    // the key was bound. A rejection carries an "error" string, which is what
    // the customer reads.
    const std::string regToken = root.GetString("token");
    if (resp.statusCode != 201 || regToken.empty()) {
        out.error = root.GetString("error", "Registration rejected.");
        out.errorCode = root.GetString("code", "REGISTER_FAILED");
        return out;
    }

    out.ok = true;
    out.token = regToken;
    if (const auto* user = root.Get("user")) out.username = user->GetString("username");
    return out;
}

RedeemResult ApiClient::RedeemLicense(const std::string& webToken, const std::string& licenseKey) const {
    RedeemResult out{};
    const std::string payload = "{\"licenseKey\":\"" + json_mini::Escape(licenseKey) + "\"}";

    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/account/licenses/redeem"), payload, webToken);
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Unexpected server response.";
        return out;
    }

    // Already on this account is not a failure: the customer typed a key they
    // had redeemed before, and the next step is the same.
    const std::string code = root.GetString("code");
    if (resp.statusCode == 200 || code == "ALREADY_REDEEMED_BY_YOU") {
        out.ok = true;
        out.errorCode = code;
        if (const auto* lic = root.Get("license")) {
            out.tier = lic->GetString("tier");
            out.expiresAt = lic->GetString("expiresAt");
        }
        return out;
    }

    out.error = root.GetString("error", "Redemption rejected.");
    out.errorCode = code.empty() ? "REDEEM_FAILED" : code;
    return out;
}

AuthResult ApiClient::CreateAccountSession(
    const std::string& webToken,
    const std::string& hwid,
    const std::string& currentProductVersion) const {
    AuthResult result{};
    const std::string nonce = aegis_sec::GenerateNonceHex(16);
    if (nonce.size() < 32) {
        result.error = "Cryptographic RNG failure.";
        result.errorCode = "CRYPTO_ERROR";
        return result;
    }

    const std::string payload =
        "{\"hwid\":\"" + json_mini::Escape(hwid) +
        "\",\"clientVersion\":\"" + json_mini::Escape(currentProductVersion) +
        "\",\"nonce\":\"" + nonce + "\"}";

    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/account/loader-session"), payload, webToken);
    return ParseVerifyResponse(resp, nonce, hwid);
}

HeartbeatResult ApiClient::SendHeartbeat(
    const std::string& token,
    const std::string& sessionId,
    const std::string& hwid,
    const std::string& currentProductVersion) const {
    HeartbeatResult res{};
    const std::string nonce = aegis_sec::GenerateNonceHex(16);
    std::string payload = "{\"clientVersion\":\"" + json_mini::Escape(currentProductVersion) +
                          "\",\"nonce\":\"" + nonce + "\"}";
    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/license/heartbeat"), payload, token);
    if (!resp.transportOk) {
        res.error = resp.error;
        res.errorCode = "NETWORK_ERROR";
        return res;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        res.error = "Malformed heartbeat response.";
        return res;
    }

    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        res.error = root.GetString("error", "Session ended.");
        res.errorCode = root.GetString("code", "SESSION_INVALID");
        return res;
    }

    const std::string respNonce = root.GetString("nonce");
    const std::string sig = root.GetString("sig");
    const std::string serverTime = root.GetString("serverTime");
    const std::string expiresAt = root.GetString("expiresAt");
    const std::string latestSha = root.GetString("latestSha256");
    const std::string canonical =
        "HB|" + nonce + "|" + serverTime + "|" + sessionId + "|" + hwid + "|" +
        (expiresAt.empty() ? std::string("LIFETIME") : expiresAt) + "|" + latestSha;
    if (respNonce != nonce || !aegis_sec::VerifyServerSignatureP256(canonical, sig)) {
        res.error = "Heartbeat signature verification failed.";
        res.errorCode = "SIGNATURE_INVALID";
        return res;
    }

    res.ok = true;
    res.updateAvailable = root.GetBool("updateAvailable", false);
    res.mandatoryUpdate = root.GetBool("mandatoryUpdate", false);
    res.latestVersion = root.GetString("latestVersion");
    res.latestSha256 = latestSha;
    res.serverTime = serverTime;

    const std::string hbPlan = root.GetString("plan");
    const std::string hbPlanSig = root.GetString("planSig");
    if (aegis_sec::VerifyHeartbeatPlan(nonce, serverTime, sessionId, hwid, hbPlan, hbPlanSig)) {
        res.plan = hbPlan;
        res.tier = root.GetString("tier", hbPlan == "vip" ? "VIP" : "Standard");
    } else {
        res.plan = "standard";
        res.tier = "Standard";
    }
    return res;
}

bool ApiClient::RequestLaunchTicket(
    const std::string& token,
    const std::string& sessionId,
    const std::string& hwid,
    aegis_sec::SignedLaunchTicket& outTicket,
    std::string& outError) const {
    outTicket = aegis_sec::SignedLaunchTicket{};
    const std::string nonce = aegis_sec::GenerateNonceHex(16);
    if (nonce.size() < 32) {
        outError = "Cryptographic RNG failure.";
        return false;
    }
    const std::string payload = "{\"nonce\":\"" + nonce + "\"}";
    HttpResponse resp = SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/license/launch-ticket"), payload, token);
    if (!resp.transportOk) {
        outError = resp.error;
        return false;
    }
    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject() || resp.statusCode != 200 || !root.GetBool("ok", false)) {
        outError = root.GetString("error", "Launch authorization rejected.");
        return false;
    }

    outTicket.ticketId  = root.GetString("ticketId");
    outTicket.sessionId = root.GetString("sessionId");
    outTicket.token     = token;
    outTicket.hwid      = root.GetString("hwid");
    outTicket.nonce     = root.GetString("nonce");
    outTicket.issuedAt  = root.GetInt("issuedAt", 0);
    outTicket.expiresAt = root.GetInt("expiresAt", 0);
    outTicket.sig       = root.GetString("sig");
    outTicket.apiBase   = baseUrl_;
    outTicket.plan      = root.GetString("plan", "standard");
    outTicket.planSig   = root.GetString("planSig");
    if (outTicket.plan != "vip" && outTicket.plan != "standard") {
        outTicket.plan = "standard";
    }
    if (outTicket.plan == "vip" && !aegis_sec::VerifyLaunchTicketPlan(outTicket)) {
        outTicket.plan = "standard";
        outTicket.planSig.clear();
    }

    if (outTicket.nonce != nonce || outTicket.sessionId != sessionId || outTicket.hwid != hwid ||
        !aegis_sec::VerifyLaunchTicketSignature(outTicket)) {
        outTicket = aegis_sec::SignedLaunchTicket{};
        outError = "Launch ticket cryptographic verification failed.";
        return false;
    }
    return true;
}

void ApiClient::ReportTamper(
    const std::string& token,
    const std::string& eventName,
    const std::string& details,
    const std::string& hwid) const {
    const std::string payload =
        "{\"event\":\"" + json_mini::Escape(eventName) +
        "\",\"details\":\"" + json_mini::Escape(details) +
        "\",\"hwid\":\"" + json_mini::Escape(hwid) + "\"}";
    SendJsonRequest(L"POST", AEGIS_XOR("/api/v1/license/tamper-report"), payload, token);
}

void ApiClient::Logout(const std::string& token) const {
    if (token.empty()) return;
    SendJsonRequest(L"POST", "/api/v1/license/logout", "{}", token);
}

CloudConfigResult ApiClient::FetchAccountConfig(const std::string& token, const std::string& productSlug) const {
    CloudConfigResult out{};
    const std::string path = "/api/v1/account/config?product=" + json_mini::Escape(productSlug);
    HttpResponse resp = SendJsonRequest(L"GET", path, "", token);
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Malformed cloud config response.";
        return out;
    }

    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        out.error = root.GetString("error", "Could not read cloud configuration.");
        out.errorCode = root.GetString("code", "CONFIG_FAILED");
        return out;
    }

    out.ok = true;
    out.exists = root.GetBool("exists", false);
    out.schemaVersion = static_cast<int>(root.GetInt("schemaVersion", 0));
    out.outdated = root.GetBool("outdated", false);
    out.updatedAt = root.GetString("updatedAt");
    out.sha256 = root.GetString("sha256");

    // The document this client writes carries its own format tag; anything else
    // (an uploaded JSON snapshot from the web dashboard) is left untouched here
    // so the loader never guesses at a shape it does not own.
    const auto* cfg = root.Get("config");
    if (cfg && cfg->IsObject()) {
        out.format = cfg->GetString("format");
        out.filename = cfg->GetString("filename");
        out.content = cfg->GetString("content");
    }
    return out;
}

CloudSaveResult ApiClient::SaveAccountConfig(
    const std::string& token,
    const std::string& productSlug,
    const std::string& filename,
    const std::string& content,
    const std::string& clientVersion,
    const std::string& baseUpdatedAt,
    bool enforceBase) const {
    CloudSaveResult out{};

    std::string payload =
        "{\"productSlug\":\"" + json_mini::Escape(productSlug) +
        "\",\"clientVersion\":\"" + json_mini::Escape(clientVersion) +
        "\",\"schemaVersion\":1,\"config\":{\"format\":\"aegis-ini-v1\",\"filename\":\"" +
        json_mini::Escape(filename) + "\",\"content\":\"" + json_mini::Escape(content) + "\"}";
    if (enforceBase) {
        payload += ",\"baseUpdatedAt\":\"" + json_mini::Escape(baseUpdatedAt) + "\"";
    }
    payload += "}";

    HttpResponse resp = SendJsonRequest(L"PUT", AEGIS_XOR("/api/v1/account/config"), payload, token);
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Malformed cloud save response.";
        return out;
    }

    out.errorCode = root.GetString("code", "CONFIG_FAILED");
    out.error = root.GetString("error", "Cloud save rejected.");
    out.updatedAt = root.GetString("updatedAt");
    out.sha256 = root.GetString("sha256");

    if (resp.statusCode == 409) {
        out.conflict = true;
        return out;
    }
    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        return out;
    }

    out.ok = true;
    out.unchanged = root.GetBool("unchanged", false);
    return out;
}

CloudConfigMeta ApiClient::FetchAccountConfigMeta(const std::string& token, const std::string& productSlug) const {
    CloudConfigMeta out{};
    const std::string path = "/api/v1/account/config/meta?product=" + json_mini::Escape(productSlug);
    HttpResponse resp = SendJsonRequest(L"GET", path, "", token);
    out.httpStatus = resp.statusCode;
    if (!resp.transportOk) {
        out.error = resp.error;
        out.errorCode = "NETWORK_ERROR";
        return out;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        out.error = "Malformed cloud config meta response.";
        return out;
    }
    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        out.error = root.GetString("error", "Could not read cloud configuration state.");
        out.errorCode = root.GetString("code", "CONFIG_FAILED");
        return out;
    }

    out.ok = true;
    out.exists = root.GetBool("exists", false);
    out.updatedAt = root.GetString("updatedAt");
    out.sha256 = root.GetString("sha256");
    out.bytes = root.GetInt("bytes", 0);
    out.schemaVersion = static_cast<int>(root.GetInt("schemaVersion", 0));
    return out;
}

bool ApiClient::ResetAccountConfig(const std::string& token, const std::string& productSlug, std::string& outError) const {
    const std::string path = "/api/v1/account/config?product=" + json_mini::Escape(productSlug);
    HttpResponse resp = SendJsonRequest(L"DELETE", path, "", token);
    if (!resp.transportOk) {
        outError = resp.error;
        return false;
    }
    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject()) {
        outError = "Malformed cloud reset response.";
        return false;
    }
    if (resp.statusCode != 200 || !root.GetBool("ok", false)) {
        outError = root.GetString("error", "Cloud reset rejected.");
        return false;
    }
    return true;
}

bool ApiClient::CheckUpdate(
    const std::string& token,
    const std::string& currentProductVersion,
    ReleaseInfo& outRelease,
    std::string& outError) const {
    HttpResponse resp = SendJsonRequest(
        L"GET",
        // target=client asks for the client runtime product, not the loader's own
        // product. Without it the payload resolves from the session's product and
        // a loader key would be handed Aegis.exe as the thing to launch.
        "/api/v1/license/check-update?currentVersion=" + currentProductVersion + "&target=client",
        "",
        token);
    if (!resp.transportOk) {
        outError = resp.error;
        return false;
    }

    json_mini::Value root;
    json_mini::Parser parser(resp.body);
    if (!parser.Parse(root) || !root.IsObject() || resp.statusCode != 200) {
        outError = root.GetString("error", "Failed to check updates.");
        return false;
    }

    outRelease = ParseReleaseObject(root.Get("release"));
    outRelease.available = root.GetBool("updateAvailable", false);
    outRelease.mandatory = root.GetBool("mandatory", false);
    return true;
}

bool ApiClient::DownloadRelease(
    const std::string& token,
    const std::string& sessionId,
    const std::string& hwid,
    const ReleaseInfo& release,
    const std::wstring& destPath,
    const std::function<void(size_t downloaded, size_t total)>& onProgress,
    std::string& outError) const {
    ParsedUrl parsed = ParseBaseUrl(baseUrl_);
    if (!parsed.valid || release.downloadUrl.empty()) {
        outError = "Invalid download configuration.";
        return false;
    }
#ifdef NDEBUG
    if (!parsed.isHttps) {
        outError = "Insecure download transport rejected.";
        return false;
    }
#endif

    const std::string dlNonce = aegis_sec::GenerateNonceHex(16);
    if (dlNonce.size() < 32) {
        outError = "Cryptographic RNG failure.";
        return false;
    }

    const std::string encSep = (release.downloadUrl.find('?') == std::string::npos) ? "?" : "&";
    const std::string encUrl = release.downloadUrl + encSep + "enc=1&nonce=" + dlNonce;

    WinHttpHandle hSession;
    WinHttpHandle hConnect;
    WinHttpHandle hRequest;
    bool responseOk = false;

    {
        const std::wstring ua = Utf8ToWide(AEGIS_XOR("AegisLoader/1.6.9"));
        WinHttpHandle s(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (s.h) {
            WinHttpSetTimeouts(s.h, 10000, 15000, 20000, 90000);
            if (parsed.isHttps) {
                DWORD secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
                if (!WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags))) {
                    secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
                    WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags));
                }
            }
            WinHttpHandle c(WinHttpConnect(s.h, parsed.host.c_str(), parsed.port, 0));
            if (c.h) {
                std::wstring fullPath = parsed.basePath + Utf8ToWide(encUrl);
                DWORD reqFlags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
                WinHttpHandle r(WinHttpOpenRequest(c.h, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
                if (r.h) {
                    std::wstring headers = L"Authorization: Bearer " + Utf8ToWide(token) + L"\r\n";
                    if (WinHttpSendRequest(r.h, headers.c_str(), static_cast<DWORD>(headers.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                        WinHttpReceiveResponse(r.h, nullptr)) {
                        hSession.h = s.h; s.h = nullptr;
                        hConnect.h = c.h; c.h = nullptr;
                        hRequest.h = r.h; r.h = nullptr;
                        responseOk = true;
                    }
                }
            }
        }
    }

    if (!responseOk) {
        outError = "Download interrupted or server unreachable.";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 200) {
        outError = "Download denied by server (HTTP " + std::to_string(statusCode) + ").";
        return false;
    }

    auto readCustomHeader = [&](const wchar_t* name) -> std::string {
        wchar_t buf[256]{};
        DWORD cb = sizeof(buf);
        if (!WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_CUSTOM, name, buf, &cb, WINHTTP_NO_HEADER_INDEX))
            return {};
        int len = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1) return {};
        std::string out(static_cast<size_t>(len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, buf, -1, out.data(), len - 1, nullptr, nullptr);
        return out;
    };

    const std::string encHeader = readCustomHeader(L"X-Payload-Encrypted");
    const std::string sigHeader = readCustomHeader(L"X-Payload-Signature");

    DWORD contentLen = 0;
    DWORD lenSize = sizeof(contentLen);
    WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &contentLen, &lenSize, WINHTTP_NO_HEADER_INDEX);
    size_t totalExpected = contentLen > 0 ? static_cast<size_t>(contentLen) : static_cast<size_t>(std::max<int64_t>(0, release.fileSize));

    std::vector<uint8_t> wireData;
    if (totalExpected > 0) wireData.reserve(totalExpected);

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.h, &avail) || avail == 0) break;
        std::vector<uint8_t> chunk(avail);
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest.h, chunk.data(), avail, &readBytes) || readBytes == 0) break;
        wireData.insert(wireData.end(), chunk.begin(), chunk.begin() + readBytes);
        if (onProgress) onProgress(wireData.size(), totalExpected);
    }

    if (wireData.empty() || (contentLen > 0 && wireData.size() != static_cast<size_t>(contentLen))) {
        outError = "Download incomplete or corrupted. Please retry.";
        return false;
    }
    if (release.sha256.empty()) {
        outError = "Missing SHA-256 manifest digest. Package rejected.";
        return false;
    }

    if (encHeader != "AGX1") {
        outError = "Unencrypted payload stream rejected.";
        return false;
    }
    const std::string dlCanon = "DL|" + release.sha256 + "|" + dlNonce + "|" + sessionId;
    if (!aegis_sec::VerifyServerSignatureP256(dlCanon, sigHeader)) {
        outError = "Payload signature verification failed. Package rejected.";
        return false;
    }

    std::vector<uint8_t> payload;
    if (!aegis_sec::DecryptServerPayloadAesGcm(wireData.data(), wireData.size(), token, hwid, dlNonce, payload)) {
        outError = "Payload decryption failed (AES-256-GCM). Package discarded.";
        return false;
    }
    wireData.clear();

    std::string actualSha = ComputeSha256Hex(payload.data(), payload.size());
    if (actualSha.empty() || actualSha != release.sha256) {
        outError = "Integrity check failed (SHA-256 mismatch). Package discarded.";
        return false;
    }

    std::wstring partPath = destPath + L"." + std::to_wstring(GetTickCount64()) + L".part";
    std::ofstream out(partPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        outError = "Unable to write downloaded update package to local storage (err " + std::to_string(GetLastError()) + ").";
        return false;
    }
    out.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
    out.flush();
    out.close();
    if (!out) {
        DeleteFileW(partPath.c_str());
        outError = "Disk write error while saving downloaded package.";
        return false;
    }

    bool moved = false;
    DWORD lastMoveErr = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(partPath.c_str(), destPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            moved = true;
            break;
        }
        lastMoveErr = GetLastError();
        Sleep(150);
    }
    if (!moved) {
        // If destination already holds this exact verified SHA-256 binary, reuse it cleanly.
        if (ComputeFileSha256Hex(destPath) == release.sha256) {
            DeleteFileW(partPath.c_str());
            return true;
        }
        DeleteFileW(partPath.c_str());
        outError = "Failed while finalizing downloaded package on disk (err " + std::to_string(lastMoveErr) + ").";
        return false;
    }

    return true;
}

} // namespace aegis
