#pragma once

#include "../util/window_averager.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace T76::DRPD::PHY {
    // Store 10 µV or 10 µA ticks so replacing samples never leaves a rounding residue.
    template<std::size_t N>
    class VBusAverager : private Util::WindowAverager<int32_t, N> {
        static constexpr int32_t ticksPerUnit = 100'000;
        static constexpr int32_t ticksPerCenti = ticksPerUnit / 100;
        // Allow ample calibration headroom beyond the ADC's ~61 V full scale.
        static constexpr float limit = 100.0f;
        static_assert(N > 0 && N <= std::numeric_limits<int32_t>::max() /
            (static_cast<int32_t>(limit) * ticksPerUnit + ticksPerCenti / 2));

    public:
        void addSample(float sample) {
            if (std::isnan(sample)) {
                return;
            }
            const float bounded = std::clamp(sample, -limit, limit);
            Util::WindowAverager<int32_t, N>::addSample(
                static_cast<int32_t>(std::round(bounded * ticksPerUnit)));
        }

        // Round the full window directly to 10 mV or 10 mA, ties away from zero.
        float average() const {
            if (this->_count == 0) {
                return 0.0f;
            }
            const int32_t divisor = static_cast<int32_t>(this->_count) * ticksPerCenti;
            const int32_t bias = this->_sum < 0 ? -divisor / 2 : divisor / 2;
            return ((this->_sum + bias) / divisor) / 100.0f;
        }
    };
}
