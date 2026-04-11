#include "hcsr04_ultrasonic.h"

/** Air temp for v ≈ 331.3 + 0.606·T (m/s), dry air; improves cm vs fixed 343 m/s. */
static float s_airTempC = 25.0f;

/** Round-trip: distance_cm = t_us * (v_m_per_s / 20000). */
static float echo_us_to_cm(float echo_us) {
    if (echo_us <= 0.0f)
        return -1.0f;
    const float vMs   = 331.3f + 0.606f * s_airTempC;
    const float rawCm = echo_us * (vMs / 20000.0f);
    const float cm    = rawCm * HCSR04_CM_SCALE + HCSR04_CM_OFFSET;
    return (cm > 0.0f) ? cm : 0.0f;
}

static float ping_cm_once(uint32_t timeout_us) {
    digitalWrite(HCSR04_TRIG_PIN, LOW);
    delayMicroseconds(2);
    digitalWrite(HCSR04_TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(HCSR04_TRIG_PIN, LOW);

    const unsigned long dur = pulseIn(HCSR04_ECHO_PIN, HIGH, timeout_us);
    if (dur == 0UL)
        return -1.0f;
    long adj = (long)dur - (long)HCSR04_ECHO_OFFSET_US;
    if (adj <= 0L)
        return -1.0f;
    return echo_us_to_cm((float)adj);
}

void hcsr04_init() {
    pinMode(HCSR04_TRIG_PIN, OUTPUT);
    digitalWrite(HCSR04_TRIG_PIN, LOW);
    pinMode(HCSR04_ECHO_PIN, INPUT);
}

void hcsr04_set_air_temp_c(float celsius) {
    if (celsius >= -30.0f && celsius <= 55.0f)
        s_airTempC = celsius;
}

float hcsr04_read_cm() {
    return ping_cm_once(HCSR04_TIMEOUT_US);
}

float hcsr04_read_cm_median(uint8_t samples) {
    if (samples < 1)
        samples = 1;
    if (samples > 15)
        samples = 15;

    float buf[15];
    uint8_t n = 0;
    for (uint8_t i = 0; i < samples; ++i) {
        const float c = ping_cm_once(HCSR04_TIMEOUT_US);
        if (c >= 0.0f)
            buf[n++] = c;
        /** HC-SR04 needs the previous echo to finish; 60 µs was too short and skewed median. */
        if (i + 1u < samples)
            delay(HCSR04_PING_GAP_MS);
    }
    if (n == 0)
        return -1.0f;

    for (uint8_t i = 1; i < n; ++i) {
        float x = buf[i];
        int j = (int)i - 1;
        while (j >= 0 && buf[(uint8_t)j] > x) {
            buf[(uint8_t)(j + 1)] = buf[(uint8_t)j];
            --j;
        }
        buf[(uint8_t)(j + 1)] = x;
    }
    if ((n & 1U) != 0)
        return buf[n / 2];
    return (buf[n / 2 - 1] + buf[n / 2]) * 0.5f;
}
