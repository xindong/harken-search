#include "platform/shim_settings.h"

#include <type_traits>

using MessageBox = int (*)(void*, const wchar_t*, const wchar_t*, unsigned int);
static_assert(std::is_same_v<decltype(&Platform::ShowMessageBox), MessageBox>);

static_assert(MB_OK == 0x00000000);
static_assert(MB_OKCANCEL == 0x00000001);
static_assert(MB_YESNO == 0x00000004);
static_assert(MB_ICONERROR == 0x00000010);
static_assert(MB_ICONQUESTION == 0x00000020);
static_assert(MB_ICONWARNING == 0x00000030);
static_assert(MB_ICONINFORMATION == 0x00000040);

using PackagePolicy = aris::bootstrap::HarkenSearchPackagePolicyResult (*)(
    const aris::bootstrap::VerifiedPackagePlanBinding&);
static_assert(std::is_same_v<decltype(&aris::bootstrap::EvaluateHarkenSearchPackagePolicy), PackagePolicy>);

int main() {
    return 0;
}
