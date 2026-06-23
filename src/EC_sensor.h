#pragma once
#include <Arduino.h>

// ── Pin & ADC ─────────────────────────────────────────────────────────────────
#define EC_PIN                  34
#define EC_ADC_RES              4096.0f
#define EC_VREF_MV              3300.0f

// ── Sampling ──────────────────────────────────────────────────────────────────
#define EC_SAMPLE_COUNT         20
#define EC_SAMPLE_INTERVAL_MS   25

// ── EEPROM — single float K stored at 0x20 ────────────────────────────────────
#define EC_EEPROM_ADDR_K        0x20
#define EC_EEPROM_SIZE          64

// ── K≈10 probe (DFR0300-H): calibrate in DFRobot 12.88 mS/cm standard only ────
//    (Do not use 1413 µS/cm solution — that is for low-range probes; wrong K.)
#define EC_CAL_BUFFER_US_CM     12880.0f
#define EC_K_DEFAULT            1.0f

// ── Salinity (approximate ppt from EC) ────────────────────────────────────────
// Linear rule often summarized in:
// https://www.researchgate.net/post/How_to_convert_EC_to_salinity
// ppt ≈ EC (µS/cm) × EC_TO_SALINITY_PPT_PER_US_CM (brackish / seawater-like; not PSS-78).
#define EC_TO_SALINITY_PPT_PER_US_CM  0.00064f
#define EC_SALINITY_EC_US_CM_FLOOR    500.0f   // below this, report 0 ppt (noise / fresh)

float ec_to_salinity_ppt(float ec_us_cm);

// ── Public API ────────────────────────────────────────────────────────────────
void  ec_init();
void  ec_tick(float temperature = 25.0f);
float get_ec_voltage();

/** EC in µS/cm, temperature-compensated and K-calibrated. */
float get_ec_value();

/** Salinity in ppt (approx., linear EC→ppt; see EC_TO_SALINITY_PPT_PER_US_CM). */
float get_ec_salinity();

/**
 * Serial (line + Enter): ENTEREC | EXITEC | RESETEC | CALSTATUS
 * Aliases: SAVEEC = EXITEC
 */
void ec_calibrate(float temperature = 25.0f);
