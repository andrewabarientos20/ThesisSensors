#include "motor_l9110.h"
#if defined(ARDUINO_ARCH_ESP32)
#include "esp32-hal-ledc.h"
#include "driver/gpio.h"
#endif

#if defined(ARDUINO_ARCH_ESP32)
static void l9110_pins_max_drive_low() {
    gpio_set_drive_capability((gpio_num_t)L9110_PIN_IA, GPIO_DRIVE_CAP_3);
    gpio_set_drive_capability((gpio_num_t)L9110_PIN_IB, GPIO_DRIVE_CAP_3);
}
#endif

void l9110_brake_pins_immediate() {
    pinMode(L9110_PIN_IA, OUTPUT);
    pinMode(L9110_PIN_IB, OUTPUT);
    digitalWrite(L9110_PIN_IA, LOW);
    digitalWrite(L9110_PIN_IB, LOW);
#if defined(ARDUINO_ARCH_ESP32)
    l9110_pins_max_drive_low();
#endif
}

static void l9110_apply_direction(int8_t dir) {
    const uint8_t d = L9110_PWM_DUTY_DEFAULT;
    noInterrupts();
#if defined(ARDUINO_ARCH_ESP32)
    if (dir != 0) {
        pinMode(L9110_PIN_IA, OUTPUT);
        pinMode(L9110_PIN_IB, OUTPUT);
    }
#endif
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
    l9110_brake_pins_immediate();
    analogWriteResolution(8);
#if defined(ARDUINO_ARCH_ESP32)
    analogWriteFrequency(L9110_PWM_FREQ_HZ);
#endif
    l9110_stop();
}

void l9110_forward() {
    l9110_apply_forward();
}

void l9110_reverse() {
    l9110_apply_reverse();
}

void l9110_stop() {
    l9110_apply_stop();
#if defined(ARDUINO_ARCH_ESP32)
    /* Release LEDC so pins are plain GPIO LOW — reduces stray pulses when rails sag on AC cut / unplug. */
    ledcDetachPin(L9110_PIN_IA);
    ledcDetachPin(L9110_PIN_IB);
    pinMode(L9110_PIN_IA, OUTPUT);
    pinMode(L9110_PIN_IB, OUTPUT);
    digitalWrite(L9110_PIN_IA, LOW);
    digitalWrite(L9110_PIN_IB, LOW);
    l9110_pins_max_drive_low();
#endif
}
