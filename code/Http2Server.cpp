/**
 * @file Http2Server.cpp
 * @brief Implementation of the lock-free, queue-free Ultra-Low-Latency Http2Server class.
 */

#include "Http2Server.hpp"

#include <new>
#include <utility>

Http2Server::Http2Server(Http2ServerConfig config) noexcept
    : m_config(std::move(config)) {
}

Http2Server::~Http2Server() noexcept {
    (void)stop();
}

bool Http2Server::start(RequestCallback callback, void* userContext) noexcept {
    if (!m_config.isValid() || !callback) {
        return false;
    }

    (void)stop();

    m_requestCallback = callback;
    m_userContext = userContext;
    m_totalActiveStreams.store(0, std::memory_order_relaxed);

    try {
        m_sessions.resize(m_config.tcpConfig.maxConnections);
    } catch (...) {
        return false;
    }

    const TcpServer::Callbacks tcpCallbacks {
        &Http2Server::onTcpConnected,
        &Http2Server::onTcpDataReceived,
        &Http2Server::onTcpDisconnected
    };

    m_transport.reset(new (std::nothrow) TcpServer(m_config.tcpConfig, tcpCallbacks, this));
    if (!m_transport || !m_transport->isRunning()) {
        (void)stop();
        return false;
    }

    return true;
}

bool Http2Server::isRunning() const noexcept {
    return m_transport && m_transport->isRunning();
}

std::uint16_t Http2Server::localPort() const noexcept {
    return m_transport ? m_transport->localPort() : 0;
}

std::size_t Http2Server::activeConnections() const noexcept {
    return m_transport ? m_transport->activeConnections() : 0U;
}

bool Http2Server::stop() noexcept {
    bool closedCleanly = true;
    if (m_transport) {
        closedCleanly = m_transport->close();
        m_transport.reset();

        for (std::unique_ptr<ClientSession>& sessionPtr : m_sessions) {
            if (sessionPtr) {
                sessionPtr->active = false;
                sessionPtr->connectionId = TcpServer::kInvalidConnectionId;
                sessionPtr->reportedStreams = 0;
                sessionPtr->engine.reset();
                sessionPtr->streamManager.clear();
            }
        }
        m_totalActiveStreams.store(0, std::memory_order_release);
    }

    return closedCleanly;
}

Http2Server::ClientSession* Http2Server::findActiveSession(
    TcpServer::ConnectionId connectionId) noexcept {
    if (connectionId <= 0) [[unlikely]] {
        return nullptr;
    }

    const std::size_t idx = TcpServer::slotIndex(connectionId);
    if (idx >= m_sessions.size() || !m_sessions[idx]) [[unlikely]] {
        return nullptr;
    }

    ClientSession& session = *m_sessions[idx];
    return (session.active && session.connectionId == connectionId) ? &session : nullptr;
}

bool Http2Server::flushOutbound(ClientSession& session) noexcept {
    if (!m_transport || !session.active) [[unlikely]] {
        return false;
    }

    const std::byte* outBuffer = nullptr;
    while (const std::size_t outBytes = session.engine.popOutboundData(outBuffer)) {
        if (!m_transport->send(session.connectionId, outBuffer, outBytes)) [[unlikely]] {
            return false;
        }
    }
    return true;
}

void Http2Server::syncSessionStreamCount(ClientSession& session) noexcept {
    const std::size_t current = session.active ? session.streamManager.activeStreamCount() : 0U;
    if (current > session.reportedStreams) {
        m_totalActiveStreams.fetch_add(current - session.reportedStreams, std::memory_order_release);
    } else if (current < session.reportedStreams) {
        m_totalActiveStreams.fetch_sub(session.reportedStreams - current, std::memory_order_release);
    }
    session.reportedStreams = current;
}

void Http2Server::handleConnect(TcpServer::ConnectionId connectionId) noexcept {
    const std::size_t idx = TcpServer::slotIndex(connectionId);
    if (idx >= m_sessions.size() || !m_transport) [[unlikely]] {
        return;
    }

    if (!m_sessions[idx]) {
        m_sessions[idx].reset(new (std::nothrow) ClientSession {});
        if (!m_sessions[idx]) [[unlikely]] {
            (void)m_transport->closeConnection(connectionId);
            return;
        }
    }

    ClientSession& session = *m_sessions[idx];
    session.owner = this;
    session.connectionId = connectionId;

    if (!session.streamManagerReady) {
        if (!session.streamManager.init(&Http2Server::onSessionRequestComplete,
                                        &session,
                                        m_config.streamHeaderReserveBytes,
                                        m_config.streamBodyReserveBytes)) [[unlikely]] {
            (void)m_transport->closeConnection(connectionId);
            return;
        }
        session.streamManagerReady = true;
    } else {
        session.streamManager.clear();
        session.streamManager.setRequestCallback(&Http2Server::onSessionRequestComplete, &session);
    }

    if (!session.engine.init(&session.streamManager)) [[unlikely]] {
        (void)m_transport->closeConnection(connectionId);
        return;
    }

    session.active = true;
    session.reportedStreams = 0;

    // Immediately transmit the HTTP/2 Server Connection Preface (initial SETTINGS frame).
    if (!flushOutbound(session)) [[unlikely]] {
        (void)m_transport->closeConnection(connectionId);
    }
}

void Http2Server::handleRxData(TcpServer::ConnectionId connectionId,
                               const std::byte* data,
                               std::size_t size) noexcept {
    if (!data || size == 0 || !m_transport) [[unlikely]] {
        return;
    }

    ClientSession* session = findActiveSession(connectionId);
    if (!session) [[unlikely]] {
        return;
    }

    const bool ok = session->engine.feedData(data, size) && flushOutbound(*session);
    syncSessionStreamCount(*session);

    if (!ok || !session->engine.isAlive()) {
        (void)m_transport->closeConnection(connectionId);
    }
}

void Http2Server::handleDisconnect(TcpServer::ConnectionId connectionId) noexcept {
    const std::size_t idx = TcpServer::slotIndex(connectionId);
    if (idx >= m_sessions.size() || !m_sessions[idx]) {
        return;
    }

    ClientSession& session = *m_sessions[idx];
    if (!session.active || session.connectionId != connectionId) {
        return;
    }

    session.active = false;
    session.connectionId = TcpServer::kInvalidConnectionId;
    syncSessionStreamCount(session);

    session.engine.reset();
    session.streamManager.clear();
}

void Http2Server::handleRequestComplete(ClientSession& session,
                                        const Http2Request& request,
                                        Http2Response& response) noexcept {
    if (m_requestCallback) [[likely]] {
        m_requestCallback(m_userContext, request, response);
    }

    const int status = (response.statusCode >= 100 && response.statusCode <= 999)
                           ? response.statusCode
                           : 500;

    const char statusChars[3] {
        static_cast<char>('0' + ((status / 100) % 10)),
        static_cast<char>('0' + ((status / 10) % 10)),
        static_cast<char>('0' + (status % 10))
    };

    constexpr std::size_t kPseudoCount = 1U;
    constexpr std::size_t kMaxHeaders = kPseudoCount + Http2Response::kMaxCustomHeaders;
    const std::size_t customCount = response.headerCount();
    const std::size_t totalHeaders = kPseudoCount + customCount;

    Http2HeaderField combinedHeaders[kMaxHeaders];
    combinedHeaders[0] = Http2HeaderField {":status", std::string_view(statusChars, 3)};

    for (std::size_t i = 0; i < customCount; ++i) {
        combinedHeaders[kPseudoCount + i] = response.headerAt(i);
    }

    (void)session.engine.submitResponse(
        request.streamId, combinedHeaders, totalHeaders, response.bodyData(), response.bodySize());
}

void Http2Server::onTcpConnected(void* userContext,
                                 TcpServer::ConnectionId connectionId) noexcept {
    static_cast<Http2Server*>(userContext)->handleConnect(connectionId);
}

void Http2Server::onTcpDataReceived(void* userContext,
                                    TcpServer::ConnectionId connectionId,
                                    const std::byte* data,
                                    std::size_t size) noexcept {
    static_cast<Http2Server*>(userContext)->handleRxData(connectionId, data, size);
}

void Http2Server::onTcpDisconnected(void* userContext,
                                    TcpServer::ConnectionId connectionId) noexcept {
    static_cast<Http2Server*>(userContext)->handleDisconnect(connectionId);
}

void Http2Server::onSessionRequestComplete(void* userContext,
                                           const Http2Request& request,
                                           Http2Response& response) noexcept {
    auto* session = static_cast<ClientSession*>(userContext);
    session->owner->handleRequestComplete(*session, request, response);
}
