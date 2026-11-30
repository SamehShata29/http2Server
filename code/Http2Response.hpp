#ifndef HTTP2_RESPONSE_HPP_
#define HTTP2_RESPONSE_HPP_

#include "nghttp2/IHttp2Engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

/**
 * @file Http2Response.hpp
 * @brief Reusable, pre-reservable outbound HTTP/2 response builder populated by request handlers.
 */

/**
 * @class Http2Response
 * @brief Outbound HTTP/2 response descriptor populated synchronously inside @c RequestCallback.
 *
 * @par ULL & Lifetime Safety:
 * Pre-reserves flat header and body arenas once during @c StreamManager::init() and reuses
 * them across requests via @ref reset(). Calling @ref addHeader and @ref setBody copies strings
 * into pre-allocated capacity—incurring **zero heap allocations** on the hot path while ensuring
 * temporary stack/local buffers created inside a request callback never dangle when it returns.
 * Callers with static/immortal buffers can also opt into @ref setBodyStatic for zero-copy views.
 */
class Http2Response {
public:
    /**
     * @brief Maximum number of custom (non-pseudo) response headers per response.
     */
    static constexpr std::size_t kMaxCustomHeaders = 28;

    int statusCode {200}; ///< HTTP response status code (e.g. 200, 201, 204, 404).

    /**
     * @brief Pre-allocates backing storage for response headers and body.
     */
    void reserve(std::size_t headerArenaBytes, std::size_t bodyBytes) {
        m_headerArena.reserve(headerArenaBytes);
        m_body.reserve(bodyBytes);
    }

    /**
     * @brief Resets the response back to @c 200 OK with empty headers and body while keeping capacity.
     */
    void reset() noexcept {
        statusCode = 200;
        m_headerCount = 0;
        m_headerArena.clear();
        m_body.clear();
        m_staticBody = nullptr;
        m_staticBodySize = 0;
    }

    /**
     * @brief Appends a lowercase HTTP response header field (e.g. "content-type", "application/json").
     *
     * @param[in] name  Lowercase header field name.
     * @param[in] value Header field value.
     * @return @c true if stored; @c false if @ref kMaxCustomHeaders capacity was reached.
     */
    [[nodiscard]] bool addHeader(std::string_view name, std::string_view value) noexcept {
        if (m_headerCount >= kMaxCustomHeaders) [[unlikely]] {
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
     * @brief Copies a string/JSON payload into the pre-reserved response body buffer.
     */
    bool setBody(std::string_view payload) noexcept {
        return setBody(reinterpret_cast<const std::byte*>(payload.data()), payload.size());
    }

    /**
     * @brief Copies raw bytes into the pre-reserved response body buffer.
     */
    bool setBody(const std::byte* data, std::size_t size) noexcept {
        m_staticBody = nullptr;
        m_staticBodySize = 0;
        m_body.clear();

        if (!data || size == 0) {
            return true;
        }

        try {
            m_body.resize(size);
            std::memcpy(m_body.data(), data, size);
            return true;
        } catch (...) {
            return false;
        }
    }

    /**
     * @brief References a static/caller-owned string literal without copying into @c m_body.
     * @warning The referenced buffer must remain valid until @c RequestCallback returns.
     */
    void setBodyStatic(std::string_view staticPayload) noexcept {
        m_body.clear();
        m_staticBody = reinterpret_cast<const std::byte*>(staticPayload.data());
        m_staticBodySize = staticPayload.size();
    }

    /**
     * @brief Returns the number of populated custom response headers.
     */
    [[nodiscard]] std::size_t headerCount() const noexcept {
        return m_headerCount;
    }

    /**
     * @brief Retrieves the custom response header at index @p index as a non-owning view.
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
     * @brief Looks up the first custom response header value matching @p name.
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
     * @brief Returns a pointer to the response payload bytes.
     */
    [[nodiscard]] const std::byte* bodyData() const noexcept {
        return m_staticBody ? m_staticBody : m_body.data();
    }

    /**
     * @brief Returns the length of the response payload in bytes.
     */
    [[nodiscard]] std::size_t bodySize() const noexcept {
        return m_staticBody ? m_staticBodySize : m_body.size();
    }

    /**
     * @brief Returns the response body interpreted as a @c std::string_view.
     */
    [[nodiscard]] std::string_view bodyAsStringView() const noexcept {
        return std::string_view(reinterpret_cast<const char*>(bodyData()), bodySize());
    }

private:
    struct HeaderPairSlice {
        std::uint32_t nameOffset {0};
        std::uint16_t nameLen {0};
        std::uint32_t valueOffset {0};
        std::uint16_t valueLen {0};
    };

    std::array<HeaderPairSlice, kMaxCustomHeaders> m_headers {};
    std::size_t m_headerCount {0};
    std::vector<char> m_headerArena {};
    std::vector<std::byte> m_body {};
    const std::byte* m_staticBody {nullptr};
    std::size_t m_staticBodySize {0};
};

#endif // HTTP2_RESPONSE_HPP_
