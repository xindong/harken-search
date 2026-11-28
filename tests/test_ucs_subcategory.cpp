#include "UcsSubcategory.h"

#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
static int checks = 0;

static void check(bool condition, const char* description) {
    ++checks;
    if (condition) std::printf("PASS: %s\n", description);
    else { std::printf("FAIL: %s\n", description); ++failures; }
}

int main() {
    check(UcsSubcategory::NormalizeValue("  forest \t") == "FOREST",
          "normalization trims whitespace and folds ASCII case");
    check(UcsSubcategory::NormalizeValue("森林") == "森林",
          "normalization preserves non-ASCII text");

    const auto tokens = UcsSubcategory::SplitValues(" forest,FOREST, , metal,,");
    check(tokens.size() == 2 && tokens[0] == "FOREST" && tokens[1] == "METAL",
          "comma values are normalized, empty segments dropped, and duplicates removed");

    const auto rawTokens = UcsSubcategory::SplitRawValues(" Forest,FOREST, Metal,,");
    check(rawTokens.size() == 2 && rawTokens[0] == "Forest" && rawTokens[1] == "Metal",
          "display tokens keep the first raw spelling while folding duplicates");

    check(UcsSubcategory::BuildPrefixGlobPattern(" fo*?[] ") == "FO[*][?][[][]]*",
          "GLOB prefix escapes wildcard metacharacters");
    return failures == 0 ? 0 : 1;
}
