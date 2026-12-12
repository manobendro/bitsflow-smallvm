/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Copyright 2018 John Maloney, Bernat Romagosa, and Jens Mönig

// sensorPrims.c - Microblocks adaptation of sensor primitives for Boardie.
// Most are just stubs. Microphone could be implemented. Tilt and acceleration
// could be implemented for mobile devices.
// Bernat Romagosa, November 2022

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "mem.h"
#include "interp.h"

#include <emscripten.h>

// Comm (stubs)
OBJ primI2cGet(OBJ *args) { return int2obj(0); }
OBJ primI2cSet(OBJ *args) { return int2obj(0); }
OBJ primSPISend(OBJ *args) { return int2obj(0); }
OBJ primSPIRecv(OBJ *args) { return int2obj(0); }
OBJ primSPIExchange(int argCount, OBJ *args) { return falseObj; }
OBJ primSPISetup(int argCount, OBJ *args) { return falseObj; }

// Touch Read (use keycodes)

static OBJ primTouchRead(int argCount, OBJ *args) {
	// instead of pins, we use keycodes
	int code = obj2int(args[0]);
	return int2obj(EM_ASM_INT({ return window.keys.get($0); }, code) ? 0 : 255);
}

// BitsFlow Simulated Sensors (BMI270, QMC5883L, PDM Mic)

OBJ primMBTiltX(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({ return (window.bitsflowSensors && window.bitsflowSensors.tiltX) || 0; }));
}
OBJ primMBTiltY(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({ return (window.bitsflowSensors && window.bitsflowSensors.tiltY) || 0; }));
}
OBJ primMBTiltZ(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({
		if (!window.bitsflowSensors) return 100;
		var x = window.bitsflowSensors.tiltX || 0;
		var y = window.bitsflowSensors.tiltY || 0;
		var z2 = Math.max(0, 10000 - x * x - y * y);
		return Math.round(Math.sqrt(z2));
	}));
}
static OBJ primAcceleration(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({
		if (!window.bitsflowSensors) return 100;
		if (window.bitsflowSensors.shakeUntil && Date.now() < window.bitsflowSensors.shakeUntil) return 320;
		var x = window.bitsflowSensors.tiltX || 0;
		var y = window.bitsflowSensors.tiltY || 0;
		var z2 = Math.max(0, 10000 - x * x - y * y);
		return Math.round(Math.sqrt(x * x + y * y + z2));
	}));
}
OBJ primMBTemp(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({ return (window.bitsflowSensors && window.bitsflowSensors.temp) || 25; }));
}
static OBJ primMicrophone(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({ return (window.bitsflowSensors && window.bitsflowSensors.loudness) || 0; }));
}
static OBJ primCompassHeading(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({ return (window.bitsflowSensors && window.bitsflowSensors.heading) || 0; }));
}
static OBJ primMagX(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({
		var h = ((window.bitsflowSensors && window.bitsflowSensors.heading) || 0) * Math.PI / 180;
		return Math.round(Math.sin(h) * 1024);
	}));
}
static OBJ primMagY(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({
		var h = ((window.bitsflowSensors && window.bitsflowSensors.heading) || 0) * Math.PI / 180;
		return Math.round(Math.cos(h) * 1024);
	}));
}
static OBJ primMagZ(int argCount, OBJ *args) { return int2obj(512); }
static OBJ primMagneticField(int argCount, OBJ *args) {
	return int2obj(EM_ASM_INT({
		var h = ((window.bitsflowSensors && window.bitsflowSensors.heading) || 0) * Math.PI / 180;
		return Math.abs(Math.round(Math.sin(h) * 1024)) + Math.abs(Math.round(Math.cos(h) * 1024)) + 512;
	}));
}
static OBJ primI2cRead(int argCount, OBJ *args) { return int2obj(0); }
static OBJ primI2cWrite(int argCount, OBJ *args) { return int2obj(0); }
static OBJ primReadDHT(int argCount, OBJ *args) { return int2obj(0); }

static PrimEntry entries[] = {
	{"acceleration", primAcceleration},
	{"temperature", primMBTemp},
	{"tiltX", primMBTiltX},
	{"tiltY", primMBTiltY},
	{"tiltZ", primMBTiltZ},
	{"magneticField", primMagneticField},
	{"compassHeading", primCompassHeading},
	{"magX", primMagX},
	{"magY", primMagY},
	{"magZ", primMagZ},
	{"touchRead", primTouchRead},
	{"i2cRead", primI2cRead},
	{"i2cWrite", primI2cWrite},
	{"spiExchange", primSPIExchange},
	{"spiSetup", primSPISetup},
	{"readDHT", primReadDHT},
	{"microphone", primMicrophone},
};

void addSensorPrims() {
	addPrimitiveSet(SensorPrims, "sensors", sizeof(entries) / sizeof(PrimEntry), entries);
}
