#ifndef AMMONIA_SENSOR_H
#define AMMONIA_SENSOR_H

#include <Arduino.h>
#include <Wire.h>
#include "DFRobot_MultiGasSensor.h"

#define NH3_I2C_ADDRESS  0x74
#define NH3_SDA_PIN      21
#define NH3_SCL_PIN      22
#define NH3_PREHEAT_MS   300000UL 
#define NH3_VOUT0_V      0.530f   
#define NH3_VOUT1_V      1.400f
#define NH3_VOUT1_PPM    50.0f
#define NH3_CMD_DELAY_MS  20

class AmmoniaSensor {
public:
    AmmoniaSensor(uint8_t addr = NH3_I2C_ADDRESS, uint8_t sda = NH3_SDA_PIN, uint8_t scl = NH3_SCL_PIN);
    bool begin(bool enableTempComp = false);
    float readPPM_calibrated();
    float readPPM_voltage();
    float readVoltage_i2c();
    float readTempC();
    String gasType();
    bool isWarmedUp() const;
    unsigned long preheatRemaining() const;

private:
    DFRobot_GAS_I2C _gas;
    uint8_t _sda, _scl;
    unsigned long _startMs;
    bool _initialised;
    float _voltToPPM(float v) const;
};

#endif