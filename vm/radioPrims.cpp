/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Copyright 2019 John Maloney, Bernat Romagosa, and Jens Mönig

// radioPrims.cpp - Primitives for the BBC micro:bit radio
// John Maloney, February 2019

#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mem.h"
#include "interp.h"

// MakeCode Packet Types

#define MAKECODE_PACKET_INTEGER 0
#define MAKECODE_PACKET_PAIR 1
#define MAKECODE_PACKET_STRING 2
#define MAKECODE_PACKET_DOUBLE 4
#define MAKECODE_PACKET_DOUBLE_PAIR 5

// Variables

static int radioSignalStrength = -999;
static uint32 receivedMessageSenderID = 0;
static int receivedMessageType = -1;
static int receivedInteger = 0;
static char receivedString[20];

#if (defined(NRF51) || defined(NRF52))

#if defined(NRF51)
	#include <nrf51.h>
	#include <nrf51_bitfields.h>
#else
	#include <nrf52.h>
	#include <nrf52_bitfields.h>
#endif

#if defined(USE_NIMBLE)
	#include <NimBLEDevice.h>
#endif

#define PACKET_SIZE 32
#define MAX_PACKETS 4 // number of packets in the receive buffer; must be a power of 2
static uint8_t receiveBuffer[MAX_PACKETS * PACKET_SIZE];

static uint8_t radioInitialized = false;
static uint8_t receivedPacketCount = 0;
static uint8_t packetIndex = 0; // index of current packet buffer (0..(MAX_PACKETS - 1)

// Radio Setup

static void startReceiving() {
	// Enable receive mode
	NRF_RADIO->EVENTS_READY = 0;
	NRF_RADIO->TASKS_RXEN = 1;
	while (NRF_RADIO->EVENTS_READY == 0);

	// Start receiving
	NRF_RADIO->EVENTS_END = 0;
	NRF_RADIO->TASKS_START = 1;

	// Enable receive interrupts
	NVIC_ClearPendingIRQ(RADIO_IRQn);
	NVIC_EnableIRQ(RADIO_IRQn);
}

static void disableRadio() {
	// Turn off the radio hardware (either trasmit or receive mode).
	NVIC_DisableIRQ(RADIO_IRQn);
	NRF_RADIO->EVENTS_DISABLED = 0;
	NRF_RADIO->TASKS_DISABLE = 1;
	while (NRF_RADIO->EVENTS_DISABLED == 0);
}

static void MB_RADIO_IRQHandler(void); // forward reference

static void initializeRadio() {
	// Set up the Nordic radio for peer-to-peer communication.
	// The radio configuration is interoperable with the micro:bit DAL radio commands.

	if (radioInitialized) return;
	BLE_stop();
	#if defined(USE_NIMBLE)
		ble_npl_hw_set_isr(RADIO_IRQn, MB_RADIO_IRQHandler);
	#endif

	// start high-frequency clock, needed by the radio
	NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
	NRF_CLOCK->TASKS_HFCLKSTART = 1;
	while (NRF_CLOCK->EVENTS_HFCLKSTARTED == 0);

	// start radio with default power, frequency, and bitrate.
	NRF_RADIO->TXPOWER = 0; // level 6 = 0 dB
	NRF_RADIO->FREQUENCY = 7;
	NRF_RADIO->MODE = RADIO_MODE_MODE_Nrf_1Mbit;

	// Use micro:bit DAL/MakeCode addressing scheme:
	// All devices use the same 32-bit base address (ASCII "uBit"). The full 400bit address
	// combines base address with an 8-bit "group" ID. All micro:bits with the same group ID
	// receive each other's broadcasts.
	NRF_RADIO->BASE0 = 0x75626974;
	NRF_RADIO->PREFIX0 = (uint32_t) 0; // default to group 0
	NRF_RADIO->TXADDRESS = 0;
	NRF_RADIO->RXADDRESSES = 1;

	// packet layout settings:
	NRF_RADIO->PCNF0 = 0x00000008; // no S0 or S1 fields, 8-bit length field
	NRF_RADIO->PCNF1 = 0x02040000 | PACKET_SIZE; // enable whitening, 4-byte base address, max packet size

	// use 16bit CRC; exclude address from CRC
	NRF_RADIO->CRCCNF = RADIO_CRCCNF_LEN_Two;
	NRF_RADIO->CRCINIT = 0xFFFF;
	NRF_RADIO->CRCPOLY = 0x11021;

	// random seed for data whitening algorithm (must be non-zero)
	NRF_RADIO->DATAWHITEIV = 0x18;

	// issue interrupt when a task completes (e.g. send/receive)
	NRF_RADIO->INTENSET = 0x00000008;
	NRF_RADIO->SHORTS |= RADIO_SHORTS_ADDRESS_RSSISTART_Msk;

	// set pointer to receive buffer for DMA
	NRF_RADIO->PACKETPTR = (uint32_t) receiveBuffer;

	startReceiving();
	radioInitialized = true;
}

// Radio Interrupt Handler

static void MB_RADIO_IRQHandler(void) {
	if (NRF_RADIO->EVENTS_READY) {
		// READY event: start the receiver and wait for the END event

		NRF_RADIO->EVENTS_READY = 0;
		NRF_RADIO->TASKS_START = 1;
	}
	if (NRF_RADIO->EVENTS_END) {
		// END event: a packet has been received

		NRF_RADIO->EVENTS_END = 0;
		if (NRF_RADIO->CRCSTATUS == 1) {
			int sample = (int) NRF_RADIO->RSSISAMPLE; // RSSI for this packet
			radioSignalStrength = -sample;

			if (receivedPacketCount < MAX_PACKETS) receivedPacketCount++;
			packetIndex = (packetIndex + 1) % MAX_PACKETS; // receive into next packet buffer
			NRF_RADIO->PACKETPTR = (uint32_t) &receiveBuffer[packetIndex * PACKET_SIZE];
		} else { // bad CRC; ignore this packet
			radioSignalStrength = 0;
		}

		// restart the receiver
		NRF_RADIO->TASKS_START = 1;
	}
}

#if !defined(USE_NIMBLE)
	// In the Nimble configuration, the interrupt handler is switched between Nimble and
	// the MicroBlocks radio hander using ble_npl_hw_set_isr().
	// In the non-Nimble configuration, this RADIO_IRQHandler always calls MB_RADIO_IRQHandler.

	extern "C" void RADIO_IRQHandler(void) { MB_RADIO_IRQHandler(); }
#endif

// Radio Functions

static void setGroup(int groupID) {
	// Set our radio group ID (0-255). Receive only packets with this groupID.

	if ((groupID < 0) || (groupID > 255)) return;
	if (!radioInitialized) initializeRadio();
	NRF_RADIO->PREFIX0 = (uint32_t) groupID;
}

static void setPower(int level) {
	// Set the transmit power level (0-7) using the micro:bit DAL power level scheme.

	const int8_t powerLevels[] = {-30, -20, -16, -12, -8, -4, 0, 4};

	if ((level < 0) || (level > 7)) return;
	if (!radioInitialized) initializeRadio();
	NRF_RADIO->TXPOWER = (uint32_t) powerLevels[level];
}

static void setChannel(int channel) {
	// Set the radio channel (center frequency). The argument (0-83) maps to frequencies
	// 2400 to 2483 MHz in 1 MHz increments.

	if ((channel < 0) || (channel > 83)) return;
	if (!radioInitialized) initializeRadio();

	disableRadio(); // must turn off radio to change channel
	NRF_RADIO->FREQUENCY = (uint32_t) channel;
	startReceiving();
}

static int receivePacket(uint8_t *packet) {
	if (!radioInitialized) initializeRadio();
	if (receivedPacketCount <= 0) return false;

	int readIndex = (packetIndex - receivedPacketCount) & (MAX_PACKETS - 1);
	memcpy(packet, &receiveBuffer[readIndex * PACKET_SIZE], 32);
	receivedPacketCount--;

	return true;
}

static void sendPacket(uint8_t *packet) {
	// Transmit the given 32-byte packet. Block until transmission is complete.
	// Note: The radio can do only one thing at at time; we need to stop receiving to transmit.

	if (packet == NULL) return;

	if (!radioInitialized) initializeRadio();
	disableRadio();

	// set the transmit packet
	NRF_RADIO->PACKETPTR = (uint32_t) packet;

	// switch to transmit mode
	NRF_RADIO->EVENTS_READY = 0;
	NRF_RADIO->TASKS_TXEN = 1;
	while (NRF_RADIO->EVENTS_READY == 0);

	// start transmission and wait until packet has been sent
	NRF_RADIO->EVENTS_END = 0;
	NRF_RADIO->TASKS_START = 1;

	while (NRF_RADIO->EVENTS_END == 0);

	// restore the receive packet
	NRF_RADIO->PACKETPTR = (uint32_t) &receiveBuffer[packetIndex * PACKET_SIZE];

	disableRadio(); // disable the transmitter
	startReceiving();
}

static int receiveMakeCodeMessage() {
	// Read the next incoming packet, if any. If a packet is received and it is a MakeCode
	// message, extract the data from it and return true. Otherwise, return false.

	uint8_t packet[32];

	if (!radioInitialized) initializeRadio();
	if (!receivePacket(packet)) return false; // no packet received

	int len = packet[0];
	if ((len < 12) || (1 != packet[1]) || (1 != packet[3])) return false; // not a MakeCode packet

	// clear old received values
	receivedInteger = 0;
	receivedString[0] = '\0';
	char *src = NULL;
	int maxStringLen = 19;
	int stringLength = 0;
	double dbl;

	receivedMessageType = packet[4];
	receivedMessageSenderID = (packet[12] << 24) | (packet[11] << 16) | (packet[10] << 8) | packet[9];

	if (MAKECODE_PACKET_INTEGER == receivedMessageType) { // integer
		receivedInteger = (packet[16] << 24) | (packet[15] << 16) | (packet[14] << 8) | packet[13];
	} else if (MAKECODE_PACKET_PAIR == receivedMessageType) { // string-integer pair
		receivedInteger = (packet[16] << 24) | (packet[15] << 16) | (packet[14] << 8) | packet[13];
		stringLength = packet[17];
		src = (char *) &packet[18];
		maxStringLen = 32 - 18;
	} else if (MAKECODE_PACKET_STRING == receivedMessageType) { // string
		stringLength = packet[13];
		src = (char *) &packet[14];
		maxStringLen = 32 - 14;
	} else if (MAKECODE_PACKET_DOUBLE == receivedMessageType) { // double
		memcpy(&dbl, &packet[13], sizeof(dbl));
		receivedInteger = (int) rint(dbl);
	} else if (MAKECODE_PACKET_DOUBLE_PAIR == receivedMessageType) { // string-double pair
		memcpy(&dbl, &packet[13], sizeof(dbl));
		receivedInteger = (int) rint(dbl);
		stringLength = packet[21];
		src = (char *) &packet[22];
		maxStringLen = 32 - 22;
	}

	// copy string into receivedString
	if (stringLength > maxStringLen) stringLength = maxStringLen;
	if (stringLength > 19) stringLength = 19;
	for (int i = 0; i < stringLength; i++) receivedString[i] = *src++;
	receivedString[stringLength] = '\0'; // null terminator

	return true;
}

static uint32 deviceID() {
	// Return the NRF51/52 device ID truncated to 31 bits to fit into a integer object.

	return NRF_FICR->DEVICEID[0];
}

static void initMakeCodePacket(uint8_t *packet, int makeCodePacketType, int packetLength) {
	uint32 timestamp = millisecs();
	uint32 id = deviceID();

	packet[0] = packetLength;
	packet[1] = 1; // protocol
	packet[2] = 0; // group (always 0)
	packet[3] = 1; // version
	packet[4] = makeCodePacketType;

	// 4-byte timestamp, LSB byte order
	packet[5] = timestamp & 255;
	packet[6] = (timestamp >> 8) & 255;
	packet[7] = (timestamp >> 16) & 255;
	packet[8] = (timestamp >> 24) & 255;

	// 4-byte micro:bit ID, LSB byte order
	packet[9] = id & 255;
	packet[10] = (id >> 8) & 255;
	packet[11] = (id >> 16) & 255;
	packet[12] = (id >> 24) & 255;
}

void resetRadio() {
	// called by softReset to restore radio defaults

	if (!radioInitialized) return; // do nothing if radio has not been initialized

	setChannel(7);
	setGroup(0);
	setPower(6);
}


// primitives

static OBJ primDisableRadio(int argCount, OBJ *args) {
	if (!radioInitialized) return falseObj;
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	disableRadio();
	radioInitialized = false;
	return falseObj;
}

static OBJ primMessageReceived(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	return receiveMakeCodeMessage() ? trueObj : falseObj;
}

static OBJ primPacketReceive(int argCount, OBJ *args) {
	// If a packet has been received, copy it into supplied 32 element list and return true.
	// Otherwise, return false.

	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && IS_TYPE(args[0], ListType) && (obj2int(FIELD(args[0], 0)) >= 32)) {
		OBJ arg0 = args[0];
		uint8_t packet[32];
		int gotData = receivePacket(packet);
		if (!gotData) return falseObj; // no packet received
		int packetLen = packet[0];
		for (int i = 0; i < 32; i++) {
			FIELD(arg0, i + 1) = (i <= packetLen) ? int2obj(packet[i]) : int2obj(0);
		}
		receivedMessageSenderID = (packet[12] << 24) | (packet[11] << 16) | (packet[10] << 8) | packet[9];
		return trueObj;
	}
	return falseObj;
}

static OBJ primPacketSend(int argCount, OBJ *args) {
	// Send the given 32-element list as a 32-byte packet.

	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && IS_TYPE(args[0], ListType) && (obj2int(FIELD(args[0], 0)) >= 32)) {
		OBJ arg0 = args[0];
		uint8_t packet[32];
		for (int i = 0; i < 32; i++) {
			OBJ item = FIELD(arg0, i + 1);
			packet[i] = isInt(item) ? obj2int(item) : 0;
		}
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodeInteger(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && isInt(args[0])) {
		int n = obj2int(args[0]);
		uint8_t packet[32];
		initMakeCodePacket(packet, MAKECODE_PACKET_INTEGER, 16);
		packet[13] = n & 255;
		packet[14] = (n >> 8) & 255;
		packet[15] = (n >> 16) & 255;
		packet[16] = (n >> 24) & 255;
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodePair(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 1) && IS_TYPE(args[0], StringType) && isInt(args[1])) {
		char *s = obj2str(args[0]);
		int n = obj2int(args[1]);
		int len = strlen(s);
		if (len > 14) len = 14;
		uint8_t packet[32];
		initMakeCodePacket(packet, MAKECODE_PACKET_PAIR, 17 + len);
		packet[13] = n & 255;
		packet[14] = (n >> 8) & 255;
		packet[15] = (n >> 16) & 255;
		packet[16] = (n >> 24) & 255;
		packet[17] = len;
		for (int i = 0; i < len; i++) {
			packet[18 + i] = s[i];
		}
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodeString(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && IS_TYPE(args[0], StringType)) {
		char *s = obj2str(args[0]);
		int len = strlen(s);
		if (len > 18) len = 18;
		uint8_t packet[32];
		initMakeCodePacket(packet, MAKECODE_PACKET_STRING, 13 + len);
		packet[13] = len;
		for (int i = 0; i < len; i++) {
			packet[14 + i] = s[i];
		}
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSetChannel(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && isInt(args[0])) {
		setChannel(obj2int(args[0]));
	}
	return falseObj;
}

static OBJ primSetGroup(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && isInt(args[0])) {
		setGroup(obj2int(args[0]));
	}
	return falseObj;
}

static OBJ primSetPower(int argCount, OBJ *args) {
	if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);

	if ((argCount > 0) && isInt(args[0])) {
		setPower(obj2int(args[0]));
	}
	return falseObj;
}

static OBJ primDeviceID(int argCount, OBJ *args) {
	char s[10];
	sprintf(s, "%08x", deviceID());
	return newStringFromBytes(s, 8);
}

#elif defined(BITSFLOW) && defined(ARDUINO_ARCH_ESP32)

// Micro:bit-style radio over ESP-NOW for BitsFlow (ESP32-S3)
// Wire frame: [RADIO_ESPNOW_MAGIC (0xB5), group (0-255), 32-byte MakeCode packet]
// Also accepts raw ESP-NOW string frames (e.g. from BitsFlow MicroPython radio.send()).

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define PACKET_SIZE 32
#define MAX_PACKETS 4 // must be a power of 2
#define RADIO_ESPNOW_MAGIC 0xB5
#define RADIO_ESPNOW_HDR_LEN 2

static uint8_t receiveBuffer[MAX_PACKETS * PACKET_SIZE];
static uint8_t radioBroadcastAddr[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static uint8_t radioInitialized = false;
static uint8_t radioGroup = 0;
static int radioChannel = 7; // default micro:bit channel (maps to WiFi channel 7)
static volatile uint8_t receivedPacketCount = 0;
static volatile uint8_t packetIndex = 0;
static portMUX_TYPE radioMux = portMUX_INITIALIZER_UNLOCKED;

static uint32 deviceID() {
	// Return lower 32 bits of the ESP32-S3 eFuse MAC as a unique board ID.
	return (uint32)(ESP.getEfuseMac() & 0xFFFFFFFFULL);
}

static int mapRadioChannelToWiFi(int channel) {
	if ((channel >= 1) && (channel <= 13)) return channel;
	if (channel < 0) channel = 0;
	return (channel % 13) + 1;
}

static void pushRadioPacket(const uint8_t *packet) {
	portENTER_CRITICAL(&radioMux);
	if (receivedPacketCount < MAX_PACKETS) {
		memcpy(&receiveBuffer[packetIndex * PACKET_SIZE], packet, PACKET_SIZE);
		packetIndex = (packetIndex + 1) & (MAX_PACKETS - 1);
		receivedPacketCount++;
		radioSignalStrength = -50; // IDF 4.4 esp_now_recv_cb_t does not expose rx_ctrl->rssi
	}
	portEXIT_CRITICAL(&radioMux);
}

void bitsflowRadioOnEspNowRecv(const uint8_t *mac_addr, const uint8_t *data, int len) {
	if (!radioInitialized || (data == NULL) || (len <= 0)) return;

	if ((len >= RADIO_ESPNOW_HDR_LEN + 1) && (data[0] == RADIO_ESPNOW_MAGIC)) {
		// MicroBlocks radio frame: check group match
		if (data[1] != radioGroup) return;
		uint8_t packet[PACKET_SIZE];
		memset(packet, 0, sizeof(packet));
		int copyLen = len - RADIO_ESPNOW_HDR_LEN;
		if (copyLen > PACKET_SIZE) copyLen = PACKET_SIZE;
		memcpy(packet, data + RADIO_ESPNOW_HDR_LEN, copyLen);
		pushRadioPacket(packet);
		return;
	}

	// Ignore MicroBlocks netPrims ESP-NOW frames (header 0x22)
	if ((len >= 2) && (data[0] == 0x22)) return;

	// Interop: raw ESP-NOW string payload (e.g. BitsFlow MicroPython radio.send())
	int strLen = len;
	if (strLen > 18) strLen = 18;
	uint8_t packet[PACKET_SIZE];
	memset(packet, 0, sizeof(packet));
	packet[0] = 13 + strLen;
	packet[1] = 1; // protocol
	packet[2] = radioGroup;
	packet[3] = 1; // version
	packet[4] = MAKECODE_PACKET_STRING;
	uint32 ts = millisecs();
	packet[5] = ts & 255;
	packet[6] = (ts >> 8) & 255;
	packet[7] = (ts >> 16) & 255;
	packet[8] = (ts >> 24) & 255;
	if (mac_addr != NULL) {
		packet[9] = mac_addr[5];
		packet[10] = mac_addr[4];
		packet[11] = mac_addr[3];
		packet[12] = mac_addr[2];
	}
	packet[13] = strLen;
	memcpy(&packet[14], data, strLen);
	pushRadioPacket(packet);
}

static void addBroadcastPeer(int wifiChan) {
	esp_now_del_peer(radioBroadcastAddr);
	esp_now_peer_info_t peerInfo;
	memset(&peerInfo, 0, sizeof(peerInfo));
	memcpy(peerInfo.peer_addr, radioBroadcastAddr, 6);
	peerInfo.ifidx = (WIFI_AP == WiFi.getMode()) ? WIFI_IF_AP : WIFI_IF_STA;
	peerInfo.channel = (WL_CONNECTED == WiFi.status()) ? 0 : wifiChan;
	peerInfo.encrypt = false;
	esp_now_add_peer(&peerInfo);
}

static void initializeRadio() {
	if (radioInitialized) return;

	if (WiFi.status() != WL_CONNECTED) {
		WiFi.mode(WIFI_STA);
		WiFi.disconnect();
	}

	int wifiChan = (WL_CONNECTED == WiFi.status()) ? WiFi.channel() : mapRadioChannelToWiFi(radioChannel);
	if (WL_CONNECTED != WiFi.status()) {
		esp_wifi_set_channel(wifiChan, WIFI_SECOND_CHAN_NONE);
	}

	esp_err_t err = esp_now_init();
	if ((err != ESP_OK) && (err != ESP_ERR_ESPNOW_EXIST)) {
		outputString("Failed to initialize ESP-NOW for radio");
		return;
	}

	addBroadcastPeer(wifiChan);
	esp_now_register_recv_cb(bitsflowRadioOnEspNowRecv);

	portENTER_CRITICAL(&radioMux);
	receivedPacketCount = 0;
	packetIndex = 0;
	portEXIT_CRITICAL(&radioMux);

	radioInitialized = true;
}

static void disableRadio() {
	if (!radioInitialized) return;
	radioInitialized = false;
	portENTER_CRITICAL(&radioMux);
	receivedPacketCount = 0;
	packetIndex = 0;
	portEXIT_CRITICAL(&radioMux);
}

static void setGroup(int groupID) {
	if ((groupID < 0) || (groupID > 255)) return;
	if (!radioInitialized) initializeRadio();
	radioGroup = (uint8_t) groupID;
}

static void setPower(int level) {
	// Map micro:bit power level (0-7) to ESP32 TX power (in 0.25 dBm units: 8..80 = 2..20 dBm)
	const int8_t powerLevels[8] = {8, 16, 28, 40, 52, 60, 72, 80};
	if ((level < 0) || (level > 7)) return;
	if (!radioInitialized) initializeRadio();
	esp_wifi_set_max_tx_power(powerLevels[level]);
}

static void setChannel(int channel) {
	if ((channel < 0) || (channel > 83)) return;
	radioChannel = channel;
	if (!radioInitialized) initializeRadio();
	if (WL_CONNECTED == WiFi.status()) return; // follow connected AP channel

	int wifiChan = mapRadioChannelToWiFi(channel);
	esp_wifi_set_channel(wifiChan, WIFI_SECOND_CHAN_NONE);
	addBroadcastPeer(wifiChan);
}

static int receivePacket(uint8_t *packet) {
	if (!radioInitialized) initializeRadio();
	int gotPacket = false;
	portENTER_CRITICAL(&radioMux);
	if (receivedPacketCount > 0) {
		int readIndex = (packetIndex - receivedPacketCount) & (MAX_PACKETS - 1);
		memcpy(packet, &receiveBuffer[readIndex * PACKET_SIZE], PACKET_SIZE);
		receivedPacketCount--;
		gotPacket = true;
	}
	portEXIT_CRITICAL(&radioMux);
	return gotPacket;
}

static void sendPacket(uint8_t *packet) {
	if (packet == NULL) return;
	if (!radioInitialized) initializeRadio();

	uint8_t frame[RADIO_ESPNOW_HDR_LEN + PACKET_SIZE];
	frame[0] = RADIO_ESPNOW_MAGIC;
	frame[1] = radioGroup;
	memcpy(frame + RADIO_ESPNOW_HDR_LEN, packet, PACKET_SIZE);

	esp_now_send(radioBroadcastAddr, frame, sizeof(frame));
}

static int receiveMakeCodeMessage() {
	uint8_t packet[PACKET_SIZE];
	if (!radioInitialized) initializeRadio();
	if (!receivePacket(packet)) return false;

	int len = packet[0];
	if ((len < 12) || (1 != packet[1]) || (1 != packet[3])) return false;

	receivedInteger = 0;
	receivedString[0] = '\0';
	char *src = NULL;
	int maxStringLen = 19;
	int stringLength = 0;
	double dbl;

	receivedMessageType = packet[4];
	receivedMessageSenderID = (packet[12] << 24) | (packet[11] << 16) | (packet[10] << 8) | packet[9];

	if (MAKECODE_PACKET_INTEGER == receivedMessageType) {
		receivedInteger = (packet[16] << 24) | (packet[15] << 16) | (packet[14] << 8) | packet[13];
	} else if (MAKECODE_PACKET_PAIR == receivedMessageType) {
		receivedInteger = (packet[16] << 24) | (packet[15] << 16) | (packet[14] << 8) | packet[13];
		stringLength = packet[17];
		src = (char *) &packet[18];
		maxStringLen = 32 - 18;
	} else if (MAKECODE_PACKET_STRING == receivedMessageType) {
		stringLength = packet[13];
		src = (char *) &packet[14];
		maxStringLen = 32 - 14;
	} else if (MAKECODE_PACKET_DOUBLE == receivedMessageType) {
		memcpy(&dbl, &packet[13], sizeof(dbl));
		receivedInteger = (int) rint(dbl);
	} else if (MAKECODE_PACKET_DOUBLE_PAIR == receivedMessageType) {
		memcpy(&dbl, &packet[13], sizeof(dbl));
		receivedInteger = (int) rint(dbl);
		stringLength = packet[21];
		src = (char *) &packet[22];
		maxStringLen = 32 - 22;
	}

	if (stringLength > maxStringLen) stringLength = maxStringLen;
	if (stringLength > 19) stringLength = 19;
	for (int i = 0; i < stringLength; i++) receivedString[i] = *src++;
	receivedString[stringLength] = '\0';

	return true;
}

static void initMakeCodePacket(uint8_t *packet, int makeCodePacketType, int packetLength) {
	memset(packet, 0, PACKET_SIZE);
	uint32 timestamp = millisecs();
	uint32 id = deviceID();

	packet[0] = packetLength;
	packet[1] = 1; // protocol
	packet[2] = radioGroup;
	packet[3] = 1; // version
	packet[4] = makeCodePacketType;

	packet[5] = timestamp & 255;
	packet[6] = (timestamp >> 8) & 255;
	packet[7] = (timestamp >> 16) & 255;
	packet[8] = (timestamp >> 24) & 255;

	packet[9] = id & 255;
	packet[10] = (id >> 8) & 255;
	packet[11] = (id >> 16) & 255;
	packet[12] = (id >> 24) & 255;
}

void resetRadio() {
	if (!radioInitialized) return;
	setChannel(7);
	setGroup(0);
	setPower(6);
}

static OBJ primDisableRadio(int argCount, OBJ *args) {
	disableRadio();
	return falseObj;
}

static OBJ primMessageReceived(int argCount, OBJ *args) {
	return receiveMakeCodeMessage() ? trueObj : falseObj;
}

static OBJ primPacketReceive(int argCount, OBJ *args) {
	if ((argCount > 0) && IS_TYPE(args[0], ListType) && (obj2int(FIELD(args[0], 0)) >= 32)) {
		OBJ arg0 = args[0];
		uint8_t packet[PACKET_SIZE];
		if (!receivePacket(packet)) return falseObj;
		int packetLen = packet[0];
		for (int i = 0; i < 32; i++) {
			FIELD(arg0, i + 1) = (i <= packetLen) ? int2obj(packet[i]) : int2obj(0);
		}
		receivedMessageSenderID = (packet[12] << 24) | (packet[11] << 16) | (packet[10] << 8) | packet[9];
		return trueObj;
	}
	return falseObj;
}

static OBJ primPacketSend(int argCount, OBJ *args) {
	if ((argCount > 0) && IS_TYPE(args[0], ListType) && (obj2int(FIELD(args[0], 0)) >= 32)) {
		OBJ arg0 = args[0];
		uint8_t packet[PACKET_SIZE];
		for (int i = 0; i < 32; i++) {
			OBJ item = FIELD(arg0, i + 1);
			packet[i] = isInt(item) ? obj2int(item) : 0;
		}
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodeInteger(int argCount, OBJ *args) {
	if ((argCount > 0) && isInt(args[0])) {
		int n = obj2int(args[0]);
		uint8_t packet[PACKET_SIZE];
		initMakeCodePacket(packet, MAKECODE_PACKET_INTEGER, 16);
		packet[13] = n & 255;
		packet[14] = (n >> 8) & 255;
		packet[15] = (n >> 16) & 255;
		packet[16] = (n >> 24) & 255;
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodePair(int argCount, OBJ *args) {
	if ((argCount > 1) && IS_TYPE(args[0], StringType) && isInt(args[1])) {
		char *s = obj2str(args[0]);
		int n = obj2int(args[1]);
		int len = strlen(s);
		if (len > 14) len = 14;
		uint8_t packet[PACKET_SIZE];
		initMakeCodePacket(packet, MAKECODE_PACKET_PAIR, 17 + len);
		packet[13] = n & 255;
		packet[14] = (n >> 8) & 255;
		packet[15] = (n >> 16) & 255;
		packet[16] = (n >> 24) & 255;
		packet[17] = len;
		for (int i = 0; i < len; i++) packet[18 + i] = s[i];
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSendMakeCodeString(int argCount, OBJ *args) {
	if ((argCount > 0) && IS_TYPE(args[0], StringType)) {
		char *s = obj2str(args[0]);
		int len = strlen(s);
		if (len > 18) len = 18;
		uint8_t packet[PACKET_SIZE];
		initMakeCodePacket(packet, MAKECODE_PACKET_STRING, 13 + len);
		packet[13] = len;
		for (int i = 0; i < len; i++) packet[14 + i] = s[i];
		sendPacket(packet);
	}
	return falseObj;
}

static OBJ primSetChannel(int argCount, OBJ *args) {
	if ((argCount > 0) && isInt(args[0])) setChannel(obj2int(args[0]));
	return falseObj;
}

static OBJ primSetGroup(int argCount, OBJ *args) {
	if ((argCount > 0) && isInt(args[0])) setGroup(obj2int(args[0]));
	return falseObj;
}

static OBJ primSetPower(int argCount, OBJ *args) {
	if ((argCount > 0) && isInt(args[0])) setPower(obj2int(args[0]));
	return falseObj;
}

static OBJ primDeviceID(int argCount, OBJ *args) {
	char s[10];
	sprintf(s, "%08x", deviceID());
	return newStringFromBytes(s, 8);
}

#else // not nrf51, nrf52, or BITSFLOW

// stubs

void resetRadio() { }
static void MB_RADIO_IRQHandler(void) { }

static OBJ primDisableRadio(int argCount, OBJ *args) { return falseObj; }
static OBJ primMessageReceived(int argCount, OBJ *args) { return falseObj; }
static OBJ primPacketReceive(int argCount, OBJ *args) { return falseObj; }
static OBJ primPacketSend(int argCount, OBJ *args) { return falseObj; }
static OBJ primSendMakeCodeInteger(int argCount, OBJ *args) { return falseObj; }
static OBJ primSendMakeCodePair(int argCount, OBJ *args) { return falseObj; }
static OBJ primSendMakeCodeString(int argCount, OBJ *args) { return falseObj; }
static OBJ primSetChannel(int argCount, OBJ *args) { return falseObj; }
static OBJ primSetGroup(int argCount, OBJ *args) { return falseObj; }
static OBJ primSetPower(int argCount, OBJ *args) { return falseObj; }
static OBJ primDeviceID(int argCount, OBJ *args) { return falseObj; }

#endif

// Additional Primitives

static OBJ primReceivedInteger(int argCount, OBJ *args) {
	#if !defined(BITSFLOW)
		if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);
	#endif

	return int2obj(receivedInteger);
}

static OBJ primReceivedMessageType(int argCount, OBJ *args) {
	#if !defined(BITSFLOW)
		if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);
	#endif

	const char *s = "other";
	if (-1 == receivedMessageType) s = "none";
	if (MAKECODE_PACKET_INTEGER == receivedMessageType) s = "number";
	if (MAKECODE_PACKET_PAIR == receivedMessageType) s = "pair";
	if (MAKECODE_PACKET_STRING == receivedMessageType) s = "string";
	if (MAKECODE_PACKET_DOUBLE == receivedMessageType) s = "number";
	if (MAKECODE_PACKET_DOUBLE_PAIR == receivedMessageType) s = "pair";

	return newStringFromBytes(s, strlen(s));
}

static OBJ primReceivedString(int argCount, OBJ *args) {
	#if !defined(BITSFLOW)
		if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);
	#endif

	return newStringFromBytes(receivedString, strlen(receivedString));
}

static OBJ primSignalStrength(int argCount, OBJ *args) {
	// Return the signal strength (RSSI) of the most recently received packet.
	// Values are negative, with higher values for stronger signals.

	#if !defined(BITSFLOW)
		if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);
	#endif
	return int2obj(radioSignalStrength);
}

static OBJ primMessageSenderID(int argCount, OBJ *args) {
	#if !defined(BITSFLOW)
		if (BLE_connected_to_IDE) return fail(cannotUseWithBLE);
	#endif

	char s[10];
	sprintf(s, "%08x", receivedMessageSenderID);
	return newStringFromBytes(s, 8);
}

static PrimEntry entries[] = {
	{"disableRadio", primDisableRadio},
	{"messageReceived", primMessageReceived},
	{"packetReceive", primPacketReceive},
	{"packetSend", primPacketSend},
	{"receivedInteger", primReceivedInteger},
	{"receivedMessageType", primReceivedMessageType},
	{"receivedString", primReceivedString},
	{"sendInteger", primSendMakeCodeInteger},
	{"sendPair", primSendMakeCodePair},
	{"sendString", primSendMakeCodeString},
	{"setChannel", primSetChannel},
	{"setGroup", primSetGroup},
	{"setPower", primSetPower},
	{"signalStrength", primSignalStrength},
	{"deviceID", primDeviceID},
	{"lastMessageID", primMessageSenderID},
};

void addRadioPrims() {
	addPrimitiveSet(RadioPrims, "radio", sizeof(entries) / sizeof(PrimEntry), entries);
}
