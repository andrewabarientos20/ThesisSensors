#pragma once
#include <Arduino.h>

#define EC_PIN                33
#define EC_ADC_RES            4096.0f
#define EC_VREF_MV            3300.0f

#define EC_SAMPLE_COUNT       20
#define EC_SAMPLE_INTERVAL_MS 25

// EEPROM layout: [0x0A] float v_low, [0x0E] float ec_low,
//                [0x12] float v_high, [0x16] float ec_high
#define EC_EEPROM_ADDR_V_LOW    0x0A
#define EC_EEPROM_ADDR_EC_LOW   0x0E
#define EC_EEPROM_ADDR_V_HIGH   0x12
#define EC_EEPROM_ADDR_EC_HIGH  0x16
#define EC_EEPROM_SIZE          32

// Default cal points (uncalibrated linear fallback)
#define EC_CAL_V_LOW_DEFAULT    150.0f    // mV at ~1413 µS/cm
#define EC_CAL_EC_LOW_DEFAULT   1413.0f   // µS/cm
#define EC_CAL_V_HIGH_DEFAULT   1800.0f   // mV at ~12880 µS/cm
#define EC_CAL_EC_HIGH_DEFAULT  12880.0f  // µS/cm

void  ec_init();
void  ec_tick(float temperature = 25.0f);
float get_ec_voltage();
float get_ec_value();
void  ec_calibrate(float temperature = 25.0f);