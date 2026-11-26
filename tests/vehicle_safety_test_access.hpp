#pragma once
#include "vehicle/agent_application.hpp"

namespace vctl::vehicle {
// Narrow private seam: no production epoch setter/getter or injection flag.
struct VehicleSafetyTestAccess {
    static void exhaust_next(VehicleSafety& core) noexcept { core.epoch_ = UINT64_MAX; }
    static std::uint64_t epoch(const VehicleSafety& core) noexcept { return core.epoch_; }
    static std::size_t records(const VehicleSafety& core) noexcept {
        return core.pending_backend_.has_value() + core.latest_backend_.has_value();
    }
};
struct AgentApplicationTestAccess {
    static void exhaust_fence(AgentApplication& app) noexcept { app.fence_ = UINT64_MAX; }
    static std::uint64_t fence(const AgentApplication& app) noexcept { return app.fence_; }
};
}
