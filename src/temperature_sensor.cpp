#include "temperature_sensor.h"
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Arduino.h>

#define ONE_WIRE_BUS      4
#define BUFFER_SIZE       5
#define TICK_INTERVAL_MS  2000
#define STABLE_THRESHOLD  0.2f

OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature sensors(&oneWire);

static float         _buf[BUFFER_SIZE];
static int           _count     = 0;
static int           _head      = 0;
static unsigned long _lastTick  = 0;
static bool          _requested = false;

void temperature_init() {
    sensors.begin();
    _count     = 0;
    _head      = 0;
    _requested = false;
}

void temperature_tick() {
    unsigned long now = millis();

    if (!_requested && (now - _lastTick >= TICK_INTERVAL_MS)) {
        sensors.requestTemperatures();
        _requested = true;
        _lastTick  = now;
        return;
    }

    if (_requested && (now - _lastTick >= 800)) {
        float val  = sensors.getTempCByIndex(0);
        _requested = false;

        if (val == DEVICE_DISCONNECTED_C || isnan(val)) return;

        _buf[_head] = val;
        _head = (_head + 1) % BUFFER_SIZE;
        if (_count < BUFFER_SIZE) _count++;
    }
}

bool temperature_has_data() {
    return _count > 0;
}

float get_stable_temperature() {
    int n = (_count < BUFFER_SIZE) ? _count : BUFFER_SIZE;
    if (n == 0) return -127.0f;

    float sum = 0;
    for (int i = 0; i < n; i++) {
        int idx = (_head - 1 - i + BUFFER_SIZE) % BUFFER_SIZE;
        sum += _buf[idx];
    }
    return sum / n;
}