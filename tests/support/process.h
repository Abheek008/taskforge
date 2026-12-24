#pragma once

#include <csignal>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <spawn.h>
#include <sys/wait.h>

extern char** environ;

namespace taskforge::testing {

// A child process, killed when this object is destroyed if it still runs.
class Process {
public:
    Process(const std::string& path, const std::map<std::string, std::string>& settings) {
        std::vector<std::string> variables;
        for (char** variable = environ; *variable != nullptr; ++variable) {
            const std::string text = *variable;
            if (!settings.contains(text.substr(0, text.find('=')))) {
                variables.push_back(text);
            }
        }
        for (const auto& [name, value] : settings) {
            variables.push_back(name + "=" + value);
        }
        std::vector<char*> environment;
        for (auto& variable : variables) {
            environment.push_back(variable.data());
        }
        environment.push_back(nullptr);
        std::string program = path;
        char* arguments[] = {program.data(), nullptr};
        const int error = posix_spawn(&pid_, path.c_str(), nullptr, nullptr, arguments, environment.data());
        if (error != 0) {
            throw std::system_error(error, std::generic_category(), "posix_spawn");
        }
    }

    ~Process() {
        if (pid_ > 0) {
            send(SIGKILL);
            wait();
        }
    }

    Process(Process&& other) noexcept : pid_(std::exchange(other.pid_, 0)) {}
    Process& operator=(Process&& other) noexcept {
        std::swap(pid_, other.pid_);
        return *this;
    }

    // Does nothing if the process has ended: kill(0, ...) would signal us too.
    void send(int signal) const {
        if (pid_ > 0) {
            kill(pid_, signal);
        }
    }

    // False once the process has ended.
    bool running() {
        int status = 0;
        if (pid_ > 0 && waitpid(pid_, &status, WNOHANG) == pid_) {
            pid_ = 0;
        }
        return pid_ > 0;
    }

    // Waits for the end. Returns the exit code, or minus the signal number.
    int wait() {
        if (pid_ <= 0) {
            return 0;
        }
        int status = 0;
        waitpid(pid_, &status, 0);
        pid_ = 0;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    }

private:
    pid_t pid_{0};
};

}  // namespace taskforge::testing
