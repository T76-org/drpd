/**
 * @file vbus_manager.hpp
 * @copyright Copyright (c) 2025 MTA, Inc.
 * 
 * The VBusManager class manages the pass-through line for the
 * USB VBUS voltage, allowing it to be enabled or disabled.
 * 
 * The class also monitors the VBUS voltage and current
 * to detect overvoltage and overcurrent conditions, entering
 * a fault state if such conditions are detected.
 * 
 * When the class enters a fault state, it disables the VBUS line
 * and refuses to re-enable it until reset.
 * 
 * Internally, the concept of “enabled” refers to whether the
 * VBUS pass-through line is allowed to be active, while the
 * actual state of the VBUS line is represented by the VBusState
 * enumeration.
 *
 * Concurrency: the OVP/OCP watchdog runs in a timer interrupt (default
 * alarm pool, core 0), while enabled() may be called from FreeRTOS tasks on
 * core 0 or from core 1. The fault check and the VBUS_EN pin writes are
 * therefore done under one spin lock, so a fault can never be overridden by
 * a concurrent enable. The watchdog only switches the pins off and latches
 * the fault; it never calls the change callback. Change notifications are
 * collected in an atomic flag and delivered by processPendingNotifications(),
 * which the app calls from a core-0 task, so callbacks may use the heap and
 * FreeRTOS APIs.
 */

#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <hardware/sync.h>
#include <pico/time.h>

#include <t76/safety.hpp>

#include "analog_monitor.hpp"
#include "../util/persistent_config.hpp"


namespace T76::DRPD::PHY {

    /**
     * @brief The state of the VBUS pass-through line
     * 
     */
    enum class VBusState : uint32_t {
        Disabled = 0,
        Enabled,
        OverCurrent,
        OverVoltage,
    };

    /** @brief A captured protection trip that still needs to be published. */
    struct VBusProtectionTrip {
        VBusState state;       ///< The protection condition that switched VBUS off.
        uint64_t timestampUs; ///< Device monotonic timestamp at the trip.
    };

    /**
     * @brief VBUS pass-through manager
     * 
     * This class provides an interface to enable or disable the
     * VBUS pass-through line. In the event of failure, it
     * disables the VBUS line to ensure safety.
     * 
     * It also monitors the VBUS voltage and current to detect
     * overvoltage and overcurrent conditions.
     * 
     * When it detects a fault condition, it enters a fault state
     * and refuses to re-enable the VBUS line until reset.
     */
    class VBusManager : T76::Core::Safety::SafeableComponent {
    public:
        VBusManager(AnalogMonitor &analogMonitor) : _analogMonitor(analogMonitor) {}

        /**
         * @brief Initialize the VBusManager on core 1
         * 
         */
        void initCore1();

        /**
         * @brief Set both VBUS pass-through enable outputs to the same state
         * 
         * @param en True to enable the VBUS pass-through, false to disable
         */
        void enabled(bool en);

        /**
         * @brief Set the VBUS pass-through enable outputs independently.
         *
         * The main VBUS enable controls the DUT-side pass-through path. The
         * USDS VBUS enable controls the USDS-side path. If the manager is in a
         * fault state, requests that would enable either output are ignored.
         *
         * @param mainEnabled True to drive VBUS_EN high.
         * @param usdsEnabled True to drive VBUS_EN_USDS high.
         */
        void enabled(bool mainEnabled, bool usdsEnabled);

        /**
         * @brief Get the VBUS pass-through state
         * 
         * @return True if VBUS pass-through is enabled, false otherwise
         */
        bool enabled();

        /**
         * @brief Get the current VBUS state
         * 
         * @return VBusState 
         */
        VBusState state();

        uint64_t lastOvpEventTimestampUs() const;
        uint64_t lastOcpEventTimestampUs() const;

        /**
         * @brief Reset the VBusManager from a fault state
         * 
         * Atomically clears the fault and reapplies the requested output state.
         * Publishes any pending trip after releasing the lock. Call from a
         * core-0 task.
         */
        void reset();

        /**
         * @brief Get the overvoltage protection threshold
         * 
         * @return float 
         */
        float ovpThreshold() const;

        /**
         * @brief Set the overvoltage protection threshold
         * 
         * @param threshold 
         */
        void ovpThreshold(float threshold);

        /**
         * @brief Get the overcurrent protection threshold
         * 
         * @return float 
         */
        float ocpThreshold() const;

        /**
         * @brief Set the overcurrent protection threshold
         * 
         * @param threshold 
         */
        void ocpThreshold(float threshold);

        /**
         * @brief Set the callback function to be called when state or settings change
         * 
         * @param callback Core-0 task callback receiving an unpublished trip, if any.
         */
        void managerChangedCallback(std::function<void(std::optional<VBusProtectionTrip>)> callback);

        /**
         * @brief Deliver a pending change notification to the callback.
         *
         * State and settings changes only set a flag; this method calls the
         * change callback once if the flag is set. It must be called
         * regularly from a FreeRTOS task on core 0 (the app loop), never from
         * an interrupt or from core 1.
         */
        void processPendingNotifications();

        /**
         * @brief Return whether either VBUS switch output is currently driven on.
         *
         * Reads the output latches of VBUS_EN and VBUS_EN_USDS. Safe to call
         * from any context, including with interrupts disabled.
         *
         * @return true if VBUS_EN or VBUS_EN_USDS is high.
         */
        bool outputsActive() const;

        /**
         * @brief Apply the persisted VBUS protection settings owned by this manager.
         *
         * @param config Persisted VBUS settings to apply.
         */
        void applyPersistentConfig(const T76::DRPD::VBusPersistentConfig &config);

        /**
         * @brief Export the VBUS settings that should be persisted in flash.
         *
         * @return T76::DRPD::VBusPersistentConfig Current persisted VBUS slice.
         */
        T76::DRPD::VBusPersistentConfig exportPersistentConfig() const;
        
    protected:
        AnalogMonitor &_analogMonitor; ///< Reference to the AnalogMonitor instance for voltage/current readings

        bool _fault = false; ///< Current fault state. The component will refuse to enable VBUS if true.
        bool _enabled = false; ///< Requested VBUS_EN state
        bool _usdsEnabled = false; ///< Requested VBUS_EN_USDS state
        VBusState _state = VBusState::Disabled; ///< Current VBUS state

        float _ovpThreshold = 48.0f;  ///< Overvoltage protection threshold in volts
        float _ocpThreshold = 5.0f;  ///< Overcurrent protection threshold in amps
        uint64_t _lastOvpEventTimestampUs = 0; ///< Latched timestamp of the most recent OVP event.
        uint64_t _lastOcpEventTimestampUs = 0; ///< Latched timestamp of the most recent OCP event.

        std::function<void(std::optional<VBusProtectionTrip>)> _managerChangedCallback;
        std::optional<VBusProtectionTrip> _pendingTrip; ///< Trip awaiting publication, guarded by _lock.
        /// Set on any change; cleared by processPendingNotifications().
        std::atomic<bool> _notificationPending{false};
        /// Guards the fault latch and the VBUS_EN pin writes across both cores and the
        /// watchdog IRQ.
        spin_lock_t *_lock = spin_lock_instance(next_striped_spin_lock_num());

        repeating_timer_t _timer; ///< Repeating timer for monitoring VBUS status

        /** 
         * @brief Timer callback for monitoring VBUS status
         * 
         * This static method is called by the repeating timer to
         * check the VBUS status and update the internal state accordingly.
         * 
         * @param rt Pointer to the repeating timer
         * @return true to continue the timer, false to stop it
         */
        static bool _timerCallback(repeating_timer_t *rt);

        /**
         * @brief Apply the requested output state while holding _lock.
         *
         * @param mainEnabled Requested main output level.
         * @param usdsEnabled Requested USDS output level.
         */
        void _applyEnabledLocked(bool mainEnabled, bool usdsEnabled);

        // Safety component interface implementations

        virtual bool activate() override;
        virtual void makeSafe() override;
        virtual const char *getComponentName() const override { return "VBusManager"; }
    };
    
} // namespace T76::DRPD::PHY
