#pragma once

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace taskforge::testing {

// Passes connections through to PostgreSQL. Once armed, it lets the next
// statement containing some text reach the server, waits for the answer, and
// then drops the connection without passing the answer on. The statement was
// carried out, but the client cannot know. It can also freeze all traffic for a while.
class CuttingProxy {
public:
    CuttingProxy(std::string host, std::string port) : host_(std::move(host)), port_(std::move(port)) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof address;
        if (listener_ < 0 || ::bind(listener_, reinterpret_cast<sockaddr*>(&address), size) != 0 ||
            ::listen(listener_, 16) != 0 ||
            ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
            throw std::system_error(errno, std::generic_category(), "proxy");
        }
        listening_port_ = ntohs(address.sin_port);
        acceptor_ = std::thread([this] { accept_connections(); });
    }

    ~CuttingProxy() {
        stopping_ = true;
        acceptor_.join();
        for (auto& thread : connections_) {
            thread.join();
        }
        ::close(listener_);
    }

    int port() const { return listening_port_; }
    void arm(std::string text) {
        cut_after_ = std::move(text);
        armed_ = true;  // publishes cut_after_ to the forwarding threads
    }
    bool has_cut() const { return cut_; }

    // While frozen, connections stay open but nothing passes, like a network
    // that silently drops every packet.
    void freeze(bool frozen) { frozen_ = frozen; }

private:
    void accept_connections() {
        while (!stopping_) {
            pollfd waiting{listener_, POLLIN, 0};
            if (::poll(&waiting, 1, 20) == 1) {
                const int client = ::accept(listener_, nullptr, nullptr);
                connections_.emplace_back([this, client] { forward(client); });
            }
        }
    }

    int connect_to_server() const {
        addrinfo hints{};
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* found = nullptr;
        if (::getaddrinfo(host_.c_str(), port_.c_str(), &hints, &found) != 0) {
            return -1;
        }
        const int server = ::socket(found->ai_family, found->ai_socktype, 0);
        const bool connected = ::connect(server, found->ai_addr, found->ai_addrlen) == 0;
        ::freeaddrinfo(found);
        return connected ? server : -1;
    }

    static bool send_all(int socket, std::string_view data) {
        while (!data.empty()) {
            const auto sent = ::send(socket, data.data(), data.size(), 0);
            if (sent <= 0) {
                return false;
            }
            data.remove_prefix(static_cast<std::size_t>(sent));
        }
        return true;
    }

    void forward(int client) {
        const int server = connect_to_server();
        std::array<char, 65536> buffer{};
        bool cutting = false;
        while (!stopping_ && server >= 0) {
            if (frozen_) {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
                continue;
            }
            std::array<pollfd, 2> sockets{{{client, POLLIN, 0}, {server, POLLIN, 0}}};
            if (::poll(sockets.data(), sockets.size(), 20) <= 0) {
                continue;
            }
            const bool from_client = sockets[0].revents != 0;
            const auto size = ::recv(from_client ? client : server, buffer.data(), buffer.size(), 0);
            if (size <= 0) {
                break;
            }
            const std::string_view data(buffer.data(), static_cast<std::size_t>(size));
            if (from_client && armed_ && data.find(cut_after_) != std::string_view::npos &&
                armed_.exchange(false)) {
                cutting = true;
            }
            if (cutting && !from_client) {
                cut_ = true;  // the server has answered, so the statement is done
                break;
            }
            if (!send_all(from_client ? server : client, data)) {
                break;
            }
        }
        ::close(client);
        if (server >= 0) {
            ::close(server);
        }
    }

    const std::string host_;
    const std::string port_;
    int listener_{-1};
    int listening_port_{};
    std::atomic<bool> stopping_{false};
    std::string cut_after_;  // set before armed_, and not changed after
    std::atomic<bool> armed_{false};
    std::atomic<bool> cut_{false};
    std::atomic<bool> frozen_{false};
    std::thread acceptor_;
    std::vector<std::thread> connections_;  // used by the acceptor, then by the destructor
};

}  // namespace taskforge::testing
