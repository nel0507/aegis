// projects/AegisPlatform/loader/src/aegis_security.hpp
// Shared cryptographic verification, AES-256-GCM transport, multi-hardware HWID,
// compile-time string obfuscation, and anti-debug / .text integrity guards for
// Aegis.exe (Desktop Loader) and rosesp.exe (Client Binary).
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <intrin.h>

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace aegis_sec {

// ---------------------------------------------------------------------------
// Compile-time XOR string obfuscation (keeps sensitive strings out of .rdata)
// ---------------------------------------------------------------------------
template <size_t N, uint8_t K1, uint8_t K2>
struct XorLiteral {
    std::array<uint8_t, N> data{};

    constexpr explicit XorLiteral(const char (&str)[N]) noexcept {
        for (size_t i = 0; i < N; ++i) {
            const uint8_t mask = static_cast<uint8_t>((K1 + static_cast<uint8_t>(i * 37u)) ^ K2);
            data[i] = static_cast<uint8_t>(str[i]) ^ mask;
        }
    }

    std::string decrypt() const {
        std::string out;
        if constexpr (N <= 1) return out;
        out.resize(N - 1);
        for (size_t i = 0; i < N - 1; ++i) {
            const uint8_t mask = static_cast<uint8_t>((K1 + static_cast<uint8_t>(i * 37u)) ^ K2);
            out[i] = static_cast<char>(data[i] ^ mask);
        }
        return out;
    }
};

#define AEGIS_XOR(s) (::aegis_sec::XorLiteral<sizeof(s), static_cast<uint8_t>((__LINE__ * 73u + 0x5Au) & 0xFFu), static_cast<uint8_t>((__LINE__ * 19u + 0xA7u) & 0xFFu)>(s).decrypt())

inline void SecureZeroString(std::string& s) {
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size());
        s.clear();
    }
}

inline std::string BytesToHex(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = kHex[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

inline bool HexToBytes(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    if (hex.size() % 2 != 0 || hex.empty()) return false;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

inline bool ComputeSha256Raw(const uint8_t* data, size_t size, uint8_t outDigest[32]) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return false;

    DWORD objLen = 0, cbData = 0, hashLen = 0;
    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(DWORD), &cbData, 0) == 0 &&
        BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(DWORD), &cbData, 0) == 0 &&
        hashLen == 32) {
        std::vector<uint8_t> hashObj(objLen);
        if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
            if (size == 0 || BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0) == 0) {
                if (BCryptFinishHash(hHash, outDigest, 32, 0) == 0) {
                    ok = true;
                }
            }
            BCryptDestroyHash(hHash);
        }
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

inline std::string ComputeSha256Hex(const uint8_t* data, size_t size) {
    uint8_t digest[32]{};
    if (!ComputeSha256Raw(data, size, digest)) return {};
    return BytesToHex(digest, 32);
}

inline std::string GenerateNonceHex(size_t numBytes = 16) {
    std::vector<uint8_t> buf(numBytes);
    if (BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }
    return BytesToHex(buf.data(), buf.size());
}

// ---------------------------------------------------------------------------
// ECDSA P-256 Server Response / Launch Ticket Verification (Windows CNG)
// Matches Node.js crypto.sign('sha256', msg, { key, dsaEncoding: 'ieee-p1363' })
// ---------------------------------------------------------------------------
inline bool VerifyServerSignatureP256(const std::string& canonicalMsg, const std::string& sigHex) {
    std::vector<uint8_t> sigBytes;
    if (!HexToBytes(sigHex, sigBytes) || sigBytes.size() != 64)
        return false;

    uint8_t digest[32]{};
    if (!ComputeSha256Raw(reinterpret_cast<const uint8_t*>(canonicalMsg.data()), canonicalMsg.size(), digest))
        return false;

    // Embedded ECDSA P-256 public key (X || Y, 64 bytes), XOR-masked with
    // per-byte key (0x5D ^ (i * 29 + 11)) so no raw key pattern sits in .rdata.
    static constexpr uint8_t kMaskedPubXY[64] = {
        0x51, 0x09, 0x17, 0xf1, 0xb0, 0x3c, 0x00, 0x5c,
        0xa6, 0x2f, 0x6d, 0xc3, 0xc0, 0xab, 0x74, 0xf2,
        0xb9, 0xe4, 0x82, 0x38, 0x33, 0x60, 0x48, 0x6a,
        0x78, 0x9f, 0x1a, 0xe9, 0xb0, 0x69, 0x0d, 0xca,
        0xde, 0xa4, 0x28, 0x6e, 0xfc, 0x32, 0xf8, 0x5e,
        0x9d, 0x9e, 0xe5, 0x2c, 0x6b, 0x48, 0x67, 0x1d,
        0x8f, 0x08, 0x9e, 0x7f, 0x23, 0x99, 0x85, 0xd2,
        0xbd, 0x0f, 0xa4, 0xa3, 0x91, 0x97, 0x74, 0x51
    };

    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64]{};
    auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
    hdr->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    uint8_t* xy = blob + sizeof(BCRYPT_ECCKEY_BLOB);
    for (size_t i = 0; i < 64; ++i) {
        const uint8_t mask = static_cast<uint8_t>(0x5Du ^ static_cast<uint8_t>(i * 29u + 11u));
        xy[i] = static_cast<uint8_t>(kMaskedPubXY[i] ^ mask);
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool verified = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptImportKeyPair(hAlg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hKey, blob, static_cast<ULONG>(sizeof(blob)), 0) == 0) {
            if (BCryptVerifySignature(hKey, nullptr, digest, 32, sigBytes.data(), 64, 0) == 0) {
                verified = true;
            }
            BCryptDestroyKey(hKey);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    SecureZeroMemory(blob, sizeof(blob));
    SecureZeroMemory(digest, sizeof(digest));
    return verified;
}

// ---------------------------------------------------------------------------
// AES-256-GCM Encrypt / Decrypt (Windows CNG)
// Wire format: [4B magic "AGX1"][12B IV][16B GCM auth tag][ciphertext]
// ---------------------------------------------------------------------------
inline bool EncryptBytesAesGcm(const uint8_t* plain, size_t plainLen, const uint8_t key[32], std::vector<uint8_t>& outWire) {
    outWire.clear();
    uint8_t iv[12]{};
    if (BCryptGenRandom(nullptr, iv, sizeof(iv), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return false;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE,
                              reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0) {
            DWORD keyObjLen = 0, cbData = 0;
            if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&keyObjLen), sizeof(DWORD), &cbData, 0) == 0) {
                std::vector<uint8_t> keyObj(keyObjLen);
                if (BCryptGenerateSymmetricKey(hAlg, &hKey, keyObj.data(), keyObjLen, const_cast<PUCHAR>(key), 32, 0) == 0) {
                    uint8_t tag[16]{};
                    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
                    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
                    authInfo.pbNonce = iv;
                    authInfo.cbNonce = sizeof(iv);
                    authInfo.pbTag = tag;
                    authInfo.cbTag = sizeof(tag);

                    std::vector<uint8_t> ct(plainLen);
                    ULONG cbOut = 0;
                    if (BCryptEncrypt(hKey,
                                      const_cast<PUCHAR>(plain), static_cast<ULONG>(plainLen),
                                      &authInfo, nullptr, 0,
                                      ct.empty() ? nullptr : ct.data(), static_cast<ULONG>(ct.size()),
                                      &cbOut, 0) == 0) {
                        outWire.reserve(4 + 12 + 16 + cbOut);
                        outWire.push_back('A'); outWire.push_back('G'); outWire.push_back('X'); outWire.push_back('1');
                        outWire.insert(outWire.end(), iv, iv + 12);
                        outWire.insert(outWire.end(), tag, tag + 16);
                        outWire.insert(outWire.end(), ct.begin(), ct.begin() + cbOut);
                        ok = true;
                    }
                    BCryptDestroyKey(hKey);
                }
            }
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
    return ok;
}

inline bool DecryptBytesAesGcm(const uint8_t* wire, size_t wireLen, const uint8_t key[32], std::vector<uint8_t>& outPlain) {
    outPlain.clear();
    if (!wire || wireLen < 32) return false;
    if (wire[0] != 'A' || wire[1] != 'G' || wire[2] != 'X' || wire[3] != '1') return false;

    const uint8_t* iv = wire + 4;
    const uint8_t* tag = wire + 16;
    const uint8_t* ct = wire + 32;
    const size_t ctLen = wireLen - 32;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE,
                              reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0) {
            DWORD keyObjLen = 0, cbData = 0;
            if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&keyObjLen), sizeof(DWORD), &cbData, 0) == 0) {
                std::vector<uint8_t> keyObj(keyObjLen);
                if (BCryptGenerateSymmetricKey(hAlg, &hKey, keyObj.data(), keyObjLen, const_cast<PUCHAR>(key), 32, 0) == 0) {
                    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
                    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
                    authInfo.pbNonce = const_cast<PUCHAR>(iv);
                    authInfo.cbNonce = 12;
                    authInfo.pbTag = const_cast<PUCHAR>(tag);
                    authInfo.cbTag = 16;

                    outPlain.resize(ctLen);
                    ULONG cbOut = 0;
                    if (BCryptDecrypt(hKey,
                                      const_cast<PUCHAR>(ct), static_cast<ULONG>(ctLen),
                                      &authInfo, nullptr, 0,
                                      outPlain.empty() ? nullptr : outPlain.data(), static_cast<ULONG>(outPlain.size()),
                                      &cbOut, 0) == 0) {
                        outPlain.resize(cbOut);
                        ok = true;
                    } else {
                        outPlain.clear();
                    }
                    BCryptDestroyKey(hKey);
                }
            }
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
    return ok;
}

inline bool DecryptServerPayloadAesGcm(
    const uint8_t* wire,
    size_t wireLen,
    const std::string& sessionToken,
    const std::string& hwid,
    const std::string& nonce,
    std::vector<uint8_t>& outPlain) {
    const std::string keyMat = sessionToken + ":" + hwid + ":" + nonce + ":aegis-payload-v1";
    uint8_t key[32]{};
    const bool hashed = ComputeSha256Raw(reinterpret_cast<const uint8_t*>(keyMat.data()), keyMat.size(), key);
    if (!hashed) return false;
    const bool ok = DecryptBytesAesGcm(wire, wireLen, key, outPlain);
    SecureZeroMemory(key, sizeof(key));
    return ok;
}

// ---------------------------------------------------------------------------
// Strong Multi-Hardware Fingerprint (shared identically by Loader & Client)
// ---------------------------------------------------------------------------
namespace detail {

inline std::string TrimAscii(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= 0x20) ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= 0x20) --b;
    return s.substr(a, b - a);
}

inline std::string ReadRegString64(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const char* fallback) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS)
        return fallback;
    wchar_t wbuf[256]{};
    DWORD cb = sizeof(wbuf);
    DWORD type = 0;
    std::string out = fallback;
    if (RegQueryValueExW(k, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(wbuf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        int len = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            out.resize(static_cast<size_t>(len - 1));
            WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, out.data(), len - 1, nullptr, nullptr);
            out = TrimAscii(out);
            if (out.empty()) out = fallback;
        }
    }
    RegCloseKey(k);
    return out;
}

inline std::string GetSystemVolumeSerial() {
    wchar_t sysDir[MAX_PATH]{};
    wchar_t rootPath[8] = L"C:\\";
    if (GetSystemWindowsDirectoryW(sysDir, MAX_PATH) >= 3) {
        rootPath[0] = sysDir[0];
        rootPath[1] = L':';
        rootPath[2] = L'\\';
        rootPath[3] = L'\0';
    }
    DWORD serial = 0;
    if (GetVolumeInformationW(rootPath, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%08lX", serial);
        return buf;
    }
    return "00000000";
}

inline std::string GetCpuSignature() {
    int info0[4]{};
    int info1[4]{};
    __cpuid(info0, 0);
    __cpuid(info1, 1);
    char vendor[13]{};
    std::memcpy(vendor + 0, &info0[1], 4);
    std::memcpy(vendor + 4, &info0[3], 4);
    std::memcpy(vendor + 8, &info0[2], 4);
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%s-%08X-%08X", vendor, info1[0], info1[3]);
    return buf;
}

inline std::string GetSmbiosFingerprint() {
    const DWORD sz = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (sz < 16 || sz > 1024 * 1024) return "NO-SMBIOS";
    std::vector<uint8_t> raw(sz);
    if (GetSystemFirmwareTable('RSMB', 0, raw.data(), sz) != sz) return "NO-SMBIOS";

    // RawSMBIOSData header is 8 bytes followed by SMBIOS structures.
    const uint8_t* p = raw.data() + 8;
    const uint8_t* end = raw.data() + raw.size();
    std::string sysUuid = "NO-UUID";
    std::string boardSerial = "NO-BOARD";

    auto getSmbiosString = [](const uint8_t* strArea, const uint8_t* limit, uint8_t index) -> std::string {
        if (index == 0) return {};
        const uint8_t* cur = strArea;
        uint8_t idx = 1;
        while (cur < limit && *cur != 0) {
            const char* start = reinterpret_cast<const char*>(cur);
            while (cur < limit && *cur != 0) ++cur;
            if (idx == index) return TrimAscii(std::string(start, reinterpret_cast<const char*>(cur)));
            ++cur;
            ++idx;
        }
        return {};
    };

    while (p + 4 <= end) {
        const uint8_t type = p[0];
        const uint8_t len = p[1];
        if (len < 4 || p + len > end) break;
        const uint8_t* strArea = p + len;

        if (type == 1 && len >= 24) {
            sysUuid = BytesToHex(p + 8, 16);
        } else if (type == 2 && len >= 8) {
            const std::string s = getSmbiosString(strArea, end, p[7]);
            if (!s.empty()) boardSerial = s;
        }

        // Advance past double-null terminator of string table
        const uint8_t* next = strArea;
        while (next + 1 < end && !(next[0] == 0 && next[1] == 0)) ++next;
        if (next + 2 > end) break;
        p = next + 2;
        if (type == 127) break;
    }

    return sysUuid + "|" + boardSerial;
}

inline std::string GetPhysicalDiskSerial() {
    HANDLE hDev = CreateFileW(L"\\\\.\\PhysicalDrive0", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hDev == INVALID_HANDLE_VALUE) return "NO-DISK";

    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> buf(4096);
    DWORD bytesRet = 0;
    std::string out = "NO-DISK";
    if (DeviceIoControl(hDev, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                        buf.data(), static_cast<DWORD>(buf.size()), &bytesRet, nullptr) &&
        bytesRet >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        if (desc->SerialNumberOffset > 0 && desc->SerialNumberOffset < bytesRet) {
            const char* rawSer = reinterpret_cast<const char*>(buf.data() + desc->SerialNumberOffset);
            size_t maxLen = bytesRet - desc->SerialNumberOffset;
            size_t actualLen = 0;
            while (actualLen < maxLen && rawSer[actualLen] != '\0') ++actualLen;
            std::string trimmed = TrimAscii(std::string(rawSer, actualLen));
            if (!trimmed.empty()) out = trimmed;
        }
    }
    CloseHandle(hDev);
    return out;
}

inline std::string GetPrimaryGpuId() {
    return ReadRegString64(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0000",
        L"MatchingDeviceId",
        "NO-GPU");
}

} // namespace detail

inline std::string ComputeHardwareId() {
    const std::string guid = detail::ReadRegString64(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Cryptography",
        L"MachineGuid",
        "NO-MACHINE-GUID");
    const std::string combined =
        "AEGIS-HWID-V2|" + guid + "|" + detail::GetSystemVolumeSerial() + "|" +
        detail::GetCpuSignature() + "|" + detail::GetSmbiosFingerprint() + "|" +
        detail::GetPhysicalDiskSerial() + "|" + detail::GetPrimaryGpuId();
    return ComputeSha256Hex(reinterpret_cast<const uint8_t*>(combined.data()), combined.size());
}

// ---------------------------------------------------------------------------
// Anti-Debug, Anti-Patch & .text Self-Integrity Engine
// ---------------------------------------------------------------------------
struct TextIntegrityBaseline {
    bool initialized = false;
    uintptr_t baseAddr = 0;
    size_t textSize = 0;
    uint8_t expectedSha256[32]{};
};

inline TextIntegrityBaseline& GetTextBaseline() {
    static TextIntegrityBaseline s_base{};
    return s_base;
}

inline void CaptureTextSectionBaseline() {
    auto& base = GetTextBaseline();
    if (base.initialized) return;

    const auto mod = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!mod) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(mod + static_cast<uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, ".text", 5) == 0 && sec[i].Misc.VirtualSize > 0) {
            const uintptr_t addr = mod + static_cast<uintptr_t>(sec[i].VirtualAddress);
            const size_t sz = static_cast<size_t>(sec[i].Misc.VirtualSize);
            if (ComputeSha256Raw(reinterpret_cast<const uint8_t*>(addr), sz, base.expectedSha256)) {
                base.baseAddr = addr;
                base.textSize = sz;
                base.initialized = true;
            }
            break;
        }
    }
}

inline bool VerifyTextSectionIntegrity() {
    const auto& base = GetTextBaseline();
    if (!base.initialized || !base.baseAddr || base.textSize == 0)
        return true;
    uint8_t current[32]{};
    if (!ComputeSha256Raw(reinterpret_cast<const uint8_t*>(base.baseAddr), base.textSize, current))
        return true;
    return std::memcmp(current, base.expectedSha256, 32) == 0;
}

inline void HideCurrentThreadFromDebugger() {
    using NtSetInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG);
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (!hNt) return;
    auto fn = reinterpret_cast<NtSetInformationThreadFn>(GetProcAddress(hNt, "NtSetInformationThread"));
    if (fn) {
        fn(GetCurrentThread(), 0x11 /* ThreadHideFromDebugger */, nullptr, 0);
    }
}

inline bool DetectAnalysisTools(std::string& outTool) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    static const wchar_t* kBlockedTools[] = {
        L"x64dbg.exe", L"x32dbg.exe", L"ollydbg.exe",
        L"ida.exe", L"ida64.exe", L"idag.exe", L"idag64.exe", L"idaw.exe", L"idaw64.exe",
        L"httpdebuggerui.exe", L"httpdebuggersvc.exe", L"fiddler.exe", L"charles.exe",
        L"wireshark.exe", L"processhacker.exe", L"systeminformer.exe",
        L"cheatengine-x86_64.exe", L"cheatengine-x86_64-sse4-avx2.exe",
        L"scylla_x64.exe", L"ksdumperclient.exe", L"dnspy.exe"
    };

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool hit = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring exe = pe.szExeFile;
            for (auto& ch : exe) ch = static_cast<wchar_t>(towlower(ch));
            for (const wchar_t* bad : kBlockedTools) {
                if (exe == bad) {
                    char narrow[128]{};
                    WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, narrow, sizeof(narrow), nullptr, nullptr);
                    outTool = narrow;
                    hit = true;
                    break;
                }
            }
            if (hit) break;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return hit;
}

inline bool DetectDebuggerOrTamper(std::string& outReason) {
    if (IsDebuggerPresent()) {
        outReason = "peb_debugger";
        return true;
    }

    BOOL remoteDbg = FALSE;
    if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remoteDbg) && remoteDbg) {
        outReason = "remote_debugger";
        return true;
    }

    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (hNt) {
        auto fn = reinterpret_cast<NtQueryInformationProcessFn>(GetProcAddress(hNt, "NtQueryInformationProcess"));
        if (fn) {
            DWORD_PTR debugPort = 0;
            if (fn(GetCurrentProcess(), 7 /* ProcessDebugPort */, &debugPort, sizeof(debugPort), nullptr) == 0 && debugPort != 0) {
                outReason = "debug_port";
                return true;
            }
            HANDLE debugObj = nullptr;
            if (fn(GetCurrentProcess(), 30 /* ProcessDebugObjectHandle */, &debugObj, sizeof(debugObj), nullptr) == 0 && debugObj != nullptr) {
                outReason = "debug_object";
                return true;
            }
            ULONG debugFlags = 1;
            if (fn(GetCurrentProcess(), 31 /* ProcessDebugFlags */, &debugFlags, sizeof(debugFlags), nullptr) == 0 && debugFlags == 0) {
                outReason = "debug_flags";
                return true;
            }
        }
    }

    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(GetCurrentThread(), &ctx)) {
        if (ctx.Dr0 != 0 || ctx.Dr1 != 0 || ctx.Dr2 != 0 || ctx.Dr3 != 0) {
            outReason = "hw_breakpoint";
            return true;
        }
    }

    if (!VerifyTextSectionIntegrity()) {
        outReason = "text_integrity_mismatch";
        return true;
    }

    std::string tool;
    if (DetectAnalysisTools(tool)) {
        outReason = "analysis_tool:" + tool;
        return true;
    }

    return false;
}

// ---------------------------------------------------------------------------
// Loader <-> Client Ticket Serialization
// ---------------------------------------------------------------------------
struct SignedLaunchTicket {
    std::string ticketId;
    std::string sessionId;
    std::string token;
    std::string hwid;
    std::string nonce;
    int64_t issuedAt = 0;
    int64_t expiresAt = 0;
    std::string sig;
    std::string apiBase;
    std::string plan = "standard";
    std::string planSig;
};

inline bool IsVipPlanString(const std::string& raw) {
    std::string low;
    low.reserve(raw.size());
    for (unsigned char ch : raw) {
        low.push_back(static_cast<char>(std::tolower(ch)));
    }
    return low == "vip" || low.find("vip") != std::string::npos;
}

inline bool VerifyLaunchTicketSignature(const SignedLaunchTicket& t) {
    if (t.ticketId.empty() || t.sessionId.empty() || t.hwid.empty() ||
        t.nonce.empty() || t.sig.size() != 128 || t.issuedAt <= 0 || t.expiresAt <= t.issuedAt) {
        return false;
    }
    const std::string canonical =
        "TICKET|" + t.ticketId + "|" + t.sessionId + "|" + t.hwid + "|" +
        t.nonce + "|" + std::to_string(t.issuedAt) + "|" + std::to_string(t.expiresAt);
    return VerifyServerSignatureP256(canonical, t.sig);
}

inline bool VerifyLaunchTicketPlan(const SignedLaunchTicket& t) {
    if ((t.plan != "standard" && t.plan != "vip") || t.planSig.size() != 128) {
        return false;
    }
    if (t.ticketId.empty() || t.sessionId.empty() || t.hwid.empty() ||
        t.nonce.empty() || t.issuedAt <= 0 || t.expiresAt <= t.issuedAt) {
        return false;
    }
    const std::string canonical =
        "PLAN|" + t.ticketId + "|" + t.sessionId + "|" + t.hwid + "|" +
        t.nonce + "|" + t.plan + "|" + std::to_string(t.issuedAt) + "|" + std::to_string(t.expiresAt);
    return VerifyServerSignatureP256(canonical, t.planSig);
}

inline bool VerifyHeartbeatPlan(const std::string& nonce,
                                const std::string& serverTime,
                                const std::string& sessionId,
                                const std::string& hwid,
                                const std::string& plan,
                                const std::string& planSig) {
    if ((plan != "standard" && plan != "vip") || planSig.size() != 128) {
        return false;
    }
    const std::string canonical =
        "HBPLAN|" + nonce + "|" + serverTime + "|" + sessionId + "|" + hwid + "|" + plan;
    return VerifyServerSignatureP256(canonical, planSig);
}

inline std::string SerializeLaunchTicket(const SignedLaunchTicket& t) {
    const std::string normPlan = (t.plan == "vip") ? "vip" : "standard";
    return t.ticketId + "\n" + t.sessionId + "\n" + t.token + "\n" + t.hwid + "\n" +
           t.nonce + "\n" + std::to_string(t.issuedAt) + "\n" + std::to_string(t.expiresAt) + "\n" +
           t.sig + "\n" + t.apiBase + "\n" + normPlan + "\n" + t.planSig + "\n";
}

inline bool DeserializeLaunchTicket(const std::string& raw, SignedLaunchTicket& out) {
    out = SignedLaunchTicket{};
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t nl = raw.find('\n', start);
        if (nl == std::string::npos) break;
        lines.push_back(raw.substr(start, nl - start));
        start = nl + 1;
    }
    if (lines.size() < 9) return false;
    out.ticketId  = lines[0];
    out.sessionId = lines[1];
    out.token     = lines[2];
    out.hwid      = lines[3];
    out.nonce     = lines[4];
    try {
        out.issuedAt  = std::stoll(lines[5]);
        out.expiresAt = std::stoll(lines[6]);
    } catch (...) {
        return false;
    }
    out.sig     = lines[7];
    out.apiBase = lines[8];
    if (lines.size() >= 11) {
        out.plan    = (lines[9] == "vip") ? "vip" : "standard";
        out.planSig = lines[10];
    } else {
        out.plan = "standard";
        out.planSig.clear();
    }
    return true;
}

} // namespace aegis_sec
