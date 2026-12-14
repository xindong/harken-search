#pragma once

#include "reaper_plugin.h"

namespace harken::reaper {

void RegisterClipPackageDrop(HINSTANCE instance, reaper_plugin_info_t* host);
void UnregisterClipPackageDrop();

}
