#include "ammonia_sensor.h"
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "DFRobot_MultiGasSensor.h"

#define I2C_ADDRESS       0x74
#define BUFFER_SIZE       5
#define TICK_INTERVAL_MS  3000

DFRobot_GAS_I2C gas(&Wire, I2C_ADDRESS);

static bool          sensorReady = false;
static float         _buf[BUFFER_SIZE];
static int           _count    = 0;
static int           _head     = 0;
static unsigned long _lastTick = 0;

void ammonia_init() {
    Wire.begin(21, 22);
    delay(1000);
    Serial.println("[NH3] Initializing...");

    int retries = 0;
    while (!gas.begin()) {
        Serial.println("[NH3] Sensor not found, retrying...");
        delay(1000);
        if (++retries >= 5) {
            Serial.println("[NH3] ERROR: Sensor not responding after 5 attempts.");
            return;
        }
    }

    Serial.println("[NH3] Sensor connected.");
    
    // Set to PASSIVITY to request data manually
    gas.changeAcquireMode(gas.PASSIVITY);
    delay(500);
    
    // Enable temperature compensation
    gas.setTempCompensation(gas.ON);
    
    Serial.println("[NH3] Ready.");
    sensorReady = true;
}

void ammonia_tick() {
    if (!sensorReady) return;

    unsigned long now = millis();
    if (now - _lastTick < TICK_INTERVAL_MS) return;
    _lastTick = now;

    float raw = gas.readGasConcentrationPPM();
    if (isnan(raw) || raw < 0.0) return;

    _buf[_head] = raw;
    _head = (_head + 1) % BUFFER_SIZE;
    if (_count < BUFFER_SIZE) _count++;

    // --- ADD THIS SECTION ---
    Serial.print("[NH3] tick: ");
    Serial.print(raw, 4);
    Serial.print(" ppm  (buffered ");
    Serial.print(_count);
    Serial.println("/5)");
    // ------------------------
}

float get_stable_ammonia_gas() {
    if (_count == 0) return 0.0;
    float sum = 0;
    for (int i = 0; i < _count; i++) {
        sum += _buf[i];
    }
    return sum / _count;
}

bool ammonia_has_data() {
    return _count > 0;
}

DissolvedAmmonia calculate_dissolved_ammonia(float gas_ppm, float water_temp_c, float ph_level) {
    const float KH_STP = 58.0; 
    const float C_CONSTANT = 4100.0; 
    const float T_STP = 298.15; 
    
    float temp_k = water_temp_c + 273.15;
    
    // Henry's Law Temperature Correction
    float kh_corrected = KH_STP * exp(C_CONSTANT * (1.0/temp_k - 1.0/T_STP));
    
    // Convert gas ppm to partial pressure (atm)
    float p_gas = gas_ppm / 1000000.0;
    
    // Dissolved Un-ionized Ammonia (NH3) in mg/L
    float c_nh3_mol_l = kh_corrected * p_gas;
    float nh3_mg_l = c_nh3_mol_l * 14010.0;
    
    // Total Ammonia Nitrogen (TAN) using pKa
    float pka = 0.09018 + (2729.92 / temp_k);
    float f = 1.0 / (pow(10, (pka - ph_level)) + 1.0);
    
    float total_ammonia_mg_l = (f > 0) ? (nh3_mg_l / f) : 0;

    return {nh3_mg_l, total_ammonia_mg_l};
}

void handleSerialCommands() {
    if (Serial.available()) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        
        if (cmd == "reset_sensor") {
            gas.begin();
            Serial.println("[NH3] Sensor interface reset.");
        }
    }
}