/**
 * @file app_scpi_analog_monitor.cpp
 * @copyright Copyright (c) 2025 MTA, Inc.
 * 
 */

#include "app.hpp"
#include "analog_format.hpp"

using namespace T76::DRPD;

void App::_measureAllAnalogValues(const std::vector<T76::SCPI::ParameterValue> &) {
    PHY::AnalogMonitorReadings readings = _analogMonitor.allReadings();
    uint64_t accumulationElapsedTimeUs = 0;

    if (readings.accumulationStartTimestampUs != 0 &&
        readings.lastAccumulationTimestampUs >= readings.accumulationStartTimestampUs) {
        accumulationElapsedTimeUs =
            readings.lastAccumulationTimestampUs - readings.accumulationStartTimestampUs;
    }

    std::string response = 
        std::to_string(readings.captureTimestampUs) + "," +
        formatAnalogValue(_analogMonitor.vBusVoltage()) + "," +
        formatAnalogValue(_analogMonitor.vBusCurrent()) + "," +
        formatAnalogValue(readings.dutCC1Voltage) + "," +
        formatAnalogValue(readings.dutCC2Voltage) + "," +
        formatAnalogValue(readings.usdsCC1Voltage) + "," +
        formatAnalogValue(readings.usdsCC2Voltage) + "," +
        formatAnalogValue(readings.adcVRefVoltage) + "," +
        formatAnalogValue(readings.groundRefVoltage) + "," +
        formatAnalogValue(readings.currentRefVoltage) + "," +
        std::to_string(accumulationElapsedTimeUs) + "," +
        std::to_string(readings.accumulatedChargeMah) + "," +
        std::to_string(readings.accumulatedEnergyMwh);

    _sendTransportTextResponse(response);
}

void App::_measureVBusVoltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.vBusVoltage()));
}

void App::_measureVBusCurrent(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.vBusCurrent()));
}

void App::_measureRawVBusCurrent(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.rawVBusCurrent()));
}

void App::_measureDUTCC1Voltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.dutCC1Voltage()));
}

void App::_measureDUTCC2Voltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.dutCC2Voltage()));
}

void App::_measureUSDSCC1Voltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.usdsCC1Voltage()));
}

void App::_measureUSDSCC2Voltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.usdsCC2Voltage()));
}

void App::_measureADCRefVoltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.adcVRefVoltage()));
}

void App::_measureCurrentRefVoltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.currentRefVoltage()));
}

void App::_measureGroundRefVoltage(const std::vector<T76::SCPI::ParameterValue> &) {
    _sendTransportTextResponse(formatAnalogValue(_analogMonitor.groundRefVoltage()));
}

void App::_measureAccumulatedValues(const std::vector<T76::SCPI::ParameterValue> &) {
    std::string response =
        std::to_string(_analogMonitor.accumulationElapsedTimeUs()) + "," +
        std::to_string(_analogMonitor.accumulatedChargeMah()) + "," +
        std::to_string(_analogMonitor.accumulatedEnergyMwh());

    _sendTransportTextResponse(response);
}

void App::_resetAccumulatedValues(const std::vector<T76::SCPI::ParameterValue> &) {
    _analogMonitor.resetAccumulatedMeasurements();
}
