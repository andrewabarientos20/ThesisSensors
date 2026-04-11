#pragma once
#include <Arduino.h>

/**
 * L9110S — PWM duty L9110_PWM_DUTY_DEFAULT. Power-on sequence timing in main.cpp; manual: f/b/m | mf|mb|mn.
 */

#ifndef L9110_PIN_IA
#define L9110_PIN_IA  26
#endif
#ifndef L9110_PIN_IB
#define L9110_PIN_IB  27
#endif

/** L9110 PWM duty 1–255; 255 = full bridge drive (tune down if motor runs too hot). */
#ifndef L9110_PWM_DUTY_DEFAULT
#define L9110_PWM_DUTY_DEFAULT  255
#endif

/** Lower Hz ⇒ stronger drive / more torque at the same duty (same avg. voltage ≈ same no-load speed). */
#ifndef L9110_PWM_FREQ_HZ
#define L9110_PWM_FREQ_HZ  1000u
#endif

/** Pause after first reverse+CCW block, before pre-sample forward. */
#ifndef L9110_POWERON_PAUSE_MS
#define L9110_POWERON_PAUSE_MS  2000UL
#endif
/** Pause after post-sample reverse, before servo CW. */
#ifndef L9110_POWERON_PAUSE_AFTER_REV3_MS
#define L9110_POWERON_PAUSE_AFTER_REV3_MS  1000UL
#endif
/** Idle after servo CW before final short forward (boot tail). */
#ifndef L9110_POWERON_PAUSE_AFTER_SERVO_MS
#define L9110_POWERON_PAUSE_AFTER_SERVO_MS  2000UL
#endif
/** Delay before first motor move at boot (servo neutral, bridge idle). Override in platformio.ini: -D L9110_POWERON_WAIT_MS=2000UL */
#ifndef L9110_POWERON_WAIT_MS
#define L9110_POWERON_WAIT_MS  10000UL
#endif
/** Gear reverse with servo CCW; match REV1_MS to CLOCK_SERVO_CR_CCW_MS for same duration. */
#ifndef L9110_POWERON_REV1_MS
#define L9110_POWERON_REV1_MS  1000UL
#endif
#ifndef L9110_POWERON_FWD2_MS
#define L9110_POWERON_FWD2_MS  2100UL
#endif
#ifndef L9110_POWERON_REV3_MS
#define L9110_POWERON_REV3_MS  2500UL
#endif
#ifndef L9110_POWERON_FWD1_MS
#define L9110_POWERON_FWD1_MS  500UL
#endif

void l9110_init();
void l9110_forward();
void l9110_reverse();
void l9110_stop();

/** Serial f/b/m | HTTP mf, mb, mn */
