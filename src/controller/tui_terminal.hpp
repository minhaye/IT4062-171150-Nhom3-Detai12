#pragma once

// tui_terminal.hpp — the only terminal I/O of the Controller TUI (--tui): raw input, alternate screen,
// nonblocking frame writes, and redirection of cout/cerr into the on-screen event list.
//
// The terminal is restored on every normal exit path and on SIGINT/SIGTERM (the Controller loop ends and the
// session destructor runs). SIGTSTP and SIGQUIT are ignored while active so a suspend/core-dump keystroke cannot
// leave the shell in raw mode. A SIGKILL or crash cannot be undone by this process: run `reset` or `stty sane`.

#include "tui_view.hpp"

#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace vctl::controller::tui {

class TerminalGuard {
public:
    TerminalGuard() = default;
    TerminalGuard(const TerminalGuard&) = delete;
    TerminalGuard& operator=(const TerminalGuard&) = delete;
    ~TerminalGuard() { leave(); }

    bool enter() noexcept {
        if (active_) return true;
        if (::tcgetattr(STDIN_FILENO, &saved_) != 0) return false;
        termios raw = saved_;
        raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | IEXTEN);   // ISIG stays: Ctrl+C still ends the session
        raw.c_iflag &= ~static_cast<tcflag_t>(IXON | ICRNL | INLCR | IGNCR);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;
        out_flags_ = ::fcntl(STDOUT_FILENO, F_GETFL, 0);
        if (out_flags_ >= 0) (void)::fcntl(STDOUT_FILENO, F_SETFL, out_flags_ | O_NONBLOCK);
        active_ = true;
        write_blocking("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H");   // alternate screen, hidden cursor
        return true;
    }

    void leave() noexcept {
        if (!active_) return;
        active_ = false;
        if (out_flags_ >= 0) (void)::fcntl(STDOUT_FILENO, F_SETFL, out_flags_);   // blocking again for the restore
        write_blocking("\x1b[0m\x1b[?25h\x1b[?1049l");
        (void)::tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
    }

    // One nonblocking attempt; resume partial frames without interleaving.
    // A stalled terminal cannot block the safety loop.
    bool write_frame(const std::string& frame) {
        if (!active_) return false;
        return output_.update(frame, [](const char* data, std::size_t size) {
            return ::write(STDOUT_FILENO, data, size);
        });
    }

    struct Dimensions { std::size_t columns, rows; };
    Dimensions dimensions() const noexcept {
        winsize size{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0)
            return {size.ws_col ? std::size_t(size.ws_col) : 80,
                    size.ws_row ? std::size_t(size.ws_row) : 24};
        return {80, 24};
    }
    bool active() const noexcept { return active_; }

private:
    static void write_blocking(const char* text) noexcept {
        std::size_t left = std::char_traits<char>::length(text);
        while (left > 0) {
            const auto written = ::write(STDOUT_FILENO, text, left);
            if (written <= 0) return;
            text += written;
            left -= static_cast<std::size_t>(written);
        }
    }

    FrameOutput output_;
    termios saved_{};
    int out_flags_ = -1;
    bool active_ = false;
};

// Owns the terminal and the cout/cerr redirection for one Controller run.
class Session {
public:
    Session() {
        ok_ = guard_.enter();
        if (!ok_) return;
        old_cout_ = std::cout.rdbuf(&log_);
        old_cerr_ = std::cerr.rdbuf(&log_);
        old_tstp_ = std::signal(SIGTSTP, SIG_IGN);
        old_quit_ = std::signal(SIGQUIT, SIG_IGN);
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { close(); }

    bool ok() const noexcept { return ok_; }
    TerminalGuard& terminal() noexcept { return guard_; }
    EventLog& log() noexcept { return log_; }

    // Restores streams and terminal, then leaves the recorded events on the normal screen for the operator.
    void close() noexcept {
        if (!ok_ || closed_) return;
        closed_ = true;
        std::cout.flush();
        std::cout.rdbuf(old_cout_);
        std::cerr.rdbuf(old_cerr_);
        std::signal(SIGTSTP, old_tstp_);
        std::signal(SIGQUIT, old_quit_);
        guard_.leave();
        for (const auto& line : log_.events()) std::cout << line << "\n";
        std::cout.flush();
    }

private:
    TerminalGuard guard_;
    EventLog log_;
    std::streambuf* old_cout_ = nullptr;
    std::streambuf* old_cerr_ = nullptr;
    void (*old_tstp_)(int) = SIG_DFL;
    void (*old_quit_)(int) = SIG_DFL;
    bool ok_ = false, closed_ = false;
};

} // namespace vctl::controller::tui
