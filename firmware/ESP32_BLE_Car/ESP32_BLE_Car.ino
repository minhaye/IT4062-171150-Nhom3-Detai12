#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include "src/it4062_drive/arduino_motor_pwm.h"
#include "control_gate.h"
#include "session_mailbox.h"
#include "bench_run.h"

#ifndef IT4062_BENCH
#define IT4062_BENCH 0
#endif
#ifndef IT4062_PWM_TRACE
#define IT4062_PWM_TRACE 0
#endif

// Lifted-wheel UAT signs for the demo chassis. Recalibrate if the wiring changes.
// Both DRV8833 EEP pins are hardwired high. There is no GPIO power cutoff.
constexpr int DIR_M1 = +1, DIR_M2 = +1, DIR_M3 = -1, DIR_M4 = -1;
static_assert(car::valid_sign(DIR_M1) && car::valid_sign(DIR_M2) &&
              car::valid_sign(DIR_M3) && car::valid_sign(DIR_M4), "Motor signs must be +1 or -1");
constexpr car::Motors MOTORS{{
    {4, 5, true, DIR_M1},    // M1 left, DRV8833 #1 A
    {6, 7, false, DIR_M2},   // M2 right, DRV8833 #1 B
    {8, 9, true, DIR_M3},    // M3 left, DRV8833 #2 A
    {10, 11, false, DIR_M4}  // M4 right, DRV8833 #2 B
}};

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
constexpr char NAME[] = "IT4062-CAR";
constexpr char SERVICE[] = "a1f40620-4b12-4a01-8b01-000000000001";
constexpr char CMD[] = "a1f40620-4b12-4a01-8b01-000000000002";
constexpr char ACK[] = "a1f40620-4b12-4a01-8b01-000000000003";
constexpr size_t ACK_SIZE = car::ACK_SIZE;
ReadablePwm pwm;
#endif

car::MotorOutputs<decltype(pwm)> outputs(pwm, MOTORS);
car::SideRamp<decltype(outputs)> ramp(outputs, MOTORS);
car::Gate gate;
car::SessionMailbox mailbox;
NimBLECharacteristic* ack_char = nullptr;
StaticSemaphore_t mailbox_mutex_storage;
SemaphoreHandle_t mailbox_mutex = nullptr;
bool started = false, restart_advertising = false;
bool target_pending = false, pwm_fault_logged = false;
uint16_t drive_seq = 0;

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

void force_safe(uint32_t now, car::End reason = car::End::none) {
    target_pending = false;
    bool zeroed = ramp.stop(now);
#if IT4062_BENCH
    if (zeroed && !pwm.confirm_zero()) {
        outputs.latch_fault();
        zeroed = false;
    }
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

void service_ramp(uint32_t now) {
    if (gate.fault || outputs.faulted()) return;
#if IT4062_BENCH
    const unsigned mask = bench.mask;
#else
    const unsigned mask = 15;
#endif
    if (!ramp.service(now, gate.left, gate.right, mask)) {
        fault(now, car::End::pwm_fault);
        return;
    }
    if (!target_pending || !ramp.reached(gate.left, gate.right)) return;
    if (IT4062_BENCH || IT4062_PWM_TRACE) {
        const auto duties = car::mapped_duties(MOTORS, gate.left, gate.right, mask);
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

void service() {
    static uint32_t seen = 0;
    car::SessionMailbox::Batch batch{};
    std::array<uint8_t, ACK_SIZE> reply{};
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
        if (!mailbox.current(batch)) return;
        if (!batch.pending) {
            service_ramp(now);
            return;
        }

        if (!batch.subscribed) {
            fault(now, car::End::ack_fault);
            return;
        }

        const auto& data = batch.mail.data;
        const auto op = data[0];
        const auto seq = car::u16(data.data() + 1);
        const bool was_armed = gate.armed;
        const int old_left = gate.left, old_right = gate.right;
#if IT4062_BENCH
        auto status = bench.command(gate, data.data(), batch.mail.size, now, batch.mail.received);
#else
        auto status = gate.command(data.data(), batch.mail.size, now, batch.mail.received);
#endif
        if (!gate.armed || (!gate.left && !gate.right)) {
            const auto reason = status != car::OK ? car::End::fault :
                op == car::STOP && (was_armed || IT4062_PWM_TRACE) ? car::End::stop : car::End::none;
            force_safe(now, reason);
        }
        if (outputs.faulted() || batch.overflow) status = car::NOT_READY;
        if (status == car::OK && op == car::ARM && (IT4062_BENCH || IT4062_PWM_TRACE))
            log_event("ARM seq=%u t=%lu", unsigned(seq), (unsigned long)now);
        if (status == car::OK && op == car::DRIVE && (gate.left != old_left || gate.right != old_right)) {
            drive_seq = seq;
            target_pending = gate.left || gate.right;
            if (IT4062_BENCH || IT4062_PWM_TRACE)
                log_event("DRIVE seq=%u t=%lu age=%lu left=%d right=%d mask=%u",
                          unsigned(seq), (unsigned long)now, (unsigned long)(now - batch.mail.received),
                          gate.left, gate.right,
#if IT4062_BENCH
                          unsigned(bench.mask)
#else
                          15U
#endif
                );
        }
        reply = {op, data[1], data[2], status, uint8_t(gate.armed)};
#if IT4062_BENCH
        bench.append_report(reply.data());
#endif
    }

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
} // namespace

void setup() {
    const bool pwm_ready = outputs.begin();
    ramp.start(millis());
    Serial.begin(115200);
    Serial.printf("%s 4WD | reset reason=%d\n", NAME, int(esp_reset_reason()));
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
    if (!service->start()) {
        Serial.println("GATT service registration failed; reset to retry.");
        return;
    }
    server->start();
    if (!service->getHandle() || !cmd->getHandle() || !ack_char->getHandle()) {
        Serial.println("GATT handles unavailable; reset to retry.");
        return;
    }
    auto* advertising = NimBLEDevice::getAdvertising();
    advertising->enableScanResponse(true);
    started = advertising->addServiceUUID(SERVICE) && advertising->setName(NAME) && advertising->start();
    if (started) Serial.printf("BLE advertising: %s\n", NAME);
    else Serial.println("Advertising failed; reset to retry.");
}

void loop() {
    if (started) {
        service();
        if (restart_advertising) {
            restart_advertising = false;
            if (!outputs.faulted() && !NimBLEDevice::startAdvertising())
                log_event("%s", "FAULT advertising restart");
        }
    }
    delay(2);
}
