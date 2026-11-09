#include "server/control/application_guard.hpp"

#include <cassert>
#include <iostream>

int main() {
    using namespace vctl::server;
    using namespace vctl::protocol;
    const auto check = [](EndpointRole role, const Message& message,
                          WaitingAction action, std::uint8_t code) {
        const auto decision = check_waiting_message(role, message);
        assert(decision.action == action && decision.error_code == code);
    };
    constexpr auto C = EndpointRole::Controller;
    constexpr auto V = EndpointRole::Vehicle;
    constexpr auto E = WaitingAction::Reject;
    constexpr auto D = WaitingAction::Drop;
    constexpr auto X = WaitingAction::RejectAndClose;

    check(C, ControlState{1, 10, -10}, E, 3);
    check(C, ControlState{1, 101, 0}, E, 4);
    check(C, ControlState{1, 0, -101}, E, 4);
    check(C, ControlState{0, 0, 0}, E, 5);
    check(C, Stop{1, 1}, E, 3);
    check(C, Stop{2, 3}, E, 3);
    check(C, Stop{0, 1}, E, 5);
    check(C, Stop{0, 2}, E, 2);
    check(C, Stop{1, 0}, E, 2);
    check(C, Unstop{1}, E, 3);
    check(C, Unstop{0}, E, 5);
    check(C, Telemetry{}, E, 2);
    check(C, AuthResponse{}, E, 2);
    check(V, ControlState{}, E, 2);
    check(V, ControlReceived{1}, X, 5);
    check(V, UnstopResult{1, 0}, X, 5);
    check(V, Telemetry{1, 0, 0, 0}, D, 0);
    check(V, Telemetry{0, 0, 0, 0}, E, 5);
    check(V, Telemetry{1, 0, -101, 0}, E, 4);
    check(V, VehicleStatus{0, 4}, D, 0);
    check(V, VehicleStatus{2, 0}, E, 7);
    check(V, VehicleStatus{0, 7}, E, 7);
    check(V, PeerStatus{}, E, 2);
    std::cout << "PASS M3-A1 guard: role, range, offline, desync and safe drops\n";
}
