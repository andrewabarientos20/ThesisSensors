#include "motor_l9110.h"

static void l9110_apply_direction(int8_t dir) {
    const uint8_t d = L9110_PWM_DUTY_DEFAULT;
    noInterrupts();
    if (dir > 0) {
        analogWrite(L9110_PIN_IB, 0);
        analogWrite(L9110_PIN_IA, d);
    } else if (dir < 0) {
        analogWrite(L9110_PIN_IA, 0);
        analogWrite(L9110_PIN_IB, d);
    } else {
        analogWrite(L9110_PIN_IA, 0);
        analogWrite(L9110_PIN_IB, 0);
    }
    interrupts();
}

static inline void l9110_apply_forward() {
    l9110_apply_direction(1);
}

static inline void l9110_apply_reverse() {
    l9110_apply_direction(-1);
}

static inline void l9110_apply_stop() {
    l9110_apply_direction(0);
}

void l9110_init() {
    analogWriteResolution(8);
#if defined(ARDUINO_ARCH_ESP32)
    analogWriteFrequency(L9110_PWM_FREQ_HZ);
#endif
    l9110_apply_stop();
}

void l9110_forward() {
    l9110_apply_forward();
}

void l9110_reverse() {
    l9110_apply_reverse();
}

void l9110_stop() {
    l9110_apply_stop();
}
