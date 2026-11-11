#pragma once

// Test-only boundary setup, shared by unit tests and the instrumented CLI test.
// No production flag, environment hook or public sequence setter is provided.
#include <cassert>
#include "src/controller/state_machine.hpp"

#ifdef NDEBUG
#error Controller sequence boundary fixtures require assertions
#endif

namespace vctl::controller {
struct ControllerSequenceTestAccess {
    static void advance_to(ControllerStateMachine& state, std::uint32_t last) {
        assert(state.connection_state() == ConnectionState::Authenticated);
        assert(!state.sequence_exhausted());
        assert(last >= state.command_seq_); // Model only skipped prior values.
        state.command_seq_ = last;
    }
};
} // namespace vctl::controller
