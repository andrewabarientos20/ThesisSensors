#include "tds_sensor.h"
#include <Arduino.h>

#define TDS_PIN 33
#define VREF          3.3
#define ADC_RES       4095.0
#define CELL_CONSTANT 0.3    // 0.3 cm gap between probe pins

void tds_init() {
    analogReadResolution(12);
}

float read_tds() {
    int raw = analogRead(TDS_PIN);
    float voltage = raw * (VREF / ADC_RES);

    Serial.print("[TDS] Raw: ");    Serial.print(raw);
    Serial.print("  Voltage: ");   Serial.print(voltage, 3); Serial.print(" V");

    if (voltage <= 0.0) {
        Serial.println("  -> invalid");
        return -1;
    }

    // Resistance (Ω) — module outputs voltage proportional to conductance
    // At low voltage = high resistance, at high voltage = low resistance
    float resistance = (VREF - voltage) / (voltage / 1000.0);

    if (resistance <= 0.0) {
        Serial.println("  -> invalid resistance");
        return -1;
    }

    // Conductance (S) = 1 / resistance
    float conductance = 1.0 / resistance;

    // Conductivity (S/cm) = conductance / cell constant
    float conductivity_mScm = (conductance / CELL_CONSTANT) * 1000.0;

    // Salinity (ppt) ≈ conductivity (mS/cm) × 0.55
    float salinity_ppt = conductivity_mScm * 0.55;

    Serial.print("  Conductivity: "); Serial.print(conductivity_mScm, 4); Serial.print(" mS/cm");
    Serial.print("  Salinity: ");     Serial.print(salinity_ppt, 3);      Serial.println(" ppt");

    return salinity_ppt;
}

float read_tds_avg(int samples) {
    float sum = 0;
    int valid = 0;
    for (int i = 0; i < samples; i++) {
        float val = read_tds();
        if (val >= 0) { sum += val; valid++; }
        delay(50);
    }
    return (valid > 0) ? (sum / valid) : -1;
}