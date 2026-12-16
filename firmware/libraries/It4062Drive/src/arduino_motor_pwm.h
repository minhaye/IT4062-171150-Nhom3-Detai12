#pragma once

#include <Arduino.h>
#include <soc/soc_caps.h>
#include "motor_outputs.h"

namespace car {
static_assert(SOC_LEDC_CHANNEL_NUM >= 8, "The four independent H bridges require eight LEDC channels");
struct ArduinoMotorPwm {
    void gpio_low(int pin) {
        pinMode(pin, OUTPUT);
        digitalWrite(pin, LOW);
    }

    bool attach(int pin) { return ledcAttach(pin, PWM_FREQ, PWM_RES); }
    bool write(int pin, int duty) { return ledcWrite(pin, duty); }

    void fallback_low(int pin) {
        // A failed detach or GPIO mux fault cannot be certified in software.
        // The fault latch still inhibits all motion and reports failure.
        ledcDetach(pin);
        gpio_low(pin);
    }
};
} // namespace car
