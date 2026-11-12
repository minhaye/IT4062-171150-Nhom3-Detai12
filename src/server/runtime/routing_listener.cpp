// M3-A3: TCP router thử nghiệm. Giữ nguyên vctl-auth-server để regression M2.
// Không điều khiển phần cứng; Vehicle Agent vẫn tự chịu trách nhiệm SAFE.
#include "server/control/application_guard.hpp"
#include "server/auth/auth.hpp"
#include "server/control/control_gate.hpp"
#include "server/auth/credentials.hpp"
#include "server/pairing/pair_registry.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
namespace protocol = vctl::protocol;
namespace net = vctl::net;
namespace auth = vctl::server::auth;
namespace server = vctl::server;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto AUTH_TIMEOUT = 5000ms;
constexpr auto TX_STALL_TIMEOUT = 1000ms;
constexpr std::size_t MAX_PEERS = 64;
constexpr std::size_t MAX_REQUIRED_EVENTS = 16;
volatile std::sig_atomic_t stop_requested = 0;
// Đặt cờ để vòng lặp chính kết thúc khi nhận tín hiệu dừng.
void on_signal(int) { stop_requested = 1; }

enum class Phase { SendingChallenge, AwaitResponse, Authenticated, Closing };
enum class TxKind { None, Required, Control, Telemetry };

struct Peer {
    net::UniqueFd socket;
    protocol::FrameParser parser;
    net::TxCursor tx;
    TxKind tx_kind = TxKind::None;
    std::uint32_t tx_control_seq = 0;
    server::ConnectionGeneration tx_controller_generation = 0;
    std::optional<protocol::Telemetry> tx_telemetry;
    std::optional<std::uint32_t> tx_unstop_seq;
    std::deque<protocol::Message> required;
    std::optional<protocol::Telemetry> latest_telemetry;
    auth::Nonce nonce{};
    Phase phase = Phase::SendingChallenge;
    Clock::time_point deadline{};
    // Absent only between TX episodes; selecting/replacing a frame is not progress.
    std::optional<Clock::time_point> tx_progress;
    std::string owner_id;
    std::string pair_id;
    server::ConnectionGeneration generation = 0;
    std::uint8_t disconnect_reason = 3; // CONNECTION_FAILED
    bool closed = false;
    // Nhận quyền sở hữu socket và tạo trạng thái RX/TX riêng cho kết nối.
    explicit Peer(int fd) : socket(fd) {}
};

struct PairFlow {
    bool active = false;
    server::ControlGate gate;
    std::uint32_t controller_watermark = 0;
    std::uint32_t telemetry_watermark = 0;
    // Một giao dịch UNSTOP hoặc một kết quả muộn đã bị STOP hủy.
    struct UnstopTxn {
        std::uint32_t sequence;
        server::ConnectionGeneration controller;
        server::ConnectionGeneration vehicle;
        bool started = false;
        bool sent = false;
        bool canceled = false;
        Clock::time_point cancellation_deadline{};
    };
    std::optional<UnstopTxn> unstop;
};

struct Server {
    const server::CredentialMap& credentials;
    server::PairRegistry registry;
    std::map<std::string, PairFlow> flows;
    std::vector<Peer> peers;
    server::ConnectionGeneration next_generation = 1;

    // Giữ cấu hình xác thực và tạo trạng thái luồng riêng cho từng cặp.
    explicit Server(const server::CredentialMap& config) : credentials(config), registry(config) {
        for (const auto& entry : config) flows.try_emplace(entry.second.pair_id);
    }

    // Tìm phiên đã xác thực còn sống theo generation, không dựa trên fd tái sử dụng.
    Peer* find(server::ConnectionGeneration generation) {
        if (generation == 0) return nullptr;
        for (auto& peer : peers)
            if (!peer.closed && peer.generation == generation &&
                peer.phase == Phase::Authenticated) return &peer;
        return nullptr;
    }

    // Tìm peer đối diện cùng cặp qua generation đang được registry giữ.
    Peer* counterpart(const Peer& peer) {
        const auto generation = registry.counterpart(peer.owner_id);
        return generation ? find(*generation) : nullptr;
    }

    // Trả trạng thái luồng của cặp đã gắn với peer.
    PairFlow& flow(const Peer& peer) { return flows.at(peer.pair_id); }

    // Xếp sự kiện bắt buộc không gộp; đánh dấu đóng kết nối nếu hàng đợi đầy.
    bool required(Peer& peer, const protocol::Message& message) {
        if (peer.closed || peer.required.size() >= MAX_REQUIRED_EVENTS) {
            peer.closed = true;
            return false;
        }
        peer.required.push_back(message);
        update_tx_episode(peer, Clock::now());
        return true;
    }

    // Xếp ERROR cho loại thông điệp liên quan qua hàng đợi sự kiện bắt buộc.
    void error(Peer& peer, std::uint8_t code, std::uint8_t related) {
        (void)required(peer, protocol::ErrorMessage{code, related});
    }

    // Xếp phản hồi cuối và chuyển sang đóng sau khi gửi, nếu còn chỗ trong hàng đợi.
    void failure(Peer& peer, const protocol::Message& message) {
        if (required(peer, message)) peer.phase = Phase::Closing;
    }

    // STOP hủy UNSTOP chưa phát byte; với UNSTOP đã gửi một phần/đã gửi hết,
    // giữ lại correlation để loại bỏ kết quả OK đến muộn.
    void cancel_unstop(PairFlow& state, Peer& vehicle) {
        if (!state.unstop || state.unstop->canceled) return;
        const auto seq = state.unstop->sequence;
        vehicle.required.erase(std::remove_if(vehicle.required.begin(), vehicle.required.end(),
            [seq](const protocol::Message& msg) {
                const auto* item = std::get_if<protocol::Unstop>(&msg);
                return item && item->command_seq == seq;
            }), vehicle.required.end());
        if (vehicle.tx_unstop_seq == seq && !vehicle.tx.started()) {
            vehicle.tx.clear();
            vehicle.tx_kind = TxKind::None;
            vehicle.tx_unstop_seq.reset();
        }
        if (!state.unstop->started && !state.unstop->sent) {
            state.unstop.reset();
        } else {
            state.unstop->canceled = true;
            state.unstop->cancellation_deadline = Clock::now() + 1000ms;
        }
    }

    // ONLINE chỉ khi hai session đã xác thực và gate không còn barrier cũ.
    void activate(Peer& peer) {
        PairFlow& state = flow(peer);
        if (state.active || state.gate.has_retiring_barrier() ||
            !registry.both_authenticated(peer.pair_id)) return;
        Peer* other = counterpart(peer);
        if (!other || other->closed || other->phase != Phase::Authenticated) return;
        // Không cho một phía nhận ONLINE nếu phía kia đã đầy event queue.
        if (peer.required.size() >= MAX_REQUIRED_EVENTS ||
            other->required.size() >= MAX_REQUIRED_EVENTS) {
            if (peer.required.size() >= MAX_REQUIRED_EVENTS) peer.closed = true;
            if (other->required.size() >= MAX_REQUIRED_EVENTS) other->closed = true;
            return;
        }
        (void)required(peer, protocol::PeerStatus{1, 1});
        (void)required(*other, protocol::PeerStatus{1, 1});
        state.active = true;
        std::cout << "PAIR_ACTIVE " << peer.pair_id << '\n';
    }

    // Kiểm tra Vehicle của cặp ACTIVE có snapshot được gate cho phép gửi hay không.
    bool has_control_work(const Peer& peer) {
        if (peer.phase != Phase::Authenticated || peer.owner_id.empty()) return false;
        const auto c = credentials.find(peer.owner_id);
        if (c == credentials.end() || c->second.role != server::EndpointRole::Vehicle) return false;
        const auto& state = flows.at(peer.pair_id);
        return state.active && state.gate.stage() == server::ControlGate::Stage::Selected;
    }

    // Cho biết còn khung, sự kiện hoặc snapshot cần gửi để đăng ký POLLOUT.
    bool has_tx_work(const Peer& peer) {
        return !peer.tx.empty() || !peer.required.empty() ||
               peer.latest_telemetry.has_value() || has_control_work(peer);
    }

    // Start on newly pending work, end on drain/retirement, otherwise retain the
    // continuous no-positive-progress interval across zero-byte replacements.
    void update_tx_episode(Peer& peer, Clock::time_point now) {
        if (!has_tx_work(peer)) peer.tx_progress.reset();
        else if (!peer.tx_progress) peer.tx_progress = now;
    }

    // Control/telemetry chưa gửi byte nào được thay thế hoặc ưu tiên event bắt buộc.
    void sync_zero_byte_tx(Peer& peer) {
        if (peer.tx.empty() || peer.tx.started()) return;
        if (peer.tx_kind == TxKind::Control) {
            const auto& state = flow(peer);
            const auto& selected = state.gate.selected();
            if (!state.active || !selected ||
                selected->control.control_seq != peer.tx_control_seq ||
                selected->controller_generation != peer.tx_controller_generation ||
                !peer.required.empty()) {
                peer.tx.clear();
                peer.tx_kind = TxKind::None;
            }
        } else if (peer.tx_kind == TxKind::Telemetry &&
                   (!peer.required.empty() || peer.latest_telemetry)) {
            if (peer.tx_telemetry && !peer.latest_telemetry)
                peer.latest_telemetry = peer.tx_telemetry;
            peer.tx_telemetry.reset();
            peer.tx.clear();
            peer.tx_kind = TxKind::None;
        }
    }

    // Giữ khung hiện tại hoặc chọn sự kiện trước control/telemetry khi TX rỗng.
    // Mã hóa khung và ghi thông tin tương quan; đóng kết nối nếu không cài được khung.
    bool choose_next(Peer& peer) {
        if (!peer.tx.empty()) return true;
        peer.tx_kind = TxKind::None;
        protocol::Message message;
        if (!peer.required.empty()) {
            message = std::move(peer.required.front());
            peer.required.pop_front();
            peer.tx_kind = TxKind::Required;
            if (const auto* u = std::get_if<protocol::Unstop>(&message))
                peer.tx_unstop_seq = u->command_seq;
            else peer.tx_unstop_seq.reset();
        } else if (has_control_work(peer)) {
            const auto& selected = flow(peer).gate.selected();
            if (!selected) { peer.closed = true; return false; }
            message = selected->control;
            peer.tx_control_seq = selected->control.control_seq;
            peer.tx_controller_generation = selected->controller_generation;
            peer.tx_kind = TxKind::Control;
        } else if (peer.latest_telemetry) {
            peer.tx_telemetry = peer.latest_telemetry;
            peer.latest_telemetry.reset();
            message = *peer.tx_telemetry;
            peer.tx_kind = TxKind::Telemetry;
        } else {
            return false;
        }
        const auto encoded = protocol::encode_frame(message);
        const auto* bytes = std::get_if<std::vector<std::uint8_t>>(&encoded);
        if (!bytes || !peer.tx.set_unsent_frame(*bytes)) {
            peer.closed = true;
            return false;
        }
        return true;
    }

    // Gửi có giới hạn, không thay khung dở; giữ barrier từ byte control đầu tiên.
    // Chỉ bắt đầu hạn receipt sau khi gửi trọn control và ghi nhận tiến độ UNSTOP.
    void flush(Peer& peer) {
        for (int budget = 0; budget < 4 && !peer.closed; ++budget) {
            sync_zero_byte_tx(peer);
            update_tx_episode(peer, Clock::now());
            if (!choose_next(peer)) {
                if (peer.phase == Phase::SendingChallenge) {
                    peer.phase = Phase::AwaitResponse;
                    peer.deadline = Clock::now() + AUTH_TIMEOUT;
                } else if (peer.phase == Phase::Closing) {
                    peer.closed = true;
                }
                return;
            }
            const auto io = net::send_some(peer.socket.get(), peer.tx.current_data(), peer.tx.remaining());
            if (io.status == net::IoStatus::WouldBlock) return;
            if (io.status == net::IoStatus::Interrupted) continue;
            if (io.status != net::IoStatus::Progress || io.bytes == 0) {
                peer.closed = true;
                return;
            }
            if (peer.tx_unstop_seq) {
                auto& txn = flow(peer).unstop;
                if (!txn || txn->sequence != *peer.tx_unstop_seq) {
                    peer.closed = true; return;
                }
                txn->started = true;
            }
            if (peer.tx_kind == TxKind::Control &&
                !flow(peer).gate.on_positive_tx(io.bytes)) {
                peer.closed = true;
                return;
            }
            if (!peer.tx.advance(io.bytes)) { peer.closed = true; return; }
            peer.tx_progress = Clock::now();
            if (peer.tx.empty()) {
                if (peer.tx_kind == TxKind::Control &&
                    !flow(peer).gate.on_full_tx(Clock::now())) {
                    peer.closed = true;
                    return;
                }
                if (peer.tx_unstop_seq) {
                    auto& txn = flow(peer).unstop;
                    if (!txn || txn->sequence != *peer.tx_unstop_seq) {
                        peer.closed = true; return;
                    }
                    txn->sent = true;
                    peer.tx_unstop_seq.reset();
                }
                peer.tx_kind = TxKind::None;
                peer.tx_telemetry.reset();
            }
            update_tx_episode(peer, Clock::now());
        }
        if (!peer.closed && peer.tx.empty() && !has_tx_work(peer)) {
            if (peer.phase == Phase::SendingChallenge) {
                peer.phase = Phase::AwaitResponse;
                peer.deadline = Clock::now() + AUTH_TIMEOUT;
            } else if (peer.phase == Phase::Closing) peer.closed = true;
        }
    }

    // Kiểm tra lệnh Controller theo trạng thái cặp, giá trị và số thứ tự chung.
    // STOP hợp lệ vẫn có tác dụng khi cũ; hủy control chưa gửi và giao dịch UNSTOP.
    void handle_controller(Peer& peer, const protocol::Message& message) {
        PairFlow& state = flow(peer);
        // Dù đang WAITING vẫn giữ nguyên validation/ERROR behavior của M3-A1.
        if (!state.active) {
            const auto decision = server::check_waiting_message(server::EndpointRole::Controller, message);
            if (decision.action == server::WaitingAction::RejectAndClose)
                failure(peer, protocol::ErrorMessage{decision.error_code,
                    static_cast<std::uint8_t>(protocol::message_type(message))});
            else if (decision.action == server::WaitingAction::Reject)
                error(peer, decision.error_code,
                      static_cast<std::uint8_t>(protocol::message_type(message)));
            return;
        }
        const auto type = static_cast<std::uint8_t>(protocol::message_type(message));
        Peer* vehicle = counterpart(peer);
        if (!vehicle) { state.active = false; error(peer, 3, type); return; }

        // Kiểm tra số thứ tự mới: bắt đầu từ 1 và luôn lớn hơn mốc đã chấp nhận.
        auto check_seq = [&](std::uint32_t seq) {
            if (seq == 0 || (state.controller_watermark == 0 && seq != 1) ||
                seq <= state.controller_watermark) return false;
            return true;
        };
        // Kiểm tra ga hoặc góc lái nằm trong miền [-100, 100].
        auto normalized = [](std::int16_t x) { return x >= -100 && x <= 100; };
        if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
            if (!normalized(control->throttle) || !normalized(control->steering)) {
                error(peer, 4, type); return;
            }
            if (!check_seq(control->control_seq)) { error(peer, 5, type); return; }
            state.controller_watermark = control->control_seq;
            state.gate.offer(*control, peer.generation);
            update_tx_episode(*vehicle, Clock::now());
        } else if (const auto* stop = std::get_if<protocol::Stop>(&message)) {
            if (stop->command_seq == 0 || (stop->reason != 1 && stop->reason != 3)) {
                error(peer, 2, type); return;
            }
            // Invalid-first is not stale: no accepted Controller command exists yet.
            if (state.controller_watermark == 0 && stop->command_seq != 1) {
                error(peer, 5, type); return;
            }
            // Một STOP được ủy quyền vẫn có tác dụng dù sequence đã cũ.
            if (check_seq(stop->command_seq)) state.controller_watermark = stop->command_seq;
            state.gate.stop_normal_controls();
            cancel_unstop(state, *vehicle);
            (void)required(*vehicle, *stop);
        } else if (const auto* unstop = std::get_if<protocol::Unstop>(&message)) {
            if (!check_seq(unstop->command_seq)) { error(peer, 5, type); return; }
            if (state.unstop) { error(peer, 2, type); return; }
            state.controller_watermark = unstop->command_seq;
            state.unstop = PairFlow::UnstopTxn{unstop->command_seq, peer.generation,
                                                vehicle->generation};
            if (!required(*vehicle, *unstop)) state.unstop.reset();
        } else {
            error(peer, 2, type);
        }
    }

    // Ngừng định tuyến cặp và xếp lỗi đóng Vehicle khi mất đồng bộ receipt/giao dịch.
    void fatal_vehicle(Peer& peer, std::uint8_t related) {
        // Unsolicited receipt/result là mất đồng bộ. Không route thêm dữ liệu.
        flow(peer).active = false;
        failure(peer, protocol::ErrorMessage{5, related});
    }

    // Kiểm tra receipt, kết quả UNSTOP, telemetry và trạng thái do Vehicle gửi.
    // Chỉ chuyển kết quả đúng phiên/cặp ACTIVE; bỏ kết quả bị hủy và không tạo trạng thái giả.
    void handle_vehicle(Peer& peer, const protocol::Message& message) {
        PairFlow& state = flow(peer);
        const auto type = static_cast<std::uint8_t>(protocol::message_type(message));
        if (const auto* receipt = std::get_if<protocol::ControlReceived>(&message)) {
            const auto verdict = state.gate.acknowledge(receipt->control_seq, Clock::now());
            update_tx_episode(peer, Clock::now());
            if (verdict != server::ControlGate::Receipt::Matched) {
                fatal_vehicle(peer, type);
            } else if (!state.active) {
                // Receipt kết thúc barrier Controller cũ, lúc này mới có thể mở phiên mới.
                activate(peer);
            }
            return;
        }
        if (const auto* result = std::get_if<protocol::UnstopResult>(&message)) {
            if (result->result_code > 4 || !state.unstop ||
                result->command_seq != state.unstop->sequence ||
                peer.generation != state.unstop->vehicle || !state.unstop->sent) {
                fatal_vehicle(peer, type); return;
            }
            const bool canceled = state.unstop->canceled;
            Peer* controller = find(state.unstop->controller);
            state.unstop.reset();
            if (!canceled && controller && state.active) (void)required(*controller, *result);
            return;
        }
        if (const auto* telemetry = std::get_if<protocol::Telemetry>(&message)) {
            if (telemetry->telemetry_seq == 0 ||
                (state.telemetry_watermark == 0 && telemetry->telemetry_seq != 1) ||
                telemetry->telemetry_seq <= state.telemetry_watermark) {
                error(peer, 5, type); return;
            }
            if (telemetry->applied_throttle < -100 || telemetry->applied_throttle > 100 ||
                telemetry->applied_steering < -100 || telemetry->applied_steering > 100) {
                error(peer, 4, type); return;
            }
            state.telemetry_watermark = telemetry->telemetry_seq;
            if (state.active) {
                Peer* controller = counterpart(peer);
                if (controller) {
                    controller->latest_telemetry = *telemetry;
                    update_tx_episode(*controller, Clock::now());
                }
            }
            return;
        }
        if (const auto* status = std::get_if<protocol::VehicleStatus>(&message)) {
            if (status->control_mode > 1 || status->reason > 6) {
                error(peer, 7, type); return;
            }
            if (state.active) {
                Peer* controller = counterpart(peer);
                if (controller) (void)required(*controller, *status);
            }
            return;
        }
        error(peer, 2, type);
    }

    // Giải mã rồi xử lý xác thực hoặc phân luồng theo vai trò lấy từ cấu hình.
    // Giữ AUTH_RESULT trước trạng thái peer và chỉ kích hoạt khi barrier cũ đã hết.
    void handle_frame(Peer& peer, const protocol::RawFrame& raw) {
        if (peer.closed || peer.phase == Phase::Closing) return;
        const auto decoded = protocol::decode_payload(raw.message_type, raw.payload);
        if (const auto* codec_error = std::get_if<protocol::CodecError>(&decoded)) {
            const std::uint8_t code = peer.phase == Phase::Authenticated &&
                              *codec_error == protocol::CodecError::UnknownMessageType ? 6 : 7;
            if (peer.phase == Phase::Authenticated) error(peer, code, raw.message_type);
            else failure(peer, protocol::ErrorMessage{code, raw.message_type});
            return;
        }
        const auto& message = std::get<protocol::Message>(decoded);
        if (peer.phase == Phase::AwaitResponse) {
            const auto* response = std::get_if<protocol::AuthResponse>(&message);
            if (!response) { failure(peer, protocol::ErrorMessage{1, raw.message_type}); return; }
            const auto id = auth::decode_client_id(response->client_id_field);
            if (!id) { failure(peer, protocol::ErrorMessage{7, raw.message_type}); return; }
            const auto identity = credentials.find(*id);
            if (identity == credentials.end()) {
                failure(peer, protocol::AuthResult{1}); return;
            }
            if (!auth::verify_authenticator(identity->second.secret, peer.nonce,
                                            response->client_id_field, response->authenticator)) {
                failure(peer, protocol::AuthResult{2}); return;
            }
            for (const auto& old : peers) {
                if (&old != &peer && !old.closed && old.phase == Phase::Authenticated &&
                    old.owner_id == *id) {
                    failure(peer, protocol::AuthResult{3}); return;
                }
            }
            if (!registry.attach(*id, peer.generation)) {
                failure(peer, protocol::AuthResult{3}); return;
            }
            peer.owner_id = *id;
            peer.pair_id = identity->second.pair_id;
            peer.phase = Phase::Authenticated;
            if (identity->second.role == server::EndpointRole::Controller)
                flow(peer).controller_watermark = 0;
            else flow(peer).telemetry_watermark = 0;
            if (!required(peer, protocol::AuthResult{0}) ||
                !required(peer, protocol::PeerStatus{0, 0})) return;
            activate(peer);
            return;
        }
        if (peer.phase == Phase::Authenticated) {
            const auto identity = credentials.find(peer.owner_id);
            if (identity == credentials.end()) { peer.closed = true; return; }
            if (identity->second.role == server::EndpointRole::Controller)
                handle_controller(peer, message);
            else handle_vehicle(peer, message);
        }
    }

    // Nhận tối đa bốn lượt không chặn và xử lý các khung đầy đủ của riêng peer.
    // Đánh dấu đóng khi EOF, lỗi socket hoặc framing hỏng.
    void receive(Peer& peer) {
        std::array<std::uint8_t, 1024> buffer{};
        for (int i = 0; i < 4 && !peer.closed; ++i) {
            const auto io = net::recv_some(peer.socket.get(), buffer.data(), buffer.size());
            if (io.status == net::IoStatus::WouldBlock) return;
            if (io.status == net::IoStatus::Interrupted) continue;
            if (io.status == net::IoStatus::Closed) {
                peer.disconnect_reason = peer.parser.finish_on_eof() == protocol::ParseStatus::Ok
                                            ? 2 : 3;
                peer.closed = true;
                return;
            }
            if (io.status != net::IoStatus::Progress) { peer.closed = true; return; }
            const auto parsed = peer.parser.feed(buffer.data(), io.bytes,
                [&](protocol::RawFrame&& raw) { handle_frame(peer, raw); });
            if (parsed.status != protocol::ParseStatus::Ok) {
                peer.closed = true; return;
            }
        }
    }

    // Giải phóng đúng generation của phiên đóng, dọn giao dịch và thông báo OFFLINE.
    // Giữ barrier Controller cũ đến receipt; xử lý cả các lần đóng lan do hàng đợi đầy.
    void cleanup() {
        bool released;
        do {
            released = false;
            for (auto& peer : peers) {
                if (!peer.closed || peer.owner_id.empty()) continue;
                const auto id = std::move(peer.owner_id);
                peer.owner_id.clear();
                released = true;
                auto& state = flow(peer);
                state.active = false;
                const auto role = credentials.at(id).role;
                if (role == server::EndpointRole::Controller) {
                    state.gate.retire_controller(peer.generation);
                    state.controller_watermark = 0;
                    // Còn UNSTOP chưa trả lời của phiên Controller cũ: fail closed
                    // Vehicle thay vì chấp nhận kết quả muộn sang phiên mới.
                    if (state.unstop && state.unstop->controller == peer.generation) {
                        const auto remote = registry.counterpart(id);
                        if (remote) {
                            if (auto* vehicle = find(*remote)) vehicle->closed = true;
                        }
                        state.unstop.reset();
                    }
                } else {
                    state.gate.reset_for_vehicle_disconnect();
                    state.telemetry_watermark = 0;
                    state.unstop.reset();
                }
                const auto remote_generation = registry.counterpart(id);
                if (!registry.detach(id, peer.generation)) continue;
                if (remote_generation) {
                    if (Peer* other = find(*remote_generation)) {
                        (void)required(*other, protocol::PeerStatus{0, peer.disconnect_reason});
                        other->latest_telemetry.reset();
                        // Drop the retired peer's selected unsent telemetry too.
                        // A partial frame must finish before OFFLINE, never be requeued.
                        if (other->tx_kind == TxKind::Telemetry && !other->tx.started()) {
                            other->tx_telemetry.reset();
                            other->tx.clear();
                            other->tx_kind = TxKind::None;
                        }
                    }
                }
            }
        } while (released);
        peers.erase(std::remove_if(peers.begin(), peers.end(),
                    [](const Peer& p) { return p.closed; }), peers.end());
    }

    // Kiểm tra hạn xác thực, TX không tiến triển, receipt và UNSTOP đã bị hủy.
    // Đóng đúng kết nối lỗi theo thời gian đơn điệu, kể cả khi RX liên tục sẵn sàng.
    void deadlines(Clock::time_point now) {
        for (auto& peer : peers) {
            if (peer.closed) continue;
            update_tx_episode(peer, now);
            if (peer.tx_progress && now - *peer.tx_progress >= TX_STALL_TIMEOUT) {
                peer.closed = true;
                continue;
            }
            if (peer.phase == Phase::AwaitResponse && now >= peer.deadline)
                failure(peer, protocol::AuthResult{4});
        }
        // UNSTOP đã bị STOP hủy nhưng không có phản hồi: đóng Vehicle sau deadline.
        // Không để canceled correlation chiếm chỗ vô hạn hoặc cho arm bằng kết quả muộn.
        for (auto& item : flows) {
            auto& txn = item.second.unstop;
            if (!txn || !txn->canceled || now < txn->cancellation_deadline) continue;
            if (Peer* vehicle = find(txn->vehicle)) vehicle->closed = true;
            txn.reset();
        }
        // Check monotonic receipt deadline ngay cả khi RX đang liên tục readable.
        for (const auto& entry : flows) {
            if (!entry.second.gate.receipt_expired(now)) continue;
            for (auto& peer : peers) {
                if (!peer.closed && peer.phase == Phase::Authenticated &&
                    peer.pair_id == entry.first &&
                    credentials.at(peer.owner_id).role == server::EndpointRole::Vehicle) {
                    peer.disconnect_reason = 3;
                    peer.closed = true;
                }
            }
        }
    }
};

// Đọc toàn bộ chuỗi thành cổng 0–65535; chỉ cập nhật đầu ra nếu hợp lệ.
bool parse_port(const std::string& text, std::uint16_t& port) {
    if (text.empty() || !std::all_of(text.begin(), text.end(),
        [](char c) { return c >= '0' && c <= '9'; })) return false;
    try {
        std::size_t parsed = 0;
        const auto value = std::stoul(text, &parsed);
        if (parsed != text.size() || value > 65535) return false;
        port = static_cast<std::uint16_t>(value);
        return true;
    } catch (...) { return false; }
}

// Cấu hình TCP keepalive 5/2/3 để phát hiện kết nối nhàn rỗi đã mất.
void configure_keepalive(int fd) {
    const int yes = 1, idle = 5, interval = 2, count = 3;
    (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof(yes));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
}

// Chạy router thử nghiệm trên một vòng poll với RX/TX và số lần accept có giới hạn.
// Quản lý xác thực, hạn và vòng đời cặp; không trực tiếp điều khiển phần cứng.
int run(const std::string& ip, std::uint16_t port, const server::CredentialMap& credentials) {
    net::UniqueFd listener(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener) { std::perror("socket"); return 1; }
    const int yes = 1;
    (void)::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &address.sin_addr) != 1) {
        std::cerr << "invalid IPv4 listen address\n"; return 2;
    }
    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(listener.get(), 64) != 0) {
        std::perror("bind/listen"); return 1;
    }
    socklen_t len = sizeof(address);
    if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &len) != 0) {
        std::perror("getsockname"); return 1;
    }
    std::cout << "M3-A3 ROUTING TEST SERVER: NO VEHICLE ACTUATION\n";
    std::cout << "LISTENING " << ip << ' ' << ntohs(address.sin_port) << std::endl;
    Server state(credentials);
    while (!stop_requested) {
        state.deadlines(Clock::now());
        state.cleanup();
        std::vector<pollfd> fds;
        fds.reserve(state.peers.size() + 1);
        fds.push_back({listener.get(), POLLIN, 0});
        for (const auto& peer : state.peers) {
            short events = 0;
            if (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated)
                events |= POLLIN;
            if (state.has_tx_work(peer)) events |= POLLOUT;
            fds.push_back({peer.socket.get(), events, 0});
        }
        const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 50);
        if (ready < 0) { if (errno == EINTR) continue; std::perror("poll"); return 1; }
        state.deadlines(Clock::now());
        if (ready <= 0) continue;
        for (std::size_t i = 0; i < state.peers.size(); ++i) {
            auto& peer = state.peers[i];
            if (peer.closed) continue;
            const short events = fds[i + 1].revents;
            if (events & (POLLERR | POLLNVAL)) { peer.closed = true; continue; }
            if (events & POLLOUT) state.flush(peer);
            if (!peer.closed && (events & (POLLIN | POLLHUP)) &&
                (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated))
                state.receive(peer);
        }
        if (fds[0].revents & POLLIN) {
            for (int i = 0; i < 16; ++i) {
                sockaddr_in client{};
                socklen_t size = sizeof(client);
                const int fd = ::accept4(listener.get(), reinterpret_cast<sockaddr*>(&client),
                                         &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (fd < 0) {
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) std::perror("accept4");
                    break;
                }
                if (state.peers.size() >= MAX_PEERS || state.next_generation == 0) {
                    (void)::close(fd); continue;
                }
                configure_keepalive(fd);
                state.peers.emplace_back(fd);
                auto& peer = state.peers.back();
                peer.generation = state.next_generation++;
                if (!auth::generate_nonce(peer.nonce) ||
                    !state.required(peer, protocol::AuthChallenge{peer.nonce})) peer.closed = true;
            }
        }
    }
    return 0;
}
} // namespace

// Đọc tùy chọn/cấu hình, đăng ký tín hiệu dừng và khởi chạy router TCP thử nghiệm.
int main(int argc, char** argv) {
    std::string ip = "127.0.0.1";
    std::uint16_t port = 9000;
    std::string credentials_path;
    for (int i = 1; i < argc; ++i) {
        const std::string option(argv[i]);
        if (i + 1 >= argc) {
            std::cerr << "Usage: vctl-server --listen IPv4 --port PORT --pairs-file PATH\n"
                      << "Defaults: --listen 127.0.0.1 --port 9000; --pairs-file required\n";
            return 2;
        }
        const std::string value(argv[++i]);
        if (option == "--pairs-file") credentials_path = value;
        else if (option == "--listen") ip = value;
        else if (option == "--port") {
            if (!parse_port(value, port)) { std::cerr << "invalid port\n"; return 2; }
        } else { std::cerr << "unknown option\n"; return 2; }
    }
    if (credentials_path.empty()) { std::cerr << "--pairs-file PATH is required\n"; return 2; }
    server::CredentialMap credentials;
    std::string error;
    if (!server::load_credentials(credentials_path, credentials, error)) {
        std::cerr << "credentials error: " << error << '\n'; return 2;
    }
    struct sigaction action{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    (void)::sigaction(SIGTERM, &action, nullptr);
    (void)::sigaction(SIGINT, &action, nullptr);
    return run(ip, port, credentials);
}
