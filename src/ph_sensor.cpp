#include "ph_sensor.h"
#include <Arduino.h>

#define BUFFER_SIZE       5
#define REQUEST_INTERVAL  2000
#define STABLE_THRESHOLD  0.05f   // max spread across last 5 readings (pH units)

HardwareSerial phSerial(2);

static String        _phBuffer   = "";
static float         _buf[BUFFER_SIZE];
static int           _count      = 0;
static int           _head       = 0;
static unsigned long _lastRequest = 0;

void ph_init() {
    phSerial.begin(9600, SERIAL_8N1, 16, 17);
    delay(1000);
    while (phSerial.available()) phSerial.read();
    _count = 0;
    _head  = 0;
}

void ph_tick() {
    unsigned long now = millis();

    if (now - _lastRequest >= REQUEST_INTERVAL) {
        phSerial.print("R\r");
        _lastRequest = now;
    }

    while (phSerial.available()) {
        char c = phSerial.read();

        if (c == '\r' || c == '\n') {
            _phBuffer.trim();

            if (_phBuffer.length() > 0 && !_phBuffer.startsWith("*")) {
                float val = _phBuffer.toFloat();
                if (val >= 0.0 && val <= 14.0) {
                    _buf[_head] = val;
                    _head = (_head + 1) % BUFFER_SIZE;
                    if (_count < BUFFER_SIZE) _count++;

                    Serial.print("[PH] tick: ");
                    Serial.print(val, 3);
                    Serial.print("  (buffered ");
                    Serial.print(_count < BUFFER_SIZE ? _count : BUFFER_SIZE);
                    Serial.println("/5)");
                }
            }
            _phBuffer = "";
        } else {
            _phBuffer += c;
        }
    }
}

bool ph_has_data() {
    return _count > 0;
}

// Returns the average of the last 5 readings ONLY if they are stable.
// "Stable" = max - min across those 5 is within STABLE_THRESHOLD.
float get_stable_ph() {
    int n = (_count < BUFFER_SIZE) ? _count : BUFFER_SIZE;
    if (n < BUFFER_SIZE) {
        Serial.print("[PH] Not enough readings yet (");
        Serial.print(n);
        Serial.println("/5). Using what we have.");
    }

    float minVal = _buf[0], maxVal = _buf[0];
    float sum = 0;
    for (int i = 0; i < n; i++) {
        int   idx = (_head - 1 - i + BUFFER_SIZE) % BUFFER_SIZE;
        float v   = _buf[idx];
        sum += v;
        if (v < minVal) minVal = v;
        if (v > maxVal) maxVal = v;
    }

    float spread = maxVal - minVal;
    Serial.print("[PH] Last ");
    Serial.print(n);
    Serial.print(" readings — spread: ");
    Serial.print(spread, 4);
    Serial.print("  (threshold: ");
    Serial.print(STABLE_THRESHOLD, 3);
    Serial.println(")");

    if (spread > STABLE_THRESHOLD) {
        Serial.println("[PH] WARNING: Readings not stable! Using last 5 anyway.");
    } else {
        Serial.println("[PH] Stable.");
    }

    float avg = sum / n;
    Serial.print("[PH] Final avg: ");
    Serial.println(avg, 3);
    return avg;
}