/**
 * The MySensors Arduino library handles the wireless radio link and protocol
 * between your home built sensors/actuators and HA controller of choice.
 * The sensors forms a self healing radio network with optional repeaters. Each
 * repeater and gateway builds a routing tables in EEPROM which keeps track of the
 * network topology allowing messages to be routed to nodes.
 *
 * Created by Henrik Ekblad <henrik.ekblad@mysensors.org>
 * Copyright (C) 2013-2026 Sensnology AB
 * Full contributor list: https://github.com/mysensors/MySensors/graphs/contributors
 *
 * Documentation: http://www.mysensors.org
 * Support Forum: http://forum.mysensors.org
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * version 2 as published by the Free Software Foundation.
 *
 *******************************
 *
 * DESCRIPTION
 * Hardware Abstraction Layer (HAL) for Raspberry Pi RP2040 microcontroller
 * Supports Raspberry Pi Pico and other RP2040-based boards
 * Requires Earle Philhower's arduino-pico core: https://github.com/earlephilhower/arduino-pico
 */

#ifndef MyHwRP2040_h
#define MyHwRP2040_h

#include <Arduino.h>
#include <EEPROM.h>
#include <hardware/watchdog.h>
#include <hardware/sync.h>
#include <hardware/gpio.h>
#include <hardware/structs/padsbank0.h>
#include <pico/unique_id.h>
#include <pico/rand.h>
#include <pico/time.h>
#include <hardware/adc.h>
#include <hardware/clocks.h>
#include <pico/bootrom.h>

#ifdef __cplusplus
#include <SPI.h>
#endif

// Define architecture
#ifndef ARDUINO_ARCH_RP2040
#error This HAL is for RP2040 architecture only
#endif

// AVR compatibility macros (RP2040 doesn't have PROGMEM)
#ifndef printf_P
#define printf_P printf
#endif

// MySensors types (define if not already defined by MyHwHAL.h)
#ifndef unique_id_t
typedef uint8_t unique_id_t[16];
#endif

// EEPROM size (arduino-pico uses last 4KB of flash)
#ifndef EEPROM_SIZE
#define EEPROM_SIZE (4096)
#endif

// Serial device (USB CDC by default)
#ifndef MY_SERIALDEVICE
#define MY_SERIALDEVICE Serial
#endif

#ifndef MY_DEBUGDEVICE
#define MY_DEBUGDEVICE MY_SERIALDEVICE
#endif

#ifndef MY_BAUD_RATE
#define MY_BAUD_RATE (115200)
#endif

// SPI settings
#ifndef MY_RP2040_SPI_DEVICE
#define MY_RP2040_SPI_DEVICE SPI
#endif

// Default SPI pins for Raspberry Pi Pico (SPI0)
// MISO: GPIO 16, MOSI: GPIO 19, SCK: GPIO 18
#define hwSPI MY_RP2040_SPI_DEVICE

// Disable software SPI (RP2040 has fast hardware SPI)
#ifndef MY_SOFTSPI
#define MY_DISABLED_SERIAL_SPI
#endif

/**
 * @brief Digital I/O macros (use Arduino core functions)
 */
#define hwDigitalWrite(__pin, __value) digitalWrite(__pin, __value)
#define hwDigitalRead(__pin) digitalRead(__pin)
#define hwPinMode(__pin, __mode) pinMode(__pin, __mode)

/**
 * @brief Timing macros
 */
#define hwMillis() millis()
#define hwMicros() micros()

/**
 * @brief Random number generation flag
 * Random numbers come from the Pico SDK (pico_rand)
 */
#define MY_HW_HAS_GETENTROPY

/**
 * @brief Helper function for MY_CRITICAL_SECTION
 */
static __inline__ void __rp2040RestoreInterrupts(const uint32_t *state)
{
	restore_interrupts(*state);
}

/**
 * @brief Critical section macro for atomic operations
 * Saves the interrupt state and restores it however the block is left, including by return or break
 */
#define MY_CRITICAL_SECTION \
	for (uint32_t __irqState __attribute__((__cleanup__(__rp2040RestoreInterrupts))) = save_and_disable_interrupts(), \
	     __once = 1; __once; __once = 0)

/**
 * @brief Sleep wake codes (define if not already defined by MySensorsCore.h)
 */
#ifndef MY_WAKE_UP_BY_TIMER
#define MY_WAKE_UP_BY_TIMER ((int8_t)-1)
#endif
#ifndef MY_SLEEP_NOT_POSSIBLE
#define MY_SLEEP_NOT_POSSIBLE ((int8_t)-2)
#endif

/**
 * @brief Interrupt handling
 */
#define MY_HWRP2040_INTERRUPT_NUM_TO_GPIO(__num) (__num)
#define MY_HWRP2040_GPIO_TO_INTERRUPT_NUM(__gpio) (__gpio)

// Interrupt modes: do NOT redefine CHANGE/FALLING/RISING here. The arduino-pico
// core provides them as values of the strongly-typed `PinStatus` enum (not as
// preprocessor macros), so `#ifndef RISING` would be true and a `#define RISING 3`
// would shadow the enum with an int, breaking the typed
// attachInterrupt(pin_size_t, voidFuncPtr, PinStatus) overload used by the radio
// drivers (e.g. RFM95). Rely on the core's definitions instead.

// Forward declarations
bool hwInit(void);

// Digital I/O (already defined as macros above)

// Timing (already defined as macros above)

// Configuration storage (EEPROM emulation)
/**
 * @brief Read a byte from emulated EEPROM
 * @param addr EEPROM address (0 to EEPROM_SIZE-1)
 * @return Value at address
 */
uint8_t hwReadConfig(const int addr);

/**
 * @brief Write a byte to emulated EEPROM
 * @param addr EEPROM address (0 to EEPROM_SIZE-1)
 * @param value Value to write
 */
void hwWriteConfig(const int addr, uint8_t value);

/**
 * @brief Read a block from emulated EEPROM
 * @param buf Destination buffer
 * @param addr EEPROM start address
 * @param length Number of bytes to read
 */
void hwReadConfigBlock(void *buf, void *addr, size_t length);

/**
 * @brief Write a block to emulated EEPROM
 * @param buf Source buffer
 * @param addr EEPROM start address
 * @param length Number of bytes to write
 */
void hwWriteConfigBlock(void *buf, void *addr, size_t length);

// System control
/**
 * @brief Reset watchdog timer
 *
 * Called by the library at start-up and while it waits (see doYield()). A sketch enables the watchdog itself, for
 * example with watchdog_enable(8000, true).
 */
void hwWatchdogReset(void);

/**
 * @brief Perform system reboot
 */
void hwReboot(void);

/**
 * @brief Initialize random number generator with hardware entropy
 */
void hwRandomNumberInit(void);

// Hardware information
/**
 * @brief Get unique board ID
 * @param uniqueID Pointer to 16-byte unique ID structure
 * @return true if successful
 */
bool hwUniqueID(unique_id_t *uniqueID);

/**
 * @brief Get system voltage (VSYS) in millivolts
 *
 * Reads the VSYS/3 divider of the Raspberry Pi Pico on GPIO29 and leaves the pin as it found it. Boards without that
 * divider return a meaningless value. Do not call it while the other core is using the ADC.
 *
 * @return Voltage in mV (0 if not supported: boards with a wireless chip, which share GPIO29 with it, and RP2350B)
 */
uint16_t hwCPUVoltage(void);

/**
 * @brief Get CPU frequency in 0.1 MHz units
 * @return Frequency (e.g., 1330 = 133.0 MHz)
 */
uint16_t hwCPUFrequency(void);

/**
 * @brief Get CPU die temperature
 * @return Temperature in Celsius (-127 if not supported)
 */
int8_t hwCPUTemperature(void);

/**
 * @brief Get free RAM in bytes
 * @return Free heap in bytes, 65535 if there is more
 */
uint16_t hwFreeMem(void);

// Sleep functions
//
// Sleeping here means that the CPU halts until the time is up or a wake-up pin fires. Clocks and peripherals keep
// running, so it saves little power. The watchdog is fed while sleeping.

/**
 * @brief Sleep with timer wake
 * @param ms Sleep duration in milliseconds (0 returns at once)
 * @return MY_WAKE_UP_BY_TIMER
 */
int8_t hwSleep(uint32_t ms);

/**
 * @brief Sleep with interrupt and timer wake. The pin mode is set by the sketch.
 * @param interrupt GPIO pin number
 * @param mode Interrupt mode (LOW, HIGH, CHANGE, FALLING, RISING)
 * @param ms Sleep duration in milliseconds (0 = no time limit)
 * @return Interrupt number, MY_WAKE_UP_BY_TIMER or MY_SLEEP_NOT_POSSIBLE (no such pin or mode)
 */
int8_t hwSleep(const uint8_t interrupt, const uint8_t mode, uint32_t ms);

/**
 * @brief Sleep with two interrupts and timer wake. The pin modes are set by the sketch.
 * @param interrupt1 First GPIO pin number
 * @param mode1 First interrupt mode
 * @param interrupt2 Second GPIO pin number
 * @param mode2 Second interrupt mode
 * @param ms Sleep duration in milliseconds (0 = no time limit)
 * @return Interrupt number, MY_WAKE_UP_BY_TIMER or MY_SLEEP_NOT_POSSIBLE (no such pin or mode)
 */
int8_t hwSleep(const uint8_t interrupt1, const uint8_t mode1,
               const uint8_t interrupt2, const uint8_t mode2, uint32_t ms);

/**
 * @brief Get remaining sleep time
 * @return Time left in ms when a pin ended the last sleep early, otherwise 0
 */
uint32_t hwGetSleepRemaining(void);

// Optional: Hardware entropy (used by random number generator)
#ifdef MY_HW_HAS_GETENTROPY
/**
 * @brief Fill buffer with hardware random bytes
 * @param buffer Destination buffer
 * @param length Number of bytes to generate
 * @return Number of bytes generated, or -1 on error
 */
ssize_t hwGetentropy(void *buffer, size_t length);
#endif

#endif // MyHwRP2040_h
