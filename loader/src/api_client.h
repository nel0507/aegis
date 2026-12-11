// projects/AegisPlatform/loader/src/api_client.h
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "aegis_security.hpp"

namespace aegis {

struct ServerStatusInfo {
    bool online = false;
    bool maintenance = false;
    bool signatureVerified = false;
    std::string maintenanceMessage;
    std::string loaderVersion;
    std::string loaderSha256;
    int64_t loaderSize = 0;
    std::string loaderDownloadUrl;
    std::string error;
};

struct ReleaseInfo {
    bool available = false;
    bool mandatory = false;
    int64_t releaseId = 0;
    std::string version;
    std::string channel;
    std::string changelog;
    std::string fileName;
    int64_t fileSize = 0;
    std::string sha256;
    std::string downloadUrl;
};

struct AuthResult {
    bool ok = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string token;
    std::string sessionId;
    std::string serverTime;
    int heartbeatIntervalSec = 45;
    std::string username;
    std::string tier;
    std::string plan = "standard";
    std::string productSlug;
    std::string productName;
    std::string expiresAt;
    bool lifetime = false;
    ReleaseInfo latestUpdate;
};

// Result of a plain account call (login / register). No license yet - the
// caller turns the token into a loader session with CreateAccountSession().
struct AccountAuthResult {
    bool ok = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string token;
    std::string username;
    bool mustChangePassword = false;
};

// Redeem binds a key to the signed-in account. Called with the web token, not
// the loader token, because the redeem route is account-scoped.
struct RedeemResult {
    bool ok = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string tier;
    std::string expiresAt;
};

struct HeartbeatResult {
    bool ok = false;
    bool updateAvailable = false;
    bool mandatoryUpdate = false;
    std::string plan = "standard";
    std::string tier;
    std::string latestVersion;
    std::string latestSha256;
    std::string serverTime;
    std::string error;
    std::string errorCode;
};

// One account's saved settings, as the loader sees them. The server stores an
// opaque JSON document; the loader only cares about the `content` field when the
// document was written by this client (format aegis-ini-v1), because that is the
// settings file the product reads on start.
struct CloudConfigResult {
    bool ok = false;
    bool exists = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string format;
    std::string filename;
    std::string content;
    std::string updatedAt;
    std::string sha256;
    int schemaVersion = 0;
    bool outdated = false;
};

// Response to the revision probe. No document body: the sync loop uses this to
// decide whether pulling the body is worth a request at all.
struct CloudConfigMeta {
    bool ok = false;
    bool exists = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string updatedAt;
    std::string sha256;
    int64_t bytes = 0;
    int schemaVersion = 0;
};

struct CloudSaveResult {
    bool ok = false;
    bool conflict = false;
    bool unchanged = false;
    int httpStatus = 0;
    std::string error;
    std::string errorCode;
    std::string updatedAt;
    std::string sha256;
};

class ApiClient {
public:
    explicit ApiClient(std::string baseUrl);

    void SetBaseUrl(const std::string& baseUrl);
    const std::string& GetBaseUrl() const { return baseUrl_; }

    ServerStatusInfo FetchServerStatus() const;

    AuthResult VerifyLicense(
        const std::string& licenseKey,
        const std::string& hwid,
        const std::string& currentProductVersion) const;

    // Username + password doors. Login proves the password; the web token it
    // returns is then exchanged for a signed loader session, which is the only
    // thing that can pull heartbeat, launch ticket and cloud config.
    AccountAuthResult LoginAccount(const std::string& identifier, const std::string& password) const;
    AccountAuthResult RegisterAccount(const std::string& username,
                                      const std::string& password,
                                      const std::string& licenseKey) const;

    // Called with the account (web) token after sign-in found no license.
    RedeemResult RedeemLicense(const std::string& webToken, const std::string& licenseKey) const;

    AuthResult CreateAccountSession(
        const std::string& webToken,
        const std::string& hwid,
        const std::string& currentProductVersion) const;

    HeartbeatResult SendHeartbeat(
        const std::string& token,
        const std::string& sessionId,
        const std::string& hwid,
        const std::string& currentProductVersion) const;

    bool RequestLaunchTicket(
        const std::string& token,
        const std::string& sessionId,
        const std::string& hwid,
        aegis_sec::SignedLaunchTicket& outTicket,
        std::string& outError) const;

    void ReportTamper(
        const std::string& token,
        const std::string& eventName,
        const std::string& details,
        const std::string& hwid) const;

    void Logout(const std::string& token) const;

    // Account-scoped cloud settings. The token may be either a loader session
    // token (this client) or a web token; the server resolves both to the same
    // account, which is why the loader never needs a second login for this.
    CloudConfigResult FetchAccountConfig(const std::string& token, const std::string& productSlug) const;

    // Header-only view of the same row: revision timestamp plus the digest of the
    // stored document. The sync loop polls this and only pulls the body when the
    // digest it knows about is no longer the digest the server holds.
    CloudConfigMeta FetchAccountConfigMeta(const std::string& token, const std::string& productSlug) const;

    // baseUpdatedAt is the revision this save is built on. Pass an empty string
    // with enforceBase=false for a manual "save now" that is allowed to overwrite
    // whatever is in the cloud.
    CloudSaveResult SaveAccountConfig(
        const std::string& token,
        const std::string& productSlug,
        const std::string& filename,
        const std::string& content,
        const std::string& clientVersion,
        const std::string& baseUpdatedAt,
        bool enforceBase) const;

    bool ResetAccountConfig(const std::string& token, const std::string& productSlug, std::string& outError) const;

    bool CheckUpdate(
        const std::string& token,
        const std::string& currentProductVersion,
        ReleaseInfo& outRelease,
        std::string& outError) const;

    bool DownloadLoaderUpdate(
        const std::string& downloadUrl,
        const std::string& expectedSha256,
        int64_t expectedSize,
        const std::wstring& destPath,
        const std::function<void(size_t downloaded, size_t total)>& onProgress,
        std::string& outError) const;

    bool DownloadRelease(
        const std::string& token,
        const std::string& sessionId,
        const std::string& hwid,
        const ReleaseInfo& release,
        const std::wstring& destPath,
        const std::function<void(size_t downloaded, size_t total)>& onProgress,
        std::string& outError) const;

private:
    struct HttpResponse {
        bool transportOk = false;
        int statusCode = 0;
        std::string body;
        std::string error;
    };

    HttpResponse SendJsonRequest(
        const wchar_t* method,
        const std::string& pathAndQuery,
        const std::string& jsonBody,
        const std::string& bearerToken) const;

    // One parser for the signed session body, so the key door and the account
    // door cannot drift apart on what they accept.
    static AuthResult ParseVerifyResponse(const HttpResponse& resp, const std::string& nonce, const std::string& hwid);

    std::string baseUrl_;
};

} // namespace aegis
