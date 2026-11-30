#ifndef STREAM_MANAGER_HPP_
#define STREAM_MANAGER_HPP_

#include "Http2Request.hpp"
#include "Http2Response.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

/**
 * @file StreamManager.hpp
 * @brief O(1) server-side HTTP/2 stream demultiplexer and synchronous request dispatcher.
 */

/**
 * @class StreamManager
 * @brief Demultiplexes incoming client HTTP/2 streams and dispatches completed requests in O(1).
 *
 * @par O(1) Direct Indexing:
 * Client-initiated HTTP/2 stream IDs are strictly positive odd integers (@c 1, @c 3, @c 5, ...).
 * @c StreamManager maps @c streamId directly to a pre-allocated slot via
 * `(streamId >> 1) & (kMaxSlots - 1)` in a single bitwise operation—avoiding @c std::unordered_map
 * hashing, bucket pointer chasing, and per-request heap allocations.
 */
class StreamManager final : public IHttp2EngineListener {
public:
    /**
     * @brief Direct C-style callback invoked synchronously when an HTTP/2 request completes (@c END_STREAM).
     *
     * @param[in]     userContext Caller-provided opaque pointer bound to this @c StreamManager.
     * @param[in]     request     Decoded client HTTP/2 request (valid for the duration of the callback).
     * @param[in,out] response    Pre-reserved response builder to populate synchronously.
     */
    using RequestCallback = void (*)(void* userContext,
                                     const Http2Request& request,
                                     Http2Response& response) noexcept;

    /**
     * @brief Number of pre-allocated concurrent stream slots per connection (power of two).
     */
    static constexpr std::size_t kMaxSlots = 256;

    /**
     * @brief Default pre-reserved header buffer capacity per stream slot (1 KiB).
     */
    static constexpr std::size_t kInitialHeaderReserveBytes = 1024;

    /**
     * @brief Default pre-reserved body buffer capacity per stream slot (4 KiB).
     */
    static constexpr std::size_t kInitialBodyReserveBytes = 4096;

    /**
     * @brief Default pre-reserved scratch response body capacity (16 KiB).
     */
    static constexpr std::size_t kInitialResponseBodyReserveBytes = 16384;

    StreamManager() noexcept = default;
    ~StreamManager() noexcept override = default;

    StreamManager(const StreamManager&) = delete;
    StreamManager& operator=(const StreamManager&) = delete;
    StreamManager(StreamManager&&) = delete;
    StreamManager& operator=(StreamManager&&) = delete;

    /**
     * @brief Pre-allocates request and response buffers across all @ref kMaxSlots slots.
     *
     * @param[in] callback           Optional request completion handler.
     * @param[in] userContext        Opaque caller pointer forwarded to @p callback.
     * @param[in] headerReserveBytes Pre-reserved header arena bytes per request slot.
     * @param[in] bodyReserveBytes   Pre-reserved payload bytes per request slot.
     * @return @c true if pre-allocation succeeded; @c false on out-of-memory.
     */
    [[nodiscard]] bool init(RequestCallback callback = nullptr,
                            void* userContext = nullptr,
                            std::size_t headerReserveBytes = kInitialHeaderReserveBytes,
                            std::size_t bodyReserveBytes = kInitialBodyReserveBytes) noexcept;

    /**
     * @brief Updates the synchronous request completion callback and opaque context pointer.
     */
    void setRequestCallback(RequestCallback callback, void* userContext = nullptr) noexcept {
        m_callback = callback;
        m_userContext = userContext;
    }

    /**
     * @brief Claims an O(1) slot for a newly opened client request stream.
     */
    void onStreamBegin(std::int32_t streamId) noexcept override;

    /**
     * @brief Handles a decoded request pseudo-header or standard header field.
     */
    void onHeader(std::int32_t streamId,
                  std::string_view name,
                  std::string_view value) noexcept override;

    /**
     * @brief Handles a decoded request @c DATA payload chunk.
     */
    void onDataChunk(std::int32_t streamId,
                     const std::byte* data,
                     std::size_t size) noexcept override;

    /**
     * @brief Dispatches the completed @ref Http2Request to @ref RequestCallback on @c END_STREAM.
     */
    void onRequestComplete(std::int32_t streamId) noexcept override;

    /**
     * @brief Releases the stream slot once the stream closes or resets.
     */
    void onStreamClose(std::int32_t streamId,
                       std::uint32_t errorCode) noexcept override;

    /**
     * @brief Returns the number of currently open client streams on this connection.
     */
    [[nodiscard]] std::size_t activeStreamCount() const noexcept {
        return m_activeCount;
    }

    /**
     * @brief Clears all active stream slots without releasing pre-reserved buffer capacities.
     */
    void clear() noexcept;

private:
    struct StreamSlot {
        std::int32_t activeStreamId {-1};
        bool dispatched {false};
        Http2Request request {};
    };

    [[nodiscard]] StreamSlot* findActiveSlot(std::int32_t streamId) noexcept;

    RequestCallback m_callback {nullptr};
    void* m_userContext {nullptr};
    Http2Response m_scratchResponse {};
    std::array<StreamSlot, kMaxSlots> m_slots {};
    std::size_t m_activeCount {0};
};

#endif // STREAM_MANAGER_HPP_
