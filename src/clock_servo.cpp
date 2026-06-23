#include "clock_servo.h"
#include <ESP32Servo.h>

static Servo s_servo;

static enum { Idle, To12, To2 } s_move = Idle;
static unsigned long s_t0 = 0;
/** 0 = use CLOCK_SERVO_CR_CCW_MS in tick; else override CCW pulse length (ms). */
static uint16_t s_ccw_duration_ms = 0;
/** 0 = use CLOCK_SERVO_CR_CW_MS in tick; else override CW pulse length (ms). */
static uint16_t s_cw_duration_ms = 0;

#if !CLOCK_SERVO_CONTINUOUS_ROTATION
static uint16_t s_fromUs = 0;
static uint16_t s_toUs   = 0;
#endif

static void write_us(uint16_t us) {
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    s_servo.writeMicroseconds(constrain(us, CLOCK_SERVO_ATTACH_MIN_US, CLOCK_SERVO_ATTACH_MAX_US));
#else
    s_servo.writeMicroseconds(constrain(us, 500, 2500));
#endif
}

void clock_servo_init() {
    s_servo.setPeriodHertz(50);
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    s_servo.attach(CLOCK_SERVO_PIN, CLOCK_SERVO_ATTACH_MIN_US, CLOCK_SERVO_ATTACH_MAX_US);
#else
    s_servo.attach(CLOCK_SERVO_PIN, 500, 2500);
#endif
    s_move = Idle;
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    write_us(CLOCK_SERVO_NEUTRAL_US);
    Serial.println(F("[SERVO] CR: neutral at boot; CCW/CW pulse lengths in clock_servo.h."));
#else
    write_us(CLOCK_SERVO_US_2_OCLOCK);
#endif
    delay(400);
}

void clock_servo_abort_to_home() {
    s_move           = Idle;
    s_ccw_duration_ms = 0;
    s_cw_duration_ms  = 0;
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    write_us(CLOCK_SERVO_NEUTRAL_US);
#else
    write_us(CLOCK_SERVO_US_2_OCLOCK);
#endif
}

void clock_servo_begin_to_12() {
    clock_servo_begin_to_12_ms(0);
}

void clock_servo_begin_to_12_ms(uint16_t duration_ms) {
    s_t0   = millis();
    s_move = To12;
    s_ccw_duration_ms = duration_ms;
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    write_us(CLOCK_SERVO_CCW_US);
#else
    s_fromUs = CLOCK_SERVO_US_2_OCLOCK;
    s_toUs   = CLOCK_SERVO_US_12_OCLOCK;
 #if CLOCK_SERVO_USE_SWEEP
    write_us(s_fromUs);
 #else
    write_us(s_toUs);
 #endif
#endif
}

void clock_servo_begin_to_2() {
    s_t0   = millis();
    s_move = To2;
    s_cw_duration_ms = 0;
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    write_us(CLOCK_SERVO_CW_US);
#else
    s_fromUs = CLOCK_SERVO_US_12_OCLOCK;
    s_toUs   = CLOCK_SERVO_US_2_OCLOCK;
 #if CLOCK_SERVO_USE_SWEEP
    write_us(s_fromUs);
 #else
    write_us(s_toUs);
 #endif
#endif
}

void clock_servo_begin_to_2_full() {
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    s_t0   = millis();
    s_move = To2;
    s_cw_duration_ms = 0;
    write_us(CLOCK_SERVO_CW_US_FULL);
#else
    clock_servo_begin_to_2();
#endif
}

void clock_servo_begin_to_2_full_ms(uint16_t duration_ms) {
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    s_t0   = millis();
    s_move = To2;
    s_cw_duration_ms = duration_ms;
    write_us(CLOCK_SERVO_CW_US_FULL);
#else
    clock_servo_begin_to_2();
#endif
}

bool clock_servo_tick() {
    if (s_move == Idle)
        return false;

    const unsigned long elapsed = millis() - s_t0;

#if CLOCK_SERVO_CONTINUOUS_ROTATION
    if (s_move == To12) {
        const unsigned long need_ms =
            (s_ccw_duration_ms != 0) ? (unsigned long)s_ccw_duration_ms : (unsigned long)CLOCK_SERVO_CR_CCW_MS;
        if (elapsed >= need_ms) {
            write_us(CLOCK_SERVO_NEUTRAL_US);
            s_move            = Idle;
            s_ccw_duration_ms = 0;
            return false;
        }
        return true;
    }
    if (s_move == To2) {
        const unsigned long need_ms =
            (s_cw_duration_ms != 0) ? (unsigned long)s_cw_duration_ms : (unsigned long)CLOCK_SERVO_CR_CW_MS;
        if (elapsed >= need_ms) {
            write_us(CLOCK_SERVO_NEUTRAL_US);
            s_move           = Idle;
            s_cw_duration_ms = 0;
            return false;
        }
        return true;
    }
    return false;
#else
    if (!CLOCK_SERVO_USE_SWEEP) {
        if (elapsed >= CLOCK_SERVO_SWEEP_MS) {
            write_us(s_toUs);
            s_move = Idle;
            return false;
        }
        return true;
    }

    if (elapsed >= CLOCK_SERVO_SWEEP_MS) {
        write_us(s_toUs);
        s_move = Idle;
        return false;
    }
    const float t = (float)elapsed / (float)CLOCK_SERVO_SWEEP_MS;
    const uint16_t us =
        (uint16_t)((float)s_fromUs + t * (float)((int)s_toUs - (int)s_fromUs));
    write_us(us);
    return true;
#endif
}
