// projects/AegisPlatform/loader/src/hwid.h
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aegis {

// Computes a deterministic 64-char hex SHA-256 hardware fingerprint from
// Windows MachineGuid + system volume serial + CPUID signature.
std::string ComputeHardwareId();

// Computes lowercase hex SHA-256 digest of an arbitrary byte buffer via CNG.
std::string ComputeSha256Hex(const uint8_t* data, size_t size);

// Computes lowercase hex SHA-256 digest of a file on disk.
std::string ComputeFileSha256Hex(const std::wstring& filePath);

} // namespace aegis
