// keyauth_example.cpp — smoke test for keyauth.hpp
// build:
//   cl /std:c++17 /EHsc keyauth_example.cpp winhttp.lib advapi32.lib bcrypt.lib
// run:
//   keyauth_example.exe https://your-domain.vercel.app XXXXX-XXXXX-XXXXX-XXXXX

#include "keyauth.hpp"
#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: %s <base-url> <license-key>\n", argv[0]);
        return 1;
    }
    std::string base = argv[1];
    std::string key  = argv[2];

    obelisk::Client c(base);
    std::printf("HWID: %s\n", c.hwid_value().c_str());

    auto v = c.verify(key);
    if (!v.ok) {
        std::printf("verify FAILED: code=%s reason=%s\n", v.code.c_str(), v.reason.c_str());
        return 2;
    }
    std::printf("verify OK: tier=%s expires=%lld token=%s...\n",
                v.tier.c_str(), v.expires_at, v.token.substr(0, 10).c_str());

    c.start_heartbeat(v.token, std::chrono::seconds(60));

    auto lr = c.latest("client");
    if (lr.url.empty()) {
        std::printf("no client payload published\n");
    } else {
        std::printf("latest client: v%s size=%lld sha=%s\n",
                    lr.version.c_str(), lr.size, lr.sha256.c_str());
        bool dl = c.download_verified(lr, L"client_runtime.exe",
            [](uint64_t p, uint64_t t) {
                if (t) std::printf("\r  dl %llu / %llu", (unsigned long long)p, (unsigned long long)t);
                return true;
            });
        std::printf(dl ? "\ndownload+sha256 OK\n" : "\ndownload FAILED (hash or net)\n");
    }

    std::printf("heartbeating... press Enter to stop\n");
    std::getchar();
    c.stop_heartbeat();
    return 0;
}
