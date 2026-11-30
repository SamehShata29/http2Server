#ifndef I_HTTP2_SERVER_HPP_
#define I_HTTP2_SERVER_HPP_

#include "Http2Request.hpp"
#include "Http2Response.hpp"

#include <cstddef>

/**
 * @file IHttp2Server.hpp
 * @brief Abstract C++ interface for an HTTP/2 server isolating upper layers (e.g. 5G SBI) from transport details.
 */

/**
 * @class IHttp2Server
 * @brief Pure virtual HTTP/2 server contract decoupling application handlers from @c NgHttp2Engine and @c TcpServer.
 */
class IHttp2Server {
public:
    /**
     * @brief Direct C-style callback invoked synchronously on the RX path when a client request finishes arriving.
     *
     * @param[in]     userContext Caller-provided opaque pointer registered with @ref start.
     * @param[in]     request     Decoded client HTTP/2 request (valid for the duration of the callback).
     * @param[in,out] response    Response builder populated by the handler for immediate transmission.
     */
    using RequestCallback = void (*)(void* userContext,
                                     const Http2Request& request,
                                     Http2Response& response) noexcept;

    virtual ~IHttp2Server() = default;

    /**
     * @brief Binds the listening socket and starts accepting HTTP/2 cleartext (@c h2c) connections.
     *
     * @param[in] callback    Mandatory request handler invoked for every completed HTTP/2 request.
     * @param[in] userContext Optional opaque pointer forwarded to @p callback.
     * @return @c true if listening and reactor started; @c false on invalid config or bind error.
     */
    [[nodiscard]] virtual bool start(RequestCallback callback,
                                     void* userContext = nullptr) noexcept = 0;

    /**
     * @brief Queries whether the HTTP/2 server is actively listening and processing connections.
     */
    [[nodiscard]] virtual bool isRunning() const noexcept = 0;

    /**
     * @brief Returns the number of currently active client TCP connections.
     */
    [[nodiscard]] virtual std::size_t activeConnections() const noexcept = 0;

    /**
     * @brief Returns the total number of currently open HTTP/2 streams across all active connections.
     */
    [[nodiscard]] virtual std::size_t activeStreams() const noexcept = 0;

    /**
     * @brief Cleanly stops accepting connections, closes active client sessions, and joins the I/O thread.
     * @return @c true if stopped cleanly; @c false otherwise.
     */
    virtual bool stop() noexcept = 0;
};

#endif // I_HTTP2_SERVER_HPP_
