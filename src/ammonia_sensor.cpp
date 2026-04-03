#include "ammonia_sensor.h"

AmmoniaSensor::AmmoniaSensor(uint8_t addr, uint8_t sda, uint8_t scl)
    : _gas(&Wire, addr), _sda(sda), _scl(scl), _startMs(0), _initialised(false) {}

bool AmmoniaSensor::begin(bool enableTempComp) {
    Wire.begin(_sda, _scl);
    bool found = false;
    for (uint8_t i = 0; i < 5; i++) {
        if (_gas.begin()) { found = true; break; }
        delay(500);
    }
    if (!found) return false;

    _gas.changeAcquireMode(_gas.PASSIVITY);
    delay(100);
    _gas.setTempCompensation(enableTempComp ? _gas.ON : _gas.OFF);
    _startMs = millis();
    _initialised = true;
    return true;
}

float AmmoniaSensor::readPPM_calibrated() {
    return _initialised ? _gas.readGasConcentrationPPM() : -1.0f;
}

float AmmoniaSensor::readPPM_voltage() {
    if (!_initialised) return -1.0f;
    return _voltToPPM(readVoltage_i2c());
}

float AmmoniaSensor::readVoltage_i2c() {
    if (!_initialised) return 0.0f;
    delay(NH3_CMD_DELAY_MS);
    return _gas.getSensorVoltage();
}

float AmmoniaSensor::readTempC() {
    return _initialised ? _gas.readTempC() : -273.0f;
}

bool AmmoniaSensor::isWarmedUp() const {
    return _initialised && (millis() - _startMs >= NH3_PREHEAT_MS);
}

unsigned long AmmoniaSensor::preheatRemaining() const {
    if (!_initialised) return NH3_PREHEAT_MS;
    unsigned long e = millis() - _startMs;
    return (e >= NH3_PREHEAT_MS) ? 0UL : (NH3_PREHEAT_MS - e);
}

float AmmoniaSensor::_voltToPPM(float v) const {
    if (v <= NH3_VOUT0_V) return 0.0f;
    float slope = NH3_VOUT1_PPM / (NH3_VOUT1_V - NH3_VOUT0_V);
    float ppm = slope * (v - NH3_VOUT0_V);
    return roundf(ppm * 10.0f) / 10.0f;
}