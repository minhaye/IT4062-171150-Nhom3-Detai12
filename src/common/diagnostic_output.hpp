#pragma once

#include "vctl/transport.hpp"

#include <array>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace vctl {

class DiagnosticOutput {
    // Independent nonblocking description: do not change inherited stderr flags
    // or let a slow diagnostic reader block the safety/network owner thread.
    net::UniqueFd sink;

public:
    explicit DiagnosticOutput(bool enabled = true) noexcept {
        if (!enabled) return;
        sink.reset(::open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_APPEND));
        struct stat info{};
        // O_NONBLOCK does not bound regular-file writes. Live diagnostics are
        // optional and only enabled for a pipe/terminal, never a disk/device log.
        if (sink && (::fstat(sink.get(), &info) != 0 ||
            (!S_ISFIFO(info.st_mode) && ::isatty(sink.get()) != 1))) sink.reset();
    }
    void line(const char* message) const noexcept { line("%s", message); }

    template<class Arg, class... Args>
    void line(const char* format, Arg arg, Args... args) const noexcept {
        if (!sink) return;
        std::array<char, 512> buffer{};
        const int length = std::snprintf(buffer.data(), buffer.size(), format, arg, args...);
        if (length > 0 && static_cast<std::size_t>(length) < buffer.size()) {
            const auto written = ::write(sink.get(), buffer.data(), static_cast<std::size_t>(length));
            (void)written; // best effort: no wait/retry/diagnostic FIFO on saturation
        }
    }
    template<class... Args>
    static void report(const DiagnosticOutput* output, const char* format, Args... args) noexcept {
        if (output) output->line(format, args...);
    }
};

} // namespace vctl
