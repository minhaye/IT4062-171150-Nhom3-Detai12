// Boundary-only CLI test binary, NOT the production executable. Compile with
// the same common sources as main.cpp. Only post-auth sequence setup differs;
// authentication, stdin/poll, allocation, codec/TX and socket teardown are real.
#include "controller_sequence_fixture.hpp"
#include "src/controller/tx_scheduler.hpp"

namespace vctl::controller {
class SequenceBoundaryStateMachine : public ControllerStateMachine {
public:
    using ControllerStateMachine::ControllerStateMachine;
    void on_authenticated(std::chrono::steady_clock::time_point now) {
        const bool fresh = connection_state() == ConnectionState::Authenticating;
        ControllerStateMachine::on_authenticated(now);
        if (fresh) ControllerSequenceTestAccess::advance_to(
            *this, std::numeric_limits<std::uint32_t>::max() - 1);
    }
};
} // namespace vctl::controller

// Substitute only main.cpp's private state object. Headers are already loaded;
// the scheduler still uses the actual production base class, not a test double.
#define ControllerStateMachine SequenceBoundaryStateMachine
#include "src/controller/main.cpp"
#undef ControllerStateMachine
