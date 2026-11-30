#ifndef I_HTTP2_ENGINE_HPP_
#define I_HTTP2_ENGINE_HPP_

#include <cstddef>
#include <cstdint>
#include <string_view>

/**
 * @file IHttp2Engine.hpp
 * @brief Transport-agnostic C++ interface for a server-side HTTP/2 framing and protocol engine.
 *
 * Defines the five core actions any server-side HTTP/2 engine must perform:
 *  - Initializing the server session and queuing initial SETTINGS (init),
 *  - Accepting outgoing HTTP/2 responses for a client stream (submitResponse),
 *  - Taking in raw incoming network bytes from a client (feedData),
 *  - Handing out serialized outgoing HTTP/2 frame bytes (popOutboundData),
 *  - Reporting if the session remains active (isAlive).
 */

/**
 * @struct Http2HeaderField
 * @brief Non-owning key-value view representing a single HTTP/2 header or pseudo-header.
 */
struct Http2HeaderField {
    std::string_view name {};  ///< Header field name (e.g. ":status", ":method", "content-type").
    std::string_view value {}; ///< Header field value (e.g. "200", "POST", "application/json").
};

/**
 * @class IHttp2EngineListener
 * @brief Observer interface notified by the server HTTP/2 engine as incoming request frames are decoded.
 *
 * Implemented by upper layers (such as @c StreamManager) to demultiplex incoming client streams,
 * accumulate headers and @c DATA chunks, dispatch completed requests on @c END_STREAM, and release
 * stream slots on stream closure.
 */
class IHttp2EngineListener {
public:
    virtual ~IHttp2EngineListener() = default;

    /**
     * @brief Invoked when a new client-initiated request stream begins (@c HEADERS frame).
     *
     * @param[in] streamId Positive odd HTTP/2 stream identifier opened by the client.
     */
    virtual void onStreamBegin(std::int32_t streamId) noexcept = 0;

    /**
     * @brief Invoked when a single decoded HTTP/2 request header field arrives on a stream.
     *
     * @param[in] streamId Identifier of the HTTP/2 stream the header belongs to.
     * @param[in] name     Decoded lowercase header or pseudo-header name.
     * @param[in] value    Decoded header value.
     */
    virtual void onHeader(std::int32_t streamId,
                          std::string_view name,
                          std::string_view value) noexcept = 0;

    /**
     * @brief Invoked when a chunk of request @c DATA frame payload arrives on a stream.
     *
     * @param[in] streamId Identifier of the HTTP/2 stream carrying the payload.
     * @param[in] data     Pointer to the decoded payload bytes.
     * @param[in] size     Number of bytes in @p data.
     */
    virtual void onDataChunk(std::int32_t streamId,
                             const std::byte* data,
                             std::size_t size) noexcept = 0;

    /**
     * @brief Invoked when the client signals @c END_STREAM on a request (@c HEADERS or @c DATA).
     *
     * Indicates the full HTTP/2 request has arrived and is ready for synchronous handling.
     *
     * @param[in] streamId Identifier of the HTTP/2 stream whose request finished arriving.
     */
    virtual void onRequestComplete(std::int32_t streamId) noexcept = 0;

    /**
     * @brief Invoked when an HTTP/2 stream fully closes (response sent or @c RST_STREAM).
     *
     * @param[in] streamId  Identifier of the closed HTTP/2 stream.
     * @param[in] errorCode HTTP/2 error code (@c 0 indicates normal @c NO_ERROR completion).
     */
    virtual void onStreamClose(std::int32_t streamId,
                               std::uint32_t errorCode) noexcept = 0;
};

/**
 * @class IHttp2Engine
 * @brief Abstract interface isolating server-side HTTP/2 framing logic from raw C library calls.
 */
class IHttp2Engine {
public:
    virtual ~IHttp2Engine() = default;

    /**
     * @brief Initializes a new server-side HTTP/2 session and queues initial @c SETTINGS.
     *
     * @param[in] listener Observer receiving decoded request stream events (must outlive the session).
     * @return @c true if initialization succeeded; @c false otherwise.
     */
    [[nodiscard]] virtual bool init(IHttp2EngineListener* listener) noexcept = 0;

    /**
     * @brief Queues an HTTP/2 response (@c HEADERS and optional @c DATA frames) on @p streamId.
     *
     * @param[in] streamId    Target positive client-initiated HTTP/2 stream ID.
     * @param[in] headers     Pointer to an array starting with @c :status followed by standard headers.
     * @param[in] headerCount Number of elements in @p headers.
     * @param[in] body        Optional pointer to response payload bytes (may be @c nullptr if empty).
     * @param[in] bodySize    Number of payload bytes in @p body.
     * @return @c true if the response was queued successfully; @c false on failure.
     */
    [[nodiscard]] virtual bool submitResponse(std::int32_t streamId,
                                              const Http2HeaderField* headers,
                                              std::size_t headerCount,
                                              const std::byte* body = nullptr,
                                              std::size_t bodySize = 0) noexcept = 0;

    /**
     * @brief Feeds raw inbound network bytes from a client into the HTTP/2 decoder.
     *
     * Parses the client connection preface and HTTP/2 frames, dispatching stream events
     * synchronously to @ref IHttp2EngineListener.
     *
     * @param[in] data Pointer to raw bytes received from the transport layer.
     * @param[in] size Number of bytes in @p data.
     * @return @c true if all bytes were processed without fatal protocol errors; @c false otherwise.
     */
    [[nodiscard]] virtual bool feedData(const std::byte* data,
                                        std::size_t size) noexcept = 0;

    /**
     * @brief Obtains the next serialized outbound frame buffer ready for socket transmission.
     *
     * Call repeatedly until @c 0 is returned to drain all pending outbound HTTP/2 frames
     * (including server @c SETTINGS, responses, @c SETTINGS ACKs, @c PING ACKs, and @c WINDOW_UPDATE).
     *
     * @param[out] outData Set to point to the engine's internal contiguous outbound byte buffer.
     * @return Number of bytes available at @p outData, or @c 0 when no outbound data is pending.
     */
    [[nodiscard]] virtual std::size_t popOutboundData(const std::byte*& outData) noexcept = 0;

    /**
     * @brief Queries whether the HTTP/2 session remains active for reading or writing.
     * @return @c true if the session is active; @c false after @c GOAWAY / session termination.
     */
    [[nodiscard]] virtual bool isAlive() const noexcept = 0;
};

#endif // I_HTTP2_ENGINE_HPP_
