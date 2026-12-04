/**
 * @file bmc_decoder.cpp
 * @copyright Copyright (c) 2025 MTA, Inc.
 * 
 */

#include "bmc_decoder.hpp"

#include <utility>

#include <FreeRTOS.h>
#include <task.h>

#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/pwm.h>
#include <hardware/sync.h>
#include <stdio.h>

#include "bmc_decoder.pio.h"
#include "4b5b.hpp"


using namespace T76::DRPD::PHY;

// Message buffers are handed to core 0 by pointer. Besides the queued ones,
// one buffer is being read by core 0 and one is being filled by core 1, so the
// ring must be at least two entries larger than the queue. Otherwise core 1
// can reuse a buffer that core 0 is still copying.
static_assert(PHY_BMC_DECODER_MESSAGE_BUFFER_SIZE >= PHY_BMC_DECODER_QUEUE_LENGTH + 2,
              "BMC decoder message buffer ring must exceed the queue length by at least 2");

namespace {
    BMCDecoder *g_bmcDecoderIRQOwner = nullptr;
}


BMCDecoder::BMCDecoder() : 
    _dataDMAChannel(-1),
    _stateMachine(0),
    _enabled(false),
    _circularBuffer(nullptr),
    _messageBuffer(nullptr) {
    queue_init(&_messageQueue, sizeof(BMCDecodedMessage*), PHY_BMC_DECODER_QUEUE_LENGTH);

    // Allocate circular buffers for storing decoded data. We
    // do this at runtime to avoid having to calculate the size
    // of the RAM available to FreeRTOS at compile time.

    _messageBuffer = new BMCDecodedMessage[PHY_BMC_DECODER_MESSAGE_BUFFER_SIZE];

    if (!_messageBuffer) {
        while(true) {
            printf("Failed to allocate message buffer!\n");
            sleep_ms(1000);
        }
    }
    _currentMessage = &_messageBuffer[0];

    _circularBuffer = new uint32_t[PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE];
    if (!_circularBuffer) {
        while(true) {
            printf("Failed to allocate circular buffer!\n");
            sleep_ms(1000);
        }
    }
}

void BMCDecoder::initCore0() {
    xTaskCreate(
        [](void *param) {
            static_cast<BMCDecoder *>(param)->_processingTask();
        },
        "BMCDProc",
        PHY_BMC_DECODER_CORE0_TASK_STACK_SIZE,
        this,
        PHY_BMC_DECODER_CORE0_TASK_PRIORITY,
        nullptr
    );
}

void BMCDecoder::initCore1() {
    // Initialize the PWM channel for CC thresholding

    gpio_set_function(PHY_BMC_DECODER_CC_VREF_PWM_PIN, GPIO_FUNC_PWM);
    
    _pwmInitialized = true;
    _applyCCVrefPwmConfiguration();

    // Initialize the PIO and load the BMC decoder program
    gpio_set_function(PHY_BMC_DECODER_INPUT_PIN, GPIO_FUNC_SIO);
    gpio_init(PHY_BMC_DECODER_INPUT_PIN);
    gpio_set_dir(PHY_BMC_DECODER_INPUT_PIN, GPIO_IN);

    _stateMachine = pio_claim_unused_sm(PHY_BMC_DECODER_PIO, true);
    uint offset = pio_add_program(PHY_BMC_DECODER_PIO, &bmc_decoder_program);

    pio_sm_config c = bmc_decoder_program_get_default_config(offset);

    // Configure the pin for JMP PIN instruction
    sm_config_set_jmp_pin(&c, PHY_BMC_DECODER_INPUT_PIN);    
    sm_config_set_in_pins(&c, PHY_BMC_DECODER_INPUT_PIN);

    // Set the clock divider to scale the system clock to the desired bit rate.
    sm_config_set_clkdiv(&c, SYS_CLK_MHZ * 1'000'000.0f / PHY_BMC_DECODER_PIO_CLOCK_HZ);

    // Initialize the state machine, but don't start it yet

    pio_sm_init(PHY_BMC_DECODER_PIO, _stateMachine, offset, &c);
    pio_sm_set_enabled(PHY_BMC_DECODER_PIO, _stateMachine, false);

    // Load the cycle timeout value into the Y register of the state machine.

    pio_sm_put_blocking(PHY_BMC_DECODER_PIO, _stateMachine, BMCDecodedMessage::TimeoutPulseWidthPIOCycles);
    pio_sm_exec_wait_blocking(PHY_BMC_DECODER_PIO, _stateMachine, pio_encode_pull(false, true));
    pio_sm_exec_wait_blocking(PHY_BMC_DECODER_PIO, _stateMachine, pio_encode_mov(pio_y, pio_osr));

    g_bmcDecoderIRQOwner = this;
    pio_interrupt_clear(PHY_BMC_DECODER_PIO, 1);
    pio_set_irq1_source_enabled(PHY_BMC_DECODER_PIO, pis_interrupt1, true);

    uint irqNum = pio_get_irq_num(PHY_BMC_DECODER_PIO, 1);
    irq_set_exclusive_handler(irqNum, []() {
        if (g_bmcDecoderIRQOwner) {
            g_bmcDecoderIRQOwner->_handleFrameStartIRQ();
        }
    });
    irq_set_enabled(irqNum, true);

    // Set up a circular buffer using chained DMA channels. The PIO program 
    // writes pulse timing information to the data buffer via the data DMA 
    // channel; when the buffer is full, an interrupt triggers the control 
    // DMA channel to reset the data DMA channel to the start of the buffer,
    // allowing for continuous data capture.

    int controlDMAChannel = dma_claim_unused_channel(true);
    _dataDMAChannel = dma_claim_unused_channel(true);

    // The control DMA channel only contains the start address of the data buffer
    // and its size. We set it up to copy that information to the data DMA channel's
    // read address and transfer count registers when triggered.

    _controlDMAData[0] = reinterpret_cast<uint32_t>(_circularBuffer);
    _controlDMAData[1] = PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE;

    dma_channel_config_t controlDMAConfig = dma_channel_get_default_config(controlDMAChannel);

    channel_config_set_transfer_data_size(&controlDMAConfig, DMA_SIZE_32);
    channel_config_set_read_increment(&controlDMAConfig, false);
    channel_config_set_write_increment(&controlDMAConfig, false);
    channel_config_set_ring(&controlDMAConfig, false, 3);
    channel_config_set_chain_to(&controlDMAConfig, _dataDMAChannel);

    dma_channel_configure(
        controlDMAChannel,                                // Channel to configure
        &controlDMAConfig,                                // Configuration
        &dma_hw->ch[_dataDMAChannel].al1_write_addr,      // Destination
        &_controlDMAData,                                 // Source address
        2,                                                // Number of transfers
        false                                             // Don't start yet
    );

    // The data DMA channel is triggered by the PIO program by PUSH instructions
    // whenever new data is available. We chain it to the control DMA channel so that
    // when the buffer is full, it triggers the control DMA to reset it.

    dma_channel_config_t dataDMAConfig = dma_channel_get_default_config(_dataDMAChannel);

    channel_config_set_transfer_data_size(&dataDMAConfig, DMA_SIZE_32);
    channel_config_set_read_increment(&dataDMAConfig, false);
    channel_config_set_write_increment(&dataDMAConfig, true);
    channel_config_set_dreq(&dataDMAConfig, pio_get_dreq(PHY_BMC_DECODER_PIO, _stateMachine, false));
    channel_config_set_chain_to(&dataDMAConfig, controlDMAChannel);
    channel_config_set_irq_quiet(&dataDMAConfig, true);

    dma_channel_configure(
        _dataDMAChannel,                                  // Channel to configure
        &dataDMAConfig,                                   // Configuration
        _circularBuffer,                                  // Destination address
        &PHY_BMC_DECODER_PIO->rxf[_stateMachine],         // Source (PIO RX FIFO)
        PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE,             // Number of transfers
        false                                             // Don't start yet
    );  

    dma_channel_set_irq0_enabled(_dataDMAChannel, true); 
    dma_channel_start(controlDMAChannel);

    // Keep the decoder disabled until explicitly enabled

    pio_sm_set_enabled(PHY_BMC_DECODER_PIO, _stateMachine, false);
    _enabled = false;

    // Initialize transfer count to 0

    _transferCount = 0;
}

void BMCDecoder::messageReceivedCallbackCore0(MessageReceivedCallback callback) {
    _messageReceivedCallbackCore0 = std::move(callback);
}

BMCDecoder::MessageReceivedCallback BMCDecoder::messageReceivedCallbackCore0() {
    return _messageReceivedCallbackCore0;
}

void BMCDecoder::messageReceivedCallbackCore1(MessageReceivedCallbackByPointer callback) {
    _messageReceivedCallbackCore1 = std::move(callback);
}

BMCDecoder::MessageReceivedCallbackByPointer BMCDecoder::messageReceivedCallbackCore1() {
    return _messageReceivedCallbackCore1;
}

void BMCDecoder::messageEventCallback(MessageEventCallback callback) {
    _messageEventCallback = std::move(callback);
}

BMCDecoder::MessageEventCallback BMCDecoder::messageEventCallback() {
    return _messageEventCallback;
}

bool BMCDecoder::enabled() const {
    return _enabled;
}

void BMCDecoder::enabled(bool enable) {
    _enabled = enable;
    pio_sm_set_enabled(PHY_BMC_DECODER_PIO, _stateMachine, enable);
}

float BMCDecoder::nsPerPulseWidthPIOCycle() const {
    return 1'000'000'000.0f / PHY_BMC_DECODER_PIO_CLOCK_HZ * 2;
}

void BMCDecoder::ccThresholdVoltage(float voltage) {
    if (voltage < 0.0f) {
        voltage = 0.0f;
    } else if (voltage > 3.3f) {
        voltage = 3.3f;
    }

    _ccThresholdVoltage = voltage;

    if (_pwmInitialized) {
        _applyCCVrefPwmConfiguration();
    }
}

float BMCDecoder::ccThresholdVoltage() const {
    return _ccThresholdVoltage;
}

void BMCDecoder::ccVrefPwmFrequencyHz(uint32_t frequencyHz) {
    _ccVrefPwmFrequencyHz = frequencyHz;
    if (_pwmInitialized) {
        _applyCCVrefPwmConfiguration();
    }
}

uint32_t BMCDecoder::ccVrefPwmFrequencyHz() const {
    return _ccVrefPwmFrequencyHz;
}

void BMCDecoder::applyPersistentConfig(const T76::DRPD::BMCDecoderPersistentConfig &config) {
    _ccThresholdVoltage = config.ccVrefVolts;
    _ccVrefPwmFrequencyHz = config.ccVrefPwmFrequencyHz;
    if (_pwmInitialized) {
        _applyCCVrefPwmConfiguration();
    }
}

T76::DRPD::BMCDecoderPersistentConfig BMCDecoder::exportPersistentConfig() const {
    return T76::DRPD::BMCDecoderPersistentConfig{
        .ccVrefVolts = _ccThresholdVoltage,
        .ccVrefPwmFrequencyHz = _ccVrefPwmFrequencyHz,
    };
}

void BMCDecoder::_applyCCVrefPwmConfiguration() {
    const uint slice = pwm_gpio_to_slice_num(PHY_BMC_DECODER_CC_VREF_PWM_PIN);
    _pwmWrapValue = static_cast<uint16_t>(
        (SYS_CLK_MHZ * 1'000'000.0f / static_cast<float>(_ccVrefPwmFrequencyHz)) - 1.0f
    );
    const uint16_t level = static_cast<uint16_t>(
        _ccThresholdVoltage / 3.3f * static_cast<float>(_pwmWrapValue + 1)
    );

    pwm_set_enabled(slice, false);
    pwm_set_wrap(slice, _pwmWrapValue);
    pwm_set_gpio_level(PHY_BMC_DECODER_CC_VREF_PWM_PIN, level);
    pwm_set_counter(slice, 0);
    pwm_set_enabled(slice, true);
}

BMCDecoder::IngressTimestampDiagnostics BMCDecoder::ingressTimestampDiagnostics() const {
    IngressTimestampDiagnostics diagnostics;
    diagnostics.rxFrameStartEvents = _ingressTimestampDiagnostics.rxFrameStartEvents;
    diagnostics.rxTimestampFifoOverflow = _ingressTimestampDiagnostics.rxTimestampFifoOverflow;
    diagnostics.rxTimestampMissing = _ingressTimestampDiagnostics.rxTimestampMissing;
    diagnostics.rxMessageQueueOverflow = _ingressTimestampDiagnostics.rxMessageQueueOverflow;
    return diagnostics;
}

void BMCDecoder::loopCore1() {
    uint32_t completedTransferCount = (PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE - dma_hw->ch[_dataDMAChannel].transfer_count) % PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE;

    while (_transferCount != completedTransferCount) {
        uint32_t pulseWidth = _circularBuffer[_transferCount];

        if (pulseWidth == FrameStartMarker) {
            uint64_t ingressTimestamp = BMCDecodedMessage::InvalidTimestamp;
            if (_consumeFrameStartTimestamp(ingressTimestamp)) {
                _currentMessage->ingressTimestamp(ingressTimestamp);
            } else {
                _currentMessage->ingressTimestamp(BMCDecodedMessage::InvalidTimestamp);
            }

            _transferCount = (_transferCount + 1) % PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE;
            continue;
        }

        BMCDecodedMessageEvent messageEvent = _currentMessage->feedPulse(pulseWidth);

        if (messageEvent != BMCDecodedMessageEvent::None) {
            if (_messageEventCallback) {
                _messageEventCallback(messageEvent, *_currentMessage);
            }
        }

        if (BMC_DECODED_MESSAGE_EVENT_IS_COMPLETION(messageEvent)) {
            const bool shouldPublish = _currentMessage->hasIngressTimestamp() || _currentMessage->data().size() > 0;
            if (shouldPublish) {
                if (messageEvent == BMCDecodedMessageEvent::MessageComplete ||
                    messageEvent == BMCDecodedMessageEvent::HardResetReceived) {
                    if (_messageReceivedCallbackCore1) {
                        _messageReceivedCallbackCore1(_currentMessage);
                    }
                }
    
                // Enqueue the completed message for processing. If the queue is
                // full, drop the message and keep using the same buffer: moving
                // on would hand core 1 a buffer that core 0 may still be reading.
                if (queue_try_add(&_messageQueue, &_currentMessage)) {
                    _currentMessageIndex =
                        (_currentMessageIndex + 1) % PHY_BMC_DECODER_MESSAGE_BUFFER_SIZE;
                    _currentMessage = &_messageBuffer[_currentMessageIndex];
                } else {
                    _ingressTimestampDiagnostics.rxMessageQueueOverflow =
                        _ingressTimestampDiagnostics.rxMessageQueueOverflow + 1;
                }
            }

            // Reset the current message. For timeouts, we reuse the same message.
            _currentMessage->reset();
        }

        // Advance the read pointer, wrapping around if necessary
        _transferCount = (_transferCount + 1) % PHY_BMC_DECODER_CIRCULAR_BUFFER_SIZE;
    }
}

void BMCDecoder::_processingTask() {
    BMCDecodedMessage* messagePtr;

    while (true) {
        // Wait for a message to be available in the queue
        // Core 1 cannot notify a FreeRTOS task directly, so poll. One tick
        // (1 ms) keeps latency low; the task only runs when it has work.
        if (queue_is_empty(&_messageQueue)) {
            vTaskDelay(1);
            continue;
        }

        queue_remove_blocking(&_messageQueue, &messagePtr);

        // If a callback is set, call it with the received message
        if (_messageReceivedCallbackCore0) {
            _messageReceivedCallbackCore0(*messagePtr);
        }
    }
}

void BMCDecoder::_handleFrameStartIRQ() {
    pio_interrupt_clear(PHY_BMC_DECODER_PIO, 1);

    _ingressTimestampDiagnostics.rxFrameStartEvents++;

    const uint64_t timestamp = time_us_64();
    const uint8_t nextHead = static_cast<uint8_t>((_ingressTimestampHead + 1) % IngressTimestampQueueLength);

    if (nextHead == _ingressTimestampTail) {
        _ingressTimestampTail = static_cast<uint8_t>((_ingressTimestampTail + 1) % IngressTimestampQueueLength);
        _pendingMissingIngressTimestamps++;
        _ingressTimestampDiagnostics.rxTimestampFifoOverflow++;
    }

    _ingressTimestampQueue[_ingressTimestampHead] = timestamp;
    _ingressTimestampHead = nextHead;
}

bool BMCDecoder::_consumeFrameStartTimestamp(uint64_t &timestamp) {
    const uint32_t irqState = save_and_disable_interrupts();

    if (_pendingMissingIngressTimestamps > 0) {
        _pendingMissingIngressTimestamps--;
        _ingressTimestampDiagnostics.rxTimestampMissing++;
        restore_interrupts(irqState);
        return false;
    }

    if (_ingressTimestampHead == _ingressTimestampTail) {
        _ingressTimestampDiagnostics.rxTimestampMissing++;
        restore_interrupts(irqState);
        return false;
    }

    timestamp = _ingressTimestampQueue[_ingressTimestampTail];
    _ingressTimestampTail = static_cast<uint8_t>((_ingressTimestampTail + 1) % IngressTimestampQueueLength);

    restore_interrupts(irqState);
    return true;
}
