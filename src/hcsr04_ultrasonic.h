#pragma once
#include <Arduino.h>

/**
 * HC-SR04 ultrasonic distance sensor (Trig / Echo).
 *
 * ── Wiring (ESP32 DevKit, common 30-pin layout) ───────────────────────────────
 *
 *   HC-SR04 pin     Connect to
 *   ───────────     ─────────────────────────────────────────────────────────
 *   VCC             5V (board "VIN" / "5V" when USB powers the board, or a 5V
 *                   supply that shares GND with the ESP32). The module is
 *                   specified for 5 V; 3.3 V VCC sometimes works but reduces
 *                   reliability / range.
 *   GND             GND
 *   Trig            GPIO HCSR04_TRIG_PIN (default 19) — 3.3 V logic is enough
 *                   to trigger most HC-SR04 boards.
 *   Echo            NOT directly to the ESP32. The Echo pin swings up to ~5 V.
 *                   Use a resistor divider to ~3.3 V then to HCSR04_ECHO_PIN:
 *
 *       Echo ──[R1=1 kΩ]──┬── GPIO HCSR04_ECHO_PIN (default 18)
 *                           │
 *                          [R2=2 kΩ]
 *                           │
 *                          GND
 *
 *       (≈3.3 V at the junction when Echo is high.) Or use a logic level
 *       shifter set to 5 V → 3.3 V. Connecting 5 V Echo straight to GPIO may
 *       damage the ESP32.
 *
 *   Pins 19 (Trig) / 18 (Echo); pH UART2 uses 16–17; temp DS18B20=4; servo=25;
 *   motor=26/27, EC=34, I2C=21/22. Override via build_flags if needed.
 *
 * ── API ─────────────────────────────────────────────────────────────────────
 *   hcsr04_init()              — call once from setup().
 *   hcsr04_set_air_temp_c(T) — dry-air speed of sound (~331.3+0.606*T m/s); call
 *                              before reads with your DS18B20 °C (or room temp).
 *   hcsr04_read_cm()           — one ping, distance in cm, or negative if no echo.
 *   hcsr04_read_cm_median()  — several pings, median cm (gap HCSR04_PING_GAP_MS).
 *
 *   Tune with build_flags if needed: HCSR04_CM_SCALE, HCSR04_CM_OFFSET,
 *   HCSR04_ECHO_OFFSET_US (µs subtracted from raw echo width).
 */

#ifndef HCSR04_TRIG_PIN
#define HCSR04_TRIG_PIN  19
#endif
#ifndef HCSR04_ECHO_PIN
#define HCSR04_ECHO_PIN  18
#endif

/** pulseIn timeout (µs). ~30 ms allows ~5 m round-trip margin. */
#ifndef HCSR04_TIMEOUT_US
#define HCSR04_TIMEOUT_US  30000UL
#endif

/** ms between pings (echo must finish; 25 ms typical; raise to 60 for ~4 m+ range). */
#ifndef HCSR04_PING_GAP_MS
#define HCSR04_PING_GAP_MS  25
#endif

#ifndef HCSR04_CM_SCALE
#define HCSR04_CM_SCALE  1.0f
#endif
#ifndef HCSR04_CM_OFFSET
#define HCSR04_CM_OFFSET 0.0f
#endif

/** Inches from tank bottom to sensor — water depth (in) = this − measured air gap (in). Override in platformio.ini if needed. */
#ifndef HCSR04_SENSOR_HEIGHT_INCHES
#define HCSR04_SENSOR_HEIGHT_INCHES  35.0f
#endif
/** Subtract this many µs from measured echo (rarely needed; default 0). */
#ifndef HCSR04_ECHO_OFFSET_US
#define HCSR04_ECHO_OFFSET_US  0
#endif

void   hcsr04_init();
void   hcsr04_set_air_temp_c(float celsius);
float  hcsr04_read_cm();
float  hcsr04_read_cm_median(uint8_t samples);
