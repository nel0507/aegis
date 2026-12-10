// loader/tests/version_tests.cpp — the self-update comparator.
//
// `invalidver` from /api/init means "the client and the published loader
// release disagree", with no direction attached. The loader now refuses to
// move backwards, which makes this ordering the thing standing between a fresh
// build and its own downgrade.
#include "../loader_state.hpp"

#include <cstdio>
#include <string>

namespace {

int g_failed = 0;

void Check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++g_failed;
  }
}

} // namespace

int main() {
  using solis::VersionLess;

  Check(VersionLess("1.0.0", "1.1.0"), "1.0.0 < 1.1.0");
  Check(!VersionLess("1.1.0", "1.0.0"), "1.1.0 is not < 1.0.0");
  Check(!VersionLess("1.1.0", "1.1.0"), "equal is not less");
  Check(VersionLess("1.9.7", "1.10.2"), "numeric, not lexicographic: 9 < 10");
  Check(VersionLess("1.1", "1.1.1"), "missing segment counts as zero");
  Check(!VersionLess("1.1.0", "1.1"), "trailing zero is equal");
  Check(VersionLess("0.9.9", "1.0.0"), "major bump");
  Check(!VersionLess("", "1.0.0"), "empty is unparseable, compares equal");
  Check(!VersionLess("latest", "1.0.0"), "non-numeric is unparseable");
  Check(VersionLess("2.0.0", "10.0.0"), "two-digit major");

  if (g_failed == 0)
    std::printf("version checks: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
