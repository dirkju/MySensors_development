/*
 * RF24 serial gateway with receive buffer, six checks:
 * - interrupts must still be on after the radio's interrupt handler ran;
 * - a message that arrives while the driver is talking to the radio must still be fetched;
 * - looking for such a message must end even with a dead radio;
 * - sending must not release the interrupt line of a message that still waits (Core 1 follows the SPI bus);
 * - a send must fetch such a message before it returns;
 * - a dead radio must not put empty messages into the receive buffer.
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

#define PIN_RADIO_SCK  (18)
#define PIN_RADIO_MOSI (19)
#define PIN_RADIO_MISO (20)

static volatile bool rescueArmed = false;
static volatile bool rescued = false;
static volatile bool captureArmed = false;
static volatile bool capturing = false;
static volatile int statusWritten = -1;
static volatile bool dataAfterStatusWrite = false;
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

// The interrupt line goes low during a transfer: the edge is lost, only the line is left to see
static void loseInterrupt(void)
{
	RF24_SPI.beginTransaction(SPISettings(MY_RF24_SPI_SPEED, RF24_SPI_DATA_ORDER, RF24_SPI_DATA_MODE));
	gpio_put(MY_RF24_IRQ_PIN, false);
	gpio_set_dir(MY_RF24_IRQ_PIN, true);
	RF24_SPI.endTransaction();
}

static void onReceiveFromDeadRadio(void)
{
	callbacks++;
	(void)RF24_readMessage(NULL);
}

// A dead or unpowered radio can hold the interrupt line low and read as "message waiting" for ever
static void testDeadRadio(void)
{
	RF24_registerReceiveCallback(onReceiveFromDeadRadio);
	gpio_pull_up(MY_RF24_IRQ_PIN);
	gpio_pull_down(PIN_RADIO_MISO);
	callbacks = 0;
	rescued = false;
	loseInterrupt(); // so that only the check in the loop can see it
	rescueArmed = true; // Core 1 ends the game after 500 ms
	(void)transportDataAvailable();
	rescueArmed = false;
	const uint32_t reads = callbacks;
	const bool stuck = rescued;
	gpio_set_dir(MY_RF24_IRQ_PIN, false);
	gpio_pull_up(PIN_RADIO_MISO);
	Serial1.printf("%s rf24_check_returns_with_a_dead_radio reads=%lu stuck=%d\r\n",
	               (!stuck && reads > 0) ? "PASS" : "FAIL", reads, stuck);
}

// Notes the last value written to the radio's status register
static void __not_in_flash_func(followStatusWrites)(void)
{
	while (captureArmed) {
		while (gpio_get(MY_RF24_CS_PIN) && captureArmed) {
		}
		uint32_t bytes = 0;
		uint32_t bits = 0;
		uint32_t command = 0;
		uint32_t value = 0;
		bool clock = false;
		while (!gpio_get(MY_RF24_CS_PIN)) {
			const bool now = gpio_get(PIN_RADIO_SCK);
			if (now && !clock) {
				value = (value << 1) | gpio_get(PIN_RADIO_MOSI);
				if (++bits == 8) {
					if (bytes == 0) {
						command = value;
					} else if (bytes == 1 && command == (RF24_CMD_WRITE_REGISTER | RF24_REG_STATUS)) {
						statusWritten = value;
						if (dataAfterStatusWrite) {
							gpio_pull_down(PIN_RADIO_MISO); // from here on the radio reports a waiting message
						}
					}
					bytes++;
					bits = 0;
					value = 0;
				}
			}
			clock = now;
		}
	}
}

// The interrupt line stays low while the radio's "data received" flag is set. Only reading a message may clear it
static void testSendKeepsReceiveInterrupt(void)
{
	gpio_pull_up(PIN_RADIO_MISO); // the status reads 0xFF, so the send ends at once
	statusWritten = -1;
	capturing = false;
	captureArmed = true;
	while (!capturing) {
	}
	const uint8_t data[4] = { 0 };
	(void)RF24_sendMessage(1, data, sizeof(data), false);
	captureArmed = false;
	Serial1.printf("%s rf24_send_keeps_the_receive_interrupt status_written=0x%02X\r\n",
	               (statusWritten >= 0 && !(statusWritten & _BV(RF24_RX_DR))) ? "PASS" : "FAIL", statusWritten & 0xFF);
}

// A message whose interrupt was lost just before a send must not wait for the sketch's next call into the library
static void testSendFetchesWaitingMessage(void)
{
	RF24_registerReceiveCallback(onReceiveAndRelease);
	gpio_pull_up(MY_RF24_IRQ_PIN);
	gpio_pull_up(PIN_RADIO_MISO);
	callbacks = 0;
	loseInterrupt();
	statusWritten = -1;
	dataAfterStatusWrite = true;
	capturing = false;
	captureArmed = true;
	while (!capturing) {
	}
	const uint8_t data[4] = { 0 };
	(void)RF24_sendMessage(1, data, sizeof(data), false);
	captureArmed = false;
	dataAfterStatusWrite = false;
	const uint32_t fetched = callbacks;
	gpio_set_dir(MY_RF24_IRQ_PIN, false);
	gpio_pull_up(PIN_RADIO_MISO);
	Serial1.printf("%s rf24_send_fetches_a_waiting_message callbacks=%lu\r\n",
	               fetched > 0 ? "PASS" : "FAIL", fetched);
}

static void testDeadRadioQueuesNothing(void)
{
	RF24_registerReceiveCallback(transportRxCallback);
	gpio_pull_up(MY_RF24_IRQ_PIN);
	gpio_pull_down(PIN_RADIO_MISO);
	loseInterrupt();
	rescueArmed = true;
	const bool queued = transportDataAvailable();
	rescueArmed = false;
	gpio_set_dir(MY_RF24_IRQ_PIN, false);
	gpio_pull_up(PIN_RADIO_MISO);
	uint32_t messages = 0;
	while (transportDataAvailable()) {
		uint8_t buffer[MAX_MESSAGE_SIZE];
		(void)transportReceive(buffer);
		messages++;
	}
	Serial1.printf("%s rf24_dead_radio_queues_nothing messages=%lu\r\n",
	               !queued ? "PASS" : "FAIL", messages);
}

void preHwInit()
{
	SPI.setRX(PIN_RADIO_MISO);
	SPI.setTX(PIN_RADIO_MOSI);
	SPI.setSCK(PIN_RADIO_SCK);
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
	testSendKeepsReceiveInterrupt();
	testDeadRadio();
	testSendFetchesWaitingMessage();
	testDeadRadioQueuesNothing();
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
	if (captureArmed) {
		capturing = true;
		followStatusWrites();
	}
	if (rescueArmed) {
		const uint32_t start = time_us_32();
		while (rescueArmed && time_us_32() - start < 500000u) {
		}
		if (rescueArmed) {
			rescued = true;
			gpio_pull_up(PIN_RADIO_MISO); // "nothing waiting": a loop on the radio's answer ends
			rescueArmed = false;
		}
	}
}
