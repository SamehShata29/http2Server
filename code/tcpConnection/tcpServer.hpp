#ifndef TCP_SERVER_HPP_
#define TCP_SERVER_HPP_

#include "TcpServerConfig.hpp"
#include "UniqueFd.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <pthread.h>
#include <sys/uio.h>
#include <vector>

/**
 * @file tcpServer.hpp
 * @brief High-performance, Ultra-Low-Latency (ULL) single-thread epoll TCP server.
 */

/**
 * @class TcpServer
 * @brief Lock-free, single-thread @c epoll TCP server managing multiple concurrent clients in O(1).
 *
 * @par Threading Model (Single I/O Reactor Rule):
 * - **Reactor Thread:** Exactly one internal background @c epoll thread accepts incoming connections,
 *   reads incoming bytes, flushes any partial non-blocking writes, and invokes @ref TcpServerCallbacks.
 * - **Lock-Free Data Path:** All invocations of @ref send, @ref sendv, and @ref closeConnection for active
 *   clients are designed to execute directly on the reactor thread (inside callbacks) with zero mutexes.
 * - **Lifecycle Control:** Construction, @ref close, and destruction (@c ~TcpServer) are controlled by the
 *   owner thread; calling @ref close from inside a reactor callback is also safe (avoids self-join).
 *
 * @par Design Features:
 * - Generation-tagged 32-bit @c ConnectionId mapping directly to pre-allocated connection slots in O(1)
 *   via `connectionId & 0xFFFF` while preventing ABA/stale-handle collisions across reconnects.
 * - Direct C-style function pointer callbacks to eliminate @c std::function heap and virtual overhead.
 * - Zero-copy fast-path @c send / @c sendmsg directly to kernel buffers, with automatic non-blocking
 *   @c EPOLLOUT overflow buffering so a slow peer never stalls other clients on the reactor thread.
 * - @c eventfd shutdown signaling to wake blocking @c epoll_wait immediately during @ref close.
 */
class TcpServer final {
public:
    /**
     * @brief Generation-tagged positive identifier uniquely referencing an active client connection.
     */
    using ConnectionId = std::int32_t;

    /**
     * @brief Sentinel representing an invalid/unassigned connection identifier.
     */
    static constexpr ConnectionId kInvalidConnectionId = -1;

    /**
     * @brief Callback invoked on the reactor thread when a new client connection is accepted.
     */
    using ConnectCallback = void (*)(void* userContext, ConnectionId connectionId) noexcept;

    /**
     * @brief Callback invoked on the reactor thread when bytes are read from a client connection.
     */
    using ReceiveCallback = void (*)(void* userContext,
                                     ConnectionId connectionId,
                                     const std::byte* data,
                                     std::size_t size) noexcept;

    /**
     * @brief Callback invoked on the reactor thread when a client connection closes or resets.
     */
    using DisconnectCallback = void (*)(void* userContext, ConnectionId connectionId) noexcept;

    /**
     * @struct Callbacks
     * @brief Bundle of C-style event callbacks notified by the @c epoll reactor thread.
     */
    struct Callbacks {
        ConnectCallback onConnect {nullptr};       ///< Optional handler for newly accepted clients.
        ReceiveCallback onData {nullptr};          ///< Handler for received client byte chunks.
        DisconnectCallback onDisconnect {nullptr}; ///< Optional handler for closed/disconnected clients.
    };

    /**
     * @brief Extracts the O(1) zero-based slot index `[0, maxConnections)` from a valid @ref ConnectionId.
     */
    [[nodiscard]] static constexpr std::size_t slotIndex(ConnectionId connectionId) noexcept {
        return static_cast<std::size_t>(connectionId) & 0xFFFFU;
    }

    /**
     * @brief Constructs, binds, listens, and starts the background @c epoll reactor thread.
     *
     * @param[in] config      Listening address, port, slot capacity, and ULL tuning options.
     * @param[in] callbacks   C-style lifecycle and data reception callbacks.
     * @param[in] userContext Opaque pointer forwarded to every callback invocation.
     */
    explicit TcpServer(const TcpServerConfig& config,
                       const Callbacks& callbacks,
                       void* userContext = nullptr) noexcept;

    /**
     * @brief Convenience constructor accepting only a data reception callback.
     *
     * @param[in] config      Listening address, port, slot capacity, and ULL tuning options.
     * @param[in] onData      Function pointer invoked when client bytes arrive.
     * @param[in] userContext Opaque pointer forwarded to @p onData.
     */
    explicit TcpServer(const TcpServerConfig& config,
                       ReceiveCallback onData,
                       void* userContext = nullptr) noexcept;

    /**
     * @brief Destructor. Gracefully stops listening, closes all client sockets, and joins the reactor thread.
     * @warning Must never be invoked from within reactor callbacks.
     */
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;
    TcpServer(TcpServer&&) = delete;
    TcpServer& operator=(TcpServer&&) = delete;

    /**
     * @brief Transmits a contiguous buffer to a connected client.
     *
     * Attempts an immediate zero-copy @c send(@c MSG_NOSIGNAL). If the kernel send buffer is
     * temporarily full (@c EAGAIN / @c EWOULDBLOCK), queues the remaining slice into the slot's
     * outbound buffer and arms @c EPOLLOUT so the reactor thread drains it asynchronously.
     *
     * @param[in] connectionId Target client connection identifier.
     * @param[in] data         Pointer to contiguous bytes to transmit.
     * @param[in] size         Number of bytes to send.
     * @return @c true if sent (or queued for @c EPOLLOUT); @c false if connection is invalid or broken.
     */
    [[nodiscard]] bool send(ConnectionId connectionId,
                            const std::byte* data,
                            std::size_t size) noexcept;

    /**
     * @brief Transmits multiple non-contiguous buffers to a client via scatter-gather @c sendmsg.
     *
     * @param[in] connectionId Target client connection identifier.
     * @param[in] iov          Array of @c iovec buffer descriptors.
     * @param[in] iovcnt       Number of elements in @p iov.
     * @return @c true if sent (or queued for @c EPOLLOUT); @c false on error.
     */
    [[nodiscard]] bool sendv(ConnectionId connectionId,
                             const iovec* iov,
                             int iovcnt) noexcept;

    /**
     * @brief Closes a single active client connection and releases its slot.
     *
     * @param[in] connectionId Client connection identifier to close.
     * @return @c true if the connection was active and closed; @c false if already closed/invalid.
     */
    bool closeConnection(ConnectionId connectionId) noexcept;

    /**
     * @brief Queries whether the listening socket and background @c epoll thread are running.
     */
    [[nodiscard]] bool isRunning() const noexcept {
        return m_running.load(std::memory_order_acquire);
    }

    /**
     * @brief Returns the local TCP port bound by the listening socket (useful with ephemeral port 0).
     */
    [[nodiscard]] std::uint16_t localPort() const noexcept {
        return m_boundPort;
    }

    /**
     * @brief Returns the current number of active accepted client connections.
     */
    [[nodiscard]] std::size_t activeConnections() const noexcept {
        return m_activeConnections.load(std::memory_order_acquire);
    }

    /**
     * @brief Stops the server, wakes and joins the reactor thread, and closes all sockets.
     *
     * @return @c true if the listening socket closed cleanly; @c false otherwise.
     * @note Safe to invoke from within reactor callbacks (defers @c pthread_join to owner thread).
     */
    bool close() noexcept;

private:
    static constexpr std::size_t kRxBufferSize = 64 * 1024;
    static constexpr std::size_t kMaxEpollEvents = 64;
    static constexpr std::size_t kMaxPendingTxBytes = 16 * (1 << 20);
    static constexpr std::uint32_t kListenToken = 0xFFFFFFFEU;
    static constexpr std::uint32_t kWakeupToken = 0xFFFFFFFFU;

    struct ConnectionSlot {
        UniqueFd socket {};
        ConnectionId connId {kInvalidConnectionId};
        std::uint16_t generation {0};
        bool active {false};
        bool epollOutArmed {false};
        std::vector<std::byte> txPending {};
        std::size_t txOffset {0};
    };

    void initServer(const TcpServerConfig& config) noexcept;
    [[nodiscard]] bool bindAndListen(const TcpServerConfig& config) noexcept;
    [[nodiscard]] bool configureClientSocket(int clientFd) const noexcept;
    [[nodiscard]] ConnectionSlot* findSlot(ConnectionId connectionId) noexcept;
    [[nodiscard]] bool queuePendingTx(ConnectionSlot& slot,
                                      const std::byte* data,
                                      std::size_t size) noexcept;
    void flushPendingTx(ConnectionSlot& slot) noexcept;
    void acceptNewConnections() noexcept;
    void handleClientReadable(ConnectionSlot& slot,
                              std::byte* buffer,
                              std::size_t bufferSize) noexcept;
    void closeSlot(ConnectionSlot& slot, bool notifyDisconnect) noexcept;
    void closeAllSlots(bool notifyDisconnect) noexcept;
    void stop() noexcept;
    void run() noexcept;

private:
    TcpServerConfig m_config {};
    Callbacks m_callbacks {};
    void* m_userContext {nullptr};

    UniqueFd m_listenSocket {};
    UniqueFd m_epollFd {};
    UniqueFd m_wakeupFd {};
    std::uint16_t m_boundPort {0};

    std::vector<ConnectionSlot> m_slots {};
    std::vector<std::uint32_t> m_freeSlots {};

    pthread_t m_ioThread {};
    bool m_threadStarted {false};
    std::atomic<bool> m_ready {false};
    std::atomic<std::size_t> m_activeConnections {0};

    /**
     * @brief Atomic server running state, cacheline-aligned to prevent false sharing.
     */
    alignas(64) std::atomic<bool> m_running {false};
};

#endif // TCP_SERVER_HPP_
