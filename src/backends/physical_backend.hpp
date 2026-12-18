#pragma once

// PhysicalBackend — VehicleHardwareInterface over the private TCP link to bridge/vctl_ble_bridge.py.
//
// It runs inside the Agent process on the Agent owner thread. It owns NO network sequence, epoch,
// freshness or UNSTOP authority (VehicleSafety/AgentApplication keep them); it only turns the exact
// submitted command and SAFE fences into bridge exchanges and reports genuine device acknowledgements.
//
//  * One request outstanding on the link. Beyond the issued DRIVE it keeps only the latest unsent command.
//  * Accepted(token, throttle, steering) is emitted only after the bridge reports an OK DRIVE reply for that
//    exact request (BLE ACK). A socket write is never acceptance.
//  * SafeApplied(id) is emitted only after an OK STOP reply for the latest fence. No normal work is released
//    while a SAFE fence is unresolved; a new fence retires unsent work and the issued DRIVE (its late reply
//    can no longer produce Accepted).
//  * ARM is sent only for a normal command while the device is believed disarmed, i.e. the first command
//    after a confirmed SAFE fence. Reconnect, recovery and watchdog never ARM or replay anything.
//  * Every link/protocol/timeout failure is a Fault: neutral+unknown, link closed, bridge reconnected after a
//    delay, then the Agent's new fence is confirmed by a real STOP exchange before Recovered.
//  * Deadlines are absolute; the oldest unresolved SAFE deadline is not restarted by newer fences.
// Not a measurement of motion: duties are commanded power, `applied_known` means "device acknowledged".

#include "backends/vehicle_hardware_interface.hpp"
#include "common/diagnostic_output.hpp"
#include "vctl/transport.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace vctl::backend {

inline constexpr std::chrono::milliseconds PHYSICAL_STARTUP_TIMEOUT{35000};

struct PhysicalConfig {
    std::string host = "127.0.0.1";                    // literal IPv4 address of the bridge host
    std::uint16_t port = 9500;
    std::chrono::milliseconds connect_timeout{3000};   // TCP connect; also bounds STATUS on runtime reconnect
    std::chrono::milliseconds startup_timeout{PHYSICAL_STARTUP_TIMEOUT}; // first STATUS and fenced STOP
    std::chrono::milliseconds reconnect_delay{500};
    std::chrono::milliseconds exchange_timeout{600};   // one bridge exchange (BLE ACK timeout is 350 ms)
    std::chrono::milliseconds safe_timeout{1500};      // oldest unresolved SAFE fence
    std::chrono::milliseconds io_poll{2};              // wake interval only while an exchange/connect is pending
    bool trace_drive = false;
    const DiagnosticOutput* diagnostics = nullptr;
};

struct SideDuty { std::int16_t left = 0, right = 0; };

class PhysicalBackend final : public VehicleHardwareInterface {
public:
    explicit PhysicalBackend(PhysicalConfig config = PhysicalConfig{}) noexcept;
    ~PhysicalBackend() override;
    PhysicalBackend(const PhysicalBackend&) = delete;
    PhysicalBackend& operator=(const PhysicalBackend&) = delete;

    void initialize(TimePoint now) noexcept override;
    SubmitResult submit_control(const Command& command, TimePoint now) noexcept override;
    void request_safe(SafeRequest request, TimePoint now) noexcept override;
    void service(TimePoint now) noexcept override;
    std::optional<Event> take_event() noexcept override;
    Snapshot snapshot() const noexcept override { return state_; }
    std::optional<TimePoint> next_deadline() const noexcept override;
    void shutdown(TimePoint now) noexcept override;

    // Logical axes [-100,100] to signed side duty [-255,255]: L = clamp(t+s), R = clamp(t-s) (positive
    // steering turns right), then value*255/100 rounded to nearest with ties toward zero (odd function).
    static SideDuty mix(std::int16_t throttle, std::int16_t steering) noexcept;
    // True when the connected bridge says it is a MOCK (no Bluetooth, nothing can move).
    bool bridge_is_mock() const noexcept { return mock_; }

private:
    enum class Link { Idle, Connecting, AwaitStatus, Up, Backoff };
    struct Out {
        bool active = false;
        std::uint32_t id = 0;
        std::uint8_t op = 0;
        std::uint64_t fence = 0;          // STOP only
        std::optional<Command> command;   // DRIVE only
        TimePoint deadline{};
        TimePoint sent_at{};
    };

    bool need_stop() const noexcept;
    bool capacity(std::size_t needed) noexcept;
    void emit(Event event) noexcept;
    void fault(FaultCode code) noexcept;                    // logical fault: neutral, unknown, SAFE pending
    void fail_link(FaultCode code, TimePoint now) noexcept; // fault + close + reconnect later
    void close_link(TimePoint now) noexcept;
    void begin_connect(TimePoint now) noexcept;
    void pump_link(TimePoint now) noexcept;
    void read_replies(TimePoint now) noexcept;
    void handle_frame(const std::uint8_t* frame, TimePoint now) noexcept;
    void handle_status(bool ok, std::uint8_t err, bool armed, bool ready, bool mock, TimePoint now) noexcept;
    void handle_reply(std::uint8_t op, std::uint32_t id, bool ok, std::uint8_t err, bool armed,
                      unsigned ble_rtt_ms, TimePoint now) noexcept;
    void issue_work(TimePoint now) noexcept;
    bool send_request(std::uint8_t op, std::int16_t left, std::int16_t right, std::uint64_t fence,
                      std::optional<Command> command, TimePoint now) noexcept;
    void flush(TimePoint now) noexcept;
    void maybe_recover() noexcept;

    PhysicalConfig config_;
    net::UniqueFd fd_;
    Link link_ = Link::Idle;
    TimePoint link_deadline_{}, retry_at_{}, last_service_{}, safe_since_{}, queued_at_{};
    std::optional<TimePoint> startup_deadline_;
    Snapshot state_{};
    std::optional<Command> next_;          // latest unsent normal command
    std::optional<Command> issued_;        // DRIVE currently outstanding and still current
    std::optional<SafeRequest> safe_;
    Out out_{};
    std::array<std::uint8_t, 10> tx_{};
    std::size_t tx_len_ = 0, tx_off_ = 0;
    std::array<std::uint8_t, 13> rx_{};
    std::size_t rx_len_ = 0;
    std::uint32_t next_id_ = 1;
    std::array<Event, 16> events_{};
    std::size_t head_ = 0, count_ = 0;
    std::optional<Fault> fault_event_;     // reserved overflow slot (HW01 contract)
    bool device_armed_ = false, mock_ = false, config_ok_ = false;
    bool initialized_ = false, stopped_ = false, announced_ = false;
    bool fault_reported_ = false, safe_timeout_reported_ = false;
};

} // namespace vctl::backend
