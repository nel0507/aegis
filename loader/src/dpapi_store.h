// projects/AegisPlatform/loader/src/dpapi_store.h
#pragma once

#include <string>

namespace aegis {

// Stores the remembered license key encrypted with Windows DPAPI in HKCU.
bool SaveRememberedKey(const std::string& licenseKey);

// Decrypts and loads the remembered license key from HKCU. Returns false if none saved.
bool LoadRememberedKey(std::string& outKey);

// Deletes any remembered license key from HKCU.
void ClearRememberedKey();

} // namespace aegis
