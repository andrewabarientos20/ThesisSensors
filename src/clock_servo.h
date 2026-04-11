#pragma once
#include <Arduino.h>

/**
 * MG995-style servo — signal on GPIO; 5–6 V + common GND (not from ESP32 logic pins).
 *
 * Default CLOCK_SERVO_CONTINUOUS_ROTATION=1: **timed** CCW/CW runs (no angle), then neutral.
 * Positional servo: set CLOCK_SERVO_CONTINUOUS_ROTATION=0 and tune US_* endpoints.
 */
#ifndef CLOCK_SERVO_PIN
#define CLOCK_SERVO_PIN  25
#endif

/** 1 = timed run + neutral (CR / “360°” mod). 0 = hold angle with µs (real positional servo). */
#ifndef CLOCK_SERVO_CONTINUOUS_ROTATION
#define CLOCK_SERVO_CONTINUOUS_ROTATION  1
#endif

#if CLOCK_SERVO_CONTINUOUS_ROTATION

/** Stopped — trim until gearbox truly stops (often ~1500 µs). */
#ifndef CLOCK_SERVO_NEUTRAL_US
#define CLOCK_SERVO_NEUTRAL_US  1500
#endif
/**
 * CR drive µs (~80% of “full” ±500 µs from CLOCK_SERVO_NEUTRAL_US).
 * Override with explicit CLOCK_SERVO_CCW_US / CLOCK_SERVO_CW_US if needed.
 */
#ifndef CLOCK_SERVO_SPEED_PERCENT
#define CLOCK_SERVO_SPEED_PERCENT  80
#endif
#ifndef CLOCK_SERVO_CCW_US
#define CLOCK_SERVO_CCW_US  (CLOCK_SERVO_NEUTRAL_US - (500 * CLOCK_SERVO_SPEED_PERCENT / 100))
#endif
#ifndef CLOCK_SERVO_CW_US
#define CLOCK_SERVO_CW_US  (CLOCK_SERVO_NEUTRAL_US + (500 * CLOCK_SERVO_SPEED_PERCENT / 100))
#endif
/** CCW pulse length; gear may keep reversing until L9110_POWERON_REV1_MS. */
#ifndef CLOCK_SERVO_CR_CCW_MS
#define CLOCK_SERVO_CR_CCW_MS  1000UL
#endif
#ifndef CLOCK_SERVO_CR_CW_MS
#define CLOCK_SERVO_CR_CW_MS  1000UL
#endif

#else

#ifndef CLOCK_SERVO_US_2_OCLOCK
#define CLOCK_SERVO_US_2_OCLOCK  1850
#endif
#ifndef CLOCK_SERVO_US_12_OCLOCK
#define CLOCK_SERVO_US_12_OCLOCK 1520
#endif
/** 1 = interpolate µs during sweep; 0 = jump to target and hold (safer if servo misbehaves). */
#ifndef CLOCK_SERVO_USE_SWEEP
#define CLOCK_SERVO_USE_SWEEP  0
#endif
#ifndef CLOCK_SERVO_SWEEP_MS
#define CLOCK_SERVO_SWEEP_MS  1500UL
#endif

#endif

void clock_servo_init();
void clock_servo_abort_to_home();
void clock_servo_begin_to_12();
void clock_servo_begin_to_2();
/** Call often from loop; returns true while move in progress. */
bool clock_servo_tick();
