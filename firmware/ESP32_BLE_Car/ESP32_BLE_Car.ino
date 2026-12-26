#include <Arduino.h>
#include "motor_calibration.h"
#include "control_gate.h"

#ifndef IT4062_USB
#define IT4062_USB 0
#endif
#ifndef IT4062_BENCH
#define IT4062_BENCH 0
#endif
#if IT4062_USB && IT4062_BENCH
#error "Select only one of IT4062_USB and IT4062_BENCH"
#endif

#if IT4062_USB
#if !defined(CONFIG_IDF_TARGET_ESP32S3) || !ARDUINO_USB_CDC_ON_BOOT || !ARDUINO_USB_MODE
#error "USB production requires ESP32-S3 Hardware CDC and JTAG with USB CDC On Boot enabled"
#endif
#include <esp_random.h>
#include <esp_system.h>
#include "usb_pulse.h"
#else
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#endif
#include "src/it4062_drive/arduino_motor_pwm.h"
#include "session_mailbox.h"
#include "calibration_mailbox.h"
#include "bench_run.h"
#include "drive_mode.h"
#if IT4062_USB
#include "usb_session.h"
#endif

#ifndef IT4062_PWM_TRACE
#define IT4062_PWM_TRACE 0
#endif

// Centralized pinmap (IT4062_PINMAP) and motor direction signs (DIR_M1..DIR_M4)
// live in firmware/libraries/It4062Drive/src/motor_outputs.h.
// Both DRV8833 EEP pins are hardwired high. There is no GPIO power cutoff.
constexpr car::Motors MOTORS = car::make_default_motors();

namespace {
struct ReadablePwm : car::ArduinoMotorPwm {
    int read(int pin) const { return ledcRead(pin); }
    uint32_t now() const { return millis(); }
    uint32_t now_us() const { return micros(); }
    void wait_us(uint32_t us) const { delayMicroseconds(us); }
};

#if IT4062_BENCH
constexpr char NAME[] = "IT4062-BENCH";
constexpr char SERVICE[] = "a1f40620-4b12-4a01-8b01-000000000011";
constexpr char CMD[] = "a1f40620-4b12-4a01-8b01-000000000012";
constexpr char ACK[] = "a1f40620-4b12-4a01-8b01-000000000013";
constexpr size_t ACK_SIZE = car::BENCH_ACK_SIZE;
car::BenchRun bench;
car::BenchPwm<ReadablePwm> pwm(bench, MOTORS);
#else
#if !IT4062_USB
constexpr char NAME[] = "IT4062-CAR";
constexpr char SERVICE[] = "a1f40620-4b12-4a01-8b01-000000000001";
constexpr char CMD[] = "a1f40620-4b12-4a01-8b01-000000000002";
constexpr char ACK[] = "a1f40620-4b12-4a01-8b01-000000000003";
constexpr char CAL_CMD[] = "a1f40620-4b12-4a01-8b01-000000000004";
constexpr char CAL_ACK[] = "a1f40620-4b12-4a01-8b01-000000000005";
constexpr size_t ACK_SIZE = car::ACK_SIZE;
#endif
ReadablePwm pwm;
car::DriveMode drive_mode = car::DEFAULT_DRIVE_MODE;
#if IT4062_USB
car::usb::Session usb_session;
#else
uint32_t pwm_zero_at_us = 0;
car::CalibrationState calibration;
#endif
#endif

car::MotorOutputs<decltype(pwm)> outputs(pwm, MOTORS);
car::SideRamp<decltype(outputs)> ramp(outputs, MOTORS);
car::Gate gate;
bool started = false;
bool target_pending = false, pwm_fault_logged = false;
uint16_t drive_seq = 0;

#if !IT4062_USB
car::SessionMailbox mailbox;
NimBLECharacteristic* ack_char = nullptr;
#if !IT4062_BENCH
car::CalibrationMailbox cal_mailbox;
NimBLECharacteristic* cal_ack_char = nullptr;
#endif
StaticSemaphore_t mailbox_mutex_storage;
SemaphoreHandle_t mailbox_mutex = nullptr;
bool restart_advertising = false;

// USB can stall independently of the motor loop. Drop diagnostics if the
// bounded queue fills. The BLE STOP report does not depend on this queue.
struct LogLine { char text[160]; };
QueueHandle_t log_queue = nullptr;
void log_writer(void*) {
    LogLine line{};
    while (true) {
        if (xQueueReceive(log_queue, &line, portMAX_DELAY) == pdTRUE) Serial.println(line.text);
    }
}

template<class... Args>
void log_event(const char* format, Args... args) {
    if (!log_queue) return;
    LogLine line{};
    snprintf(line.text, sizeof(line.text), format, args...);
    xQueueSend(log_queue, &line, 0);
}

const char* end_name(car::End reason) {
    switch (reason) {
        case car::End::stop: return "STOP";
        case car::End::timeout: return "STOP timeout";
        case car::End::watchdog: return "WATCHDOG";
        case car::End::disconnect: return "STOP disconnect";
        case car::End::ack_fault: return "FAULT ACK";
        case car::End::pwm_fault: return "FAULT PWM";
        default: return "FAULT";
    }
}

class MailboxLock {
public:
    MailboxLock() { xSemaphoreTake(mailbox_mutex, portMAX_DELAY); }
    ~MailboxLock() { xSemaphoreGive(mailbox_mutex); }
    MailboxLock(const MailboxLock&) = delete;
    MailboxLock& operator=(const MailboxLock&) = delete;
};

class ServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
        const auto handle = info.getConnHandle();
        bool accepted;
        {
            MailboxLock lock;
            accepted = mailbox.connect(handle);
        }
        if (!accepted) server->disconnect(handle);
    }

    void onDisconnect(NimBLEServer*, NimBLEConnInfo& info, int) override {
        MailboxLock lock;
        mailbox.disconnect(info.getConnHandle());
    }
};

class CommandCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* characteristic, NimBLEConnInfo& info) override {
        auto value = characteristic->getValue();
        car::Mail mail;
        mail.received = millis();
        mail.size = value.size();
        for (size_t i = 0; i < mail.size && i < mail.data.size(); ++i) mail.data[i] = value.data()[i];
        MailboxLock lock;
        mailbox.receive(info.getConnHandle(), mail);
    }
};

class AckCallbacks : public NimBLECharacteristicCallbacks {
    void onStatus(NimBLECharacteristic*, int status) override {
        if (status == 0) return;
        MailboxLock lock;
        mailbox.failed_ack();
    }

    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& info, uint16_t value) override {
        MailboxLock lock;
        mailbox.subscribe(info.getConnHandle(), (value & 1) != 0);
    }
};

ServerCallbacks server_callbacks;
CommandCallbacks command_callbacks;
AckCallbacks ack_callbacks;
#if !IT4062_BENCH
class CalCommandCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* characteristic, NimBLEConnInfo& info) override {
        auto value = characteristic->getValue();
        car::CalMail mail;
        mail.size = value.size();
        for (size_t i = 0; i < mail.size && i < mail.data.size(); ++i) mail.data[i] = value.data()[i];
        MailboxLock lock;
        cal_mailbox.receive(info.getConnHandle(), mail);
    }
};

class CalAckCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& info, uint16_t value) override {
        MailboxLock lock;
        cal_mailbox.subscribe(info.getConnHandle(), (value & 1) != 0);
    }
};

CalCommandCallbacks cal_command_callbacks;
CalAckCallbacks cal_ack_callbacks;
#endif
#else
// No diagnostics are written to the framed CDC channel.
template<class... Args>
void log_event(const char*, Args...) {}
const char* end_name(car::End) { return ""; }
#endif

void force_safe(uint32_t now, car::End reason = car::End::none) {
    target_pending = false;
    bool zeroed = ramp.stop(now);
#if IT4062_BENCH
    if (zeroed && !pwm.confirm_zero()) {
        outputs.latch_fault();
        zeroed = false;
    }
#elif IT4062_USB
    if (zeroed) usb_session.mark_zero_written(micros());
#else
    if (zeroed) pwm_zero_at_us = micros();
#endif
    if (!zeroed) {
        gate.fail();
        reason = car::End::pwm_fault;
    }
#if IT4062_BENCH
    if (bench.finish(reason, zeroed)) {
        log_event("%s t=%lu zero=%d", end_name(reason), (unsigned long)now, int(zeroed));
        log_event("SUMMARY mask=%u duty=%d peak=%u,%u,%u,%u nonzero_ms=%u,%u,%u,%u stop=%d",
                  unsigned(bench.mask), bench.duty,
                  unsigned(bench.peak[0]), unsigned(bench.peak[1]), unsigned(bench.peak[2]), unsigned(bench.peak[3]),
                  unsigned(bench.nonzero_ms[0]), unsigned(bench.nonzero_ms[1]),
                  unsigned(bench.nonzero_ms[2]), unsigned(bench.nonzero_ms[3]), int(zeroed));
    } else if (!zeroed && !pwm_fault_logged) {
        log_event("FAULT PWM zero=%d", int(zeroed));
    }
#else
    if ((IT4062_PWM_TRACE && reason != car::End::none && reason != car::End::pwm_fault) ||
        (!zeroed && !pwm_fault_logged) || reason == car::End::ack_fault)
        log_event("%s t=%lu zero=%d", end_name(reason), (unsigned long)now, int(zeroed));
#endif
    pwm_fault_logged = pwm_fault_logged || !zeroed;
}

void fault(uint32_t now, car::End reason = car::End::fault) {
    gate.fail();
    force_safe(now, reason);
}

bool service_gate_timeout(uint32_t now) {
    if (gate.tick(now)) {
        force_safe(now, car::End::watchdog);
        return true;
    }
#if IT4062_BENCH
    if (bench.expired(now)) {
        gate.stop();
        force_safe(now, car::End::timeout);
        return true;
    }
#endif
    return false;
}

car::DriveTarget current_target() {
#if IT4062_BENCH
    return {gate.left, gate.right, bench.mask};
#else
#if IT4062_USB
    if (usb_session.pulse_limit) return {gate.left, gate.right, usb_session.pulse.mask};
#endif
    return car::drive_target(drive_mode, gate.left, gate.right);
#endif
}

#if !IT4062_BENCH && !IT4062_USB
bool motor_outputs_zero() {
    // LEDC readback may lag a duty write. Allow two periods without delaying the loop.
    constexpr uint32_t settle_us = 2000000 / car::PWM_FREQ;
    if (outputs.faulted() || !ramp.reached(0, 0) || micros() - pwm_zero_at_us < settle_us)
        return false;
    for (const auto& motor : MOTORS) {
        if (pwm.read(motor.forward_pin) != 0 || pwm.read(motor.reverse_pin) != 0) return false;
    }
    return true;
}
#endif

void service_ramp(uint32_t now) {
    if (gate.fault || outputs.faulted()) return;
    const auto target = current_target();
#if !IT4062_BENCH && !IT4062_USB
    const auto& gains = calibration.gains;
#else
    const auto& gains = car::NEUTRAL_GAINS;
#endif
    if (!ramp.service(now, target.left, target.right, target.mask, gains)) {
        fault(now, car::End::pwm_fault);
        return;
    }
    if (!target_pending || !ramp.reached(target.left, target.right, target.mask, gains)) return;
    if (IT4062_BENCH || IT4062_PWM_TRACE) {
        const auto duties = car::mapped_duties(MOTORS, target.left, target.right, target.mask, gains);
#if IT4062_BENCH
        if (!bench.reached(duties)) return;
#endif
        const auto read = [](size_t i, bool reverse) {
            return pwm.read(reverse ? MOTORS[i].reverse_pin : MOTORS[i].forward_pin);
        };
        log_event("PWM_TARGET seq=%u t=%lu target=%d,%d,%d,%d pwm=%d/%d,%d/%d,%d/%d,%d/%d",
                  unsigned(drive_seq), (unsigned long)now, duties[0], duties[1], duties[2], duties[3],
                  read(0, false), read(0, true), read(1, false), read(1, true),
                  read(2, false), read(2, true), read(3, false), read(3, true));
    }
    target_pending = false;
}

std::array<uint8_t, car::ACK_SIZE> apply_command(const car::Mail& mail, uint32_t now) {
    const auto& data = mail.data;
    const auto op = data[0];
    const auto seq = car::u16(data.data() + 1);
    const bool was_armed = gate.armed;
    const int old_left = gate.left, old_right = gate.right;
#if IT4062_BENCH
    auto status = bench.command(gate, data.data(), mail.size, now, mail.received);
#else
    auto status = gate.command(data.data(), mail.size, now, mail.received);
#endif
    bool force_zero = !gate.armed || (!gate.left && !gate.right);
#if IT4062_USB
    // A repeated valid neutral DRIVE refreshes the Gate without rewriting
    // eight already-neutral channels. STOP always writes and verifies zero.
    if (status == car::OK && op == car::DRIVE && !old_left && !old_right)
        force_zero = false;
#endif
    if (force_zero) {
        const auto reason = status != car::OK ? car::End::fault :
            op == car::STOP && (was_armed || IT4062_PWM_TRACE) ? car::End::stop : car::End::none;
        force_safe(now, reason);
    }
    if (outputs.faulted()) status = car::NOT_READY;
    if (status == car::OK && op == car::ARM && (IT4062_BENCH || IT4062_PWM_TRACE))
        log_event("ARM seq=%u t=%lu", unsigned(seq), (unsigned long)now);
    if (status == car::OK && op == car::DRIVE && (gate.left != old_left || gate.right != old_right)) {
        drive_seq = seq;
        target_pending = gate.left || gate.right;
        if (IT4062_BENCH || IT4062_PWM_TRACE) {
            const auto target = current_target();
            log_event("DRIVE seq=%u t=%lu age=%lu left=%d right=%d mask=%u",
                      unsigned(seq), (unsigned long)now, (unsigned long)(now - mail.received),
                      target.left, target.right, target.mask);
        }
    }
    return {op, data[1], data[2], status, uint8_t(gate.armed)};
}

#if IT4062_USB
// Separate UART0 TX; this never writes to the framed USB Serial/JTAG channel.
void usb_log(const char* event, uint32_t request, unsigned detail = 0,
             unsigned pressure = 0, unsigned short_writes = 0) {
    char line[144];
    const int n = snprintf(line, sizeof(line), "USB %s req=%lu detail=%u pressure=%u short=%u\n",
                           event, (unsigned long)request, detail, pressure, short_writes);
    if (n > 0 && n < int(sizeof(line)) && Serial0.availableForWrite() >= n)
        Serial0.write(reinterpret_cast<const uint8_t*>(line), n);
}

struct UsbHost {
    uint32_t now_ms() const { return millis(); }
    uint32_t now_us() const { return micros(); }
    bool is_plugged() { return Serial.isPlugged(); }
    int read_byte() { return Serial.read(); }
    auto& serial() { return Serial; }
    uint64_t random_token() {
        uint64_t token = 0;
        esp_fill_random(&token, sizeof(token));
        return token;
    }
    car::Gate& gate() { return ::gate; }
    car::DriveMode& drive_mode() { return ::drive_mode; }
    bool target_pending() const { return ::target_pending; }
    bool outputs_faulted() const { return ::outputs.faulted(); }
    void latch_outputs_fault() { ::outputs.latch_fault(); }
    bool ramp_at_zero() const { return ::ramp.reached(0, 0); }
    bool read_all_pwm_zero() const {
        for (const auto& motor : MOTORS) {
            if (pwm.read(motor.forward_pin) != 0 || pwm.read(motor.reverse_pin) != 0) return false;
        }
        return true;
    }
    void force_safe(uint32_t now, car::End reason = car::End::none) { ::force_safe(now, reason); }
    void fault(uint32_t now, car::End reason = car::End::fault) { ::fault(now, reason); }
    bool service_gate_timeout(uint32_t now) { return ::service_gate_timeout(now); }
    void service_ramp(uint32_t now) { ::service_ramp(now); }
    std::array<uint8_t, car::ACK_SIZE> apply_command(const car::Mail& mail, uint32_t now) {
        return ::apply_command(mail, now);
    }
    void log(const char* event, uint32_t request, unsigned detail, unsigned pressure, unsigned short_writes) {
        usb_log(event, request, detail, pressure, short_writes);
    }
};

void service_usb() {
    UsbHost host;
    usb_session.service(host);
}
#else
void service() {
    static uint32_t seen = 0;
#if !IT4062_BENCH
    // Read at most one byte per loop, outside the BLE mailbox lock.
    const auto requested_mode = car::parse_drive_mode(Serial.read());
#endif
    car::SessionMailbox::Batch batch{};
    std::array<uint8_t, ACK_SIZE> reply{};
#if !IT4062_BENCH
    car::CalibrationMailbox::Batch cal_batch{};
    std::array<uint8_t, car::CAL_ACK_SIZE> cal_reply{};
    bool send_cal_reply = false;
#endif
    {
        MailboxLock lock;
        batch = mailbox.take();
        const auto now = millis();
        if (batch.generation != seen) {
            seen = batch.generation;
            const bool was_armed = gate.armed;
            gate.reset(now);
            force_safe(now, was_armed ? car::End::disconnect : car::End::none);
#if IT4062_BENCH
            if (batch.owner != car::SessionMailbox::NONE) bench = {};
#else
            calibration.reset_session();
            cal_mailbox.sync(batch.owner, batch.generation);
#endif
            restart_advertising = batch.owner == car::SessionMailbox::NONE;
        }
#if IT4062_BENCH
        if (!outputs.faulted() && (gate.left || gate.right) && !pwm.sample()) {
            outputs.latch_fault();
            fault(now, car::End::pwm_fault);
        }
#endif
        if (batch.overflow) fault(now, car::End::ack_fault);
        service_gate_timeout(now);
#if !IT4062_BENCH
        if (requested_mode != car::DriveMode::none) {
            if (car::select_drive_mode(drive_mode, requested_mode, batch, gate,
                                       target_pending, motor_outputs_zero))
                log_event("Motor mode: %c", char(drive_mode));
            else
                log_event("Motor mode %c rejected; current mode: %c", char(requested_mode), char(drive_mode));
        }
#endif
        if (!mailbox.current(batch)) return;
        if (!batch.pending) {
            service_ramp(now);
#if !IT4062_BENCH
            cal_batch = cal_mailbox.take(batch.owner, batch.generation);
            if (cal_batch.pending && cal_batch.subscribed && cal_ack_char != nullptr) {
                const bool cal_ready = !outputs.faulted() && !gate.fault;
                calibration.handle(cal_batch.mail.data.data(), cal_batch.mail.size, MOTORS, cal_ready, cal_reply);
                send_cal_reply = true;
            }
            if (!send_cal_reply) return;
#else
            return;
#endif
        } else {
            if (!batch.subscribed) {
                fault(now, car::End::ack_fault);
                return;
            }

            const auto command_ack = apply_command(batch.mail, now);
            for (size_t i = 0; i < command_ack.size(); ++i) reply[i] = command_ack[i];
            if (batch.overflow) reply[3] = car::NOT_READY;
#if IT4062_BENCH
            bench.append_report(reply.data());
#endif
        }
    }

#if !IT4062_BENCH
    if (send_cal_reply) {
        const bool cal_notified = cal_ack_char->notify(cal_reply.data(), cal_reply.size(), cal_batch.owner);
        if (!cal_notified) log_event("%s", "CAL ACK notify failed");
        MailboxLock lock;
        const auto now = millis();
        if (!mailbox.same_session(batch)) {
            fault(now, car::End::disconnect);
        } else if (!service_gate_timeout(now)) {
            service_ramp(now);
        }
        return;
    }
#endif

    // NimBLE calls can take its own locks. Keep notifications outside the
    // mailbox lock and recheck the generation before committing PWM work.
    const bool notified = ack_char->notify(reply.data(), reply.size(), batch.owner);
    {
        MailboxLock lock;
        const auto now = millis();
        if (!mailbox.same_session(batch)) {
            fault(now, car::End::disconnect);
        } else if (!notified || !mailbox.current(batch)) {
            fault(now, car::End::ack_fault);
        } else if (!service_gate_timeout(now)) {
#if IT4062_BENCH
            if (!mailbox.pending()) service_ramp(now);
#else
            service_ramp(now);
#endif
        }
    }
}
#endif
} // namespace

void setup() {
    const bool pwm_ready = outputs.begin();
    ramp.start(millis());
    Serial.begin(115200);
#if IT4062_USB
    Serial.setDebugOutput(false);
    Serial.setTxTimeoutMs(0);
    Serial0.setTxBufferSize(512);
    Serial0.begin(115200, SERIAL_8N1, -1, 43);
    const unsigned reset_reason = unsigned(esp_reset_reason());
    usb_session.init_boot(reset_reason);
    usb_session.mark_zero_written(micros());
    usb_log(pwm_ready ? "boot" : "pwm-init-failed", 0, reset_reason);
    started = pwm_ready;
#else
#if IT4062_BENCH
    Serial.printf("%s 4WD | reset reason=%d\n", NAME, int(esp_reset_reason()));
#else
    pwm_zero_at_us = micros();
    Serial.printf("%s | Motor mode: %c | reset reason=%d\n", NAME, char(drive_mode), int(esp_reset_reason()));
#endif
    if (!pwm_ready) {
        Serial.println("PWM INIT FAILED. Cut motor power.");
        return;
    }

    log_queue = xQueueCreate(8, sizeof(LogLine));
    if (log_queue && xTaskCreate(log_writer, "car-log", 3072, nullptr, tskIDLE_PRIORITY, nullptr) != pdPASS) {
        vQueueDelete(log_queue);
        log_queue = nullptr;
    }
    mailbox_mutex = xSemaphoreCreateMutexStatic(&mailbox_mutex_storage);
    if (!mailbox_mutex) return;
    if (!NimBLEDevice::init(NAME)) {
        Serial.println("BLE init failed; reset to retry.");
        return;
    }
    auto* server = NimBLEDevice::createServer();
    server->setCallbacks(&server_callbacks, false);
    // Restart only from loop() after neutralizing the old session and completing
    // any old notify call. This prevents reusing its connection handle for an ACK.
    server->advertiseOnDisconnect(false);
    auto* service = server->createService(SERVICE);
    // Admit the full BLE attribute range to the callback so malformed writes,
    // including an oversize STOP, reach the gate and clear motion. Only the
    // exact seven-byte V1 frame may be accepted by the gate.
    constexpr size_t ATT_VALUE_MAX = 512;
    auto* cmd = service->createCharacteristic(CMD, NIMBLE_PROPERTY::WRITE, ATT_VALUE_MAX);
    cmd->setCallbacks(&command_callbacks);
    ack_char = service->createCharacteristic(ACK, NIMBLE_PROPERTY::NOTIFY, ACK_SIZE);
    ack_char->setCallbacks(&ack_callbacks);
#if !IT4062_BENCH
    auto* cal_cmd = service->createCharacteristic(CAL_CMD, NIMBLE_PROPERTY::WRITE, ATT_VALUE_MAX);
    cal_cmd->setCallbacks(&cal_command_callbacks);
    cal_ack_char = service->createCharacteristic(CAL_ACK, NIMBLE_PROPERTY::NOTIFY, car::CAL_ACK_SIZE);
    cal_ack_char->setCallbacks(&cal_ack_callbacks);
#endif
    if (!service->start()) {
        Serial.println("GATT service registration failed; reset to retry.");
        return;
    }
    server->start();
    if (!service->getHandle() || !cmd->getHandle() || !ack_char->getHandle()
#if !IT4062_BENCH
        || !cal_cmd->getHandle() || !cal_ack_char->getHandle()
#endif
    ) {
        Serial.println("GATT handles unavailable; reset to retry.");
        return;
    }
    auto* advertising = NimBLEDevice::getAdvertising();
    advertising->enableScanResponse(true);
    started = advertising->addServiceUUID(SERVICE) && advertising->setName(NAME) && advertising->start();
    if (started) Serial.printf("BLE advertising: %s\n", NAME);
    else Serial.println("Advertising failed; reset to retry.");
#endif
}

void loop() {
    if (started) {
#if IT4062_USB
        service_usb();
#else
        service();
        if (restart_advertising) {
            restart_advertising = false;
            if (!outputs.faulted() && !NimBLEDevice::startAdvertising())
                log_event("%s", "FAULT advertising restart");
        }
#endif
    }
    delay(2);
}
