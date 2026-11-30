/**
 * @file StreamManager.cpp
 * @brief Implementation of the O(1) server-side HTTP/2 StreamManager class.
 */

#include "StreamManager.hpp"

namespace {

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
            slot.payloadTooLarge = false;
            slot.receivedBodyBytes = 0;
            slot.request.reserve(headerReserveBytes, bodyReserveBytes);
            slot.request.reset(-1, -1);
        }

        m_activeCount = 0;
        return true;
    } catch (...) {
        return false;
    }
}

void StreamManager::onStreamBegin(std::int32_t streamId) noexcept {
    if (streamId <= 0 || (streamId & 1) == 0) [[unlikely]] {
        return;
    }

    StreamSlot& slot = m_slots[slotIndexFor(streamId)];
    if (slot.activeStreamId != -1) [[unlikely]] {
        return;
    }

    slot.activeStreamId = streamId;
    slot.dispatched = false;
    slot.payloadTooLarge = false;
    slot.receivedBodyBytes = 0;
    slot.request.reset(streamId, m_connectionId);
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

    slot->receivedBodyBytes += size;
    if (m_maxBodyBytes > 0 && slot->receivedBodyBytes > m_maxBodyBytes) [[unlikely]] {
        slot->payloadTooLarge = true;
        return;
    }

    if (!slot->request.appendBody(data, size)) [[unlikely]] {
        slot->payloadTooLarge = true;
    }
}

void StreamManager::onRequestComplete(std::int32_t streamId) noexcept {
    StreamSlot* slot = findActiveSlot(streamId);
    if (!slot || slot->dispatched) [[unlikely]] {
        return;
    }

    slot->dispatched = true;

    if (slot->payloadTooLarge) [[unlikely]] {
        if (m_rejectCallback) {
            (void)m_scratchResponse.setProblemDetails(
                413,
                "PAYLOAD_TOO_LARGE",
                "Payload Too Large",
                "Request payload exceeds maximum configured SBI body size");
            m_rejectCallback(m_userContext, streamId, m_scratchResponse);
        }
        return;
    }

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
    slot->payloadTooLarge = false;
    slot->receivedBodyBytes = 0;
    if (m_activeCount > 0) [[likely]] {
        --m_activeCount;
    }
}

void StreamManager::onPingAck(std::uint64_t opaquePayload) noexcept {
    if (m_pingAckCallback) {
        m_pingAckCallback(m_userContext, opaquePayload);
    }
}

bool StreamManager::isStreamOpen(std::int32_t streamId) const noexcept {
    return findActiveSlot(streamId) != nullptr;
}

bool StreamManager::shouldAbortOversizedStream(std::int32_t streamId) const noexcept {
    if (m_maxBodyBytes == 0) {
        return false;
    }
    const StreamSlot* slot = findActiveSlot(streamId);
    return slot && slot->payloadTooLarge && (slot->receivedBodyBytes > (m_maxBodyBytes * 2U));
}

void StreamManager::clear() noexcept {
    for (StreamSlot& slot : m_slots) {
        slot.activeStreamId = -1;
        slot.dispatched = false;
        slot.payloadTooLarge = false;
        slot.receivedBodyBytes = 0;
        slot.request.reset(-1, -1);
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

const StreamManager::StreamSlot* StreamManager::findActiveSlot(std::int32_t streamId) const noexcept {
    if (streamId <= 0 || (streamId & 1) == 0) [[unlikely]] {
        return nullptr;
    }

    const StreamSlot& slot = m_slots[slotIndexFor(streamId)];
    return (slot.activeStreamId == streamId) ? &slot : nullptr;
}
