#include "clock_servo.h"
#include <ESP32Servo.h>

static Servo s_servo;

static enum { Idle, To12, To2 } s_move = Idle;
static unsigned long s_t0 = 0;

#if !CLOCK_SERVO_CONTINUOUS_ROTATION
static uint16_t s_fromUs = 0;
static uint16_t s_toUs   = 0;
#endif

static void write_us(uint16_t us) {
    s_servo.writeMicroseconds(constrain(us, 500, 2500));
}

void clock_servo_init() {
    s_servo.setPeriodHertz(50);
    s_servo.attach(CLOCK_SERVO_PIN, 500, 2500);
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
    s_move = Idle;
#if CLOCK_SERVO_CONTINUOUS_ROTATION
    write_us(CLOCK_SERVO_NEUTRAL_US);
#else
    write_us(CLOCK_SERVO_US_2_OCLOCK);
#endif
}

void clock_servo_begin_to_12() {
    s_t0   = millis();
    s_move = To12;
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

bool clock_servo_tick() {
    if (s_move == Idle)
        return false;

    const unsigned long elapsed = millis() - s_t0;

#if CLOCK_SERVO_CONTINUOUS_ROTATION
    if (s_move == To12) {
        if (elapsed >= CLOCK_SERVO_CR_CCW_MS) {
            write_us(CLOCK_SERVO_NEUTRAL_US);
            s_move = Idle;
            return false;
        }
        return true;
    }
    if (s_move == To2) {
        if (elapsed >= CLOCK_SERVO_CR_CW_MS) {
            write_us(CLOCK_SERVO_NEUTRAL_US);
            s_move = Idle;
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
