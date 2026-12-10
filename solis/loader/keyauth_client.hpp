// loader/keyauth_client.hpp — Zero-dependency WinHTTP self-hosted auth client,
// CNG SHA-256, DPAPI credential storage, and machine HWID helper (x64 Windows).
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace keyauth {

// ---------------------------------------------------------------------------
// String / URL / Hex / SHA-256 utilities
// ---------------------------------------------------------------------------

inline std::wstring Utf8ToWide(const std::string &s) {
  if (s.empty())
    return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0)
    return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      &out[0], n);
  return out;
}

inline std::string WideToUtf8(const std::wstring &w) {
  if (w.empty())
    return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                    static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      &out[0], n, nullptr, nullptr);
  return out;
}

inline std::string ToLowerAscii(std::string s) {
  for (char &c : s) {
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c + 32);
  }
  return s;
}

inline std::string TrimAscii(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return s.substr(a, b - a);
}

inline std::string UrlEncode(const std::string &in) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(in.size() * 3 / 2 + 8);
  for (unsigned char ch : in) {
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
        ch == '~') {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[(ch >> 4) & 0x0F]);
      out.push_back(kHex[ch & 0x0F]);
    }
  }
  return out;
}

inline std::string BytesToHexLower(const uint8_t *data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(len * 2, '\0');
  for (size_t i = 0; i < len; ++i) {
    out[i * 2] = kHex[(data[i] >> 4) & 0x0F];
    out[i * 2 + 1] = kHex[data[i] & 0x0F];
  }
  return out;
}

inline bool Sha256Buffer(const uint8_t *data, size_t len, std::string &outHex) {
  outHex.clear();
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) !=
      0)
    return false;

  DWORD objLen = 0, cbData = 0;
  bool ok = false;
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH,
                        reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen),
                        &cbData, 0) == 0 &&
      objLen > 0) {
    std::vector<uint8_t> obj(objLen);
    if (BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) == 0) {
      if (len == 0 ||
          BCryptHashData(hash, const_cast<PUCHAR>(data),
                         static_cast<ULONG>(len), 0) == 0) {
        uint8_t digest[32]{};
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
          outHex = BytesToHexLower(digest, sizeof(digest));
          ok = true;
        }
      }
      BCryptDestroyHash(hash);
    }
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

inline bool Sha256File(const std::wstring &path, std::string &outHex) {
  outHex.clear();
  HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
  if (hf == INVALID_HANDLE_VALUE)
    return false;

  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  bool ok = false;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) ==
      0) {
    DWORD objLen = 0, cbData = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen),
                          &cbData, 0) == 0 &&
        objLen > 0) {
      std::vector<uint8_t> obj(objLen);
      if (BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) ==
          0) {
        std::vector<uint8_t> buf(65536);
        DWORD got = 0;
        bool readOk = true;
        while (ReadFile(hf, buf.data(), static_cast<DWORD>(buf.size()), &got,
                        nullptr) &&
               got > 0) {
          if (BCryptHashData(hash, buf.data(), got, 0) != 0) {
            readOk = false;
            break;
          }
        }
        if (readOk) {
          uint8_t digest[32]{};
          if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            outHex = BytesToHexLower(digest, sizeof(digest));
            ok = true;
          }
        }
        BCryptDestroyHash(hash);
      }
    }
    BCryptCloseAlgorithmProvider(alg, 0);
  }
  CloseHandle(hf);
  return ok;
}

inline bool IsValidSha256Hex(const std::string &s) {
  if (s.size() != 64)
    return false;
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
          (c >= 'A' && c <= 'F')))
      return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Hardware ID (Windows User SID + MachineGuid fallback)
// ---------------------------------------------------------------------------

inline std::string GetMachineHwid() {
  HANDLE tok = nullptr;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
    DWORD needed = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
    if (needed > 0) {
      std::vector<uint8_t> buf(needed);
      if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
        const auto *tu = reinterpret_cast<const TOKEN_USER *>(buf.data());
        LPWSTR sidStr = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &sidStr) && sidStr) {
          std::string res = WideToUtf8(sidStr);
          LocalFree(sidStr);
          CloseHandle(tok);
          if (!res.empty())
            return res;
        }
      }
    }
    CloseHandle(tok);
  }

  wchar_t guid[128]{};
  DWORD cb = sizeof(guid);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography",
                   L"MachineGuid", RRF_RT_REG_SZ, nullptr, guid, &cb) ==
      ERROR_SUCCESS) {
    std::string raw = WideToUtf8(guid);
    std::string hashed;
    if (Sha256Buffer(reinterpret_cast<const uint8_t *>(raw.data()), raw.size(),
                     hashed))
      return hashed;
    return raw;
  }
  return "UNKNOWN-HWID";
}

// ---------------------------------------------------------------------------
// Local AppData directory & DPAPI encrypted license cache
// ---------------------------------------------------------------------------

inline std::wstring GetStorageDir(const wchar_t *folderName) {
  PWSTR base = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)) &&
      base) {
    dir = base;
    CoTaskMemFree(base);
  } else {
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    dir = tmp;
  }
  if (!dir.empty() && dir.back() != L'\\')
    dir.push_back(L'\\');
  dir += folderName;
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

inline bool SaveEncryptedKey(const std::wstring &path, const std::string &key) {
  const std::string clean = TrimAscii(key);
  if (clean.empty()) {
    DeleteFileW(path.c_str());
    return true;
  }
  const size_t slash = path.find_last_of(L"\\/");
  if (slash != std::wstring::npos && slash > 0)
    CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);

  DATA_BLOB inBlob{};
  inBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(clean.data()));
  inBlob.cbData = static_cast<DWORD>(clean.size());
  DATA_BLOB outBlob{};
  if (!CryptProtectData(&inBlob, L"RosLoaderKey", nullptr, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
    return false;

  const std::wstring tmpPath = path + L".tmp";
  HANDLE hf = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  bool ok = false;
  if (hf != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    ok = WriteFile(hf, outBlob.pbData, outBlob.cbData, &written, nullptr) &&
         written == outBlob.cbData;
    FlushFileBuffers(hf);
    CloseHandle(hf);
  }
  LocalFree(outBlob.pbData);
  if (!ok) {
    DeleteFileW(tmpPath.c_str());
    return false;
  }
  if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmpPath.c_str());
    return false;
  }
  return true;
}

inline std::string LoadEncryptedKey(const std::wstring &path) {
  HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hf == INVALID_HANDLE_VALUE)
    return {};
  LARGE_INTEGER sz{};
  if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 65536) {
    CloseHandle(hf);
    return {};
  }
  std::vector<BYTE> enc(static_cast<size_t>(sz.QuadPart));
  DWORD got = 0;
  const BOOL rd =
      ReadFile(hf, enc.data(), static_cast<DWORD>(enc.size()), &got, nullptr);
  CloseHandle(hf);
  if (!rd || got != enc.size())
    return {};

  DATA_BLOB inBlob{static_cast<DWORD>(enc.size()), enc.data()};
  DATA_BLOB outBlob{};
  if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &outBlob))
    return {};
  std::string out(reinterpret_cast<const char *>(outBlob.pbData),
                  outBlob.cbData);
  SecureZeroMemory(outBlob.pbData, outBlob.cbData);
  LocalFree(outBlob.pbData);
  return TrimAscii(out);
}

// ---------------------------------------------------------------------------
// Lightweight JSON field extractor
// ---------------------------------------------------------------------------

namespace json {

inline size_t SkipWs(const std::string &s, size_t i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' ||
                          s[i] == '\n'))
    ++i;
  return i;
}

inline bool ParseStringAt(const std::string &s, size_t &i, std::string &out) {
  out.clear();
  if (i >= s.size() || s[i] != '"')
    return false;
  ++i;
  while (i < s.size()) {
    const char c = s[i++];
    if (c == '"')
      return true;
    if (c == '\\' && i < s.size()) {
      const char e = s[i++];
      switch (e) {
      case '"':
      case '\\':
      case '/':
        out.push_back(e);
        break;
      case 'b':
        out.push_back('\b');
        break;
      case 'f':
        out.push_back('\f');
        break;
      case 'n':
        out.push_back('\n');
        break;
      case 'r':
        out.push_back('\r');
        break;
      case 't':
        out.push_back('\t');
        break;
      case 'u':
        if (i + 4 <= s.size()) {
          unsigned int cp = 0;
          if (std::sscanf(s.substr(i, 4).c_str(), "%4x", &cp) == 1 &&
              cp < 0x80)
            out.push_back(static_cast<char>(cp));
          i += 4;
        }
        break;
      default:
        out.push_back(e);
        break;
      }
    } else {
      out.push_back(c);
    }
  }
  return false;
}

inline bool FindValuePos(const std::string &doc, const char *key,
                         size_t &valPos, size_t startPos = 0) {
  const std::string needle = std::string("\"") + key + "\"";
  size_t pos = startPos;
  while (pos < doc.size()) {
    const size_t hit = doc.find(needle, pos);
    if (hit == std::string::npos)
      return false;
    size_t j = SkipWs(doc, hit + needle.size());
    if (j < doc.size() && doc[j] == ':') {
      valPos = SkipWs(doc, j + 1);
      return valPos < doc.size();
    }
    pos = hit + needle.size();
  }
  return false;
}

inline bool GetBool(const std::string &doc, const char *key, bool &out,
                    size_t startPos = 0) {
  size_t p = 0;
  if (!FindValuePos(doc, key, p, startPos))
    return false;
  if (doc.compare(p, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (doc.compare(p, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

inline bool GetString(const std::string &doc, const char *key, std::string &out,
                      size_t startPos = 0) {
  size_t p = 0;
  if (!FindValuePos(doc, key, p, startPos))
    return false;
  if (doc[p] == '"')
    return ParseStringAt(doc, p, out);
  if (doc.compare(p, 4, "null") == 0) {
    out.clear();
    return false;
  }
  size_t e = p;
  while (e < doc.size() && doc[e] != ',' && doc[e] != '}' && doc[e] != ']' &&
         !std::isspace(static_cast<unsigned char>(doc[e])))
    ++e;
  out = doc.substr(p, e - p);
  return !out.empty();
}

inline bool GetInt64(const std::string &doc, const char *key, int64_t &out,
                     size_t startPos = 0) {
  std::string s;
  if (!GetString(doc, key, s, startPos))
    return false;
  try {
    out = std::stoll(s);
    return true;
  } catch (...) {
    return false;
  }
}

} // namespace json

// ---------------------------------------------------------------------------
// WinHTTP POST & streaming download (HTTPS required; HTTP allowed on localhost)
// ---------------------------------------------------------------------------

struct UrlParts {
  bool isHttps = false;
  bool isLocalhost = false;
  INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
  std::wstring host;
  std::wstring path;
};

inline bool CrackUrl(const std::string &url, UrlParts &out) {
  const std::wstring wurl = Utf8ToWide(url);
  if (wurl.empty())
    return false;
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t hostBuf[512]{};
  wchar_t pathBuf[2048]{};
  uc.lpszHostName = hostBuf;
  uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
  uc.lpszUrlPath = pathBuf;
  uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
  if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc))
    return false;
  out.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  out.port = uc.nPort;
  out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
  out.path.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
  if (out.path.empty())
    out.path = L"/";
  out.isLocalhost = (_wcsicmp(out.host.c_str(), L"127.0.0.1") == 0 ||
                     _wcsicmp(out.host.c_str(), L"localhost") == 0);
  return !out.host.empty() &&
         (out.isHttps || (uc.nScheme == INTERNET_SCHEME_HTTP && out.isLocalhost));
}

inline bool HttpPostForm(const std::string &url, const std::string &formBody,
                         std::string &outBody, std::string &outErr,
                         const std::string &bearerToken = {}) {
  outBody.clear();
  outErr.clear();

  UrlParts up{};
  if (!CrackUrl(url, up)) {
    outErr = "API URL must be valid HTTPS (or localhost for dev)";
    return false;
  }

  HINTERNET hSess =
      WinHttpOpen(L"RosLoader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSess) {
    outErr = "WinHttpOpen failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  WinHttpSetTimeouts(hSess, 10000, 10000, 15000, 20000);

  HINTERNET hConn = WinHttpConnect(hSess, up.host.c_str(), up.port, 0);
  if (!hConn) {
    outErr = "WinHttpConnect failed (" + std::to_string(GetLastError()) + ")";
    WinHttpCloseHandle(hSess);
    return false;
  }

  const DWORD reqFlags = up.isHttps ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", up.path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
  if (!hReq) {
    outErr = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    return false;
  }

  std::wstring hdr = L"Content-Type: application/x-www-form-urlencoded\r\n";
  if (!bearerToken.empty())
    hdr += L"Authorization: Bearer " + Utf8ToWide(bearerToken) + L"\r\n";

  bool ok = false;
  if (WinHttpSendRequest(
          hReq, hdr.c_str(), static_cast<DWORD>(hdr.size()),
          const_cast<char *>(formBody.data()),
          static_cast<DWORD>(formBody.size()),
          static_cast<DWORD>(formBody.size()), 0) &&
      WinHttpReceiveResponse(hReq, nullptr)) {
    DWORD status = 0, stSz = sizeof(status);
    WinHttpQueryHeaders(hReq,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSz,
                        WINHTTP_NO_HEADER_INDEX);
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
      const size_t prev = outBody.size();
      outBody.resize(prev + avail);
      DWORD got = 0;
      if (!WinHttpReadData(hReq, &outBody[prev], avail, &got)) {
        outBody.resize(prev);
        break;
      }
      outBody.resize(prev + got);
      if (outBody.size() > 64u * 1024u * 1024u)
        break;
    }
    if (status >= 200 && status < 300) {
      ok = true;
    } else {
      std::string apiMsg;
      if (json::GetString(outBody, "message", apiMsg) && !apiMsg.empty())
        outErr = apiMsg;
      else
        outErr = "HTTP " + std::to_string(status);
    }
  } else {
    outErr = "Request failed (" + std::to_string(GetLastError()) + ")";
  }

  WinHttpCloseHandle(hReq);
  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSess);
  return ok;
}

inline bool HttpGetJson(const std::string &url, std::string &outBody,
                        std::string &outErr,
                        const std::string &bearerToken = {}) {
  outBody.clear();
  outErr.clear();

  UrlParts up{};
  if (!CrackUrl(url, up)) {
    outErr = "API URL must be valid HTTPS (or localhost for dev)";
    return false;
  }

  HINTERNET hSess =
      WinHttpOpen(L"RosLoader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSess) {
    outErr = "WinHttpOpen failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  WinHttpSetTimeouts(hSess, 10000, 10000, 15000, 20000);

  HINTERNET hConn = WinHttpConnect(hSess, up.host.c_str(), up.port, 0);
  if (!hConn) {
    outErr = "WinHttpConnect failed (" + std::to_string(GetLastError()) + ")";
    WinHttpCloseHandle(hSess);
    return false;
  }

  const DWORD reqFlags = up.isHttps ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", up.path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
  if (!hReq) {
    outErr = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    return false;
  }

  std::wstring hdr;
  if (!bearerToken.empty())
    hdr = L"Authorization: Bearer " + Utf8ToWide(bearerToken) + L"\r\n";

  bool ok = false;
  if (WinHttpSendRequest(
          hReq, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
          static_cast<DWORD>(hdr.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(hReq, nullptr)) {
    DWORD status = 0, stSz = sizeof(status);
    WinHttpQueryHeaders(hReq,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSz,
                        WINHTTP_NO_HEADER_INDEX);
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
      const size_t prev = outBody.size();
      outBody.resize(prev + avail);
      DWORD got = 0;
      if (!WinHttpReadData(hReq, &outBody[prev], avail, &got)) {
        outBody.resize(prev);
        break;
      }
      outBody.resize(prev + got);
      if (outBody.size() > 1024u * 1024u)
        break;
    }
    if (status >= 200 && status < 300) {
      ok = true;
    } else {
      std::string apiMsg;
      if (json::GetString(outBody, "message", apiMsg) && !apiMsg.empty())
        outErr = apiMsg;
      else
        outErr = "HTTP " + std::to_string(status);
    }
  } else {
    outErr = "Request failed (" + std::to_string(GetLastError()) + ")";
  }

  WinHttpCloseHandle(hReq);
  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSess);
  return ok;
}

inline bool DownloadHttpsFile(
    const std::string &url, const std::wstring &destPath,
    const std::function<void(uint64_t, uint64_t)> &onProgress,
    std::string &outErr, const std::string &bearerToken = {}) {
  outErr.clear();
  UrlParts up{};
  if (!CrackUrl(url, up)) {
    outErr = "Download URL must be HTTPS (or localhost for dev)";
    return false;
  }

  HINTERNET hSess =
      WinHttpOpen(L"RosLoader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSess) {
    outErr = "WinHttpOpen failed";
    return false;
  }
  WinHttpSetTimeouts(hSess, 10000, 15000, 30000, 60000);
  DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  WinHttpSetOption(hSess, WINHTTP_OPTION_REDIRECT_POLICY, &redir,
                   sizeof(redir));

  HINTERNET hConn = WinHttpConnect(hSess, up.host.c_str(), up.port, 0);
  if (!hConn) {
    outErr = "WinHttpConnect failed";
    WinHttpCloseHandle(hSess);
    return false;
  }

  const DWORD reqFlags = up.isHttps ? WINHTTP_FLAG_SECURE : 0;
  std::wstring hdr;
  if (!bearerToken.empty())
    hdr = L"Authorization: Bearer " + Utf8ToWide(bearerToken) + L"\r\n";

  bool ok = false;
  constexpr int kMaxAttempts = 3;
  for (int attempt = 1; attempt <= kMaxAttempts && !ok; ++attempt) {
    if (attempt > 1)
      Sleep(900);
    outErr.clear();

    HINTERNET hReq = WinHttpOpenRequest(
        hConn, L"GET", up.path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
    if (!hReq) {
      outErr = "WinHttpOpenRequest failed";
      continue;
    }

    if (WinHttpSendRequest(
            hReq, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
            static_cast<DWORD>(hdr.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
      DWORD status = 0, stSz = sizeof(status);
      WinHttpQueryHeaders(hReq,
                          WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSz,
                          WINHTTP_NO_HEADER_INDEX);
      if (status < 200 || status >= 300) {
        std::string errBody;
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 &&
               errBody.size() < 4096) {
          const size_t prev = errBody.size();
          errBody.resize(prev + avail);
          DWORD got = 0;
          if (!WinHttpReadData(hReq, &errBody[prev], avail, &got)) {
            errBody.resize(prev);
            break;
          }
          errBody.resize(prev + got);
        }
        std::string apiMsg;
        if (json::GetString(errBody, "message", apiMsg) && !apiMsg.empty())
          outErr = apiMsg;
        else
          outErr = "Download HTTP " + std::to_string(status);
        WinHttpCloseHandle(hReq);
        if (status < 500 && status != 429)
          break; // auth/404 errors will not heal on retry
        continue;
      }

      uint64_t totalLen = 0;
      wchar_t clBuf[64]{};
      DWORD clSz = sizeof(clBuf);
      if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH,
                              WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clSz,
                              WINHTTP_NO_HEADER_INDEX)) {
        totalLen = std::wcstoull(clBuf, nullptr, 10);
      }

      HANDLE hf = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (hf == INVALID_HANDLE_VALUE) {
        outErr = "Cannot write update file";
        WinHttpCloseHandle(hReq);
        break;
      }

      std::vector<uint8_t> chunk(65536);
      uint64_t received = 0;
      bool ioOk = true;
      DWORD ioErr = 0;
      DWORD avail = 0;
      for (;;) {
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
          ioOk = false;
          ioErr = GetLastError();
          break;
        }
        if (avail == 0)
          break;
        while (avail > 0) {
          const DWORD want =
              (std::min)(avail, static_cast<DWORD>(chunk.size()));
          DWORD got = 0;
          if (!WinHttpReadData(hReq, chunk.data(), want, &got)) {
            ioOk = false;
            ioErr = GetLastError();
            break;
          }
          if (got == 0)
            break;
          DWORD wr = 0;
          if (!WriteFile(hf, chunk.data(), got, &wr, nullptr) || wr != got) {
            ioOk = false;
            ioErr = GetLastError();
            break;
          }
          received += got;
          avail -= got;
          if (onProgress)
            onProgress(received, totalLen);
        }
        if (!ioOk)
          break;
      }
      CloseHandle(hf);

      const bool sizeOk = (totalLen == 0) ? (received > 0) : (received == totalLen);
      if (ioOk && sizeOk) {
        ok = true;
      } else {
        DeleteFileW(destPath.c_str());
        outErr = "Download interrupted (" + std::to_string(received);
        if (totalLen > 0)
          outErr += "/" + std::to_string(totalLen);
        outErr += " B";
        if (ioErr != 0)
          outErr += ", err " + std::to_string(ioErr);
        outErr += ")";
      }
    } else {
      outErr =
          "Download request failed (" + std::to_string(GetLastError()) + ")";
    }

    WinHttpCloseHandle(hReq);
  }

  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSess);
  return ok;
}

// ---------------------------------------------------------------------------
// Self-hosted Cloudflare Workers Auth Client
// ---------------------------------------------------------------------------

struct InitResult {
  bool ok = false;
  bool updateRequired = false;
  std::string serverVersion;
  std::string downloadUrl;
  std::string loaderSha256;
  std::string appVersion;
  std::string appChangelog;
  std::string announcementTitle;
  std::string announcementBody;
  std::string announcementLevel;
  std::string message;
};

struct LicenseResult {
  bool ok = false;
  bool transportError = false;
  std::string sessionId;
  int64_t expiryUnix = 0;
  int64_t timeLeftSec = 0;
  std::string appVersion;
  std::string appSha256;
  std::string downloadUrl;
  // Discord tag that claimed the key via /redeem. Shown in the footer and the
  // menu rail so the name on screen is the name the licence was claimed with.
  std::string holder;
  std::string message;
};

class Client {
public:
  Client(std::string appName, std::string version, std::string apiBaseUrl)
      : appName_(std::move(appName)), version_(std::move(version)),
        apiBaseUrl_(StripTrailingSlash(std::move(apiBaseUrl))) {}

  bool IsConfigured() const {
    return !apiBaseUrl_.empty() &&
           apiBaseUrl_.find("REPLACE_WITH") == std::string::npos;
  }

  const std::string &SessionId() const { return sessionId_; }
  const std::string &AppName() const { return appName_; }
  const std::string &ApiBaseUrl() const { return apiBaseUrl_; }

  InitResult Init(const std::string &selfHashHex) {
    InitResult r{};
    if (!IsConfigured()) {
      r.message = "Auth server URL not configured in loader_config.hpp";
      return r;
    }

    std::string form = "ver=" + UrlEncode(version_) +
                       "&name=" + UrlEncode(appName_);
    if (!selfHashHex.empty())
      form += "&hash=" + UrlEncode(selfHashHex);

    std::string resp, err;
    if (!HttpPostForm(apiBaseUrl_ + "/api/init", form, resp, err)) {
      r.message = "Connection failed: " + err;
      return r;
    }

    bool succ = false;
    json::GetBool(resp, "success", succ);
    json::GetString(resp, "message", r.message);
    json::GetString(resp, "version", r.serverVersion);
    json::GetString(resp, "download", r.downloadUrl);
    json::GetString(resp, "loader_sha256", r.loaderSha256);
    json::GetString(resp, "app_version", r.appVersion);
    json::GetString(resp, "app_changelog", r.appChangelog);
    json::GetString(resp, "announcement_title", r.announcementTitle);
    json::GetString(resp, "announcement_body", r.announcementBody);
    json::GetString(resp, "announcement_level", r.announcementLevel);

    if (succ) {
      r.ok = true;
      return r;
    }

    if (ToLowerAscii(r.message) == "invalidver" ||
        r.message.find("invalidver") != std::string::npos) {
      r.updateRequired = true;
    }
    if (r.message.empty())
      r.message = "Server init rejected";
    return r;
  }

  LicenseResult License(const std::string &key, const std::string &hwid) {
    LicenseResult r{};
    const std::string form = "key=" + UrlEncode(key) +
                             "&hwid=" + UrlEncode(hwid) +
                             "&name=" + UrlEncode(appName_);

    std::string resp, err;
    if (!HttpPostForm(apiBaseUrl_ + "/api/login", form, resp, err)) {
      r.transportError = true;
      r.message = err.empty() ? "Authentication failed" : err;
      return r;
    }

    bool succ = false;
    if (!json::GetBool(resp, "success", succ)) {
      r.transportError = true;
      r.message = "Unexpected response from auth server";
      return r;
    }
    json::GetString(resp, "message", r.message);
    if (!succ) {
      if (r.message.empty())
        r.message = "Invalid or expired license key";
      return r;
    }

    json::GetString(resp, "sessionid", r.sessionId);
    if (r.sessionId.empty()) {
      r.transportError = true;
      r.message = "Server returned empty session token";
      return r;
    }

    sessionId_ = r.sessionId;
    r.ok = true;
    json::GetInt64(resp, "expiry", r.expiryUnix);
    json::GetInt64(resp, "timeleft", r.timeLeftSec);
    json::GetString(resp, "holder", r.holder);
    json::GetString(resp, "app_version", r.appVersion);
    json::GetString(resp, "app_sha256", r.appSha256);
    json::GetString(resp, "download_url", r.downloadUrl);
    return r;
  }

  bool CheckSession(std::string &outMsg) const {
    outMsg.clear();
    if (sessionId_.empty()) {
      outMsg = "No session";
      return false;
    }
    const std::string form = "sessionid=" + UrlEncode(sessionId_);
    std::string resp, err;
    if (!HttpPostForm(apiBaseUrl_ + "/api/check", form, resp, err, sessionId_)) {
      outMsg = err;
      return false;
    }
    bool succ = false;
    json::GetBool(resp, "success", succ);
    json::GetString(resp, "message", outMsg);
    return succ;
  }

  bool DownloadPayload(
      const std::string &url, const std::wstring &destPath,
      const std::function<void(uint64_t, uint64_t)> &onProgress,
      std::string &outErr) const {
    if (sessionId_.empty()) {
      outErr = "Not authenticated";
      return false;
    }
    const std::string target =
        url.empty() ? (apiBaseUrl_ + "/api/download") : url;
    return DownloadHttpsFile(target, destPath, onProgress, outErr, sessionId_);
  }

  bool GetCloudConfig(std::string &outConfig, std::string &outErr) const {
    outConfig.clear();
    outErr.clear();
    if (sessionId_.empty()) {
      outErr = "Not authenticated";
      return false;
    }
    std::string resp;
    if (!HttpGetJson(apiBaseUrl_ + "/api/config", resp, outErr, sessionId_))
      return false;
    bool succ = false;
    if (!json::GetBool(resp, "success", succ) || !succ) {
      json::GetString(resp, "message", outErr);
      if (outErr.empty())
        outErr = "Failed to fetch cloud config";
      return false;
    }
    json::GetString(resp, "config", outConfig);
    return true;
  }

  bool SaveCloudConfig(const std::string &configText,
                       std::string &outErr) const {
    outErr.clear();
    if (sessionId_.empty()) {
      outErr = "Not authenticated";
      return false;
    }
    const std::string form = "config=" + UrlEncode(configText);
    std::string resp;
    if (!HttpPostForm(apiBaseUrl_ + "/api/config", form, resp, outErr,
                      sessionId_))
      return false;
    bool succ = false;
    if (!json::GetBool(resp, "success", succ) || !succ) {
      json::GetString(resp, "message", outErr);
      if (outErr.empty())
        outErr = "Failed to save cloud config";
      return false;
    }
    return true;
  }

  void Logout() {
    if (sessionId_.empty())
      return;
    const std::string form = "sessionid=" + UrlEncode(sessionId_);
    std::string resp, err;
    HttpPostForm(apiBaseUrl_ + "/api/logout", form, resp, err, sessionId_);
    sessionId_.clear();
  }

private:
  static std::string StripTrailingSlash(std::string s) {
    while (!s.empty() && s.back() == '/')
      s.pop_back();
    return s;
  }

  std::string appName_;
  std::string version_;
  std::string apiBaseUrl_;
  std::string sessionId_;
};

} // namespace keyauth
