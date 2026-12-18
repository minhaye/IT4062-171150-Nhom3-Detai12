#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include "src/it4062_drive/arduino_motor_pwm.h"
#include "control_gate.h"
#include "session_mailbox.h"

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
constexpr char NAME[] = "IT4062-CAR";
constexpr char SERVICE[] = "a1f40620-4b12-4a01-8b01-000000000001";
constexpr char CMD[] = "a1f40620-4b12-4a01-8b01-000000000002";
constexpr char ACK[] = "a1f40620-4b12-4a01-8b01-000000000003";

car::ArduinoMotorPwm pwm;
car::MotorOutputs<car::ArduinoMotorPwm> outputs(pwm, MOTORS);
car::SideRamp<decltype(outputs)> ramp(outputs, MOTORS);
car::Gate gate;
car::SessionMailbox mailbox;
NimBLECharacteristic* ack_char = nullptr;
StaticSemaphore_t mailbox_mutex_storage;
SemaphoreHandle_t mailbox_mutex = nullptr;
bool started = false, restart_advertising = false;

// Enable with -DIT4062_PWM_TRACE=1 on the bench. Skip a sample when USB/serial is busy.
#if defined(IT4062_PWM_TRACE) && IT4062_PWM_TRACE
uint8_t trace_op = 0, trace_status = 0;
uint16_t trace_seq = 0;
uint32_t trace_mail_age = 0;
bool trace_expired = false;

void trace_pwm() {
    static uint32_t previous = 0;
    const uint32_t now = millis();
    if (now - previous < 50) return;
    previous = now;
    uint32_t duty[8];
    for (size_t i = 0; i < MOTORS.size(); ++i) {
        duty[2 * i] = ledcRead(MOTORS[i].forward_pin);
        duty[2 * i + 1] = ledcRead(MOTORS[i].reverse_pin);
    }
    char line[128];
    const int size = snprintf(line, sizeof(line),
        "PWM t=%lu op=%u seq=%u status=%u age=%lu a=%d f=%d x=%d target=%d,%d pins=%lu/%lu,%lu/%lu,%lu/%lu,%lu/%lu\n",
        static_cast<unsigned long>(now), unsigned(trace_op), unsigned(trace_seq), unsigned(trace_status),
        static_cast<unsigned long>(trace_mail_age), int(gate.armed), int(gate.fault), int(trace_expired),
        gate.left, gate.right,
        static_cast<unsigned long>(duty[0]), static_cast<unsigned long>(duty[1]),
        static_cast<unsigned long>(duty[2]), static_cast<unsigned long>(duty[3]),
        static_cast<unsigned long>(duty[4]), static_cast<unsigned long>(duty[5]),
        static_cast<unsigned long>(duty[6]), static_cast<unsigned long>(duty[7]));
    if (size > 0 && size < int(sizeof(line)) && Serial.availableForWrite() >= size) {
        Serial.write(reinterpret_cast<const uint8_t*>(line), size);
        trace_expired = false;
    }
}
#endif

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

    void onDisconnect(NimBLEServer*, NimBLEConnInfo& info, int reason) override {
        {
            MailboxLock lock;
            mailbox.disconnect(info.getConnHandle());
        }
        Serial.printf("BLE disconnect reason: %d (0x%X)\n", reason, static_cast<unsigned>(reason));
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

void force_safe(uint32_t now) {
    if (!ramp.stop(now)) gate.fail();
}

void fault(uint32_t now) {
    gate.fail();
    force_safe(now);
}

bool service_gate_timeout(uint32_t now) {
    if (!gate.tick(now)) return false;
    force_safe(now);
#if defined(IT4062_PWM_TRACE) && IT4062_PWM_TRACE
    trace_expired = true;
#endif
    return true;
}

void service() {
    static uint32_t seen = 0;
    car::SessionMailbox::Batch batch{};
    std::array<uint8_t, car::ACK_SIZE> reply{};
    {
        MailboxLock lock;
        batch = mailbox.take();
        const auto now = millis();
        if (batch.generation != seen) {
            seen = batch.generation;
            gate.reset(now);
            force_safe(now);
            restart_advertising = batch.owner == car::SessionMailbox::NONE;
        }
        if (batch.overflow) fault(now);
        service_gate_timeout(now);
        if (!mailbox.current(batch)) return;
        if (!batch.pending) {
            if (!gate.fault && !outputs.faulted() && !ramp.service(now, gate.left, gate.right)) fault(now);
            return;
        }

        if (!batch.subscribed) {
            fault(now);
            return;
        }
        auto status = gate.command(batch.mail.data.data(), batch.mail.size, now, batch.mail.received);
        if (!gate.armed || (!gate.left && !gate.right)) force_safe(now);
        if (outputs.faulted() || batch.overflow) status = car::NOT_READY;
        reply = {batch.mail.data[0], batch.mail.data[1], batch.mail.data[2], status, uint8_t(gate.armed)};
#if defined(IT4062_PWM_TRACE) && IT4062_PWM_TRACE
        trace_op = reply[0];
        trace_seq = car::u16(reply.data() + 1);
        trace_status = status;
        trace_mail_age = now - batch.mail.received;
#endif
    }

    // NimBLE calls can take its own locks. Keep notifications outside the
    // mailbox lock and recheck the generation before committing PWM work.
    const bool notified = ack_char->notify(reply.data(), reply.size(), batch.owner);
    {
        MailboxLock lock;
        const auto now = millis();
        if (!notified || !mailbox.current(batch)) {
            fault(now);
        } else if (!service_gate_timeout(now) && !gate.fault && !outputs.faulted() && !ramp.service(now, gate.left, gate.right)) {
            fault(now);
        }
    }
    if (outputs.faulted()) Serial.println("PWM FAULT. Cut motor power.");
    else if (!notified) Serial.println("ACK failed; reconnect required.");
}
} // namespace

void setup() {
    const bool pwm_ready = outputs.begin();
    ramp.start(millis());
    Serial.begin(115200);
    Serial.printf("BLE V1 4WD | reset reason=%d\n", int(esp_reset_reason()));
    if (!pwm_ready) {
        Serial.println("PWM INIT FAILED. Cut motor power.");
        return;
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
    ack_char = service->createCharacteristic(ACK, NIMBLE_PROPERTY::NOTIFY, car::ACK_SIZE);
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
    Serial.println(started ? "BLE advertising: IT4062-CAR" : "Advertising failed; reset to retry.");
}

void loop() {
    if (started) {
        service();
#if defined(IT4062_PWM_TRACE) && IT4062_PWM_TRACE
        trace_pwm();
#endif
        if (restart_advertising) {
            restart_advertising = false;
            if (!outputs.faulted() && !NimBLEDevice::startAdvertising())
                Serial.println("Advertising restart failed; reset to retry.");
        }
    }
    delay(2);
}
