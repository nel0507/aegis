// projects/AegisPlatform/loader/src/hwid.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "aegis_security.hpp"
#include "hwid.h"

#include <fstream>
#include <vector>

namespace aegis {

std::string ComputeSha256Hex(const uint8_t* data, size_t size) {
    return aegis_sec::ComputeSha256Hex(data, size);
}

std::string ComputeFileSha256Hex(const std::wstring& filePath) {
    std::ifstream f(filePath, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamsize sz = f.tellg();
    if (sz <= 0) return {};
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return {};
    return ComputeSha256Hex(buf.data(), buf.size());
}

std::string ComputeHardwareId() {
    return aegis_sec::ComputeHardwareId();
}

} // namespace aegis
