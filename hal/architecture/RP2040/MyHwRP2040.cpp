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
 * Hardware Abstraction Layer (HAL) implementation for Raspberry Pi RP2040
 */

#include "MyHwRP2040.h"

/**
 * @brief Initialize hardware
 * @return true if initialization successful
 */
bool hwInit(void)
{
#if !defined(MY_DISABLED_SERIAL)
	// Initialize USB CDC serial
	MY_SERIALDEVICE.begin(MY_BAUD_RATE);

#if defined(MY_GATEWAY_SERIAL)
	// Wait for USB CDC connection (gateway mode)
	// Timeout after 5 seconds to allow headless operation
	const unsigned long start = hwMillis();
	while (!MY_SERIALDEVICE && (hwMillis() - start < 5000)) {
		// Wait for USB serial or timeout
	}
#endif // MY_GATEWAY_SERIAL
#endif // MY_DISABLED_SERIAL

	// Initialize EEPROM emulation
	// arduino-pico EEPROM library uses last 4KB of flash
	EEPROM.begin(EEPROM_SIZE);

	// Note: Watchdog is not enabled by default
	// User can enable via watchdog_enable() if desired
	// Example: watchdog_enable(8300, false); // 8.3 second timeout

	return true;
}

// ================================
// Configuration Storage (EEPROM)
// ================================

uint8_t hwReadConfig(const int addr)
{
	// EEPROM.begin() already called in hwInit()
	return EEPROM.read(addr);
}

void hwWriteConfig(const int addr, uint8_t value)
{
	// Only write if value changed (reduces flash wear)
	if (EEPROM.read(addr) != value) {
		EEPROM.write(addr, value);
		EEPROM.commit();  // Must commit to persist to flash
	}
}

void hwReadConfigBlock(void *buf, void *addr, size_t length)
{
	uint8_t *dst = static_cast<uint8_t *>(buf);
	const int offs = reinterpret_cast<int>(addr);

	for (size_t i = 0; i < length; i++) {
		*dst++ = EEPROM.read(offs + i);
	}
}

void hwWriteConfigBlock(void *buf, void *addr, size_t length)
{
	const uint8_t *src = static_cast<uint8_t *>(buf);
	const int offs = reinterpret_cast<int>(addr);
	bool changed = false;

	// Write all bytes, tracking if any changed
	for (size_t i = 0; i < length; i++) {
		const uint8_t value = *src++;
		if (EEPROM.read(offs + i) != value) {
			EEPROM.write(offs + i, value);
			changed = true;
		}
	}

	// Only commit if something changed (reduces flash wear)
	if (changed) {
		EEPROM.commit();
	}
}

// ================================
// System Control
// ================================

void hwWatchdogReset(void)
{
	// As on AVR, ESP8266, nRF5 and STM32: feed the watchdog from every place where the library waits. This has no
	// effect while the sketch has not enabled the watchdog.
	watchdog_update();
}

void hwReboot(void)
{
	// Use watchdog for clean reset
	watchdog_enable(1, true);  // 1ms timeout, reset enabled
	while (true) {
		tight_loop_contents();  // Wait for watchdog reset
	}
}

void hwRandomNumberInit(void)
{
	randomSeed(get_rand_32());
}

#ifdef MY_HW_HAS_GETENTROPY
ssize_t hwGetentropy(void *buffer, size_t length)
{
	if (buffer == NULL || length == 0) {
		return -1;
	}

	uint8_t *buf = static_cast<uint8_t *>(buffer);

	// The SDK's generator: continuously mixed with ring oscillator, timer and bus counter entropy (RP2350: hardware
	// TRNG). Raw ring oscillator bits are biased and the datasheet does not consider them fit for security.
	for (size_t done = 0; done < length;) {
		const uint32_t word = get_rand_32();
		const size_t count = (length - done) < sizeof(word) ? (length - done) : sizeof(word);
		memcpy(buf + done, &word, count);
		done += count;
	}

	return static_cast<ssize_t>(length);
}
#endif // MY_HW_HAS_GETENTROPY

// ================================
// Hardware Information
// ================================

bool hwUniqueID(unique_id_t *uniqueID)
{
	if (uniqueID == NULL) {
		return false;
	}

	pico_unique_board_id_t board_id;
	pico_get_unique_board_id(&board_id);

	// board_id.id is 8 bytes (flash ROM ID)
	// Copy to first 8 bytes of uniqueID
	memcpy(uniqueID, board_id.id, PICO_UNIQUE_BOARD_ID_SIZE_BYTES);

	// Pad remaining bytes with zeros (uniqueID is already a pointer to array)
	memset((uint8_t*)uniqueID + PICO_UNIQUE_BOARD_ID_SIZE_BYTES, 0,
	       sizeof(unique_id_t) - PICO_UNIQUE_BOARD_ID_SIZE_BYTES);

	return true;
}

uint16_t hwCPUVoltage(void)
{
#if defined(PICO_CYW43_SUPPORTED) || (PICO_RP2350 && !PICO_RP2350A)
	// GPIO29 also clocks the wireless chip on boards that have one, and is not an ADC input on the RP2350B
	return 0;
#else
	// The Pico has a VSYS/3 divider on GPIO29 (ADC3)
	const uint8_t pin = 29;

	// The other core may be using the ADC or this pin as well, so hold it while they are changed (about 0.13 ms); this
	// does nothing if the sketch has no setup1() or loop1(). No delayMicroseconds() in here: it does not return while
	// interrupts are off
	rp2040.idleOtherCore();
	noInterrupts();
	if ((adc_hw->cs & (ADC_CS_START_MANY_BITS | ADC_CS_RROBIN_BITS)) || (adc_hw->fcs & ADC_FCS_EN_BITS)) {
		// The sketch samples continuously, from several inputs in turn or into the FIFO: leave the ADC alone
		rp2040.resumeOtherCore();
		interrupts();
		return 0;
	}
	if (!(adc_hw->cs & ADC_CS_EN_BITS)) {
		adc_init();
	}
	while (!(adc_hw->cs & ADC_CS_READY_BITS)) {
		tight_loop_contents();	// a conversion of the other core
	}

	// Leave the ADC and the pin as they were: analogRead() remembers which input it selected and which pins it has set
	// up, and boards without the divider may use GPIO29 for something else
	const uint input = adc_get_selected_input();
	const auto function = gpio_get_function(pin);
	const uint32_t pad = padsbank0_hw->io[pin];

	adc_gpio_init(pin);	// analogue input, pulls off
	busy_wait_us_32(100);	// let the pin settle
	adc_select_input(3);
	for (int i = 0; i < 3; i++) {
		(void)adc_read();	// the first conversions after switching inputs are not settled
	}
	uint32_t sum = 0;
	for (int i = 0; i < 8; i++) {
		sum += adc_read();
	}
	const uint16_t raw = sum / 8;

	gpio_set_function(pin, function);
	padsbank0_hw->io[pin] = pad;
	adc_select_input(input);
	// The other core may be about to fetch the result of its conversion: leave a settled one of its own input
	for (int i = 0; i < 4; i++) {
		(void)adc_read();
	}
	rp2040.resumeOtherCore();
	interrupts();

	// Convert to voltage:
	// ADC is 12-bit (0-4095)
	// Reference voltage is 3.3V
	// VSYS/3 means multiply by 3
	// voltage_mv = (raw * 3300 * 3) / 4096
	const uint32_t voltage_mv = (raw * 9900UL) / 4096;

	return static_cast<uint16_t>(voltage_mv);
#endif
}

uint16_t hwCPUFrequency(void)
{
	// Get system clock frequency in Hz
	const uint32_t freq_hz = clock_get_hz(clk_sys);

	// Convert to 0.1 MHz units
	// 133 MHz = 1330 units
	return static_cast<uint16_t>(freq_hz / 100000UL);
}

int8_t hwCPUTemperature(void)
{
	// The core's function shares the ADC correctly with analogRead() and waits for the sensor to settle
	float sum = 0.0f;
	for (int i = 0; i < 4; i++) {
		sum += analogReadTemp();
	}

	return static_cast<int8_t>(sum / 4.0f);
}

uint16_t hwFreeMem(void)
{
	// There is usually far more free RAM than the return type holds: report the largest value then
	const int freeBytes = rp2040.getFreeHeap();
	return static_cast<uint16_t>(freeBytes > 0xFFFF ? 0xFFFF : freeBytes);
}

// ================================
// Sleep Functions
// ================================
// The CPU halts (WFE) until the time is up or a wake-up pin fires. Clocks and peripherals keep running: this is not a
// power-down mode.

// Longest uninterrupted halt. The watchdog is fed in between, so any longer timeout survives a sleep.
#define RP2040_SLEEP_SLICE_MS (100u)

static volatile uint8_t _wokeUpByInterrupt = INVALID_INTERRUPT_NUM;
static volatile uint8_t _wakeUp1Interrupt = INVALID_INTERRUPT_NUM;
static volatile uint8_t _wakeUp2Interrupt = INVALID_INTERRUPT_NUM;
static uint32_t sleepRemainingMs = 0ul;

// A level interrupt fires again and again while the level holds, which would keep the sleep loop from ever running
// again: switch the pin's interrupts off as soon as it has fired
static void disarmWakeUp(const uint8_t pin)
{
	gpio_set_irq_enabled(pin, GPIO_IRQ_LEVEL_LOW | GPIO_IRQ_LEVEL_HIGH | GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, false);
}

static void wakeUp1(void)
{
	disarmWakeUp(_wakeUp1Interrupt);
	// The first pin to fire wins
	if (_wokeUpByInterrupt == INVALID_INTERRUPT_NUM) {
		_wokeUpByInterrupt = _wakeUp1Interrupt;
	}
}

static void wakeUp2(void)
{
	disarmWakeUp(_wakeUp2Interrupt);
	if (_wokeUpByInterrupt == INVALID_INTERRUPT_NUM) {
		_wokeUpByInterrupt = _wakeUp2Interrupt;
	}
}

static int8_t hwSleepInternal(const uint8_t interrupt1, const uint8_t mode1,
                              const uint8_t interrupt2, const uint8_t mode2, const uint32_t ms)
{
	const bool hasInterrupt = (interrupt1 != INVALID_INTERRUPT_NUM) || (interrupt2 != INVALID_INTERRUPT_NUM);
	const bool timed = ms > 0;

	sleepRemainingMs = 0ul;
	if (!timed && !hasInterrupt) {
		return MY_WAKE_UP_BY_TIMER;	// nothing to wait for
	}
	const absolute_time_t end = make_timeout_time_ms(ms);

	_wokeUpByInterrupt = INVALID_INTERRUPT_NUM;
	_wakeUp1Interrupt = interrupt1;
	_wakeUp2Interrupt = interrupt2;
	if (interrupt1 != INVALID_INTERRUPT_NUM) {
		attachInterrupt(digitalPinToInterrupt(interrupt1), wakeUp1, static_cast<PinStatus>(mode1));
	}
	if (interrupt2 != INVALID_INTERRUPT_NUM) {
		attachInterrupt(digitalPinToInterrupt(interrupt2), wakeUp2, static_cast<PinStatus>(mode2));
	}

	// An interrupt between the check and the halt is not lost: it leaves the event flag set, so WFE returns at once
	while (_wokeUpByInterrupt == INVALID_INTERRUPT_NUM && !(timed && time_reached(end))) {
		hwWatchdogReset();
		absolute_time_t next = make_timeout_time_ms(RP2040_SLEEP_SLICE_MS);
		if (timed && absolute_time_diff_us(end, next) > 0) {
			next = end;
		}
		// Arms a timer alarm for "next" and halts until an event or interrupt
		(void)best_effort_wfe_or_timeout(next);
	}
	hwWatchdogReset();

	if (interrupt1 != INVALID_INTERRUPT_NUM) {
		detachInterrupt(digitalPinToInterrupt(interrupt1));
	}
	if (interrupt2 != INVALID_INTERRUPT_NUM) {
		detachInterrupt(digitalPinToInterrupt(interrupt2));
	}

	if (_wokeUpByInterrupt == INVALID_INTERRUPT_NUM) {
		return MY_WAKE_UP_BY_TIMER;
	}
	if (timed) {
		const int64_t left = absolute_time_diff_us(get_absolute_time(), end);
		sleepRemainingMs = left > 0 ? static_cast<uint32_t>(left / 1000) : 0ul;
	}
	return static_cast<int8_t>(_wokeUpByInterrupt);
}

// Whether this pin can end a sleep in this mode. The core ignores unknown modes, and a sleep without time limit would
// then never end. NUM_DIGITAL_PINS is no limit for the pin: some boards count only the pins on their headers.
static bool canWakeUp(const uint8_t pin, const uint8_t mode)
{
	return pin < __GPIOCNT && mode <= static_cast<uint8_t>(RISING);
}

static int8_t rejectSleep(void)
{
	sleepRemainingMs = 0ul;
	return MY_SLEEP_NOT_POSSIBLE;
}

int8_t hwSleep(uint32_t ms)
{
	return hwSleepInternal(INVALID_INTERRUPT_NUM, 0, INVALID_INTERRUPT_NUM, 0, ms);
}

int8_t hwSleep(const uint8_t interrupt, const uint8_t mode, uint32_t ms)
{
	if (!canWakeUp(interrupt, mode)) {
		return rejectSleep();
	}
	return hwSleepInternal(interrupt, mode, INVALID_INTERRUPT_NUM, 0, ms);
}

int8_t hwSleep(const uint8_t interrupt1, const uint8_t mode1,
               const uint8_t interrupt2, const uint8_t mode2, uint32_t ms)
{
	if (!canWakeUp(interrupt1, mode1) || !canWakeUp(interrupt2, mode2)) {
		return rejectSleep();
	}
	return hwSleepInternal(interrupt1, mode1, interrupt2, mode2, ms);
}

uint32_t hwGetSleepRemaining(void)
{
	return sleepRemainingMs;
}
