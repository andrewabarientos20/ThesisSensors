#pragma once
#include <Arduino.h>

/**
 * L9110S — PWM duty L9110_PWM_DUTY_DEFAULT. Power-on sequence timing in main.cpp; manual: f/b/m | mf|mb|mn.
 * Call l9110_brake_pins_immediate() before any long delay if l9110_init() has not run yet.
 *
 * Hot-unplug / contactor off: when AC drops, ESP32 and driver rails can decay at different rates — GPIO may
 * float and the bridge can briefly see a false "reverse" drive. Firmware detaches PWM, forces IA/IB LOW, and
 * uses max GPIO drive on those lines while stopped.
 *
 * Two adapters on one extension (USB-C ESP32 + separate brick for motor/servo red): unplugging the extension
 * removes AC from both, but each brick’s output capacitors decay differently. Often the motor +V rail stays up
 * longer than the ESP32 3.3 V rail — the L9110 still has supply while GPIO is no longer valid → brief uncommanded
 * motion. Same mitigations: pull-downs on IA/IB, flyback on the DC motor, and/or cutting motor +V with mains.
 * Hardware (recommended): ~10 kΩ from each L9110 input (IA, IB) to **driver/motor GND**; flyback diode (or RC snubber)
 * across the **gear motor** terminals to dump inductive / “stored” energy so it does not appear as a spurious
 * reverse through the bridge. Firmware cannot clamp the motor wires — only the logic inputs.
 *
 * For **no motion at all** when the **main plug** is pulled, the **motor supply** must drop with AC (e.g. motor
 * +V through a relay/contactor that de-energizes when mains is lost). The MCU cannot hold GPIO after VDD collapses.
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
/** Delay before first motor move at boot (servo neutral, bridge idle). Override in platformio.ini: -D L9110_POWERON_WAIT_MS=… */
#ifndef L9110_POWERON_WAIT_MS
#define L9110_POWERON_WAIT_MS  30000UL
#endif
/** First-block gear motor reverse duration (servo CCW uses L9110_POWERON_BOOT_SERVO_CCW_MS). */
#ifndef L9110_POWERON_REV1_MS
#define L9110_POWERON_REV1_MS  3000UL
#endif
/** Joint block: servo CCW duration (match REV1 for simultaneous CCW + gear reverse). */
#ifndef L9110_POWERON_BOOT_SERVO_CCW_MS
#define L9110_POWERON_BOOT_SERVO_CCW_MS  3000UL
#endif
#ifndef L9110_POWERON_FWD2_MS
#define L9110_POWERON_FWD2_MS  2000UL
#endif
#ifndef L9110_POWERON_REV3_MS
#define L9110_POWERON_REV3_MS  2200UL
#endif
/** After post-sample rev + pause: servo CW only, full pulse (`clock_servo_begin_to_2_full_ms`). */
#ifndef L9110_POST_SAMPLE_SERVO_CW_MS
#define L9110_POST_SAMPLE_SERVO_CW_MS  2000UL
#endif
/** Idle after that servo move, before final gear forward. */
#ifndef L9110_POST_SAMPLE_PAUSE_AFTER_SERVO_MS
#define L9110_POST_SAMPLE_PAUSE_AFTER_SERVO_MS  2000UL
#endif
/** Final gear forward (servo neutral). */
#ifndef L9110_POST_SAMPLE_FINAL_FWD_MS
#define L9110_POST_SAMPLE_FINAL_FWD_MS  400UL
#endif

/** Drive both bridge inputs low before PWM init (prevents stray direction at cold boot). */
void l9110_brake_pins_immediate();

void l9110_init();
void l9110_forward();
void l9110_reverse();
void l9110_stop();

/** Serial f/b/m | HTTP mf, mb, mn */
