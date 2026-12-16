#include "../lib/phy/vbus_averager.hpp"

#include <cstdio>

using Averager = T76::DRPD::PHY::VBusAverager<32>;

static bool checkDrift(int scale) {
    Averager window;
    uint32_t state = 1;
    // Repeatable noise around a binary exponent boundary stresses float running sums.
    for (int i = 0; i < 20'000'000; ++i) {
        state = state * 1664525u + 1013904223u;
        const int noise = static_cast<int>(state >> 30);
        window.addSample(scale * (401 + (noise == 3) - (noise == 0)) / 100.0f);
    }
    for (int i = 0; i < 32; ++i) {
        window.addSample(0.0f);
    }
    if (window.average() != 0.0f) {
        std::fprintf(stderr, "Residual after flushing %.2f: %f\n",
                     scale * 4.01, window.average());
        return false;
    }
    return true;
}

static bool checkRounding() {
    Averager window;
    if (window.average() != 0.0f) {
        return false;
    }
    // One tick below the rounding boundary, then exactly halfway.
    window.addSample(1.00499f);
    if (window.average() != 1.00f) {
        return false;
    }
    window.addSample(1.00501f);
    if (window.average() != 1.01f) {
        return false;
    }
    for (int i = 0; i < 32; ++i) {
        window.addSample(-1.005f);
    }
    return window.average() == -1.01f;
}

int main() {
    const bool current = checkDrift(1);
    const bool voltage = checkDrift(4);
    return current && voltage && checkRounding() ? 0 : 1;
}
