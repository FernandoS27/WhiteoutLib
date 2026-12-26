// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// SimpleHttpHandler against a server in this process that is slow, stalls or
// hangs up.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "whiteout/utils/simple_http_handler.h"

using namespace std::chrono_literals;
using whiteout::interfaces::HttpResponse;
using whiteout::utils::SimpleHttpHandler;
using Clock = std::chrono::steady_clock;

namespace {

#ifdef _WIN32
using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;
void closeSocket(Socket s) {
    closesocket(s);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void closeSocket(Socket s) {
    close(s);
}
#endif

enum class Behaviour {
    SendSlowly, // the whole body, in pieces with a pause after each
    StopMidway, // half the body, then nothing, the connection stays open
    NeverReply, // reads the request, sends nothing
    HangUp,     // half the body, then closes the connection
};

constexpr int kPieces = 12;
constexpr std::size_t kPieceSize = 100;
constexpr auto kPause = 250ms; // 12 of them: 3 s, three times the stall time below
constexpr auto kStallTime = 1s;

class Server {
public:
    explicit Server(Behaviour behaviour) : m_behaviour(behaviour) {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#else
        // libcurl takes a proxy from the environment, also for this address:
        // https://curl.se/libcurl/c/libcurl-env.html
        setenv("no_proxy", "127.0.0.1", 1);
#endif
        m_listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(address);
        if (m_listener != kNoSocket &&
            bind(m_listener, reinterpret_cast<sockaddr*>(&address), size) == 0 &&
            listen(m_listener, 4) == 0 &&
            getsockname(m_listener, reinterpret_cast<sockaddr*>(&address), &size) == 0) {
            m_port = ntohs(address.sin_port);
            m_thread = std::thread([this] { run(); });
        }
    }

    ~Server() {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        if (m_listener != kNoSocket)
            closeSocket(m_listener);
#ifdef _WIN32
        WSACleanup();
#endif
    }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool listening() const {
        return m_port != 0;
    }
    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(m_port) + "/file";
    }

private:
    // True once `s` can be read or accepted from, false when the server stops.
    bool waitReadable(Socket s) const {
        while (!m_stop) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval timeout{0, 50000};
            if (select(static_cast<int>(s) + 1, &set, nullptr, nullptr, &timeout) > 0)
                return true;
        }
        return false;
    }

    void pause(std::chrono::milliseconds time) const {
        for (const auto end = Clock::now() + time; !m_stop && Clock::now() < end;)
            std::this_thread::sleep_for(10ms);
    }

    static void sendAll(Socket s, const std::string& data) {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        std::size_t sent = 0;
        while (sent < data.size()) {
            const auto n = send(s, data.data() + sent, static_cast<int>(data.size() - sent), flags);
            if (n <= 0)
                return;
            sent += static_cast<std::size_t>(n);
        }
    }

    void run() {
        while (waitReadable(m_listener)) {
            const Socket client = accept(m_listener, nullptr, nullptr);
            if (client == kNoSocket)
                continue;
#ifdef SO_NOSIGPIPE
            const int on = 1;
            setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            serve(client);
            closeSocket(client);
        }
    }

    void serve(Socket client) const {
        std::string request;
        while (request.find("\r\n\r\n") == std::string::npos) {
            char buffer[1024];
            if (!waitReadable(client))
                return;
            const auto n = recv(client, buffer, sizeof(buffer), 0);
            if (n <= 0)
                return;
            request.append(buffer, static_cast<std::size_t>(n));
        }

        if (m_behaviour != Behaviour::NeverReply) {
            sendAll(client, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                                std::to_string(kPieces * kPieceSize) + "\r\n\r\n");
            const int pieces = m_behaviour == Behaviour::SendSlowly ? kPieces : kPieces / 2;
            for (int i = 0; i < pieces && !m_stop; ++i) {
                sendAll(client, std::string(kPieceSize, 'x'));
                if (m_behaviour == Behaviour::SendSlowly)
                    pause(kPause);
            }
        }
        if (m_behaviour == Behaviour::StopMidway || m_behaviour == Behaviour::NeverReply)
            pause(1h);
    }

    const Behaviour m_behaviour;
    Socket m_listener = kNoSocket;
    int m_port = 0;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

struct Result {
    HttpResponse response;
    Clock::duration time{};
};

Result get(Behaviour behaviour) {
    const Server server(behaviour);
    REQUIRE(server.listening());

    SimpleHttpHandler http(1, kStallTime);
    if (http.capabilities() == whiteout::interfaces::HttpCapability::None)
        SKIP("no HTTP backend in this build");

    const auto done = std::make_shared<std::promise<HttpResponse>>();
    auto response = done->get_future();
    const auto start = Clock::now();
    http.getAsync(server.url(), [done](HttpResponse r) { done->set_value(std::move(r)); });
    REQUIRE(response.wait_for(40s) == std::future_status::ready);
    Result result;
    result.time = Clock::now() - start;
    result.response = response.get();
    return result;
}

void checkFailed(const HttpResponse& response) {
    CHECK_FALSE(response.error.empty());
    CHECK(response.statusCode == 0);
    CHECK(response.body.empty());
}

} // namespace

TEST_CASE("SimpleHttpHandler finishes a slow download that takes longer than the stall time",
          "[http]") {
    const Result result = get(Behaviour::SendSlowly);
    CHECK(result.response.error == "");
    CHECK(result.response.statusCode == 200);
    CHECK(result.response.body.size() == kPieces * kPieceSize);
    CHECK(result.time > 2 * kStallTime);
}

TEST_CASE("SimpleHttpHandler gives up on a download that stops midway", "[http]") {
    const Result result = get(Behaviour::StopMidway);
    checkFailed(result.response);
    CHECK(result.time < 30s);
}

TEST_CASE("SimpleHttpHandler gives up on a server that never replies", "[http]") {
    const Result result = get(Behaviour::NeverReply);
    checkFailed(result.response);
    CHECK(result.time < 30s);
}

TEST_CASE("SimpleHttpHandler reports a connection that closes midway", "[http]") {
    checkFailed(get(Behaviour::HangUp).response);
}
