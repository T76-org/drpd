/**
 * @file vbus_manager.cpp
 * @copyright Copyright (c) 2025 MTA, Inc.
 * 
 */

#include "vbus_manager.hpp"
#include <cmath>


using namespace T76::DRPD::PHY;


void VBusManager::initCore1() {
    // Set up a recurring timer on core 1 to monitor VBUS status

    add_repeating_timer_us(
        -1000000 / PHY_VBUS_MANAGER_VBUS_WATCHDOG_FREQUENCY_HZ,
        VBusManager::_timerCallback, 
        this, 
        &_timer);
}

bool VBusManager::activate() {
    gpio_set_function(PHY_VBUS_MANAGER_VBUS_EN_PIN, GPIO_FUNC_SIO);
    gpio_init(PHY_VBUS_MANAGER_VBUS_EN_PIN);
    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_PIN, false);
    gpio_set_dir(PHY_VBUS_MANAGER_VBUS_EN_PIN, GPIO_OUT);

    gpio_set_function(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, GPIO_FUNC_SIO);
    gpio_init(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN);
    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, false);
    gpio_set_dir(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, GPIO_OUT);

    enabled(false);

    return true;
}

void VBusManager::makeSafe() {
    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_PIN, false);
    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, false);
}

bool VBusManager::outputsActive() const {
    return gpio_get_out_level(PHY_VBUS_MANAGER_VBUS_EN_PIN) ||
           gpio_get_out_level(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN);
}

void VBusManager::processPendingNotifications() {
    if (_notificationPending.exchange(false, std::memory_order_acq_rel) &&
        _managerChangedCallback) {
        const uint32_t lockState = spin_lock_blocking(_lock);
        const auto trip = std::exchange(_pendingTrip, std::nullopt);
        spin_unlock(_lock, lockState);
        _managerChangedCallback(trip);
    }
}

bool VBusManager::enabled() {
    return gpio_get(PHY_VBUS_MANAGER_VBUS_EN_PIN);
}

void VBusManager::enabled(bool value) {
    enabled(value, value);
}

void VBusManager::enabled(bool mainEnabled, bool usdsEnabled) {
    // Check the fault latch and drive the pins atomically with respect to the
    // watchdog IRQ and the other core, so a fault cannot be overridden.
    const uint32_t lockState = spin_lock_blocking(_lock);

    _applyEnabledLocked(mainEnabled, usdsEnabled);
    spin_unlock(_lock, lockState);

    _notificationPending.store(true, std::memory_order_release);
}

void VBusManager::_applyEnabledLocked(bool mainEnabled, bool usdsEnabled) {
    if (_fault && (mainEnabled || usdsEnabled)) {
        return;
    }

    _enabled = mainEnabled;
    _usdsEnabled = usdsEnabled;
    if (!_fault) {
        _state = (mainEnabled || usdsEnabled) ? VBusState::Enabled : VBusState::Disabled;
    }

    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_PIN, mainEnabled);
    gpio_put(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, usdsEnabled);
}

VBusState VBusManager::state() {
    return _state;
}

/**
 * @brief Return the most recently latched OVP event timestamp.
 *
 * The timestamp is captured in microseconds using the device monotonic
 * timebase at the moment the OVP watchdog condition is detected. A value
 * of 0 indicates that no OVP event is currently latched.
 *
 * @return uint64_t Latched OVP event timestamp in microseconds, or 0.
 */
uint64_t VBusManager::lastOvpEventTimestampUs() const {
    return _lastOvpEventTimestampUs;
}

/**
 * @brief Return the most recently latched OCP event timestamp.
 *
 * The timestamp is captured in microseconds using the device monotonic
 * timebase at the moment the OCP watchdog condition is detected. A value
 * of 0 indicates that no OCP event is currently latched.
 *
 * @return uint64_t Latched OCP event timestamp in microseconds, or 0.
 */
uint64_t VBusManager::lastOcpEventTimestampUs() const {
    return _lastOcpEventTimestampUs;
}

/**
 * @brief Clear the current VBUS fault state and any latched event timestamps.
 *
 * Reset removes both the active fault latch and the retained OVP/OCP event
 * timestamps so subsequent SCPI status queries report no stored protection
 * event until a new fault is observed. The previously requested enable state
 * is then re-applied through enabled().
 */
void VBusManager::reset() {
    const uint32_t lockState = spin_lock_blocking(_lock);
    _fault = false;
    _lastOvpEventTimestampUs = 0;
    _lastOcpEventTimestampUs = 0;
    const auto trip = std::exchange(_pendingTrip, std::nullopt);
    _applyEnabledLocked(_enabled, _usdsEnabled);
    spin_unlock(_lock, lockState);

    _notificationPending.store(true, std::memory_order_release);
    if (trip && _managerChangedCallback) {
        _managerChangedCallback(trip);
    }
}

float VBusManager::ovpThreshold() const {
    return _ovpThreshold;
}

void VBusManager::ovpThreshold(float threshold) {
    _ovpThreshold = threshold;
    _notificationPending.store(true, std::memory_order_release);
}

float VBusManager::ocpThreshold() const {
    return _ocpThreshold;
}

void VBusManager::ocpThreshold(float threshold) {
    _ocpThreshold = threshold;
    _notificationPending.store(true, std::memory_order_release);
}

void VBusManager::managerChangedCallback(
    std::function<void(std::optional<VBusProtectionTrip>)> callback
) {
    _managerChangedCallback = std::move(callback);
}

void VBusManager::applyPersistentConfig(const T76::DRPD::VBusPersistentConfig &config) {
    ovpThreshold(config.ovpThresholdVolts);
    ocpThreshold(config.ocpThresholdAmps);
}

T76::DRPD::VBusPersistentConfig VBusManager::exportPersistentConfig() const {
    return T76::DRPD::VBusPersistentConfig{
        .ovpThresholdVolts = _ovpThreshold,
        .ocpThresholdAmps = _ocpThreshold,
    };
}

bool VBusManager::_timerCallback(repeating_timer_t *rt) {
    // Get the VBusManager instance from the timer's user_data
    VBusManager* manager = static_cast<VBusManager*>(rt->user_data);

    // Read the current VBUS voltage and current

    const float voltage = manager->_analogMonitor.vBusVoltage();
    const float current = manager->_analogMonitor.vBusCurrent();

    // Check for overvoltage and overcurrent conditions. This runs in interrupt
    // context: only switch the pins off and latch the fault here. Callbacks
    // (heap, FreeRTOS mutexes) are deferred to processPendingNotifications().

    bool tripped = false;
    const uint32_t lockState = spin_lock_blocking(manager->_lock);

    // Monitor whenever either switch path is requested on, not just the main one.
    if (!manager->_fault && (manager->_enabled || manager->_usdsEnabled)) {
        if (voltage > manager->_ovpThreshold) {
            manager->_lastOvpEventTimestampUs = time_us_64();
            manager->_state = VBusState::OverVoltage;
            manager->_pendingTrip = VBusProtectionTrip{
                VBusState::OverVoltage, manager->_lastOvpEventTimestampUs
            };
            tripped = true;
        } else if (std::abs(current) > manager->_ocpThreshold) {
            manager->_lastOcpEventTimestampUs = time_us_64();
            manager->_state = VBusState::OverCurrent;
            manager->_pendingTrip = VBusProtectionTrip{
                VBusState::OverCurrent, manager->_lastOcpEventTimestampUs
            };
            tripped = true;
        }

        if (tripped) {
            manager->_fault = true;
            gpio_put(PHY_VBUS_MANAGER_VBUS_EN_PIN, false);
            gpio_put(PHY_VBUS_MANAGER_VBUS_EN_USDS_PIN, false);
        }
    }

    spin_unlock(manager->_lock, lockState);

    if (tripped) {
        manager->_notificationPending.store(true, std::memory_order_release);
    }

    // Return true to continue the timer
    return true;
}
