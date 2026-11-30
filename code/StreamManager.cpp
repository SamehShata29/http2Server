/**
 * @file StreamManager.cpp
 * @brief Implementation of the O(1) server-side HTTP/2 StreamManager class.
 */

#include "StreamManager.hpp"

namespace {

/**
 * @brief Computes the direct slot index for an odd client-initiated HTTP/2 stream ID.
 */
[[nodiscard]] constexpr std::size_t slotIndexFor(std::int32_t streamId) noexcept {
    return static_cast<std::size_t>(streamId >> 1) & (StreamManager::kMaxSlots - 1U);
}

} // namespace

bool StreamManager::init(RequestCallback callback,
                         void* userContext,
                         std::size_t headerReserveBytes,
                         std::size_t bodyReserveBytes) noexcept {
    try {
        m_callback = callback;
        m_userContext = userContext;

        m_scratchResponse.reserve(kInitialHeaderReserveBytes * 4U, kInitialResponseBodyReserveBytes);
        m_scratchResponse.reset();

        for (StreamSlot& slot : m_slots) {
            slot.activeStreamId = -1;
            slot.dispatched = false;
            slot.request.reserve(headerReserveBytes, bodyReserveBytes);
            slot.request.reset(-1);
        }

        m_activeCount = 0;
        return true;
    } catch (...) {
        return false;
    }
}

void StreamManager::onStreamBegin(std::int32_t streamId) noexcept {
    // Client-initiated HTTP/2 stream IDs must be strictly positive odd integers (RFC 9113).
    if (streamId <= 0 || (streamId & 1) == 0) [[unlikely]] {
        return;
    }

    StreamSlot& slot = m_slots[slotIndexFor(streamId)];
    if (slot.activeStreamId != -1) [[unlikely]] {
        return;
    }

    slot.activeStreamId = streamId;
    slot.dispatched = false;
    slot.request.reset(streamId);
    ++m_activeCount;
}

void StreamManager::onHeader(std::int32_t streamId,
                             std::string_view name,
                             std::string_view value) noexcept {
    StreamSlot* slot = findActiveSlot(streamId);
    if (!slot || slot->dispatched) [[unlikely]] {
        return;
    }

    if (!name.empty() && name[0] == ':') {
        if (name == ":method") {
            (void)slot->request.setMethod(value);
        } else if (name == ":path") {
            (void)slot->request.setPath(value);
        } else if (name == ":scheme") {
            (void)slot->request.setScheme(value);
        } else if (name == ":authority") {
            (void)slot->request.setAuthority(value);
        }
        return;
    }

    (void)slot->request.appendHeader(name, value);
}

void StreamManager::onDataChunk(std::int32_t streamId,
                                const std::byte* data,
                                std::size_t size) noexcept {
    StreamSlot* slot = findActiveSlot(streamId);
    if (!slot || slot->dispatched) [[unlikely]] {
        return;
    }

    (void)slot->request.appendBody(data, size);
}

void StreamManager::onRequestComplete(std::int32_t streamId) noexcept {
    StreamSlot* slot = findActiveSlot(streamId);
    if (!slot || slot->dispatched) [[unlikely]] {
        return;
    }

    slot->dispatched = true;

    if (m_callback) [[likely]] {
        m_scratchResponse.reset();
        m_callback(m_userContext, slot->request, m_scratchResponse);
    }
}

void StreamManager::onStreamClose(std::int32_t streamId,
                                  std::uint32_t /*errorCode*/) noexcept {
    StreamSlot* slot = findActiveSlot(streamId);
    if (!slot) [[unlikely]] {
        return;
    }

    slot->activeStreamId = -1;
    slot->dispatched = false;
    if (m_activeCount > 0) [[likely]] {
        --m_activeCount;
    }
}

void StreamManager::clear() noexcept {
    for (StreamSlot& slot : m_slots) {
        slot.activeStreamId = -1;
        slot.dispatched = false;
        slot.request.reset(-1);
    }
    m_scratchResponse.reset();
    m_activeCount = 0;
}

StreamManager::StreamSlot* StreamManager::findActiveSlot(std::int32_t streamId) noexcept {
    if (streamId <= 0 || (streamId & 1) == 0) [[unlikely]] {
        return nullptr;
    }

    StreamSlot& slot = m_slots[slotIndexFor(streamId)];
    return (slot.activeStreamId == streamId) ? &slot : nullptr;
}
