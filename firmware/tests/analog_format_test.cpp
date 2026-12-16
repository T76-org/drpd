#include "../lib/app/analog_format.hpp"

#include <cstdio>

int main() {
    int failures = 0;
    for (int code = -600; code <= 6000; ++code) {
        const int magnitude = code < 0 ? -code : code;
        char expected[16];
        std::snprintf(expected, sizeof(expected), "%s%d.%02d",
                      code < 0 ? "-" : "", magnitude / 100, magnitude % 100);
        const auto actual = T76::DRPD::formatAnalogValue(code / 100.0f);
        if (actual == expected) {
            continue;
        }
        ++failures;
        if (failures <= 5) {
            std::fprintf(stderr, "Expected %s, got %s\n", expected, actual.c_str());
        }
    }
    if (failures) {
        std::fprintf(stderr, "%d incorrect SCPI readings\n", failures);
        return 1;
    }
    return 0;
}
