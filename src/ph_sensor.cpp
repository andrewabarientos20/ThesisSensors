#include "ph_sensor.h"
#include <Arduino.h>

#define BUFFER_SIZE       5
#define REQUEST_INTERVAL  2000
#define STABLE_THRESHOLD  0.05f

HardwareSerial phSerial(2);

static String        _phBuffer    = "";
static float         _buf[BUFFER_SIZE];
static int           _count       = 0;
static int           _head        = 0;
static unsigned long _lastRequest = 0;
static bool          _serialCalUsbToEzo = false;
static String        _serialCalLineBuf;

void ph_init() {
    phSerial.begin(9600, SERIAL_8N1, 16, 17);
    Serial.setTimeout(50);
    delay(1000);
    while (phSerial.available()) phSerial.read();
    _count = 0;
    _head  = 0;
}

bool ph_serial_calibration_active() {
    return _serialCalUsbToEzo;
}

void ph_serial_monitor_calibration_poll() {
    if (_serialCalUsbToEzo) {
        while (Serial.available()) {
            char c = (char)Serial.read();
            if (c == '\r')
                continue;
            if (c == '\n') {
                String cmd = _serialCalLineBuf;
                _serialCalLineBuf = "";
                cmd.trim();
                if (cmd.length() == 0)
                    continue;
                if (cmd.equalsIgnoreCase("+PHEND")) {
                    _serialCalUsbToEzo = false;
                    Serial.println(F("[PH-CAL] OFF — auto R\\r resumed."));
                    continue;
                }
                phSerial.print(cmd);
                phSerial.print('\r');
                Serial.print(F("[PH-CAL] >> "));
                Serial.println(cmd);
            } else {
                if (_serialCalLineBuf.length() < 192)
                    _serialCalLineBuf += c;
            }
        }
        while (phSerial.available())
            Serial.print((char)phSerial.read());
        return;
    }

    if (!Serial.available() || Serial.peek() != '+')
        return;

    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.equalsIgnoreCase("+PHCAL")) {
        _serialCalUsbToEzo = true;
        _serialCalLineBuf  = "";
        Serial.println(F("[PH-CAL] ON — each line → Atlas EZO + CR. Examples: R | T,28.0 | Cal,mid,6.68"));
        Serial.println(F("[PH-CAL] Exit: +PHEND (own line, Enter). EC commands (ENTEREC) disabled until exit."));
    }
}

void ph_tick() {
    unsigned long now = millis();

    if (!_serialCalUsbToEzo) {
        if (now - _lastRequest >= REQUEST_INTERVAL) {
            phSerial.print("R\r");
            _lastRequest = now;
        }
    }

    while (phSerial.available()) {
        if (_serialCalUsbToEzo)
            break;
        char c = phSerial.read();

        if (c == '\r' || c == '\n') {
            _phBuffer.trim();

            if (_phBuffer.length() > 0 && !_phBuffer.startsWith("*")) {
                float val = _phBuffer.toFloat();
                if (val >= 0.0 && val <= 14.0) {
                    _buf[_head] = val;
                    _head = (_head + 1) % BUFFER_SIZE;
                    if (_count < BUFFER_SIZE) _count++;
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

float get_stable_ph() {
    int n = (_count < BUFFER_SIZE) ? _count : BUFFER_SIZE;
    if (n == 0) return -1.0f;

    float sum = 0;
    for (int i = 0; i < n; i++) {
        int   idx = (_head - 1 - i + BUFFER_SIZE) % BUFFER_SIZE;
        sum += _buf[idx];
    }
    return sum / n;
}