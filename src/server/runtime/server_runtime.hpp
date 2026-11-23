#pragma once

#include "server/auth/credentials.hpp"
#include <csignal>
#include <cstdint>
#include <string>

namespace vctl::server_runtime {
// Private runtime entrypoint and shutdown signal, shared with the CLI and F04.
extern volatile std::sig_atomic_t stop_requested;
void on_signal(int);
int run(const std::string& ip, std::uint16_t port,
        const vctl::server::CredentialMap& credentials);
} // namespace vctl::server_runtime
