// Force-included into every source under tests/ (see the end of CMakeLists.txt).
// Release defines NDEBUG, which turns assert() into nothing: a test that checks
// with assert() would then pass without checking anything.
#pragma once
#undef NDEBUG
