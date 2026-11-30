#ifndef HTTP2_REQUEST_HPP_
#define HTTP2_REQUEST_HPP_

#include "nghttp2/IHttp2Engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

/**
 * @file Http2Request.hpp
 * @brief Pre-reservable decoded HTTP/2 request container populated by StreamManager.
 */

/**
 * @class Http2Request
 * @brief Represents a decoded client-initiated HTTP/2 request for a completed stream.
 *
 * @par ULL Memory Design:
 * Pseudo-headers (@c :method, @c :path, @c :scheme, @c :authority), custom header strings,
 * and request body payload bytes are stored in flat contiguous buffers (@c m_headerArena and
 * @c m_body) pre-reserved once by @c StreamManager::init() and reused across streams via
 * @ref reset() without releasing capacity—avoiding heap allocations on the RX hot path.
 * Slices are tracked by integer offsets so @c std::string_view accessors never dangle even if
 * an oversized header block grows @c m_headerArena.
 */
class Http2Request {
public:
    /**
     * @brief Maximum number of non-pseudo request headers recorded per stream.
     */
    static constexpr std::size_t kMaxHeaders = 64;

    std::int32_t streamId {-1}; ///< Client-initiated odd HTTP/2 stream identifier.

    /**
     * @brief Pre-allocates backing storage for headers and body on the cold initialization path.
     *
     * @param[in] headerArenaBytes Initial byte capacity for pseudo-headers and header names/values.
     * @param[in] bodyBytes        Initial byte capacity for request payload bytes.
     */
    void reserve(std::size_t headerArenaBytes, std::size_t bodyBytes) {
        m_headerArena.reserve(headerArenaBytes);
        m_body.reserve(bodyBytes);
    }

    /**
     * @brief Resets all request fields for stream slot reuse while preserving allocated capacities.
     * @param[in] newStreamId Assigned stream ID for the newly opened request stream.
     */
    void reset(std::int32_t newStreamId = -1) noexcept {
        streamId = newStreamId;
        m_method = {};
        m_path = {};
        m_scheme = {};
        m_authority = {};
        m_headerCount = 0;
        m_headerArena.clear();
        m_body.clear();
    }

    /**
     * @brief Stores the @c :method pseudo-header in the contiguous header arena.
     */
    bool setMethod(std::string_view value) noexcept {
        return storeArenaSlice(value, m_method);
    }

    /**
     * @brief Stores the @c :path pseudo-header in the contiguous header arena.
     */
    bool setPath(std::string_view value) noexcept {
        return storeArenaSlice(value, m_path);
    }

    /**
     * @brief Stores the @c :scheme pseudo-header in the contiguous header arena.
     */
    bool setScheme(std::string_view value) noexcept {
        return storeArenaSlice(value, m_scheme);
    }

    /**
     * @brief Stores the @c :authority pseudo-header in the contiguous header arena.
     */
    bool setAuthority(std::string_view value) noexcept {
        return storeArenaSlice(value, m_authority);
    }

    /**
     * @brief Returns the decoded @c :method pseudo-header (e.g. "GET", "POST").
     */
    [[nodiscard]] std::string_view method() const noexcept {
        return viewSlice(m_method);
    }

    /**
     * @brief Returns the decoded @c :path pseudo-header (e.g. "/api/v1/health").
     */
    [[nodiscard]] std::string_view path() const noexcept {
        return viewSlice(m_path);
    }

    /**
     * @brief Returns the decoded @c :scheme pseudo-header (e.g. "http").
     */
    [[nodiscard]] std::string_view scheme() const noexcept {
        return viewSlice(m_scheme);
    }

    /**
     * @brief Returns the decoded @c :authority pseudo-header (e.g. "127.0.0.1:8080").
     */
    [[nodiscard]] std::string_view authority() const noexcept {
        return viewSlice(m_authority);
    }

    /**
     * @brief Appends a decoded non-pseudo request header into the contiguous header arena.
     *
     * @param[in] name  Lowercase header field name.
     * @param[in] value Header field value.
     * @return @c true if stored; @c false if @ref kMaxHeaders was exceeded or allocation failed.
     */
    bool appendHeader(std::string_view name, std::string_view value) noexcept {
        if (m_headerCount >= kMaxHeaders) [[unlikely]] {
            return false;
        }

        try {
            const auto nameOffset = static_cast<std::uint32_t>(m_headerArena.size());
            m_headerArena.insert(m_headerArena.end(), name.begin(), name.end());

            const auto valueOffset = static_cast<std::uint32_t>(m_headerArena.size());
            m_headerArena.insert(m_headerArena.end(), value.begin(), value.end());

            m_headers[m_headerCount++] = HeaderPairSlice {
                nameOffset,
                static_cast<std::uint16_t>(name.size()),
                valueOffset,
                static_cast<std::uint16_t>(value.size())
            };
            return true;
        } catch (...) {
            return false;
        }
    }

    /**
     * @brief Appends a decoded @c DATA chunk into the contiguous request body buffer.
     *
     * @param[in] data Pointer to payload chunk bytes.
     * @param[in] size Number of bytes in @p data.
     * @return @c true on success; @c false on allocation failure.
     */
    bool appendBody(const std::byte* data, std::size_t size) noexcept {
        if (!data || size == 0) {
            return true;
        }

        try {
            const std::size_t oldSize = m_body.size();
            m_body.resize(oldSize + size);
            std::memcpy(m_body.data() + oldSize, data, size);
            return true;
        } catch (...) {
            return false;
        }
    }

    /**
     * @brief Returns the number of decoded non-pseudo request headers.
     */
    [[nodiscard]] std::size_t headerCount() const noexcept {
        return m_headerCount;
    }

    /**
     * @brief Retrieves the request header at index @p index as a non-owning view.
     * @param[in] index Header index in `[0, headerCount())`.
     * @return @ref Http2HeaderField view, or empty view if @p index is out of bounds.
     */
    [[nodiscard]] Http2HeaderField headerAt(std::size_t index) const noexcept {
        if (index >= m_headerCount) [[unlikely]] {
            return Http2HeaderField {};
        }
        const HeaderPairSlice& slice = m_headers[index];
        return Http2HeaderField {
            std::string_view(m_headerArena.data() + slice.nameOffset, slice.nameLen),
            std::string_view(m_headerArena.data() + slice.valueOffset, slice.valueLen)
        };
    }

    /**
     * @brief Looks up the first request header value matching @p name (lowercase).
     * @param[in] name Lowercase header name to search for (e.g. "content-type").
     * @return Header value view if found, or empty @c std::string_view otherwise.
     */
    [[nodiscard]] std::string_view findHeader(std::string_view name) const noexcept {
        for (std::size_t i = 0; i < m_headerCount; ++i) {
            const Http2HeaderField hdr = headerAt(i);
            if (hdr.name == name) {
                return hdr.value;
            }
        }
        return {};
    }

    /**
     * @brief Returns a pointer to the contiguous request body bytes.
     */
    [[nodiscard]] const std::byte* bodyData() const noexcept {
        return m_body.data();
    }

    /**
     * @brief Returns the size of the request body in bytes.
     */
    [[nodiscard]] std::size_t bodySize() const noexcept {
        return m_body.size();
    }

    /**
     * @brief Returns the request body interpreted as a @c std::string_view.
     */
    [[nodiscard]] std::string_view bodyAsStringView() const noexcept {
        return std::string_view(reinterpret_cast<const char*>(m_body.data()), m_body.size());
    }

private:
    struct ValueSlice {
        std::uint32_t offset {0};
        std::uint16_t len {0};
    };

    struct HeaderPairSlice {
        std::uint32_t nameOffset {0};
        std::uint16_t nameLen {0};
        std::uint32_t valueOffset {0};
        std::uint16_t valueLen {0};
    };

    bool storeArenaSlice(std::string_view value, ValueSlice& outSlice) noexcept {
        try {
            const auto offset = static_cast<std::uint32_t>(m_headerArena.size());
            m_headerArena.insert(m_headerArena.end(), value.begin(), value.end());
            outSlice = ValueSlice {offset, static_cast<std::uint16_t>(value.size())};
            return true;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] std::string_view viewSlice(const ValueSlice& slice) const noexcept {
        if (slice.len == 0) {
            return {};
        }
        return std::string_view(m_headerArena.data() + slice.offset, slice.len);
    }

    ValueSlice m_method {};
    ValueSlice m_path {};
    ValueSlice m_scheme {};
    ValueSlice m_authority {};

    std::array<HeaderPairSlice, kMaxHeaders> m_headers {};
    std::size_t m_headerCount {0};
    std::vector<char> m_headerArena {};
    std::vector<std::byte> m_body {};
};

#endif // HTTP2_REQUEST_HPP_
