/**
 * @file main.cpp
 * @brief Example HTTP/2 cleartext (h2c) server built on the Ultra-Low-Latency Http2Server stack.
 *
 * Usage:
 *   ./http2_server [bind_address] [port]
 *
 * Defaults:
 *   bind_address = 0.0.0.0
 *   port         = 8080
 */

#include "Http2Server.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_shutdownRequested {false};

void signalHandler(int /*signum*/) noexcept {
    g_shutdownRequested.store(true, std::memory_order_release);
}

struct ServerStats {
    std::atomic<std::uint64_t> requestsHandled {0};
};

/**
 * @brief Synchronous request handler executed directly on the epoll RX path.
 */
void onHttp2Request(void* userContext,
                    const Http2Request& request,
                    Http2Response& response) noexcept {
    auto* stats = static_cast<ServerStats*>(userContext);
    stats->requestsHandled.fetch_add(1, std::memory_order_relaxed);

    (void)response.addHeader("server", "ull-http2-server/1.0");

    if (request.method() == "GET" && request.path() == "/health") {
        response.statusCode = 200;
        (void)response.addHeader("content-type", "application/json");
        response.setBodyStatic(R"({"status":"healthy"})");
        return;
    }

    if (request.method() == "POST") {
        response.statusCode = 200;
        const std::string_view reqContentType = request.findHeader("content-type");
        (void)response.addHeader(
            "content-type",
            reqContentType.empty() ? "application/octet-stream" : reqContentType);

        if (request.bodySize() > 0) {
            (void)response.setBody(request.bodyData(), request.bodySize());
        } else {
            response.setBodyStatic(R"({"received":true})");
        }
        return;
    }

    response.statusCode = 200;
    (void)response.addHeader("content-type", "application/json");

    try {
        std::string payload = R"({"method":")";
        payload.append(request.method());
        payload.append(R"(","path":")");
        payload.append(request.path());
        payload.append(R"("})");
        (void)response.setBody(payload);
    } catch (...) {
        response.statusCode = 500;
    }
}

} // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, &signalHandler);
    std::signal(SIGTERM, &signalHandler);

    Http2ServerConfig config {};
    config.tcpConfig.bindAddress = (argc > 1) ? argv[1] : "0.0.0.0";
    config.tcpConfig.port = (argc > 2) ? static_cast<std::uint16_t>(std::atoi(argv[2])) : 8080;
    config.tcpConfig.spinPollRx = false;
    config.tcpConfig.enableQuickAck = true;

    ServerStats stats {};
    Http2Server server(config);

    if (!server.start(&onHttp2Request, &stats)) {
        std::cerr << "Failed to start HTTP/2 (h2c) server on "
                  << config.tcpConfig.bindAddress << ":" << config.tcpConfig.port << "\n";
        return EXIT_FAILURE;
    }

    std::cout << "HTTP/2 (h2c) server listening on h2c://"
              << config.tcpConfig.bindAddress << ":" << server.localPort()
              << " (press Ctrl+C to stop)...\n";

    while (!g_shutdownRequested.load(std::memory_order_acquire) && server.isRunning()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    (void)server.stop();
    std::cout << "\nServer stopped cleanly. Total requests served: "
              << stats.requestsHandled.load(std::memory_order_relaxed) << "\n";
    return EXIT_SUCCESS;
}
