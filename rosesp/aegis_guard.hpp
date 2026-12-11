// projects/rosesp/aegis_guard.hpp
// Client runtime protection layer:
//  1. Mandatory ECDSA P-256 signed launch ticket delivered via AES-256-GCM encrypted
//     named pipe from Aegis.exe (blocks standalone copying/execution).
//  2. Independent periodic ECDSA P-256 signed server heartbeat (enforces revokes,
//     expirations, HWID resets, and maintenance mode live).
//  3. Hidden anti-debug & .text self-integrity watchdog with server tamper reporting.
//  4. Clean session release on exit so the license slot frees immediately.
#pragma once

#include <windows.h>
#include <winhttp.h>

#include "../loader/src/aegis_security.hpp"
#include "../loader/src/json_mini.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace aegis_guard {

namespace detail {

struct HttpHandle {
    HINTERNET h = nullptr;
    ~HttpHandle() { if (h) WinHttpCloseHandle(h); }
    HttpHandle() = default;
    explicit HttpHandle(HINTERNET handle) : h(handle) {}
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
};

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

struct JsonHttpResult {
    bool transportOk = false;
    int statusCode = 0;
    std::string body;
};

inline JsonHttpResult PostJsonDirect(
    const std::string& baseUrl,
    const std::string& path,
    const std::string& jsonBody,
    const std::string& bearerToken) {
    JsonHttpResult res{};
    std::wstring wurl = Utf8ToWide(baseUrl);
    URL_COMPONENTS comps{};
    comps.dwStructSize = sizeof(comps);
    wchar_t hostBuf[256]{};
    wchar_t basePathBuf[512]{};
    comps.lpszHostName = hostBuf;
    comps.dwHostNameLength = _countof(hostBuf);
    comps.lpszUrlPath = basePathBuf;
    comps.dwUrlPathLength = _countof(basePathBuf);
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &comps))
        return res;

    const bool isHttps = (comps.nScheme == INTERNET_SCHEME_HTTPS);
#ifndef ROSESP_DEV_LOCAL_BYPASS
    if (!isHttps) return res;
#endif

    std::wstring host(comps.lpszHostName, comps.dwHostNameLength);
    std::wstring basePath(comps.lpszUrlPath, comps.dwUrlPathLength);
    while (!basePath.empty() && basePath.back() == L'/') basePath.pop_back();
    std::wstring fullPath = basePath + Utf8ToWide(path);

    const std::wstring ua = Utf8ToWide(AEGIS_XOR("AegisClient/1.5.0"));
    HttpHandle hSession(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession.h) return res;
    WinHttpSetTimeouts(hSession.h, 8000, 10000, 12000, 20000);
    if (isHttps) {
        DWORD secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(hSession.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags))) {
            secFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(hSession.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &secFlags, sizeof(secFlags));
        }
    }

    HttpHandle hConnect(WinHttpConnect(hSession.h, host.c_str(), comps.nPort, 0));
    if (!hConnect.h) return res;

    const DWORD reqFlags = isHttps ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle hRequest(WinHttpOpenRequest(hConnect.h, L"POST", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags));
    if (!hRequest.h) return res;

    std::wstring headers = L"Accept: application/json\r\nContent-Type: application/json\r\n";
    if (!bearerToken.empty()) {
        headers += L"Authorization: Bearer " + Utf8ToWide(bearerToken) + L"\r\n";
    }

    if (!WinHttpSendRequest(hRequest.h, headers.c_str(), static_cast<DWORD>(headers.size()),
                            jsonBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(jsonBody.data()),
                            static_cast<DWORD>(jsonBody.size()), static_cast<DWORD>(jsonBody.size()), 0)) {
        return res;
    }
    if (!WinHttpReceiveResponse(hRequest.h, nullptr))
        return res;

    DWORD status = 0, statusLen = sizeof(status);
    WinHttpQueryHeaders(hRequest.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusLen, WINHTTP_NO_HEADER_INDEX);
    res.statusCode = static_cast<int>(status);
    res.transportOk = true;

    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest.h, &avail) || avail == 0) break;
        std::vector<char> chunk(avail);
        DWORD got = 0;
        if (!WinHttpReadData(hRequest.h, chunk.data(), avail, &got) || got == 0) break;
        res.body.append(chunk.data(), got);
    }
    return res;
}

inline std::wstring ReadAndScrubEnvVar(const std::wstring& name) {
    wchar_t buf[512]{};
    DWORD n = GetEnvironmentVariableW(name.c_str(), buf, _countof(buf));
    SetEnvironmentVariableW(name.c_str(), nullptr);
    if (n == 0 || n >= _countof(buf)) {
        SecureZeroMemory(buf, sizeof(buf));
        return {};
    }
    std::wstring out(buf, n);
    SecureZeroMemory(buf, sizeof(buf));
    return out;
}

inline void RejectNamedPipe(const std::wstring& pipeName, char code) {
    if (pipeName.empty()) return;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; ++attempt) {
        h = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(pipeName.c_str(), 150);
        else Sleep(80);
    }
    if (h == INVALID_HANDLE_VALUE) return;

    // Drain the ticket frame before answering. Aegis.exe writes the frame and
    // only then reads the ACK; a reject written first would be consumed as the
    // first two bytes of the length prefix.
    uint32_t frameLen = 0;
    DWORD got = 0;
    if (ReadFile(h, &frameLen, 4, &got, nullptr) && got == 4 && frameLen <= 65536) {
        std::vector<uint8_t> discard(frameLen);
        DWORD total = 0;
        while (total < frameLen) {
            DWORD chunk = 0;
            if (!ReadFile(h, discard.data() + total, frameLen - total, &chunk, nullptr) || chunk == 0) break;
            total += chunk;
        }
        SecureZeroMemory(discard.data(), discard.size());
    }

    const char msg[2] = { 'E', code };
    DWORD wrote = 0;
    WriteFile(h, msg, 2, &wrote, nullptr);
    FlushFileBuffers(h);
    CloseHandle(h);
}

// Early refusals happen before the ticket frame is read (anti-tamper, missing
// launch environment). The loader is still waiting on its pipe, so the client
// names the gate instead of dying silently and surfacing as "ack_rejected".
inline void RejectViaPipe(char code) {
    RejectNamedPipe(ReadAndScrubEnvVar(Utf8ToWide(AEGIS_XOR("AEGIS_IPC_PIPE"))), code);
}

// Two-byte refusal code back to Aegis.exe so the loader can name the gate that
// killed the launch. A silent close only produced "ack_rejected", which told the
// customer nothing and support even less.
inline void RejectTicket(HANDLE hPipe, char code) {
    const char msg[2] = { 'E', code };
    DWORD wrote = 0;
    WriteFile(hPipe, msg, 2, &wrote, nullptr);
    FlushFileBuffers(hPipe);
    CloseHandle(hPipe);
}

struct GuardState {
    bool authorized = false;
    std::atomic<bool> vipAuthorized{ false };
    aegis_sec::SignedLaunchTicket ticket{};
    std::string localHwid;
    std::atomic<bool> stopFlag{ false };
    std::thread watchdog;
};

inline GuardState& State() {
    static GuardState s{};
    return s;
}

} // namespace detail

inline void ReportTamperAndDie(const std::string& eventName, const std::string& reason, std::atomic<bool>* exitFlag) {
    auto& st = detail::State();
    if (!st.ticket.apiBase.empty() && !st.ticket.token.empty()) {
        const std::string body =
            "{\"event\":\"" + json_mini::Escape(eventName) +
            "\",\"details\":\"" + json_mini::Escape(reason) +
            "\",\"hwid\":\"" + json_mini::Escape(st.localHwid) + "\"}";
        detail::PostJsonDirect(st.ticket.apiBase, AEGIS_XOR("/api/v1/license/tamper-report"), body, st.ticket.token);
    }
    if (exitFlag) exitFlag->store(true);
    Sleep(400);
    ExitProcess(0xDEAD);
}

// Verifies runtime integrity and performs encrypted named-pipe launch ticket
// handshake with Aegis.exe. Returns false if run standalone or tampered.
inline bool InitializeAndAuthorize() {
    aegis_sec::CaptureTextSectionBaseline();

    std::string initTamper;
    if (aegis_sec::DetectDebuggerOrTamper(initTamper)) {
        detail::RejectViaPipe('7');
        return false;
    }

    auto& st = detail::State();
    st.localHwid = aegis_sec::ComputeHardwareId();

#ifdef ROSESP_DEV_LOCAL_BYPASS
    st.authorized = true;
    {
        wchar_t devPlanBuf[32]{};
        DWORD n = GetEnvironmentVariableW(L"AEGIS_DEV_PLAN", devPlanBuf, _countof(devPlanBuf));
        bool devVip = true;
        if (n > 0 && n < _countof(devPlanBuf)) {
            const std::string p = detail::WideToUtf8(std::wstring(devPlanBuf, n));
            devVip = aegis_sec::IsVipPlanString(p);
        }
        st.vipAuthorized.store(devVip, std::memory_order_release);
    }
    return true;
#else
    const std::wstring pipeName = detail::ReadAndScrubEnvVar(detail::Utf8ToWide(AEGIS_XOR("AEGIS_IPC_PIPE")));
    const std::wstring keyHexW  = detail::ReadAndScrubEnvVar(detail::Utf8ToWide(AEGIS_XOR("AEGIS_IPC_KEY")));
    if (pipeName.empty() || keyHexW.empty()) {
        if (!pipeName.empty()) detail::RejectNamedPipe(pipeName, '8');
        return false;
    }

    const std::string keyHex = detail::WideToUtf8(keyHexW);
    std::vector<uint8_t> pipeKey;
    if (!aegis_sec::HexToBytes(keyHex, pipeKey) || pipeKey.size() != 32) {
        return false;
    }

    // Server clock offset handed over by Aegis.exe. Café and shop PCs run minutes
    // off the wall clock; the freshness gate below must judge the ticket against
    // the server's notion of now, not theirs.
    int64_t serverOffsetSec = 0;
    {
        const std::string offStr = detail::WideToUtf8(
            detail::ReadAndScrubEnvVar(detail::Utf8ToWide(AEGIS_XOR("AEGIS_SRV_OFFSET"))));
        if (!offStr.empty()) {
            const long long parsed = std::strtoll(offStr.c_str(), nullptr, 10);
            // A dead CMOS battery can put a PC decades off, so the bound is
            // deliberately wide. The value only shifts the freshness check on an
            // already server-signed, HWID-bound ticket.
            if (parsed > -1576800000LL && parsed < 1576800000LL) {
                serverOffsetSec = static_cast<int64_t>(parsed);
            }
        }
    }

    HANDLE hPipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 25; ++attempt) {
        hPipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hPipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipeName.c_str(), 200);
        } else {
            Sleep(100);
        }
    }
    if (hPipe == INVALID_HANDLE_VALUE) {
        SecureZeroMemory(pipeKey.data(), pipeKey.size());
        return false;
    }

    uint32_t frameLen = 0;
    DWORD got = 0;
    bool readOk = (ReadFile(hPipe, &frameLen, 4, &got, nullptr) && got == 4 && frameLen >= 32 && frameLen <= 65536);
    std::vector<uint8_t> encBuf;
    if (readOk) {
        encBuf.resize(frameLen);
        DWORD totalRead = 0;
        while (totalRead < frameLen) {
            DWORD chunkGot = 0;
            if (!ReadFile(hPipe, encBuf.data() + totalRead, frameLen - totalRead, &chunkGot, nullptr) || chunkGot == 0) {
                readOk = false;
                break;
            }
            totalRead += chunkGot;
        }
    }

    if (!readOk) {
        CloseHandle(hPipe);
        SecureZeroMemory(pipeKey.data(), pipeKey.size());
        return false;
    }

    std::vector<uint8_t> plainBuf;
    const bool decOk = aegis_sec::DecryptBytesAesGcm(encBuf.data(), encBuf.size(), pipeKey.data(), plainBuf);
    SecureZeroMemory(pipeKey.data(), pipeKey.size());
    if (!decOk || plainBuf.empty()) {
        detail::RejectTicket(hPipe, '5');
        return false;
    }

    std::string raw(reinterpret_cast<const char*>(plainBuf.data()), plainBuf.size());
    SecureZeroMemory(plainBuf.data(), plainBuf.size());

    aegis_sec::SignedLaunchTicket ticket{};
    const bool parsed = aegis_sec::DeserializeLaunchTicket(raw, ticket);
    aegis_sec::SecureZeroString(raw);
    if (!parsed) {
        detail::RejectTicket(hPipe, '6');
        return false;
    }

    // 1. Verify server ECDSA P-256 signature against embedded public key
    if (!aegis_sec::VerifyLaunchTicketSignature(ticket)) {
        detail::RejectTicket(hPipe, '1');
        return false;
    }

    // 2. Verify exact local hardware match (blocks ticket transfer across machines)
    if (ticket.hwid != st.localHwid) {
        detail::RejectTicket(hPipe, '2');
        return false;
    }

    // 3. Verify ticket freshness (allow +/- 5 min clock skew for café PCs)
    const int64_t nowSec = static_cast<int64_t>(std::time(nullptr)) + serverOffsetSec;
    if (nowSec > ticket.expiresAt + 300 || nowSec < ticket.issuedAt - 300) {
        detail::RejectTicket(hPipe, '3');
        return false;
    }

    // 4. Enforce pinned production server host
    const std::string expectedHost = AEGIS_XOR("https://rosaegis.vercel.app");
    if (ticket.apiBase != expectedHost || ticket.token.empty()) {
        detail::RejectTicket(hPipe, '4');
        return false;
    }

    // 5. Cryptographically enforce subscription plan (fail-closed to Standard)
    const bool vipOk = (ticket.plan == "vip") && aegis_sec::VerifyLaunchTicketPlan(ticket);
    st.vipAuthorized.store(vipOk, std::memory_order_release);

    // Send 2-byte ACK so Aegis.exe knows the ticket was received & verified cleanly
    const char ack[2] = { 'O', 'K' };
    DWORD ackWrote = 0;
    WriteFile(hPipe, ack, 2, &ackWrote, nullptr);
    FlushFileBuffers(hPipe);
    CloseHandle(hPipe);

    st.ticket = std::move(ticket);
    st.authorized = true;
    return true;
#endif
}

inline void StartWatchdog(std::atomic<bool>* requestExitFlag) {
    auto& st = detail::State();
    if (!st.authorized) return;
    st.stopFlag.store(false);

    st.watchdog = std::thread([requestExitFlag]() {
        aegis_sec::HideCurrentThreadFromDebugger();
        auto& s = detail::State();
        int ticks = 0;
        int consecutiveNetFails = 0;
        bool initialBeatDone = false;

        while (!s.stopFlag.load()) {
            for (int i = 0; i < 40 && !s.stopFlag.load(); ++i) Sleep(100);
            if (s.stopFlag.load()) break;

            // Every 4s: anti-debug + .text self-integrity check
            std::string tamperReason;
            if (aegis_sec::DetectDebuggerOrTamper(tamperReason)) {
                ReportTamperAndDie("client_watchdog_tamper", tamperReason, requestExitFlag);
                return;
            }

            ++ticks;
#ifndef ROSESP_DEV_LOCAL_BYPASS
            // Immediate live verification after ~8s, then every ~44s (11 ticks * 4s)
            if ((!initialBeatDone && ticks >= 2) || (ticks >= 11)) {
                initialBeatDone = true;
                ticks = 0;

                const std::string nonce = aegis_sec::GenerateNonceHex(16);
                const std::string body =
                    "{\"clientVersion\":\"" + std::string(ROSESP_VERSION_STR) +
                    "\",\"nonce\":\"" + nonce + "\"}";
                const auto resp = detail::PostJsonDirect(
                    s.ticket.apiBase,
                    AEGIS_XOR("/api/v1/license/heartbeat"),
                    body,
                    s.ticket.token);

                if (!resp.transportOk) {
                    ++consecutiveNetFails;
                    if (consecutiveNetFails >= 4) {
                        if (requestExitFlag) requestExitFlag->store(true);
                        return;
                    }
                    continue;
                }

                consecutiveNetFails = 0;
                if (resp.statusCode != 200) {
                    // Session revoked, key expired, HWID reset, or maintenance mode -> exit cleanly
                    if (requestExitFlag) requestExitFlag->store(true);
                    return;
                }

                json_mini::Value root;
                json_mini::Parser parser(resp.body);
                if (!parser.Parse(root) || !root.IsObject() || !root.GetBool("ok", false)) {
                    if (requestExitFlag) requestExitFlag->store(true);
                    return;
                }

                const std::string respNonce = root.GetString("nonce");
                const std::string sig = root.GetString("sig");
                const std::string serverTime = root.GetString("serverTime");
                const std::string expiresAt = root.GetString("expiresAt");
                const std::string latestSha = root.GetString("latestSha256");
                const std::string canonical =
                    "HB|" + nonce + "|" + serverTime + "|" + s.ticket.sessionId + "|" +
                    s.localHwid + "|" + (expiresAt.empty() ? std::string("LIFETIME") : expiresAt) +
                    "|" + latestSha;
                if (respNonce != nonce || !aegis_sec::VerifyServerSignatureP256(canonical, sig)) {
                    ReportTamperAndDie("client_sig_forgery", "heartbeat_signature_mismatch", requestExitFlag);
                    return;
                }

                // Refresh live subscription plan from ECDSA-signed heartbeat plan proof
                const std::string hbPlan = root.GetString("plan");
                const std::string hbPlanSig = root.GetString("planSig");
                const bool liveVip = (hbPlan == "vip") &&
                    aegis_sec::VerifyHeartbeatPlan(nonce, serverTime, s.ticket.sessionId,
                                                   s.localHwid, hbPlan, hbPlanSig);
                s.vipAuthorized.store(liveVip, std::memory_order_release);
            }
#endif
        }
    });
}

inline void Shutdown() {
    auto& st = detail::State();
    st.stopFlag.store(true);
    if (st.watchdog.joinable()) {
        st.watchdog.join();
    }
#ifndef ROSESP_DEV_LOCAL_BYPASS
    if (st.authorized && !st.ticket.apiBase.empty() && !st.ticket.token.empty()) {
        detail::PostJsonDirect(st.ticket.apiBase, AEGIS_XOR("/api/v1/license/logout"), "{}", st.ticket.token);
    }
#endif
    aegis_sec::SecureZeroString(st.ticket.token);
    aegis_sec::SecureZeroString(st.ticket.sessionId);
    aegis_sec::SecureZeroString(st.ticket.ticketId);
    aegis_sec::SecureZeroString(st.ticket.sig);
    aegis_sec::SecureZeroString(st.ticket.planSig);
    st.vipAuthorized.store(false, std::memory_order_release);
    st.authorized = false;
}

inline bool IsVipPlan() {
    const auto& st = detail::State();
    return st.authorized && st.vipAuthorized.load(std::memory_order_acquire);
}

inline const char* ActivePlanName() {
    return IsVipPlan() ? "VIP" : "STANDARD";
}

} // namespace aegis_guard
