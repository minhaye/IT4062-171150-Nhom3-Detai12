#include "backends/physical_backend.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace vctl::backend {
namespace {
// Bridge wire format (bridge/README.md). Little endian, fixed size.
constexpr std::uint8_t REQ_MAGIC = 0xB5, REP_MAGIC = 0xB6;
constexpr std::uint8_t OP_ARM = 1, OP_DRIVE = 2, OP_STOP = 3, OP_STATUS = 0x10;
constexpr std::uint8_t ERR_WATCHDOG = 8;
constexpr int MAX_IO_PER_SERVICE = 4;   // contract proposal: bounded nonblocking attempts per turn

bool normalized(std::int16_t value) noexcept { return value >= -100 && value <= 100; }
std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
void put16(std::uint8_t* p, std::int16_t v) noexcept {
    const auto u = static_cast<std::uint16_t>(v);
    p[0] = static_cast<std::uint8_t>(u & 0xff); p[1] = static_cast<std::uint8_t>(u >> 8);
}
bool parse_ipv4(const PhysicalConfig& config, sockaddr_in& addr) noexcept {
    addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config.port);
    return config.port != 0 && ::inet_pton(AF_INET, config.host.c_str(), &addr.sin_addr) == 1;
}
} // namespace

SideDuty PhysicalBackend::mix(std::int16_t throttle, std::int16_t steering) noexcept {
    const auto clamp = [](int v) { return std::max(-100, std::min(100, v)); };
    const auto duty = [](int v) {            // |v|*255/100, ties toward zero, odd function
        const int magnitude = v < 0 ? -v : v, scaled = magnitude * 255;
        int result = scaled / 100;
        if (scaled % 100 > 50) ++result;
        return static_cast<std::int16_t>(v < 0 ? -result : result);
    };
    return {duty(clamp(throttle + steering)), duty(clamp(throttle - steering))};
}

PhysicalBackend::PhysicalBackend(PhysicalConfig config) noexcept : config_(std::move(config)) {}
PhysicalBackend::~PhysicalBackend() { shutdown(TimePoint{}); }

bool PhysicalBackend::need_stop() const noexcept {
    return state_.safe_pending && safe_ && safe_->request_id > state_.last_safe_request_id;
}

bool PhysicalBackend::capacity(std::size_t needed) noexcept {
    if (needed <= events_.size() - count_) return true;
    // Never drop an acceptance/SAFE/Ready silently: latch the explicit overflow fault instead.
    head_ = count_ = 0;
    fault(FaultCode::EventOverflow);
    return false;
}

void PhysicalBackend::emit(Event event) noexcept {
    events_[(head_ + count_) % events_.size()] = event;
    ++count_;
}

void PhysicalBackend::fault(FaultCode code) noexcept {
    issued_.reset(); next_.reset();
    state_.active_control.reset();
    state_.throttle = state_.steering = 0;
    state_.applied_known = false;          // a physical device is not neutral until a STOP is acknowledged
    state_.ready = false;
    state_.safe_pending = true;
    if (!state_.faulted || code == FaultCode::EventOverflow) {
        state_.faulted = true;
        fault_reported_ = false;
        if (code == FaultCode::EventOverflow || count_ == events_.size()) {
            head_ = count_ = 0;
            fault_event_ = Fault{FaultCode::EventOverflow};
        } else {
            emit(Fault{code});
        }
    }
}

void PhysicalBackend::close_link(TimePoint now) noexcept {
    fd_.reset();
    link_ = Link::Backoff;
    retry_at_ = now + config_.reconnect_delay;
    out_ = Out{};
    tx_len_ = tx_off_ = rx_len_ = 0;
    device_armed_ = false;
    issued_.reset();
    state_.applied_known = false;          // link loss: the bridge's best-effort STOP is not a confirmation
}

void PhysicalBackend::fail_link(FaultCode code, TimePoint now) noexcept {
    // Before the first ready the bridge is merely not up yet: keep retrying without a fault.
    if (announced_ || code != FaultCode::LinkLost) fault(code);
    close_link(now);
}

void PhysicalBackend::begin_connect(TimePoint now) noexcept {
    sockaddr_in addr{};
    parse_ipv4(config_, addr);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) { fd_.reset(); link_ = Link::Backoff; retry_at_ = now + config_.reconnect_delay; return; }
    fd_.reset(fd);
    const int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    out_ = Out{};
    tx_len_ = tx_off_ = rx_len_ = 0;
    next_id_ = 1;                          // ids are per connection; the bridge needs them strictly increasing
    link_deadline_ = now + config_.connect_timeout;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0) link_ = Link::AwaitStatus;
    else if (errno == EINPROGRESS || errno == EINTR) link_ = Link::Connecting;
    else { fd_.reset(); link_ = Link::Backoff; retry_at_ = now + config_.reconnect_delay; }
}

void PhysicalBackend::initialize(TimePoint now) noexcept {
    if (initialized_ || stopped_) return;
    initialized_ = true;
    last_service_ = now;
    sockaddr_in addr{};
    config_ok_ = parse_ipv4(config_, addr);
    if (!config_ok_) { fault(FaultCode::Initialization); return; }   // permanent: nothing to connect to
    startup_deadline_ = now + config_.startup_timeout;
    begin_connect(now);
    // Zero numeric defaults are not confirmation. Wait for the Agent startup fence and a real STOP.
}

SubmitResult PhysicalBackend::submit_control(const Command& command, TimePoint now) noexcept {
    if (stopped_ || !initialized_) return SubmitResult::NotReady;
    if (state_.faulted) return SubmitResult::Faulted;
    if (!state_.ready || state_.safe_pending || link_ != Link::Up) return SubmitResult::NotReady;
    if (command.sequence == 0 || command.epoch == 0 || !normalized(command.throttle) ||
        !normalized(command.steering)) return SubmitResult::InvalidCommand;
    next_ = command;                       // replaces only the unsent slot; token and axes are never rewritten
    queued_at_ = now;
    return SubmitResult::Queued;
}

void PhysicalBackend::request_safe(SafeRequest request, TimePoint now) noexcept {
    if (!initialized_ || stopped_) return;
    if (request.request_id == 0 || (safe_ && request.request_id <= safe_->request_id)) return;
    const bool was_unresolved = need_stop();
    safe_ = request;
    next_.reset();
    issued_.reset();                       // a late DRIVE reply can no longer become Accepted
    state_.active_control.reset();
    state_.throttle = state_.steering = 0;
    state_.safe_pending = true;
    // Neutral is known only if nothing could be armed or moving: otherwise wait for the STOP reply.
    if (device_armed_ || (out_.active && out_.op != OP_STOP)) state_.applied_known = false;
    if (!was_unresolved) { safe_since_ = now; safe_timeout_reported_ = false; }   // oldest deadline is kept
    if (request.cause == SafeCause::BackendFault && !state_.faulted) fault(FaultCode::DeviceFault);
}

void PhysicalBackend::handle_status(bool ok, std::uint8_t err, bool armed, bool ready, bool mock,
                                    TimePoint now) noexcept {
    (void)ok;
    mock_ = mock;
    if (!ready) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] bridge STATUS ready=0 err=%u phase=%s\n", unsigned(err),
                     startup_deadline_ ? "startup" : link_ == Link::AwaitStatus ? "reconnect" : "runtime");
        fail_link(FaultCode::DeviceFault, now);
        return;
    }
    if (link_ == Link::AwaitStatus) {
        if (armed || err != 0) { fail_link(FaultCode::InconsistentAcceptance, now); return; }
        if (startup_deadline_) DiagnosticOutput::report(config_.diagnostics, "[physical] bridge startup STATUS ready; awaiting fenced STOP\n");
        link_ = Link::Up;                  // the bridge confirmed STOP at session start: fresh sessions are disarmed
        device_armed_ = false;
        return;
    }
    // Unsolicited status in an established session: idle watchdog or anything else means we lost the device state.
    fail_link(err == ERR_WATCHDOG && !armed ? FaultCode::DeviceFault : FaultCode::InconsistentAcceptance, now);
}

void PhysicalBackend::handle_reply(std::uint8_t op, std::uint32_t id, bool ok, std::uint8_t err, bool armed,
                                   unsigned ble_rtt_ms, TimePoint now) noexcept {
    if (!out_.active || id != out_.id || op != out_.op) {       // stale, duplicate or foreign reply
        fail_link(FaultCode::InconsistentAcceptance, now);
        return;
    }
    const Out done = out_;
    out_.active = false;
    if (!ok) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] bridge rejected op=%u id=%u err=%u\n", unsigned(op), id, unsigned(err));
        fail_link(FaultCode::DeviceFault, now);
        return;
    }
    if ((op == OP_STOP) == armed) { fail_link(FaultCode::InconsistentAcceptance, now); return; }
    if (config_.trace_drive)
        DiagnosticOutput::report(config_.diagnostics, "[physical] ACK op=%u id=%u ble_ms=%u total_ms=%lld armed=%d\n",
                     unsigned(op), id, ble_rtt_ms,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - done.sent_at).count()),
                     int(armed));
    if (op == OP_ARM) { device_armed_ = true; return; }
    if (op == OP_DRIVE) {
        device_armed_ = true;
        const Command c = *done.command;
        const bool current = issued_ && issued_->sequence == c.sequence && issued_->epoch == c.epoch;
        if (!current) return;                                   // retired by SAFE: no Accepted, STOP follows
        if (!state_.ready || state_.faulted || state_.safe_pending) { issued_.reset(); return; }
        if (!capacity(1)) return;                                // reserve the event BEFORE changing truth
        issued_.reset();
        state_.active_control = Token{c.sequence, c.epoch};
        state_.throttle = c.throttle;
        state_.steering = c.steering;
        state_.applied_known = true;
        emit(Accepted{{c.sequence, c.epoch}, c.throttle, c.steering});
        return;
    }
    // STOP acknowledged: the device is disarmed. Only the latest fence may confirm SAFE.
    device_armed_ = false;
    if (!(safe_ && done.fence == safe_->request_id && need_stop())) return;
    const bool first = !announced_ && !state_.faulted;
    if (!capacity(first ? 2 : 1)) return;
    state_.applied_known = true;
    state_.active_control.reset();
    state_.throttle = state_.steering = 0;
    state_.safe_pending = false;
    state_.last_safe_request_id = done.fence;
    safe_timeout_reported_ = false;
    emit(SafeApplied{done.fence});
    if (startup_deadline_) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] startup STOP confirmed\n");
        startup_deadline_.reset();
    }
    if (first) {
        announced_ = true;
        state_.ready = true;
        emit(Ready{});                      // always after the startup SafeApplied
    }
}

void PhysicalBackend::handle_frame(const std::uint8_t* f, TimePoint now) noexcept {
    if (f[0] != REP_MAGIC) { fail_link(FaultCode::DeviceFault, now); return; }
    const std::uint8_t op = f[1], err = f[7];
    const std::uint32_t id = le32(f + 2);
    if (f[6] > 1 || f[8] > 1 || f[9] > 1 || f[10] > 1) { fail_link(FaultCode::DeviceFault, now); return; }
    if ((f[6] == 1) != (err == 0) || (f[6] == 1 && f[9] == 0) ||
        (op == OP_STATUS && id != 0)) {
        fail_link(FaultCode::InconsistentAcceptance, now);
        return;
    }
    if (op == OP_STATUS) handle_status(f[6] == 1, err, f[8] == 1, f[9] == 1, f[10] == 1, now);
    else handle_reply(op, id, f[6] == 1, err, f[8] == 1, unsigned(f[11]) | unsigned(f[12]) << 8, now);
}

void PhysicalBackend::read_replies(TimePoint now) noexcept {
    for (int i = 0; i < MAX_IO_PER_SERVICE && (link_ == Link::AwaitStatus || link_ == Link::Up); ++i) {
        const auto result = net::recv_some(fd_.get(), rx_.data() + rx_len_, rx_.size() - rx_len_);
        if (result.status == net::IoStatus::Progress) {
            rx_len_ += result.bytes;
            if (rx_len_ == rx_.size()) {
                std::array<std::uint8_t, 13> frame = rx_;
                rx_len_ = 0;
                handle_frame(frame.data(), now);
            }
        } else if (result.status == net::IoStatus::Interrupted) {
            continue;
        } else if (result.status == net::IoStatus::WouldBlock) {
            break;
        } else {                           // EOF or socket error
            fail_link(FaultCode::LinkLost, now);
            break;
        }
    }
}

void PhysicalBackend::flush(TimePoint now) noexcept {
    for (int i = 0; i < MAX_IO_PER_SERVICE && tx_off_ < tx_len_; ++i) {
        const auto result = net::send_some(fd_.get(), tx_.data() + tx_off_, tx_len_ - tx_off_);
        if (result.status == net::IoStatus::Progress) tx_off_ += result.bytes;
        else if (result.status == net::IoStatus::Interrupted) continue;
        else if (result.status == net::IoStatus::WouldBlock) return;
        else { fail_link(FaultCode::LinkLost, now); return; }
    }
}

bool PhysicalBackend::send_request(std::uint8_t op, std::int16_t left, std::int16_t right, std::uint64_t fence,
                                   std::optional<Command> command, TimePoint now) noexcept {
    if (next_id_ == 0xffffffffu) { fail_link(FaultCode::DeviceFault, now); return false; }   // never wrap ids
    const std::uint32_t id = next_id_++;
    tx_[0] = REQ_MAGIC; tx_[1] = op;
    for (int i = 0; i < 4; ++i) tx_[2 + i] = static_cast<std::uint8_t>(id >> (8 * i));
    put16(&tx_[6], left); put16(&tx_[8], right);
    tx_len_ = tx_.size(); tx_off_ = 0;
    out_ = Out{true, id, op, fence, command, now + config_.exchange_timeout, now};
    flush(now);
    if (link_ == Link::Up && config_.trace_drive && command) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] DRIVE id=%u seq=%u epoch=%llu axes=%d,%d duty=%d,%d queued_ms=%lld\n",
                     id, command->sequence, static_cast<unsigned long long>(command->epoch),
                     command->throttle, command->steering, left, right,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - queued_at_).count()));
    }
    return link_ == Link::Up;
}

void PhysicalBackend::issue_work(TimePoint now) noexcept {
    if (link_ != Link::Up || out_.active || tx_off_ < tx_len_) return;
    if (state_.faulted && !fault_reported_) return;                // observe the fault before any SAFE progress
    if (need_stop()) { send_request(OP_STOP, 0, 0, safe_->request_id, std::nullopt, now); return; }
    if (state_.safe_pending || !state_.ready || state_.faulted || !next_) return;
    // ARM may consume the unissued command's entire freshness window even
    // while the Agent continues receiving newer input. Fail closed and fence
    // the now-armed device rather than issue that aged setpoint.
    if (now - queued_at_ >= vehicle::VehicleSafety::CONTROL_TIMEOUT) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] DRIVE expired before send (ARM/queue age reached 250 ms)\n");
        fault(FaultCode::AcceptanceTimeout);
        return;
    }
    if (!device_armed_) { send_request(OP_ARM, 0, 0, 0, std::nullopt, now); return; }   // ARM never moves
    issued_ = next_;
    next_.reset();
    const SideDuty duty = mix(issued_->throttle, issued_->steering);
    send_request(OP_DRIVE, duty.left, duty.right, 0, issued_, now);
}

void PhysicalBackend::pump_link(TimePoint now) noexcept {
    switch (link_) {
    case Link::Backoff:
        if (now >= retry_at_) begin_connect(now);
        break;
    case Link::Connecting: {
        if (now >= link_deadline_) {
            DiagnosticOutput::report(config_.diagnostics, "[physical] TCP connect timeout (%lld ms)\n",
                         static_cast<long long>(config_.connect_timeout.count()));
            fail_link(FaultCode::LinkLost, now);
            break;
        }
        pollfd p{fd_.get(), POLLOUT, 0};
        const int r = ::poll(&p, 1, 0);
        if (r > 0) {
            int error = 0; socklen_t length = sizeof error;
            if (::getsockopt(fd_.get(), SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0 ||
                (p.revents & (POLLERR | POLLHUP)) != 0) fail_link(FaultCode::LinkLost, now);
            else link_ = Link::AwaitStatus;
        } else if (r < 0 && errno != EINTR) {
            fail_link(FaultCode::LinkLost, now);
        }
        break;
    }
    case Link::AwaitStatus:
        if (!startup_deadline_ && now >= link_deadline_) {
            DiagnosticOutput::report(config_.diagnostics, "[physical] runtime reconnect STATUS timeout (%lld ms)\n",
                         static_cast<long long>(config_.connect_timeout.count()));
            fail_link(FaultCode::LinkLost, now);
        } else read_replies(now);
        break;
    case Link::Up:
        if (out_.active && now >= out_.deadline) {
            pollfd p{fd_.get(), POLLIN, 0};
            const int pr = fd_ ? ::poll(&p, 1, 0) : 0;
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - out_.sent_at).count();
            DiagnosticOutput::report(
                config_.diagnostics,
                "[physical] %s exchange timeout op=%u id=%u (%lld ms) elapsed_ms=%lld tx_rem=%zu rx_len=%zu poll_in=%d poll_err=%d\n",
                startup_deadline_ ? "startup" : "runtime", unsigned(out_.op), out_.id,
                static_cast<long long>(config_.exchange_timeout.count()),
                static_cast<long long>(elapsed_ms), tx_len_ - tx_off_, rx_len_,
                (pr > 0 && (p.revents & POLLIN)) ? 1 : 0,
                (pr > 0 && (p.revents & (POLLERR | POLLHUP))) ? 1 : 0);
            if (startup_deadline_) startup_deadline_.reset();
            fail_link(out_.op == OP_STOP ? FaultCode::SafeTimeout : FaultCode::AcceptanceTimeout, now);
            break;
        }
        flush(now);
        if (link_ == Link::Up) read_replies(now);
        break;
    case Link::Idle:
        break;
    }
}

void PhysicalBackend::maybe_recover() noexcept {
    // A separate turn after fault and SAFE delivery verifies the entire recovery condition. Recovery
    // never ARMs, never releases normal work and never replays a command.
    if (!state_.faulted || !config_ok_) return;
    if (!fault_reported_ || count_ != 0 || fault_event_ || !safe_ || need_stop() || link_ != Link::Up ||
        !state_.applied_known || state_.active_control || state_.throttle != 0 || state_.steering != 0 ||
        state_.safe_pending || state_.last_safe_request_id != safe_->request_id) return;
    if (!capacity(1)) return;
    state_.faulted = false;
    state_.ready = true;
    announced_ = true;
    emit(Recovered{});
}

void PhysicalBackend::service(TimePoint now) noexcept {
    if (!initialized_ || stopped_) return;
    last_service_ = now;
    if (startup_deadline_ && now >= *startup_deadline_) {
        const char* phase = link_ == Link::Up ? "fenced STOP ACK" :
                            link_ == Link::AwaitStatus ? "bridge STATUS" : "TCP connection";
        DiagnosticOutput::report(config_.diagnostics, "[physical] startup deadline expired awaiting %s (%lld ms)\n",
                     phase, static_cast<long long>(config_.startup_timeout.count()));
        startup_deadline_.reset();
        safe_timeout_reported_ = true;
        fail_link(FaultCode::SafeTimeout, now);
        return;
    }
    if (!startup_deadline_ && need_stop() && !safe_timeout_reported_ && now >= safe_since_ + config_.safe_timeout) {
        DiagnosticOutput::report(config_.diagnostics, "[physical] runtime SAFE fence timeout (%lld ms)\n",
                     static_cast<long long>(config_.safe_timeout.count()));
        safe_timeout_reported_ = true;     // reported once per unresolved episode; never restarted by newer fences
        fault(FaultCode::SafeTimeout);
        return;                             // report expiry before processing any late reply
    }
    pump_link(now);
    issue_work(now);
    maybe_recover();
}

std::optional<Event> PhysicalBackend::take_event() noexcept {
    if (stopped_) return std::nullopt;
    if (fault_event_) {
        const auto event = *fault_event_;
        fault_event_.reset();
        fault_reported_ = true;
        return event;
    }
    if (count_ == 0) return std::nullopt;
    const auto event = events_[head_];
    head_ = (head_ + 1) % events_.size();
    --count_;
    if (std::holds_alternative<Fault>(event)) fault_reported_ = true;
    return event;
}

std::optional<TimePoint> PhysicalBackend::next_deadline() const noexcept {
    if (stopped_ || !initialized_) return std::nullopt;
    if (fault_event_ || count_ != 0) return last_service_;          // events need prompt draining
    std::optional<TimePoint> result;
    const auto add = [&](TimePoint t) { if (!result || t < *result) result = t; };
    const auto now = Clock::now();
    switch (link_) {
    case Link::Backoff: add(retry_at_); break;
    case Link::Connecting: add(now + config_.io_poll); add(link_deadline_); break;
    case Link::AwaitStatus:
        add(now + config_.io_poll);
        if (!startup_deadline_) add(link_deadline_);
        break;
    case Link::Up:
        if (out_.active) { add(now + config_.io_poll); add(out_.deadline); }
        else if (tx_off_ < tx_len_) add(now + config_.io_poll);
        else if (need_stop() || (next_ && state_.ready && !state_.safe_pending && !state_.faulted)) add(now);
        break;
    case Link::Idle: break;
    }
    if (startup_deadline_) add(*startup_deadline_);
    else if (need_stop() && !safe_timeout_reported_) add(safe_since_ + config_.safe_timeout);
    return result;
}

void PhysicalBackend::shutdown(TimePoint) noexcept {
    if (stopped_) return;
    stopped_ = true;
    if (link_ == Link::Up && fd_ && tx_off_ == tx_len_ && next_id_ != 0xffffffffu) {
        // Best effort only: one nonblocking STOP. The bridge also stops on EOF; this is not SafeApplied.
        std::array<std::uint8_t, 10> frame{};
        frame[0] = REQ_MAGIC; frame[1] = OP_STOP;
        for (int i = 0; i < 4; ++i) frame[2 + i] = static_cast<std::uint8_t>(next_id_ >> (8 * i));
        (void)net::send_some(fd_.get(), frame.data(), frame.size());
    }
    fd_.reset();
    link_ = Link::Idle;
    next_.reset(); issued_.reset();
    state_.active_control.reset();
    state_.throttle = state_.steering = 0;
    state_.ready = false;
    state_.safe_pending = true;            // shutdown itself is not a new confirmation
    state_.applied_known = false;
    head_ = count_ = 0;
    fault_event_.reset();
}

} // namespace vctl::backend
