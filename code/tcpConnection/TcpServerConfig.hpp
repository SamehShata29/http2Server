#ifndef TCP_SERVER_CONFIG_HPP_
#define TCP_SERVER_CONFIG_HPP_

#include <cstddef>
#include <cstdint>
#include <string>

/**
 * @file TcpServerConfig.hpp
 * @brief Configuration parameters for the Ultra-Low-Latency TcpServer.
 */

/**
 * @struct TcpServerConfig
 * @brief Encapsulates listening endpoint settings, concurrency limits, and ULL socket tuning options.
 *
 * @note All ULL tuning parameters (busy polling, quick ACK, and buffer sizing)
 * are best-effort optimizations. They may fail or be ignored by the OS/kernel without causing
 * connection acceptance to fail (e.g. if the process lacks @c CAP_NET_ADMIN privileges).
 */
struct TcpServerConfig {
    /**
     * @brief Maximum supported connection slot table size (fits within 16-bit slot index).
     */
    static constexpr std::size_t kMaxSupportedConnections = 65534;

    /**
     * @brief Local IPv4/IPv6 address or hostname to bind to (e.g. "0.0.0.0", "127.0.0.1", "::").
     */
    std::string bindAddress {"0.0.0.0"};

    /**
     * @brief Local TCP port number to listen on.
     */
    std::uint16_t port {0};

    /**
     * @brief Allows binding to port 0 so the OS assigns an ephemeral port (useful for testing).
     */
    bool allowEphemeralPort {false};

    /**
     * @brief Kernel @c listen() pending connection backlog size.
     */
    int backlog {128};

    /**
     * @brief Maximum number of simultaneous client TCP connections managed in O(1) slots.
     */
    std::size_t maxConnections {64};

    /**
     * @brief Socket busy-poll time in microseconds (@c SO_BUSY_POLL).
     * @details Allows kernel network stack to poll the device queue directly before context switching.
     *          Set to 0 to disable busy polling.
     */
    int busyPollMicroseconds {50};

    /**
     * @brief Per-connection socket receive buffer size in bytes (@c SO_RCVBUF).
     * @details Default is 1 MiB (1 << 20) to absorb micro-bursts and minimize packet drops.
     */
    int recvBufferBytes {1 << 20};

    /**
     * @brief Per-connection socket send buffer size in bytes (@c SO_SNDBUF).
     * @details Default is 1 MiB (1 << 20) to prevent send starvation under high throughput.
     */
    int sendBufferBytes {1 << 20};

    /**
     * @brief Enables aggressive 100% CPU non-blocking @c epoll_wait spin-polling on the I/O thread.
     * @details When @c true, polls @c epoll_wait with timeout @c 0 and CPU pause instructions.
     *          When @c false, blocks cleanly in @c epoll_wait until network activity or shutdown wakeup.
     */
    bool spinPollRx {false};

    /**
     * @brief Re-arms @c TCP_QUICKACK after each client socket read.
     * @details Forces immediate TCP ACKs, preventing peer send delay caused by TCP delayed ACKs.
     */
    bool enableQuickAck {true};

    /**
     * @brief Validates that essential listening configuration parameters are set.
     * @return @c true if valid; @c false otherwise.
     */
    [[nodiscard]] bool isValid() const noexcept {
        if (bindAddress.empty() || backlog <= 0 ||
            maxConnections == 0 || maxConnections > kMaxSupportedConnections) {
            return false;
        }
        return (port != 0) || allowEphemeralPort;
    }
};

#endif // TCP_SERVER_CONFIG_HPP_
