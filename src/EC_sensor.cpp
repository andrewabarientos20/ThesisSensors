#include "ec_sensor.h"
#include <EEPROM.h>
#include <algorithm>
#include <cstring>

// DFRobot K=10 analog path: EC(µS/cm) = 1e6 * V_comp_mV / 820 / 200 * K
// Temp comp: ~2%/°C vs 25°C (common for EC probes)
static constexpr float EC_DIV_R1_OHM   = 820.0f;
static constexpr float EC_DIV_R2_OHM   = 200.0f;
static constexpr float EC_FORMULA_DEN  = EC_DIV_R1_OHM * EC_DIV_R2_OHM;
static constexpr float EC_MV_FLOOR     = 5.0f;
static constexpr float EC_TEMP_PCT_PER_C = 0.02f;

static float    _voltage   = 0.0f;
static float    _ecValue   = 0.0f;
static float    _salinity  = 0.0f;
static float    _kFactor   = EC_K_DEFAULT;

static uint16_t _samples[EC_SAMPLE_COUNT];
static uint8_t  _sampleIdx    = 0;
static uint32_t _lastSampleMs = 0;
static bool     _bufferFull   = false;

static bool     _calibrating = false;
static String   _cmdBuf;

static void _saveK(float k) {
    EEPROM.put(EC_EEPROM_ADDR_K, k);
    EEPROM.commit();
}

static void _loadK() {
    float k;
    EEPROM.get(EC_EEPROM_ADDR_K, k);
    if (!isnan(k) && k > 0.0f && k <= 200.0f) {
        _kFactor = k;
        Serial.printf("[EC] K loaded from EEPROM: %.4f\n", _kFactor);
    } else {
        _kFactor = EC_K_DEFAULT;
        Serial.println("[EC] No valid K in EEPROM — calibrate: ENTEREC, then EXITEC in 12.88 mS/cm buffer.");
    }
}

static float _tempCoeff(float temperature_c) {
    return 1.0f + EC_TEMP_PCT_PER_C * (temperature_c - 25.0f);
}

/** mV at the probe as if measured at 25°C (for formula + calibration). */
static float _compensatedVoltage_mV(float raw_mV, float temperature_c) {
    return raw_mV / _tempCoeff(temperature_c);
}

static float _ecFromCompensated_mV(float comp_mV, float k) {
    if (comp_mV < EC_MV_FLOOR) return 0.0f;
    return (1.0e6f * comp_mV / EC_FORMULA_DEN) * k;
}

/** Uncalibrated EC (K=1) from compensated mV — used to derive K from standard solution. */
static float _ecUncalibrated_uS_cm(float comp_mV) {
    return _ecFromCompensated_mV(comp_mV, 1.0f);
}

static float _trimmedMean_mV(const uint16_t* adc, size_t n) {
    if (n < 5) return 0.0f;
    uint16_t sorted[EC_SAMPLE_COUNT];
    std::memcpy(sorted, adc, n * sizeof(uint16_t));
    std::sort(sorted, sorted + n);

    const unsigned trim = 2;
    uint32_t sum = 0;
    for (size_t i = trim; i < n - trim; i++) sum += sorted[i];
    return (float)sum / (float)(n - 2 * trim) / EC_ADC_RES * EC_VREF_MV;
}

float ec_to_salinity_ppt(float ec_us_cm) {
    if (ec_us_cm < EC_SALINITY_EC_US_CM_FLOOR) return 0.0f;
    float ppt = ec_us_cm * EC_TO_SALINITY_PPT_PER_US_CM;
    if (ppt > 120.0f) return 120.0f;
    return ppt;
}

void ec_init() {
    analogSetPinAttenuation(EC_PIN, ADC_11db);
    analogReadResolution(12);

    EEPROM.begin(EC_EEPROM_SIZE);
    _loadK();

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

    _voltage  = _trimmedMean_mV(_samples, EC_SAMPLE_COUNT);
    _ecValue  = _ecFromCompensated_mV(_compensatedVoltage_mV(_voltage, temperature), _kFactor);
    _salinity = ec_to_salinity_ppt(_ecValue);
}

float get_ec_voltage()  { return _voltage;  }
float get_ec_value()    { return _ecValue;  }
float get_ec_salinity() { return _salinity; }

static bool _isExitSaveCmd(const String& s) {
    return s.equalsIgnoreCase("EXITEC") || s.equalsIgnoreCase("SAVEEC");
}

void ec_calibrate(float temperature) {
    while (Serial.available()) {
        char c = (char)Serial.read();

        if (c != '\n' && c != '\r') {
            _cmdBuf += c;
            continue;
        }

        if (_cmdBuf.length() == 0) continue;
        _cmdBuf.trim();

        if (_cmdBuf.equalsIgnoreCase("ENTEREC")) {
            _calibrating = true;
            Serial.println("[EC CAL] Rinse probe, then immerse in 12.88 mS/cm standard (K=10 kit).");
            Serial.println("[EC CAL] Wait until mV/EC stable (~1 min), then send EXITEC or SAVEEC.");
        } else if (_isExitSaveCmd(_cmdBuf) && _calibrating) {
            float compV = _compensatedVoltage_mV(_voltage, temperature);
            if (compV > EC_MV_FLOOR) {
                float rawEc = _ecUncalibrated_uS_cm(compV);
                float newK    = EC_CAL_BUFFER_US_CM / rawEc;
                _kFactor = newK;
                _saveK(newK);
                // ec_tick() has not run yet — refresh EC so Verify matches new K
                _ecValue  = _ecFromCompensated_mV(compV, _kFactor);
                _salinity = ec_to_salinity_ppt(_ecValue);
                Serial.printf("[EC CAL] K = %.4f saved (expected ~%.0f uS/cm now).\n",
                              newK, EC_CAL_BUFFER_US_CM);
                Serial.printf("[EC CAL] Verify: %.1f uS/cm | %.2f ppt | %.2f mV raw\n",
                              _ecValue, _salinity, _voltage);
            } else {
                Serial.println("[EC CAL] Voltage too low — wiring, attenuation, or probe. Aborted.");
            }
            _calibrating = false;
        } else if (_isExitSaveCmd(_cmdBuf) && !_calibrating) {
            Serial.println("[EC CAL] Send ENTEREC first, probe in standard, then EXITEC.");
        } else if (_cmdBuf.equalsIgnoreCase("RESETEC")) {
            _kFactor = EC_K_DEFAULT;
            _saveK(_kFactor);
            _calibrating = false;
            Serial.println("[EC CAL] K reset to 1.0 — recalibrate with ENTEREC / EXITEC.");
        } else if (_cmdBuf.equalsIgnoreCase("CALSTATUS")) {
            float compV = _compensatedVoltage_mV(_voltage, temperature);
            Serial.printf("[EC CAL] K=%.4f | mode=%s | raw=%.2f mV | comp@25=%.2f mV\n",
                          _kFactor, _calibrating ? "CAL" : "RUN", _voltage, compV);
            Serial.printf("[EC CAL] EC=%.1f uS/cm | sal=%.2f ppt\n", _ecValue, _salinity);
        } else {
            Serial.printf("[EC CAL] Unknown: '%s'\n", _cmdBuf.c_str());
            Serial.println("[EC CAL] ENTEREC | EXITEC | SAVEEC | RESETEC | CALSTATUS");
        }

        _cmdBuf = "";
    }
}