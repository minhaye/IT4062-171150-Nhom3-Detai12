#include "src/it4062_drive/arduino_motor_pwm.h"
#include "src/it4062_drive/calibration_pulse.h"

// Bench-only raw polarity; leave the wheels lifted. This sketch has no BLE.
constexpr car::Motors MOTORS{{{4, 5, true, 1}, {6, 7, false, 1},
                              {8, 9, true, 1}, {10, 11, false, 1}}};
car::ArduinoMotorPwm pwm;
car::MotorOutputs<car::ArduinoMotorPwm> outputs(pwm, MOTORS);
car::CalibrationPulse<decltype(outputs)> pulse(outputs);

void setup() {
    const bool ready = outputs.begin();
    Serial.begin(115200);
    Serial.println(ready ? "Lift all wheels. Send 1..4, -1..-4 or 0, with LF or CRLF."
                         : "PWM FAULT. Cut motor power.");
}

void loop() {
    static char line[2];
    static std::size_t size = 0;
    static bool invalid = false, trailing_cr = false;
    pulse.service(millis());
    for (unsigned count = 0; count < 32 && Serial.available() > 0; ++count) {
        const char input = static_cast<char>(Serial.read());
        if (input == '\n') {
            const auto now = millis();
            pulse.service(now);
            const auto motor = invalid ? car::INVALID_SELECTION : car::parse_selection(line, size);
            pulse.select(motor, now);
            size = 0;
            invalid = trailing_cr = false;
        } else if (input == '\r' && !trailing_cr) {
            trailing_cr = true;
        } else if (trailing_cr || size == sizeof(line)) {
            invalid = true;
        } else {
            line[size++] = input;
        }
    }
    delay(2);
}
