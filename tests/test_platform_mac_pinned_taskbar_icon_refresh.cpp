#include "platform/system.h"

#include <cstdio>

int main() {
    const auto defaultCount = Platform::RefreshPinnedTaskbarIcons();
    const auto upgradeCount = Platform::RefreshPinnedTaskbarIcons(true);
    std::printf("default=%u explicit_true=%u\n", defaultCount, upgradeCount);
    return defaultCount == 0 && upgradeCount == 0 ? 0 : 1;
}
