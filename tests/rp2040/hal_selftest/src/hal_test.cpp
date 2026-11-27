/*
 * On-target checks of the RP2040 hardware layer (see ../platformio.ini).
 *
 * Send 'r' on UART0 to run all checks. Each prints one PASS or FAIL line; the last line is DONE. A check that resets
 * the board (watchdog) is reported as failed after the restart, and the run continues with the next one.
 */
#define MY_CORE_ONLY
#define MY_SERIALDEVICE Serial1

#include <Arduino.h>
#include <MySensors.h>
#include "drivers/CircularBuffer/CircularBuffer.h"

#include <hardware/dma.h>
#include <hardware/structs/padsbank0.h>
#include <hardware/structs/systick.h>

#define PIN_WAKE_A (17)
#define PIN_WAKE_B (21)

#define MARKER (0x5AFE0000u)

// ---------------------------------------------------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------------------------------------------------

static void check(const bool ok, const char *name, const char *format = "", ...)
{
	char detail[120];
	va_list args;
	va_start(args, format);
	vsnprintf(detail, sizeof(detail), format, args);
	va_end(args);
	watchdog_hw->scratch[ok ? 1 : 2]++;
	Serial1.printf("%s %s %s\r\n", ok ? "PASS" : "FAIL", name, detail);
	Serial1.flush();
}

// ---------------------------------------------------------------------------------------------------------------------
// Core 1: drives a wake-up pin after a delay, and uses the ADC when asked. It never signals an event to Core 0.
// ---------------------------------------------------------------------------------------------------------------------

static volatile int triggerPin = -1;
static volatile bool triggerLevel = false;
static volatile uint32_t triggerDelayMs = 0;
static volatile bool useAdc = false;
static volatile bool adcInUse = false;
static volatile uint32_t adcReads = 0;
static volatile uint32_t adcWrongPin = 0;
static volatile uint32_t adcWrongTemperature = 0;
static volatile int readVsysAfterUs = -1;

void setup1()
{
}

void loop1()
{
	const int afterUs = readVsysAfterUs;
	if (afterUs >= 0) {
		const uint32_t start = time_us_32();
		while (time_us_32() - start < (uint32_t)afterUs) {
		}
		(void)analogRead(29);
		readVsysAfterUs = -1;
	}
	if (useAdc) {
		adcInUse = true;
		// GP26 is pulled up: every reading must be near full scale (10 bits)
		for (int i = 0; i < 50; i++) {
			if (analogRead(26) < 900) {
				adcWrongPin++;
			}
			adcReads++;
		}
		const float temperature = analogReadTemp();
		if (temperature < 5.0f || temperature > 70.0f) {
			adcWrongTemperature++;
		}
	} else {
		adcInUse = false;
	}
	const int pin = triggerPin;
	if (pin >= 0) {
		const uint32_t start = time_us_32();
		while (time_us_32() - start < triggerDelayMs * 1000u) {
		}
		gpio_put(pin, triggerLevel);
		gpio_set_dir(pin, true);
		busy_wait_us_32(2000);
		gpio_set_dir(pin, false);
		triggerPin = -1;
	}
}

static void trigger(const int pin, const bool level, const uint32_t afterMs)
{
	while (triggerPin >= 0) {
	}
	triggerLevel = level;
	triggerDelayMs = afterMs;
	triggerPin = pin;
}

// ---------------------------------------------------------------------------------------------------------------------
// Critical sections
// ---------------------------------------------------------------------------------------------------------------------

static uint32_t interruptsOff(void)
{
	uint32_t primask;
	__asm volatile("mrs %0, primask" : "=r"(primask));
	return primask & 1u;
}

// Reports whether interrupts were left off, and switches them on again so that the test can go on
static uint32_t takeInterruptsOff(void)
{
	const uint32_t off = interruptsOff();
	__asm volatile("cpsie i");
	return off;
}

static uint8_t ringStorage[4];
static CircularBuffer<uint8_t> ring(ringStorage, 4);

static void testRingBuffer(void)
{
	(void)takeInterruptsOff();
	ring.clear();
	uint8_t *front = ring.getFront();
	const uint32_t afterGetFront = takeInterruptsOff();
	*front = 7;
	(void)ring.pushFront(front);
	const uint32_t afterPush = takeInterruptsOff();
	uint8_t *back = ring.getBack();
	const uint32_t afterGetBack = takeInterruptsOff();
	const bool value = back != NULL && *back == 7;
	(void)ring.popBack();
	const uint32_t afterPop = takeInterruptsOff();
	check(value && !afterGetFront && !afterPush && !afterGetBack && !afterPop, "critical_ring_buffer_keeps_interrupts_on",
	      "off after getFront=%lu pushFront=%lu getBack=%lu popBack=%lu", afterGetFront, afterPush, afterGetBack, afterPop);
}

static void testCriticalNesting(void)
{
	volatile uint32_t inside = 0;
	MY_CRITICAL_SECTION {
		(void)ring.full(); // a critical section of its own
		inside = interruptsOff();
	}
	const uint32_t after = takeInterruptsOff();
	check(inside && !after, "critical_nested_stays_off_until_outer_end", "inside=%lu after=%lu", inside, after);

	__asm volatile("cpsid i");
	MY_CRITICAL_SECTION {
		inside = interruptsOff();
	}
	const uint32_t kept = takeInterruptsOff();
	check(kept, "critical_keeps_interrupts_off_if_they_were_off", "after=%lu", kept);

	for (;;) {
		MY_CRITICAL_SECTION {
			break;
		}
		break;
	}
	const uint32_t afterBreak = takeInterruptsOff();
	check(!afterBreak, "critical_break_restores", "off=%lu", afterBreak);
}

// ---------------------------------------------------------------------------------------------------------------------
// ADC, random numbers, memory
// ---------------------------------------------------------------------------------------------------------------------

// Whether GP29 was an analogue input at some time during a voltage reading. A DMA channel copies the pad setting once a
// microsecond, because Core 1 is held while the voltage is read
static bool vsysPadAnalogWhileReading(uint16_t *millivolt)
{
	static uint32_t samples[1000];
	const int channel = dma_claim_unused_channel(true);
	const int timer = dma_claim_unused_timer(true);
	dma_timer_set_fraction(timer, 1, clock_get_hz(clk_sys) / 1000000u);
	dma_channel_config config = dma_channel_get_default_config(channel);
	channel_config_set_transfer_data_size(&config, DMA_SIZE_32);
	channel_config_set_read_increment(&config, false);
	channel_config_set_write_increment(&config, true);
	channel_config_set_dreq(&config, dma_get_timer_dreq(timer));
	dma_channel_configure(channel, &config, samples, &padsbank0_hw->io[29], 1000, true);
	*millivolt = hwCPUVoltage();
	dma_channel_wait_for_finish_blocking(channel);
	dma_channel_unclaim(channel);
	dma_timer_unclaim(timer);
	for (const uint32_t pad : samples) {
		if (!(pad & (PADS_BANK0_GPIO0_PDE_BITS | PADS_BANK0_GPIO0_PUE_BITS | PADS_BANK0_GPIO0_IE_BITS))) {
			return true;
		}
	}
	return false;
}

static void testAdc(void)
{
	(void)analogRead(26);
	const int temperature = hwCPUTemperature();
	(void)analogRead(26);
	uint32_t input = adc_get_selected_input();
	check(input == 0, "adc_channel_after_temperature", "analogRead(26) used input %lu", input);
	check(temperature > 5 && temperature < 70, "temperature_plausible", "%d C", temperature);

	(void)analogRead(26);
	(void)hwCPUVoltage();
	(void)analogRead(26);
	input = adc_get_selected_input();
	check(input == 0, "adc_channel_after_voltage", "analogRead(26) used input %lu", input);

	(void)analogRead(26);
	hwRandomNumberInit();
	(void)analogRead(26);
	input = adc_get_selected_input();
	check(input == 0, "adc_channel_after_random_init", "analogRead(26) used input %lu", input);

	pinMode(29, INPUT_PULLDOWN);
	const uint32_t padBefore = padsbank0_hw->io[29];
	const uint32_t functionBefore = gpio_get_function(29);
	uint16_t millivolt = 0;
	const bool analog = vsysPadAnalogWhileReading(&millivolt);
	check(analog, "voltage_pin_is_analog_while_reading", "reading %u mV (needs the VSYS divider)", millivolt);
	check(padsbank0_hw->io[29] == padBefore && gpio_get_function(29) == functionBefore, "voltage_pin_restored",
	      "pad 0x%lx -> 0x%lx", padBefore, (uint32_t)padsbank0_hw->io[29]);
}

// A sketch may use the ADC on Core 1 while Core 0 reads the voltage (the library does so on request of the controller)
static void testAdcSharedBetweenCores(void)
{
	(void)analogRead(26);
	gpio_pull_up(26); // after the first analogRead(), which switches the pulls off
	adcReads = 0;
	adcWrongPin = 0;
	adcWrongTemperature = 0;
	useAdc = true;
	while (!adcInUse) {
	}
	uint16_t lowest = 0xFFFF;
	uint16_t highest = 0;
	const uint32_t start = millis();
	for (int i = 0; i < 500; i++) {
		const uint16_t millivolt = hwCPUVoltage();
		lowest = millivolt < lowest ? millivolt : lowest;
		highest = millivolt > highest ? millivolt : highest;
		delayMicroseconds(137);
	}
	const uint32_t elapsed = millis() - start;
	useAdc = false;
	while (adcInUse) {
	}
	gpio_disable_pulls(26);
	check(adcReads > 1000 && adcWrongPin == 0, "adc_on_core1_reads_its_own_pin", "%lu of %lu readings wrong", adcWrongPin,
	      adcReads);
	check(adcWrongTemperature == 0, "adc_on_core1_temperature_stays_right", "%lu wrong", adcWrongTemperature);
	// GP29 holds a steady level: a reading taken from another input (GP26 is at full scale) shows up as a jump
	check(highest - lowest < 1000, "voltage_not_disturbed_by_core1", "%u to %u mV in %lu ms", lowest, highest, elapsed);
}

// Core 1 reads GP29 for the first time while Core 0 is busy reading the voltage. The core sets a pin up only on the first
// analogRead(), so the pin must stay analogue afterwards
static void testFirstAnalogReadDuringVoltage(void)
{
	pinMode(29, INPUT_PULLDOWN); // also makes the next analogRead(29) set the pin up again
	delay(2);
	readVsysAfterUs = 30;
	(void)hwCPUVoltage();
	while (readVsysAfterUs >= 0) {
	}
	const uint32_t pad = padsbank0_hw->io[29];
	check(!(pad & (PADS_BANK0_GPIO0_PDE_BITS | PADS_BANK0_GPIO0_PUE_BITS | PADS_BANK0_GPIO0_IE_BITS)),
	      "analog_read_during_voltage_keeps_pin_analog", "pad 0x%lx", pad);
}

// A sketch that samples with adc_run() and DMA must not get foreign samples; there is no voltage then
static void testVoltageWithFreeRunningAdc(void)
{
	(void)analogRead(26);
	adc_run(true);
	const uint16_t millivolt = hwCPUVoltage();
	const bool running = adc_hw->cs & ADC_CS_START_MANY_BITS;
	const uint32_t input = adc_get_selected_input();
	adc_run(false);
	check(millivolt == 0 && running && input == 0, "voltage_leaves_a_free_running_adc_alone",
	      "%u mV, running=%d, input %lu", millivolt, running, input);

	(void)analogRead(26);
	adc_set_round_robin(0x3);
	const uint16_t whileRoundRobin = hwCPUVoltage();
	const uint32_t afterRoundRobin = adc_get_selected_input();
	adc_set_round_robin(0);
	adc_select_input(0); // the input of analogRead(26), which the core believes to be selected
	check(whileRoundRobin == 0 && afterRoundRobin == 0, "voltage_leaves_round_robin_alone", "%u mV, input %lu",
	      whileRoundRobin, afterRoundRobin);

	adc_fifo_setup(true, false, 1, false, false);
	const uint16_t whileFifo = hwCPUVoltage();
	const uint32_t level = adc_fifo_get_level();
	adc_fifo_drain();
	adc_fifo_setup(false, false, 0, false, false);
	check(whileFifo == 0 && level == 0, "voltage_leaves_the_adc_fifo_alone", "%u mV, %lu samples in the FIFO", whileFifo,
	      level);
}

static void testEntropy(void)
{
	static uint8_t buffer[2048];
	const ssize_t length = hwGetentropy(buffer, sizeof(buffer));
	uint32_t ones = 0;
	uint32_t sameAsPrevious = 0;
	uint32_t previous = buffer[0] & 1u;
	for (uint32_t i = 0; i < sizeof(buffer) * 8; i++) {
		const uint32_t bit = (buffer[i / 8] >> (i % 8)) & 1u;
		ones += bit;
		if (i > 0 && bit == previous) {
			sameAsPrevious++;
		}
		previous = bit;
	}
	const uint32_t bits = sizeof(buffer) * 8;
	const float onesPercent = 100.0f * ones / bits;
	const float samePercent = 100.0f * sameAsPrevious / (bits - 1);
	check(length == (ssize_t)sizeof(buffer), "entropy_length", "%d", (int)length);
	// 16384 bits: the standard error is 0.4 %, so 3 % is far outside chance
	check(onesPercent > 47.0f && onesPercent < 53.0f && samePercent > 47.0f && samePercent < 53.0f,
	      "entropy_bits_balanced_and_independent", "ones %.1f %%, equal neighbours %.1f %%", onesPercent, samePercent);
	uint8_t odd[7] = { 0, 0, 0, 0, 0, 0, 0x5A };
	const ssize_t oddLength = hwGetentropy(odd, 6);
	check(oddLength == 6 && odd[6] == 0x5A, "entropy_odd_length_stays_in_bounds", "%d", (int)oddLength);
}

static void testFreeMem(void)
{
	const uint16_t freeBytes = hwFreeMem();
	check(freeBytes == 65535u, "free_memory_clamped", "%u (heap free %d)", freeBytes, rp2040.getFreeHeap());
}

// ---------------------------------------------------------------------------------------------------------------------
// Sleep
// ---------------------------------------------------------------------------------------------------------------------

static void watchdogOff(void)
{
	hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
}

static bool watchdogArmed(void)
{
	return (watchdog_hw->ctrl & WATCHDOG_CTRL_ENABLE_BITS) != 0;
}

static void testSleepWaits(void)
{
	const uint32_t start = millis();
	const int8_t result = hwSleep((uint32_t)500);
	const uint32_t elapsed = millis() - start;
	check(result == MY_WAKE_UP_BY_TIMER && elapsed >= 500 && elapsed <= 510, "sleep_waits_the_time", "result %d after %lu ms",
	      result, elapsed);
}

static void testSleepWakesByItself(void)
{
	// Nothing else may wake the CPU: no USB (build flag), no SysTick, Core 1 silent
	watchdog_enable(3000, false);
	Serial1.flush();
	delay(20);
	const uint32_t csr = systick_hw->csr;
	systick_hw->csr = csr & ~M0PLUS_SYST_CSR_TICKINT_BITS;
	const uint32_t start = micros();
	const int8_t result = hwSleep((uint32_t)20);
	const uint32_t elapsed = micros() - start;
	systick_hw->csr = csr;
	watchdogOff();
	check(result == MY_WAKE_UP_BY_TIMER && elapsed >= 19900 && elapsed <= 25000, "sleep_wakes_with_no_other_interrupt",
	      "result %d after %lu us", result, elapsed);
}

static void testSleepLongerThanWatchdog(void)
{
	watchdog_enable(1000, false);
	const uint32_t start = millis();
	const int8_t result = hwSleep((uint32_t)3000);
	const uint32_t elapsed = millis() - start;
	const bool armed = watchdogArmed();
	watchdogOff();
	check(result == MY_WAKE_UP_BY_TIMER && elapsed >= 3000 && elapsed <= 3020 && armed,
	      "sleep_longer_than_watchdog_timeout", "result %d after %lu ms, watchdog %s", result, elapsed,
	      armed ? "still armed" : "off");
}

static void testSleepWakeByPin(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	delay(5);
	trigger(PIN_WAKE_A, false, 300);
	const uint32_t start = millis();
	const int8_t result = hwSleep(PIN_WAKE_A, FALLING, (uint32_t)5000);
	const uint32_t elapsed = millis() - start;
	const uint32_t remaining = hwGetSleepRemaining();
	check(result == PIN_WAKE_A && elapsed >= 290 && elapsed <= 350, "sleep_wakes_by_pin", "result %d after %lu ms", result,
	      elapsed);
	check(remaining >= 4650 && remaining <= 4710, "sleep_remaining_after_pin_wake", "%lu ms", remaining);
}

static void testSleepSecondPin(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	pinMode(PIN_WAKE_B, INPUT_PULLUP);
	delay(5);
	trigger(PIN_WAKE_B, false, 300);
	const int8_t result = hwSleep(PIN_WAKE_A, FALLING, PIN_WAKE_B, FALLING, (uint32_t)5000);
	check(result == PIN_WAKE_B, "sleep_reports_second_pin", "result %d", result);
}

static void testSleepForeverWithWatchdog(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	delay(5);
	watchdog_enable(1000, false);
	trigger(PIN_WAKE_A, false, 3000);
	const uint32_t start = millis();
	const int8_t result = hwSleep(PIN_WAKE_A, FALLING, (uint32_t)0);
	const uint32_t elapsed = millis() - start;
	watchdogOff();
	check(result == PIN_WAKE_A && elapsed >= 2990 && elapsed <= 3050, "sleep_without_time_limit_and_watchdog",
	      "result %d after %lu ms", result, elapsed);
}

static void testSleepKeepsPinMode(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLDOWN);
	delay(5);
	trigger(PIN_WAKE_A, true, 300);
	const int8_t result = hwSleep(PIN_WAKE_A, RISING, (uint32_t)2000);
	const uint32_t pad = padsbank0_hw->io[PIN_WAKE_A];
	const bool pulldown = (pad & PADS_BANK0_GPIO0_PDE_BITS) && !(pad & PADS_BANK0_GPIO0_PUE_BITS);
	check(result == PIN_WAKE_A && pulldown, "sleep_keeps_the_sketch_pin_mode", "result %d, pad 0x%lx", result, pad);
}

static void testSleepTimeoutWithPin(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	delay(5);
	const uint32_t start = millis();
	const int8_t result = hwSleep(PIN_WAKE_A, FALLING, (uint32_t)200);
	const uint32_t elapsed = millis() - start;
	check(result == MY_WAKE_UP_BY_TIMER && elapsed >= 200 && elapsed <= 210 && hwGetSleepRemaining() == 0,
	      "sleep_times_out_with_pin_attached", "result %d after %lu ms, remaining %lu", result, elapsed,
	      hwGetSleepRemaining());
}

static void testSleepInvalidPin(void)
{
	const int8_t result = hwSleep((uint8_t)200, FALLING, (uint32_t)100);
	check(result == MY_SLEEP_NOT_POSSIBLE, "sleep_rejects_invalid_pin", "result %d", result);
}

static void testSleepLevelAlreadyThere(void)
{
	// A level interrupt keeps firing while the level holds: the sleep must still return
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	delay(5);
	watchdog_enable(1000, false);
	const uint32_t start = millis();
	const int8_t result = hwSleep(PIN_WAKE_A, HIGH, (uint32_t)500);
	const uint32_t elapsed = millis() - start;
	watchdogOff();
	check(result == PIN_WAKE_A && elapsed <= 10, "sleep_wakes_on_a_level_that_holds", "result %d after %lu ms", result,
	      elapsed);

	pinMode(PIN_WAKE_B, INPUT_PULLDOWN);
	delay(5);
	watchdog_enable(1000, false);
	const int8_t second = hwSleep(PIN_WAKE_A, FALLING, PIN_WAKE_B, LOW, (uint32_t)500);
	watchdogOff();
	check(second == PIN_WAKE_B, "sleep_wakes_on_a_level_on_the_second_pin", "result %d", second);
}

static void testSleepUnknownMode(void)
{
	// No handler would be attached, so without a time limit such a sleep could never end
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	pinMode(PIN_WAKE_B, INPUT_PULLUP);
	delay(5);
	const int8_t single = hwSleep(PIN_WAKE_A, (uint8_t)255, (uint32_t)200);
	const int8_t second = hwSleep(PIN_WAKE_A, FALLING, PIN_WAKE_B, (uint8_t)5, (uint32_t)200);
	check(single == MY_SLEEP_NOT_POSSIBLE && second == MY_SLEEP_NOT_POSSIBLE, "sleep_rejects_unknown_mode",
	      "results %d and %d", single, second);
}

static void testSleepRemainingAfterRejection(void)
{
	pinMode(PIN_WAKE_A, INPUT_PULLUP);
	delay(5);
	trigger(PIN_WAKE_A, false, 100);
	(void)hwSleep(PIN_WAKE_A, FALLING, (uint32_t)4000);
	const uint32_t before = hwGetSleepRemaining();
	(void)hwSleep((uint8_t)200, FALLING, (uint32_t)1000);
	const uint32_t after = hwGetSleepRemaining();
	check(before > 0 && after == 0, "sleep_remaining_cleared_after_rejection", "%lu ms, then %lu ms", before, after);
}

// ---------------------------------------------------------------------------------------------------------------------
// Runner
// ---------------------------------------------------------------------------------------------------------------------

struct Test {
	const char *name;
	void (*run)(void);
};

static const Test tests[] = {
	{ "ring_buffer", testRingBuffer },
	{ "critical_nesting", testCriticalNesting },
	{ "adc", testAdc },
	{ "adc_shared_between_cores", testAdcSharedBetweenCores },
	{ "adc_first_read_during_voltage", testFirstAnalogReadDuringVoltage },
	{ "voltage_with_free_running_adc", testVoltageWithFreeRunningAdc },
	{ "entropy", testEntropy },
	{ "free_mem", testFreeMem },
	{ "sleep_waits", testSleepWaits },
	{ "sleep_wakes_by_itself", testSleepWakesByItself },
	{ "sleep_longer_than_watchdog", testSleepLongerThanWatchdog },
	{ "sleep_wake_by_pin", testSleepWakeByPin },
	{ "sleep_second_pin", testSleepSecondPin },
	{ "sleep_forever_with_watchdog", testSleepForeverWithWatchdog },
	{ "sleep_keeps_pin_mode", testSleepKeepsPinMode },
	{ "sleep_timeout_with_pin", testSleepTimeoutWithPin },
	{ "sleep_invalid_pin", testSleepInvalidPin },
	{ "sleep_level_already_there", testSleepLevelAlreadyThere },
	{ "sleep_unknown_mode", testSleepUnknownMode },
	{ "sleep_remaining_after_rejection", testSleepRemainingAfterRejection },
};
static const uint32_t testCount = sizeof(tests) / sizeof(tests[0]);

static void runFrom(const uint32_t first)
{
	for (uint32_t i = first; i < testCount; i++) {
		watchdog_hw->scratch[0] = MARKER | i;
		tests[i].run();
		watchdogOff();
	}
	watchdog_hw->scratch[0] = 0;
	Serial1.printf("DONE passed=%lu failed=%lu\r\n", watchdog_hw->scratch[1], watchdog_hw->scratch[2]);
}

void setup()
{
	Serial1.setTX(0);
	Serial1.setRX(1);
	Serial1.begin(115200);
	(void)hwInit();
	const uint32_t marker = watchdog_hw->scratch[0];
	if (watchdog_enable_caused_reboot() && (marker & 0xFFFF0000u) == MARKER && (marker & 0xFFFFu) < testCount) {
		const uint32_t crashed = marker & 0xFFFFu;
		delay(100);
		check(false, tests[crashed].name, "the watchdog reset the board during this check");
		runFrom(crashed + 1);
	}
}

void loop()
{
	static uint32_t lastPrompt = 0;
	if (millis() - lastPrompt >= 1000) {
		lastPrompt = millis();
		Serial1.println("WAITING");
	}
	if (Serial1.read() == 'r') {
		watchdog_hw->scratch[1] = 0;
		watchdog_hw->scratch[2] = 0;
		Serial1.println("BEGIN");
		runFrom(0);
	}
}
