#ifndef HTTP2_SERVER_CONFIG_HPP_
#define HTTP2_SERVER_CONFIG_HPP_

#include "tcpConnection/TcpServerConfig.hpp"

#include <cstddef>

/**
 * @file Http2ServerConfig.hpp
 * @brief Configuration parameters for the Ultra-Low-Latency Http2Server.
 */

/**
 * @struct Http2ServerConfig
 * @brief Aggregates TCP listener tuning parameters and per-stream pre-allocation capacities.
 */
struct Http2ServerConfig {
    /**
     * @brief Underlying TCP listener, concurrency limits, and ULL socket tuning settings.
     */
    TcpServerConfig tcpConfig {};

    /**
     * @brief Initial pre-reserved header arena bytes per stream slot in @c StreamManager.
     */
    std::size_t streamHeaderReserveBytes {1024};

    /**
     * @brief Initial pre-reserved request body bytes per stream slot in @c StreamManager.
     */
    std::size_t streamBodyReserveBytes {4096};

    /**
     * @brief Validates that the underlying TCP server configuration is valid.
     * @return @c true if valid; @c false otherwise.
     */
    [[nodiscard]] bool isValid() const noexcept {
        return tcpConfig.isValid();
    }
};

#endif // HTTP2_SERVER_CONFIG_HPP_
