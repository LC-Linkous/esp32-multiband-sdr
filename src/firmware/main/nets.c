// SPDX-License-Identifier: GPL-3.0-only
/*
 * Reception of 802.11 frames and Bluetooth LE advertisements through the
 * decoders of the chip. Beacons, probe responses and advertisements are
 * reported once per sender and turn.
 */
#include "nets.h"
#include "esp_bt.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <string.h>

#define ID_LEN 6 /* MAC address, bytes */
#define MET_MAX 64
#define QUEUE_LEN 40

/* 802.11 frame header, lengths in bytes. */
#define WIFI_CHECKSUM 4
#define WIFI_SHORTEST 10
#define WIFI_TYPE 0x0c
#define WIFI_TYPE_DATA 0x08
#define WIFI_BEACON 0x80
#define WIFI_PROBE_ANSWER 0x50
#define WIFI_BSSID 16
#define WIFI_MIN_LEN 38

/* Bluetooth host controller interface (HCI). */
#define HCI_COMMAND 1
#define HCI_EVENT 4
#define HCI_COMMAND_COMPLETE 0x0e
#define HCI_LE_EVENT 0x3e
#define HCI_LE_REPORT 2
#define HCI_SET_EVENTS 0x0c01
#define HCI_RESET 0x0c03
#define HCI_LE_SET_EVENTS 0x2001
#define HCI_LE_SCAN_SETUP 0x200b
#define HCI_LE_SCAN 0x200c
#define BLE_DATA_MAX 31

static QueueHandle_t queue;
static unsigned int now_mhz;

/* Senders already reported in the current turn. */
static uint8_t met[MET_MAX][ID_LEN];
static unsigned int nmet;

/* Incremented by the receive callbacks, read by the main task after a turn. */
unsigned int nets_heard;

static bool was_met(const uint8_t *who)
{
	for (unsigned int i = 0; i < nmet; i++) {
		if (!memcmp(met[i], who, ID_LEN))
			return true;
	}
	return false;
}

/* Queue a packet unless its sender was already reported in this turn. */
static void add(int kind, const uint8_t *who, int rssi, unsigned int more,
		const uint8_t *data, unsigned int len)
{
	/* One buffer is sufficient: Wi-Fi and Bluetooth alternate. */
	static struct packet p = { .magic = PACKET_MAGIC };

	nets_heard++;
	if (was_met(who))
		return;
	p.mhz = now_mhz;
	p.len = len < sizeof(p.data) ? len : sizeof(p.data);
	p.kind = kind;
	p.rssi = rssi;
	p.more = more;
	memset(p.data, 0, sizeof(p.data));
	memcpy(p.data, data, p.len);
	/* If the queue is full, the sender is reported with its next packet. */
	if (xQueueSend(queue, &p, 0) && nmet < MET_MAX)
		memcpy(met[nmet++], who, ID_LEN);
}

static void queue_init(void)
{
	if (!queue)
		queue = xQueueCreate(QUEUE_LEN, sizeof(struct packet));
}

/**
 * nets_turn() - start a new turn and clear the list of reported senders
 * @mhz: channel frequency to report in the packets
 */
void nets_turn(unsigned int mhz)
{
	now_mhz = mhz;
	nmet = 0;
	nets_heard = 0;
}

/**
 * nets_get() - wait for the next packet
 * @p: destination
 * @ms: timeout, ms
 *
 * Return: false on timeout.
 */
bool nets_get(struct packet *p, int ms)
{
	return xQueueReceive(queue, p, pdMS_TO_TICKS(ms));
}

/* Beacons and probe responses contain the network name (SSID). */
static void on_wifi(void *buf, wifi_promiscuous_pkt_type_t type)
{
	const wifi_promiscuous_pkt_t *w = buf;
	const uint8_t *frame = w->payload;
	const int len = (int)w->rx_ctrl.sig_len - WIFI_CHECKSUM;

	if (type != WIFI_PKT_MGMT || len < WIFI_MIN_LEN)
		return;
	if (frame[0] != WIFI_BEACON && frame[0] != WIFI_PROBE_ANSWER)
		return;
	add(PACKET_WIFI, frame + WIFI_BSSID, w->rx_ctrl.rssi, 0, frame, len);
}

/* Report every frame. Data frames are truncated to the header. */
static void on_frame(void *buf, wifi_promiscuous_pkt_type_t type)
{
	static struct packet p = { .magic = PACKET_MAGIC,
				   .kind = PACKET_FRAME };
	const wifi_promiscuous_pkt_t *w = buf;
	const int len = (int)w->rx_ctrl.sig_len - WIFI_CHECKSUM;
	int used = len;

	if (type == WIFI_PKT_MISC || len < WIFI_SHORTEST)
		return;
	nets_heard++;
	if ((w->payload[0] & WIFI_TYPE) == WIFI_TYPE_DATA &&
	    used > PACKET_DATA_HEAD)
		used = PACKET_DATA_HEAD;
	if (used > (int)sizeof(p.data))
		used = sizeof(p.data);
	p.mhz = now_mhz;
	p.len = len;
	p.rssi = w->rx_ctrl.rssi;
	p.more = w->rx_ctrl.rate | w->rx_ctrl.cur_bb_format << 8;
	memset(p.data, 0, sizeof(p.data));
	memcpy(p.data, w->payload, used);
	xQueueSend(queue, &p, 0);
}

/* nets_frames() - report all 802.11 frames until nets_wifi(false) */
void nets_frames(void)
{
	const wifi_promiscuous_filter_t all = {
		.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT |
			       WIFI_PROMIS_FILTER_MASK_CTRL |
			       WIFI_PROMIS_FILTER_MASK_DATA,
	};
	const wifi_promiscuous_filter_t all_control = {
		.filter_mask = WIFI_PROMIS_CTRL_FILTER_MASK_ALL,
	};

	queue_init();
	esp_wifi_set_promiscuous_filter(&all);
	esp_wifi_set_promiscuous_ctrl_filter(&all_control);
	esp_wifi_set_promiscuous_rx_cb(on_frame);
}

/**
 * nets_wifi() - start or stop reporting 802.11 networks
 * @on: true to start
 */
void nets_wifi(bool on)
{
	const wifi_promiscuous_filter_t only_management = {
		.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT,
	};

	queue_init();
	esp_wifi_set_promiscuous_filter(&only_management);
	esp_wifi_set_promiscuous_rx_cb(on ? on_wifi : NULL);
}

/*
 * Bluetooth LE. The controller is accessed directly through HCI, without a host
 * stack, to save memory.
 */
static SemaphoreHandle_t command_done;

/* Required by the controller. Unused, command() polls for readiness instead. */
static void on_ble_ready(void)
{
}

/*
 * Layout of an advertising report: event type, address type, address (LSB
 * first), data length, data, RSSI.
 */
static void on_ble_reports(const uint8_t *p, const uint8_t *end, int count)
{
	uint8_t out[ID_LEN + BLE_DATA_MAX];

	for (int k = 0; k < count && p + 10 <= end; k++) {
		const int len = p[8];
		const int used = len > BLE_DATA_MAX ? BLE_DATA_MAX : len;

		if (p + 10 + len > end)
			break;
		for (int i = 0; i < ID_LEN; i++)
			out[i] = p[7 - i];
		memcpy(out + ID_LEN, p + 9, used);
		add(PACKET_BLE, out, (int8_t)p[9 + len], p[1], out,
		    ID_LEN + used);
		p += 10 + len;
	}
}

static int on_ble(uint8_t *d, uint16_t n)
{
	if (n < 4 || d[0] != HCI_EVENT)
		return 0;
	if (d[1] == HCI_COMMAND_COMPLETE)
		xSemaphoreGive(command_done);
	if (n > 4 && d[1] == HCI_LE_EVENT && d[3] == HCI_LE_REPORT)
		on_ble_reports(d + 5, d + n, d[4]);
	return 0;
}

/* Send a command and wait for its completion. Return: false on timeout. */
static bool command(unsigned int op, const uint8_t *arg, int n)
{
	uint8_t c[40] = { HCI_COMMAND, op & 255, op >> 8, n };

	memcpy(c + 4, arg, n);
	for (int i = 0; !esp_vhci_host_check_send_available(); i++) {
		if (i > 50)
			return false;
		vTaskDelay(1);
	}
	xSemaphoreTake(command_done, 0);
	esp_vhci_host_send_packet(c, 4 + n);
	return xSemaphoreTake(command_done, pdMS_TO_TICKS(500));
}

static bool ble_start(void)
{
	static const esp_vhci_host_callback_t callbacks = {
		on_ble_ready,
		on_ble,
	};
	static const uint8_t all_events[8] = {
		255, 255, 255, 255, 255, 255, 255, 63,
	};
	static const uint8_t only_reports[8] = { 2 };
	esp_bt_controller_config_t c = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
	esp_err_t e;

	command_done = xSemaphoreCreateBinary();
	e = esp_bt_controller_init(&c);
	if (!e)
		e = esp_bt_controller_enable(ESP_BT_MODE_BLE);
	if (!e)
		e = esp_vhci_host_register_callback(&callbacks);
	if (e) {
		printf("bluetooth: %s\n", esp_err_to_name(e));
		return false;
	}
	if (!command(HCI_RESET, all_events, 0) ||
	    !command(HCI_SET_EVENTS, all_events, 8) ||
	    !command(HCI_LE_SET_EVENTS, only_reports, 8)) {
		printf("bluetooth: no response from the controller\n");
		return false;
	}
	return true;
}

/**
 * nets_ble() - start or stop reporting Bluetooth LE advertisements
 * @on: true to start
 *
 * The controller is initialized on first use. A failed initialization is not
 * repeated.
 *
 * Return: false if the controller is not available or does not respond.
 */
bool nets_ble(bool on)
{
	static enum { BLE_OFF, BLE_RUNS, BLE_BROKEN } state;
	/* Passive scan. Interval and window are 30 ms: continuous reception. */
	static const uint8_t setup[] = { 0, 48, 0, 48, 0, 0, 0 };
	const uint8_t scan[] = { on, 0 };

	queue_init();
	if (state == BLE_OFF) {
		if (!on)
			return true;
		state = ble_start() ? BLE_RUNS : BLE_BROKEN;
	}
	if (state == BLE_BROKEN)
		return false;
	if (on)
		command(HCI_LE_SCAN_SETUP, setup, sizeof(setup));
	return command(HCI_LE_SCAN, scan, sizeof(scan));
}
