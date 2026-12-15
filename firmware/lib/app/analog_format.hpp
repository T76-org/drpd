#pragma once

#include <cstdio>
#include <string>

namespace T76::DRPD {
    /// Format analog measurements and calibration entries for SCPI responses.
    inline std::string formatAnalogValue(float value) {
        char buffer[20];
        int written = std::snprintf(
            buffer, sizeof(buffer), "%.2f", static_cast<double>(value));
        if (written < 0) {
            return "0.00";
        }
        if (written >= static_cast<int>(sizeof(buffer))) {
            return std::string(buffer, sizeof(buffer) - 1);
        }
        return std::string(buffer);
    }
}
