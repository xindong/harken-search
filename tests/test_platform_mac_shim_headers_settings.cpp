#include "platform/shim_settings.h"

bool HarkenShimSettingsHeaderCompiles() {
    static_assert(MB_OK == 0x00000000);
    return true;
}
