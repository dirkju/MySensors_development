/*
 * RF24 serial gateway with receive buffer, two checks:
 * - interrupts must still be on after the radio's interrupt handler ran;
 * - a message that arrives while the driver is talking to the radio must still be fetched.
 *
 * No radio is needed. Core 1 drives the (unconnected) interrupt pin; the SPI input is pulled low for that moment, so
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
static volatile bool dropDuringTransfer = false;
static volatile bool dropArmed = false;
static volatile bool droppedDuringTransfer = false;

static void onReceive(void)
{
	callbacks++;
	gpio_pull_up(PIN_RADIO_MISO);
}

// Reading the message makes the radio release its interrupt line
static void onReceiveAndRelease(void)
{
	callbacks++;
	gpio_set_dir(MY_RF24_IRQ_PIN, false);
	gpio_pull_up(PIN_RADIO_MISO);
}

static bool interruptsLeftOff(void)
{
	uint32_t primask;
	__asm volatile("mrs %0, primask" : "=r"(primask));
	__asm volatile("cpsie i");
	return primask & 1u;
}

// A message arrives during a transfer. The radio then holds the line low until the message is read, so there is no
// second edge to hope for
static void testArrivalDuringTransfer(void)
{
	RF24_registerReceiveCallback(onReceiveAndRelease);
	gpio_pull_up(MY_RF24_IRQ_PIN);
	gpio_pull_up(PIN_RADIO_MISO);
	busy_wait_us_32(1000);
	callbacks = 0;
	droppedDuringTransfer = false;
	dropArmed = false;
	dropDuringTransfer = true;
	while (!dropArmed) {
	}
	gpio_pull_down(PIN_RADIO_MISO); // a message is waiting
	(void)RF24_readByteRegister(RF24_REG_FIFO_STATUS);
	for (uint32_t i = 0; i < 20; i++) {
		(void)transportDataAvailable(); // the library calls this in every pass of its loop
		busy_wait_us_32(1000);
	}
	const bool off = interruptsLeftOff();
	gpio_set_dir(MY_RF24_IRQ_PIN, false);
	gpio_pull_up(PIN_RADIO_MISO);
	Serial1.printf("%s rf24_message_during_transfer_is_fetched callbacks=%lu line_low_during_transfer=%d off=%d\r\n",
	               (callbacks > 0 && droppedDuringTransfer && !off) ? "PASS" : "FAIL", callbacks, droppedDuringTransfer, off);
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

	testArrivalDuringTransfer();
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
	if (dropDuringTransfer) {
		dropArmed = true;
		while (gpio_get(MY_RF24_CS_PIN)) {
		}
		gpio_put(MY_RF24_IRQ_PIN, false);
		gpio_set_dir(MY_RF24_IRQ_PIN, true); // stays low until the message is read
		droppedDuringTransfer = !gpio_get(MY_RF24_CS_PIN);
		dropDuringTransfer = false;
	}
}
