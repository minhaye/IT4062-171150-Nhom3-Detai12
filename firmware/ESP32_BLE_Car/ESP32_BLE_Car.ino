#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include "src/it4062_drive/arduino_motor_pwm.h"
#include "control_gate.h"
#include "session_mailbox.h"

// Uncalibrated signs. Set each to +1 or -1 from the local lifted-wheel test.
// Both DRV8833 EEP pins are hardwired high. There is no GPIO power cutoff.
constexpr int DIR_M1 = +1, DIR_M2 = +1, DIR_M3 = +1, DIR_M4 = +1;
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
        if (gate.tick(now)) force_safe(now);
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
    }

    // NimBLE calls can take its own locks. Keep notifications outside the
    // mailbox lock and recheck the generation before committing PWM work.
    const bool notified = ack_char->notify(reply.data(), reply.size(), batch.owner);
    {
        MailboxLock lock;
        const auto now = millis();
        if (!notified || !mailbox.current(batch)) {
            fault(now);
        } else if (gate.tick(now)) {
            force_safe(now);
        } else if (!gate.fault && !outputs.faulted() && !ramp.service(now, gate.left, gate.right)) {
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
        if (restart_advertising) {
            restart_advertising = false;
            if (!outputs.faulted() && !NimBLEDevice::startAdvertising())
                Serial.println("Advertising restart failed; reset to retry.");
        }
    }
    delay(2);
}
