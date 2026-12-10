// projects/AegisPlatform/loader/src/dpapi_store.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dpapi.h>

#include "dpapi_store.h"

#include <vector>

#pragma comment(lib, "crypt32.lib")

namespace aegis {

namespace {
constexpr wchar_t kRegSubKey[] = L"Software\\AegisLoader";
constexpr char kEntropy[] = "AegisLoader-DPAPI-v1";

std::wstring GetScopedValueName() {
    wchar_t exePath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    uint32_t h = 2166136261u;
    for (DWORD i = 0; i < len; ++i) {
        wchar_t c = towlower(exePath[i]);
        h ^= static_cast<uint32_t>(c);
        h *= 16777619u;
    }
    wchar_t buf[40] = {};
    swprintf_s(buf, L"RememberedKey_%08X", h);
    return buf;
}
} // namespace

bool SaveRememberedKey(const std::string& licenseKey) {
    if (licenseKey.empty()) {
        ClearRememberedKey();
        return true;
    }

    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(licenseKey.data()));
    inBlob.cbData = static_cast<DWORD>(licenseKey.size());

    DATA_BLOB entropy{};
    entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy));
    entropy.cbData = static_cast<DWORD>(sizeof(kEntropy) - 1);

    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"AegisLoaderKey", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return false;
    }

    HKEY hKey = nullptr;
    bool ok = false;
    std::wstring valName = GetScopedValueName();
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegSubKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        ok = (RegSetValueExW(hKey, valName.c_str(), 0, REG_BINARY, outBlob.pbData, outBlob.cbData) == ERROR_SUCCESS);
        RegCloseKey(hKey);
    }

    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return ok;
}

bool LoadRememberedKey(std::string& outKey) {
    outKey.clear();
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    std::wstring valName = GetScopedValueName();
    DWORD type = 0;
    DWORD cbData = 0;
    if (RegQueryValueExW(hKey, valName.c_str(), nullptr, &type, nullptr, &cbData) != ERROR_SUCCESS ||
        type != REG_BINARY || cbData == 0 || cbData > 4096) {
        RegCloseKey(hKey);
        return false;
    }

    std::vector<BYTE> enc(cbData);
    if (RegQueryValueExW(hKey, valName.c_str(), nullptr, nullptr, enc.data(), &cbData) != ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return false;
    }
    RegCloseKey(hKey);

    DATA_BLOB inBlob{ cbData, enc.data() };
    DATA_BLOB entropy{ static_cast<DWORD>(sizeof(kEntropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy)) };
    DATA_BLOB outBlob{};

    if (!CryptUnprotectData(&inBlob, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return false;
    }

    outKey.assign(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return !outKey.empty();
}

void ClearRememberedKey() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSubKey, 0, KEY_WRITE, &hKey) == ERROR_SUCCESS) {
        std::wstring valName = GetScopedValueName();
        RegDeleteValueW(hKey, valName.c_str());
        RegDeleteValueW(hKey, L"RememberedLicense");
        RegCloseKey(hKey);
    }
}

} // namespace aegis
