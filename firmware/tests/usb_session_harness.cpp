#include "usb_session.h"
#include "src/it4062_drive/motor_outputs.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace usb = car::usb;

namespace {
constexpr car::Motors MOTORS = car::make_motors(1, 1, -1, -1);

struct HarnessPwm {
    std::array<int, 64> duty{};
    bool fault_readback = false;
    void gpio_low(int pin) { duty.at(static_cast<size_t>(pin)) = 0; }
    bool attach(int pin) { duty.at(static_cast<size_t>(pin)) = 0; return true; }
    bool write(int pin, int value) { duty.at(static_cast<size_t>(pin)) = value; return true; }
    void fallback_low(int pin) { duty.at(static_cast<size_t>(pin)) = 0; }
    int read(int pin) const { return fault_readback && pin == MOTORS[0].forward_pin ? 1 : duty.at(static_cast<size_t>(pin)); }
};

struct HarnessSerial {
    std::string rx;
    size_t rx_pos = 0;
    std::string tx;
    int availableForWrite() const { return 512; }
    size_t write(const uint8_t* p, size_t n) {
        tx.append(reinterpret_cast<const char*>(p), n);
        return n;
    }
    int read() {
        if (rx_pos >= rx.size()) return -1;
        return static_cast<uint8_t>(rx[rx_pos++]);
    }
};

struct HarnessHost {
    HarnessPwm pwm{};
    car::MotorOutputs<HarnessPwm> outputs{pwm, MOTORS};
    car::SideRamp<car::MotorOutputs<HarnessPwm>> ramp{outputs, MOTORS};
    car::Gate gate_{};
    car::DriveMode mode_ = car::DEFAULT_DRIVE_MODE;
    usb::Session session{};
    HarnessSerial serial_port{};
    uint32_t ms = 0;
    uint32_t us = 0;
    bool plugged = true;
    bool target_pend = false;
    uint64_t next_token = 0x55aa000000000001ULL;

    void init(unsigned reason) {
        outputs.begin();
        ramp.start(ms);
        session.init_boot(reason);
        session.mark_zero_written(us);
    }

    uint32_t now_ms() const { return ms; }
    uint32_t now_us() const { return us; }
    bool is_plugged() { return plugged; }
    int read_byte() { return serial_port.read(); }
    HarnessSerial& serial() { return serial_port; }
    uint64_t random_token() { return next_token++; }
    car::Gate& gate() { return gate_; }
    car::DriveMode& drive_mode() { return mode_; }
    bool target_pending() const { return target_pend; }
    bool outputs_faulted() const { return outputs.faulted(); }
    void latch_outputs_fault() { outputs.latch_fault(); }
    bool ramp_at_zero() const { return ramp.reached(0, 0); }
    bool read_all_pwm_zero() const {
        for (const auto& m : MOTORS) {
            if (pwm.read(m.forward_pin) != 0 || pwm.read(m.reverse_pin) != 0) return false;
        }
        return true;
    }
    void force_safe(uint32_t now, car::End = car::End::none) {
        target_pend = false;
        bool zeroed = ramp.stop(now);
        if (zeroed) session.mark_zero_written(us);
        if (!zeroed) gate_.fail();
    }
    void fault(uint32_t now, car::End reason = car::End::fault) {
        gate_.fail();
        force_safe(now, reason);
    }
    bool service_gate_timeout(uint32_t now) {
        if (gate_.tick(now)) {
            force_safe(now, car::End::watchdog);
            return true;
        }
        return false;
    }
    void service_ramp(uint32_t now) {
        if (gate_.fault || outputs.faulted()) return;
        const auto target = session.pulse_limit
            ? car::DriveTarget{gate_.left, gate_.right, session.pulse.mask}
            : car::drive_target(mode_, gate_.left, gate_.right);
        if (!ramp.service(now, target.left, target.right, target.mask)) {
            fault(now, car::End::pwm_fault);
            return;
        }
        if (target_pend && ramp.reached(target.left, target.right)) target_pend = false;
    }
    std::array<uint8_t, car::ACK_SIZE> apply_command(const car::Mail& mail, uint32_t now) {
        const auto& data = mail.data;
        const auto op = data[0];
        const bool was_armed = gate_.armed;
        const int old_left = gate_.left, old_right = gate_.right;
        auto status = gate_.command(data.data(), mail.size, now, mail.received);
        bool force_zero = !gate_.armed || (!gate_.left && !gate_.right);
        if (status == car::OK && op == car::DRIVE && !old_left && !old_right)
            force_zero = false;
        if (force_zero) {
            const auto reason = status != car::OK ? car::End::fault :
                op == car::STOP && was_armed ? car::End::stop : car::End::none;
            force_safe(now, reason);
        }
        if (outputs.faulted()) status = car::NOT_READY;
        if (status == car::OK && op == car::DRIVE && (gate_.left != old_left || gate_.right != old_right))
            target_pend = gate_.left || gate_.right;
        return {op, data[1], data[2], status, uint8_t(gate_.armed)};
    }
    void log(const char* event, uint32_t request, unsigned detail, unsigned pressure, unsigned short_writes) {
        std::printf("LOG %s req=%lu detail=%u pressure=%u short=%u\n",
                    event, static_cast<unsigned long>(request), detail, pressure, short_writes);
    }
};

std::string hex_encode(const std::string& bytes) {
    static constexpr char HEX[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(HEX[b >> 4]);
        out.push_back(HEX[b & 15]);
    }
    return out;
}

std::string hex_decode(const char* hex) {
    std::string out;
    const size_t n = std::strlen(hex);
    for (size_t i = 0; i + 1 < n; i += 2) {
        char buf[3]{hex[i], hex[i + 1], '\0'};
        out.push_back(static_cast<char>(std::strtoul(buf, nullptr, 16)));
    }
    return out;
}
} // namespace

int main() {
    auto host = std::make_unique<HarnessHost>();
    host->init(1);
    char line[1024];
    while (std::fgets(line, sizeof(line), stdin)) {
        const size_t len = std::strlen(line);
        if (len && line[len - 1] == '\n') line[len - 1] = '\0';
        if (std::strncmp(line, "TX ", 3) == 0) {
            host->serial_port.rx.append(hex_decode(line + 3));
        } else if (std::strncmp(line, "TICK ", 5) == 0) {
            const uint32_t delta = static_cast<uint32_t>(std::strtoul(line + 5, nullptr, 10));
            host->ms += delta;
            host->us += delta * 1000;
            host->session.service(*host);
        } else if (std::strncmp(line, "PLUG ", 5) == 0) {
            host->plugged = std::atoi(line + 5) != 0;
        } else if (std::strncmp(line, "RESET ", 6) == 0) {
            const uint32_t ms = host->ms;
            const uint32_t us = host->us;
            host = std::make_unique<HarnessHost>();
            host->ms = ms;
            host->us = us;
            host->init(static_cast<unsigned>(std::strtoul(line + 6, nullptr, 10)));
        } else if (std::strncmp(line, "PWM_FAULT ", 10) == 0) {
            host->pwm.fault_readback = std::atoi(line + 10) != 0;
        }
        if (!host->serial_port.tx.empty()) {
            std::printf("RX %s\n", hex_encode(host->serial_port.tx).c_str());
            host->serial_port.tx.clear();
        }
        std::printf("STATE armed=%d zero=%d phase=%d\n",
                    int(host->gate_.armed), int(host->read_all_pwm_zero()), int(host->session.phase));
        std::fflush(stdout);
    }
    return 0;
}
