#pragma once

#include "ConsentManager.h"

namespace Platform::MacOS {
aris::legal::ConsentResult ReadConsentDocument(aris::legal::ConsentDocument document,
                                               const std::string& text,
                                               aris::legal::ConsentUiPresentedCallback onPresented);
}
