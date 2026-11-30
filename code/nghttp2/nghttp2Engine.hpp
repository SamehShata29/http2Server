#ifndef NGHTTP2_ENGINE_HPP_
#define NGHTTP2_ENGINE_HPP_

#include "IHttp2Engine.hpp"

#include <cstddef>
#include <cstdint>

/**
 * @file nghttp2Engine.hpp
 * @brief Concrete HTTP/2 server protocol engine backed by the nghttp2 C library.
 */

/// Forward declaration of the opaque nghttp2 C session handle to avoid leaking C headers.
struct nghttp2_session;

/**
 * @class NgHttp2Engine
 * @brief RAII C++ adapter encapsulating a server @c nghttp2_session behind @ref IHttp2Engine.
 *
 * @par Responsibilities:
 * - Manages the lifecycle of an underlying server-mode @c nghttp2_session instance.
 * - Serializes outbound HTTP/2 responses and control frames via @c nghttp2_session_mem_send2.
 * - Decodes inbound client connection preface and byte streams via @c nghttp2_session_mem_recv2,
 *   forwarding stream start, headers, data chunks, request completion, and stream closure events
 *   to @ref IHttp2EngineListener.
 * - Hides all @c nghttp2 C types, macros, and static C callback functions inside the @c .cpp file.
 *
 * @warning Not thread-safe. All calls on a single @c NgHttp2Engine instance must execute on a
 *          single reactor/owner thread.
 */
class NgHttp2Engine final : public IHttp2Engine {
public:
    /**
     * @brief Internal per-stream response payload buffer node (defined in @c nghttp2Engine.cpp).
     */
    struct StreamBodyBuffer;

    /**
     * @brief Constructs an uninitialized NgHttp2Engine instance.
     * @note Call @ref init before feeding client bytes or submitting responses.
     */
    NgHttp2Engine() noexcept = default;

    /**
     * @brief Destructor. Releases the underlying @c nghttp2_session resource if initialized.
     */
    ~NgHttp2Engine() noexcept override;

    NgHttp2Engine(const NgHttp2Engine&) = delete;
    NgHttp2Engine& operator=(const NgHttp2Engine&) = delete;
    NgHttp2Engine(NgHttp2Engine&&) = delete;
    NgHttp2Engine& operator=(NgHttp2Engine&&) = delete;

    /**
     * @brief Initializes the @c nghttp2 server session, binds callbacks, and queues @c SETTINGS.
     *
     * If a previous session was active, it is cleanly destroyed before re-initializing.
     *
     * @param[in] listener Pointer to the observer receiving decoded HTTP/2 request events.
     *                     Must not be @c nullptr and must outlive this engine's active session.
     * @return @c true if the @c nghttp2 server session and initial @c SETTINGS frame were queued;
     *         @c false on allocation failure or invalid @p listener.
     */
    [[nodiscard]] bool init(IHttp2EngineListener* listener) noexcept override;

    /**
     * @brief Submits an HTTP/2 response on @p streamId to @c nghttp2.
     *
     * Converts @p headers into @c nghttp2_nv entries, attaches @p body (if non-empty),
     * and queues @c HEADERS (and @c DATA) frames via @c nghttp2_submit_response2.
     *
     * @param[in] streamId    Positive odd client-initiated stream ID to respond on.
     * @param[in] headers     Array starting with @c :status followed by regular response headers.
     * @param[in] headerCount Number of header fields in @p headers.
     * @param[in] body        Optional pointer to contiguous response body bytes.
     * @param[in] bodySize    Size of @p body in bytes.
     * @return @c true if queued in @c nghttp2; @c false on invalid arguments or protocol state error.
     */
    [[nodiscard]] bool submitResponse(std::int32_t streamId,
                                      const Http2HeaderField* headers,
                                      std::size_t headerCount,
                                      const std::byte* body = nullptr,
                                      std::size_t bodySize = 0) noexcept override;

    /**
     * @brief Feeds raw received client TCP bytes into @c nghttp2_session_mem_recv2.
     *
     * @param[in] data Pointer to the contiguous buffer of received network bytes.
     * @param[in] size Number of bytes in @p data.
     * @return @c true if @c nghttp2 consumed the buffer without fatal error; @c false otherwise.
     */
    [[nodiscard]] bool feedData(const std::byte* data,
                                std::size_t size) noexcept override;

    /**
     * @brief Pulls the next contiguous block of serialized HTTP/2 bytes via @c nghttp2_session_mem_send2.
     *
     * @param[out] outData Receives a pointer to @c nghttp2's internal outbound frame buffer,
     *                     or @c nullptr if no bytes are pending or an error occurred.
     * @return Number of bytes ready to transmit (> 0), or @c 0 when outbound queue is empty.
     */
    [[nodiscard]] std::size_t popOutboundData(const std::byte*& outData) noexcept override;

    /**
     * @brief Checks whether @c nghttp2 still wants to read or write on the session.
     * @return @c true if the session is initialized and active; @c false otherwise.
     */
    [[nodiscard]] bool isAlive() const noexcept override;

    /**
     * @brief Explicitly destroys the active @c nghttp2_session and resets internal state.
     */
    void reset() noexcept;

    /**
     * @brief Accesses the bound stream event listener (used internally by @c .cpp C callbacks).
     */
    [[nodiscard]] IHttp2EngineListener* listener() const noexcept {
        return m_listener;
    }

    /**
     * @brief Releases any buffered outbound response body associated with a closed stream.
     * @param[in] streamId Identifier of the closed HTTP/2 stream.
     */
    void releaseStreamBody(std::int32_t streamId) noexcept;

private:
    nghttp2_session* m_session {nullptr};       ///< Opaque nghttp2 server session handle.
    IHttp2EngineListener* m_listener {nullptr}; ///< Observer notified on decoded request events.
    StreamBodyBuffer* m_activeBodies {nullptr}; ///< Singly-linked list of in-flight response bodies.
    std::uint32_t m_maxConcurrentStreams {100}; ///< Local max concurrent streams advertised in SETTINGS.
    std::uint32_t m_initialWindowSize {65535};  ///< Local stream flow-control window size in bytes.
};

#endif // NGHTTP2_ENGINE_HPP_
