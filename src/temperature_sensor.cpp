#include "temperature_sensor.h"
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Arduino.h>

#define ONE_WIRE_BUS      4
#define BUFFER_SIZE       5
#define TICK_INTERVAL_MS  2000
#define STABLE_THRESHOLD  0.2f    // max spread across last 5 readings (°C)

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

        if (val == DEVICE_DISCONNECTED_C || isnan(val)) {
            Serial.println("[TEMP] Invalid read, skipping.");
            return;
        }

        _buf[_head] = val;
        _head = (_head + 1) % BUFFER_SIZE;
        if (_count < BUFFER_SIZE) _count++;

        Serial.print("[TEMP] tick: ");
        Serial.print(val, 2);
        Serial.print(" C  (buffered ");
        Serial.print(_count < BUFFER_SIZE ? _count : BUFFER_SIZE);
        Serial.println("/5)");
    }
}

bool temperature_has_data() {
    return _count > 0;
}

// Returns the average of the last 5 readings ONLY if they are stable.
// "Stable" = max - min across those 5 is within STABLE_THRESHOLD.
// Returns -127.0 if not enough data or readings are not yet stable.
float get_stable_temperature() {
    int n = (_count < BUFFER_SIZE) ? _count : BUFFER_SIZE;
    if (n < BUFFER_SIZE) {
        Serial.print("[TEMP] Not enough readings yet (");
        Serial.print(n);
        Serial.println("/5). Returning last available avg.");
        // fall through and use what we have
    }

    float minVal = _buf[0], maxVal = _buf[0];
    float sum = 0;
    for (int i = 0; i < n; i++) {
        int idx = (_head - 1 - i + BUFFER_SIZE) % BUFFER_SIZE;
        float v = _buf[idx];
        sum += v;
        if (v < minVal) minVal = v;
        if (v > maxVal) maxVal = v;
    }

    float spread = maxVal - minVal;
    Serial.print("[TEMP] Last ");
    Serial.print(n);
    Serial.print(" readings — spread: ");
    Serial.print(spread, 3);
    Serial.print(" C  (threshold: ");
    Serial.print(STABLE_THRESHOLD, 2);
    Serial.println(")");

    if (spread > STABLE_THRESHOLD) {
        Serial.println("[TEMP] WARNING: Readings not stable! Using last 5 anyway.");
    } else {
        Serial.println("[TEMP] Stable.");
    }

    float avg = sum / n;
    Serial.print("[TEMP] Final avg: ");
    Serial.print(avg, 2);
    Serial.println(" C");
    return avg;
}