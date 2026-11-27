/*
 * RF24 serial gateway with receive buffer: interrupts must still be on after the radio's interrupt handler ran.
 *
 * No radio is needed. Core 1 pulses the (unconnected) interrupt pin; the SPI input is pulled low for that moment, so
 * the handler sees data waiting and calls the receive callback, which pulls it high again ("FIFO empty").
 */
#define MY_GATEWAY_SERIAL
#define MY_SERIALDEVICE Serial1
#define MY_RADIO_RF24
#define MY_RX_MESSAGE_BUFFER_FEATURE
#define MY_RF24_IRQ_PIN 17
#define MY_RF24_CE_PIN 21
#define MY_RF24_CS_PIN 22
#define MY_TRANSPORT_WAIT_READY_MS 1000

#include <MySensors.h>

#define PIN_RADIO_MISO (20)

static volatile uint32_t callbacks = 0;
static volatile bool pulse = false;

static void onReceive(void)
{
	callbacks++;
	gpio_pull_up(PIN_RADIO_MISO);
}

void preHwInit()
{
	SPI.setRX(PIN_RADIO_MISO);
	SPI.setTX(19);
	SPI.setSCK(18);
	gpio_pull_up(PIN_RADIO_MISO);
}

void setup()
{
	gpio_pull_up(MY_RF24_IRQ_PIN);
}

void loop()
{
	static uint32_t last = 0;
	if (millis() - last < 3000) {
		return;
	}
	last = millis();
	RF24_registerReceiveCallback(onReceive);
	gpio_pull_up(MY_RF24_IRQ_PIN);
	callbacks = 0;
	gpio_pull_down(PIN_RADIO_MISO);
	delayMicroseconds(50);
	pulse = true;
	busy_wait_us_32(20000); // delay() would hang if the handler left interrupts off
	uint32_t primask;
	__asm volatile("mrs %0, primask" : "=r"(primask));
	__asm volatile("cpsie i");
	gpio_pull_up(PIN_RADIO_MISO);
	Serial1.printf("%s rf24_interrupt_leaves_interrupts_on callbacks=%lu off=%lu\r\n",
	               (callbacks > 0 && !(primask & 1u)) ? "PASS" : "FAIL", callbacks, primask & 1u);
}

void setup1()
{
}

void loop1()
{
	if (pulse) {
		gpio_put(MY_RF24_IRQ_PIN, false);
		gpio_set_dir(MY_RF24_IRQ_PIN, true);
		busy_wait_us_32(100);
		gpio_set_dir(MY_RF24_IRQ_PIN, false);
		pulse = false;
	}
}
