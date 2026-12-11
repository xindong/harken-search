// Supplies the bundled miniz for targets that link code calling it but do not
// compile another source that includes its amalgamated header.
#if defined(_WIN32)
#include <direct.h>  // _wmkdir, which the amalgamation uses without including it
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "../thirdparty/rlottie/src/lottie/zip/miniz.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
