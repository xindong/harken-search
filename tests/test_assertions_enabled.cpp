// Fails when assert() is compiled out of the test programs, as Release does by default.
#include <cassert>
#include <cstdio>

int main() {
    bool evaluated = false;
    assert((evaluated = true));
    if (!evaluated) {
        std::puts("FAIL: assert() is disabled, tests that rely on it check nothing");
        return 1;
    }
    std::puts("PASS: assert() is active in test sources");
    return 0;
}
