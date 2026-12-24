#pragma once

#include <csignal>
#include <system_error>

namespace taskforge {

// Blocks SIGINT and SIGTERM so that wait() can receive them on this thread.
// Create it before any other thread, because new threads inherit the block.
class StopSignals {
public:
    StopSignals() {
        sigemptyset(&signals_);
        sigaddset(&signals_, SIGINT);
        sigaddset(&signals_, SIGTERM);
        set_blocked(SIG_BLOCK);
    }

    // Returns on the first signal. A second one then ends the process at once.
    void wait() {
        int received = 0;
        const int error = sigwait(&signals_, &received);
        set_blocked(SIG_UNBLOCK);
        if (error != 0) {
            throw std::system_error(error, std::generic_category(), "sigwait");
        }
    }

private:
    void set_blocked(int how) {
        if (const int error = pthread_sigmask(how, &signals_, nullptr); error != 0) {
            throw std::system_error(error, std::generic_category(), "pthread_sigmask");
        }
    }

    sigset_t signals_{};
};

}  // namespace taskforge
