#include "platform/shim_settings.h"
#include "platform/shim_ui.h"

int main() {
    constexpr auto title = harken::platform::MakeUiFontSpec(
        harken::platform::UiFontRole::Title);
    static_assert(title.pixels == 18);
    static_assert(title.weight == harken::platform::UiFontWeight::Semibold);
    static_assert(MB_OK == 0x00000000);
    return 0;
}
