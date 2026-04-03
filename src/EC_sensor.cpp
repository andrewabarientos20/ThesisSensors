#include "ec_sensor.h"
#include <EEPROM.h>

static float    _voltage      = 0.0f;
static float    _ecValue      = 0.0f;

// Two-point calibration curve
static float    _vLow         = EC_CAL_V_LOW_DEFAULT;
static float    _ecLow        = EC_CAL_EC_LOW_DEFAULT;
static float    _vHigh        = EC_CAL_V_HIGH_DEFAULT;
static float    _ecHigh       = EC_CAL_EC_HIGH_DEFAULT;

static uint16_t _samples[EC_SAMPLE_COUNT];
static uint8_t  _sampleIdx    = 0;
static uint32_t _lastSampleMs = 0;
static bool     _bufferFull   = false;

// Calibration state: 0=idle, 1=waiting low point, 2=waiting high point
static uint8_t  _calState     = 0;
static String   _cmdBuf;

// ── EEPROM ────────────────────────────────────────────────────────────────────
static void _saveCal() {
    EEPROM.put(EC_EEPROM_ADDR_V_LOW,   _vLow);
    EEPROM.put(EC_EEPROM_ADDR_EC_LOW,  _ecLow);
    EEPROM.put(EC_EEPROM_ADDR_V_HIGH,  _vHigh);
    EEPROM.put(EC_EEPROM_ADDR_EC_HIGH, _ecHigh);
    EEPROM.commit();
}

static bool _validFloat(float v, float lo, float hi) {
    return !isnan(v) && v >= lo && v <= hi;
}

static void _loadCal() {
    float vl, ecl, vh, ech;
    EEPROM.get(EC_EEPROM_ADDR_V_LOW,   vl);
    EEPROM.get(EC_EEPROM_ADDR_EC_LOW,  ecl);
    EEPROM.get(EC_EEPROM_ADDR_V_HIGH,  vh);
    EEPROM.get(EC_EEPROM_ADDR_EC_HIGH, ech);

    if (_validFloat(vl,  10.0f, 3300.0f) &&
        _validFloat(ecl, 1.0f,  100000.0f) &&
        _validFloat(vh,  10.0f, 3300.0f) &&
        _validFloat(ech, 1.0f,  100000.0f) &&
        vh > vl) {
        _vLow  = vl;  _ecLow  = ecl;
        _vHigh = vh;  _ecHigh = ech;
        Serial.printf("[EC] Cal loaded: LOW=%.1fmV→%.0fµS/cm  HIGH=%.1fmV→%.0fµS/cm\n",
                      _vLow, _ecLow, _vHigh, _ecHigh);
    } else {
        Serial.println("[EC] No valid cal in EEPROM, using defaults.");
    }
}

// ── EC formula: two-point linear interpolation with temp compensation ─────────
static float _computeEC(float voltage_mV, float temperature) {
    float tempCoeff   = 1.0f + 0.0185f * (temperature - 25.0f);
    float compV       = voltage_mV / tempCoeff;

    if (compV < 10.0f) return 0.0f;

    // Linear interpolation between cal points
    // EC = ecLow + (compV - vLow) * (ecHigh - ecLow) / (vHigh - vLow)
    float slope = (_ecHigh - _ecLow) / (_vHigh - _vLow);
    float ec    = _ecLow + (compV - _vLow) * slope;

    return ec < 0.0f ? 0.0f : ec;
}

// ── Public API ────────────────────────────────────────────────────────────────
void ec_init() {
    analogSetPinAttenuation(EC_PIN, ADC_11db);
    analogReadResolution(12);

    EEPROM.begin(EC_EEPROM_SIZE);
    _loadCal();

    for (uint8_t i = 0; i < EC_SAMPLE_COUNT; i++)
        _samples[i] = (uint16_t)analogRead(EC_PIN);
    _bufferFull = true;
}

void ec_tick(float temperature) {
    uint32_t now = millis();
    if (now - _lastSampleMs < EC_SAMPLE_INTERVAL_MS) return;
    _lastSampleMs = now;

    _samples[_sampleIdx] = (uint16_t)analogRead(EC_PIN);
    _sampleIdx = (_sampleIdx + 1) % EC_SAMPLE_COUNT;
    if (_sampleIdx == 0) _bufferFull = true;
    if (!_bufferFull) return;

    uint16_t sorted[EC_SAMPLE_COUNT];
    memcpy(sorted, _samples, sizeof(_samples));
    for (uint8_t i = 0; i < EC_SAMPLE_COUNT - 1; i++)
        for (uint8_t j = 0; j < EC_SAMPLE_COUNT - 1 - i; j++)
            if (sorted[j] > sorted[j + 1]) {
                uint16_t tmp = sorted[j]; sorted[j] = sorted[j+1]; sorted[j+1] = tmp;
            }

    uint32_t sum = 0;
    for (uint8_t i = 2; i < EC_SAMPLE_COUNT - 2; i++) sum += sorted[i];
    float avg = (float)sum / (EC_SAMPLE_COUNT - 4);

    _voltage = avg / EC_ADC_RES * EC_VREF_MV;
    _ecValue = _computeEC(_voltage, temperature);
}

float get_ec_voltage() { return _voltage; }
float get_ec_value()   { return _ecValue; }

void ec_calibrate(float temperature) {
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c != '\n' && c != '\r') { _cmdBuf += c; return; }
        _cmdBuf.trim();

        // ── CAL LOW (1413 µS/cm buffer) ───────────────────────────────────
        if (_cmdBuf.equalsIgnoreCase("CALLOW")) {
            _calState = 1;
            Serial.println("[EC CAL] Place probe in LOW buffer (1413 µS/cm), then type SAVELOW.");

        } else if (_cmdBuf.equalsIgnoreCase("SAVELOW") && _calState == 1) {
            float tempCoeff = 1.0f + 0.0185f * (temperature - 25.0f);
            float compV     = _voltage / tempCoeff;
            if (compV > 10.0f) {
                _vLow  = compV;
                _ecLow = 1413.0f;
                Serial.printf("[EC CAL] LOW point saved: %.1f mV → 1413 µS/cm\n", compV);
                Serial.println("[EC CAL] Now type CALHIGH to calibrate the high point.");
                _calState = 0;
            } else {
                Serial.println("[EC CAL] Voltage too low, check probe. Aborted.");
                _calState = 0;
            }

        // ── CAL HIGH (12880 µS/cm buffer) ─────────────────────────────────
        } else if (_cmdBuf.equalsIgnoreCase("CALHIGH")) {
            _calState = 2;
            Serial.println("[EC CAL] Place probe in HIGH buffer (12880 µS/cm), then type SAVEHIGH.");

        } else if (_cmdBuf.equalsIgnoreCase("SAVEHIGH") && _calState == 2) {
            float tempCoeff = 1.0f + 0.0185f * (temperature - 25.0f);
            float compV     = _voltage / tempCoeff;
            if (compV > _vLow) {
                _vHigh  = compV;
                _ecHigh = 12880.0f;
                _saveCal();
                Serial.printf("[EC CAL] HIGH point saved: %.1f mV → 12880 µS/cm\n", compV);
                Serial.println("[EC CAL] ✅ Two-point calibration complete and saved.");
                _calState = 0;
            } else {
                Serial.printf("[EC CAL] High voltage (%.1f mV) must exceed low (%.1f mV). Aborted.\n",
                              compV, _vLow);
                _calState = 0;
            }

        // ── RESET ──────────────────────────────────────────────────────────
        } else if (_cmdBuf.equalsIgnoreCase("RESETEC")) {
            _vLow  = EC_CAL_V_LOW_DEFAULT;  _ecLow  = EC_CAL_EC_LOW_DEFAULT;
            _vHigh = EC_CAL_V_HIGH_DEFAULT; _ecHigh = EC_CAL_EC_HIGH_DEFAULT;
            _saveCal();
            _calState = 0;
            Serial.println("[EC CAL] Calibration reset to defaults.");

        // ── STATUS ─────────────────────────────────────────────────────────
        } else if (_cmdBuf.equalsIgnoreCase("CALSTATUS")) {
            Serial.printf("[EC CAL] LOW:  %.1f mV → %.0f µS/cm\n", _vLow,  _ecLow);
            Serial.printf("[EC CAL] HIGH: %.1f mV → %.0f µS/cm\n", _vHigh, _ecHigh);
        }

        _cmdBuf = "";
    }
}