#ifndef HTTP2_SERVER_HPP_
#define HTTP2_SERVER_HPP_

#include "Http2Request.hpp"
#include "Http2Response.hpp"
#include "Http2ServerConfig.hpp"
#include "IHttp2Server.hpp"
#include "StreamManager.hpp"
#include "nghttp2/nghttp2Engine.hpp"
#include "tcpConnection/tcpServer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

/**
 * @file Http2Server.hpp
 * @brief Lock-free, queue-free Ultra-Low-Latency (ULL) HTTP/2 cleartext (h2c) server.
 */

/**
 * @class Http2Server
 * @brief Direct HTTP/2 server orchestrating multi-client @c epoll I/O, @c NgHttp2Engine framing,
 *        and O(1) @c StreamManager request dispatch with zero locks or internal queues.
 */
class Http2Server final : public IHttp2Server {
public:
    /**
     * @brief Callback type invoked synchronously when a client HTTP/2 request completes.
     */
    using RequestCallback = IHttp2Server::RequestCallback;

    /**
     * @brief Constructs an unstarted Http2Server with the given configuration.
     * @param[in] config Listener endpoint, concurrency limits, ULL socket tuning, and buffer capacities.
     */
    explicit Http2Server(Http2ServerConfig config) noexcept;

    /**
     * @brief Destructor. Cleanly stops the transport and releases all session resources.
     */
    ~Http2Server() noexcept override;

    Http2Server(const Http2Server&) = delete;
    Http2Server& operator=(const Http2Server&) = delete;
    Http2Server(Http2Server&&) = delete;
    Http2Server& operator=(Http2Server&&) = delete;

    /**
     * @brief Allocates session slot table, starts @c TcpServer, and begins serving @c h2c traffic.
     *
     * @param[in] callback    Synchronous request handler invoked on the reactor thread.
     * @param[in] userContext Optional caller context forwarded to @p callback.
     * @return @c true if started and listening; @c false on failure.
     */
    [[nodiscard]] bool start(RequestCallback callback,
                             void* userContext = nullptr) noexcept override;

    /**
     * @brief Queries whether the underlying @c TcpServer reactor is active.
     */
    [[nodiscard]] bool isRunning() const noexcept override;

    /**
     * @brief Returns the local TCP port bound by the server (especially useful with ephemeral port 0).
     */
    [[nodiscard]] std::uint16_t localPort() const noexcept;

    /**
     * @brief Returns the number of currently connected HTTP/2 client sessions.
     */
    [[nodiscard]] std::size_t activeConnections() const noexcept override;

    /**
     * @brief Returns the aggregate count of open HTTP/2 streams across all connected clients.
     */
    [[nodiscard]] std::size_t activeStreams() const noexcept override {
        return m_totalActiveStreams.load(std::memory_order_acquire);
    }

    /**
     * @brief Cleanly shuts down all client connections, joins the reactor thread, and resets sessions.
     * @return @c true if stopped cleanly; @c false otherwise.
     */
    bool stop() noexcept override;

private:
    struct ClientSession {
        Http2Server* owner {nullptr};
        TcpServer::ConnectionId connectionId {TcpServer::kInvalidConnectionId};
        bool streamManagerReady {false};
        bool active {false};
        std::size_t reportedStreams {0};
        StreamManager streamManager {};
        NgHttp2Engine engine {};
    };

    [[nodiscard]] ClientSession* findActiveSession(TcpServer::ConnectionId connectionId) noexcept;
    [[nodiscard]] bool flushOutbound(ClientSession& session) noexcept;
    void syncSessionStreamCount(ClientSession& session) noexcept;

    void handleConnect(TcpServer::ConnectionId connectionId) noexcept;
    void handleRxData(TcpServer::ConnectionId connectionId,
                      const std::byte* data,
                      std::size_t size) noexcept;
    void handleDisconnect(TcpServer::ConnectionId connectionId) noexcept;
    void handleRequestComplete(ClientSession& session,
                               const Http2Request& request,
                               Http2Response& response) noexcept;

    static void onTcpConnected(void* userContext,
                               TcpServer::ConnectionId connectionId) noexcept;
    static void onTcpDataReceived(void* userContext,
                                  TcpServer::ConnectionId connectionId,
                                  const std::byte* data,
                                  std::size_t size) noexcept;
    static void onTcpDisconnected(void* userContext,
                                  TcpServer::ConnectionId connectionId) noexcept;
    static void onSessionRequestComplete(void* userContext,
                                         const Http2Request& request,
                                         Http2Response& response) noexcept;

private:
    Http2ServerConfig m_config {};
    RequestCallback m_requestCallback {nullptr};
    void* m_userContext {nullptr};

    std::vector<std::unique_ptr<ClientSession>> m_sessions {};
    std::atomic<std::size_t> m_totalActiveStreams {0};
    std::unique_ptr<TcpServer> m_transport {}; ///< Created last in start(), closed first in stop().
};

#endif // HTTP2_SERVER_HPP_
