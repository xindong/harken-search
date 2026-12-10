#include "UcsMetadataCsv.h"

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
    std::vector<std::vector<std::string>> rows;
    std::string error;
    const std::string input = "\xEF\xBB\xBF" "FilePath,user_category,user_subcategory\r\n"
                              "\"D:/Audio/a,1.wav\",\"impact \"\"big\"\"\",\"body\r\nmetal\"\r\n";
    check(UcsMetadataCsv::Parse(input, rows, error), "parses UTF-8 BOM, CRLF, escaped quotes, and embedded newlines");
    check(rows.size() == 2 && rows[1].size() == 3 &&
          rows[1][0] == "D:/Audio/a,1.wav" &&
          rows[1][1] == "impact \"big\"" &&
          rows[1][2] == "body\r\nmetal",
          "preserves CSV cell values exactly");
    check(UcsMetadataCsv::EscapeField("impact, \"big\"") == "\"impact, \"\"big\"\"\"",
          "escapes commas and double quotes on export");

    rows.clear();
    check(!UcsMetadataCsv::Parse("FilePath,user_subcategory\n\"unterminated", rows, error) &&
          error == "unterminated quoted CSV field",
          "rejects an unterminated quoted field");
    return failures == 0 ? 0 : 1;
}
