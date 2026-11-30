/**
 * @file StreamManagerTest.cpp
 * @brief Unit tests for server-side O(1) StreamManager demultiplexing and 413 payload size guard.
 */

#include "StreamManager.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace {

struct DispatchRecorder {
    int appCallCount {0};
    int rejectCount {0};
    int lastRejectStatus {0};
    std::string lastRejectBody {};
    std::unordered_map<std::int32_t, std::string> bodyByStream {};

    static void onRequest(void* ctx,
                          const Http2Request& req,
                          Http2Response& resp) noexcept {
        auto* self = static_cast<DispatchRecorder*>(ctx);
        ++self->appCallCount;
        self->bodyByStream[req.streamId] = std::string(req.bodyAsStringView());
        resp.statusCode = 200;
    }

    static void onReject(void* ctx,
                         std::int32_t /*streamId*/,
                         const Http2Response& errResp) noexcept {
        auto* self = static_cast<DispatchRecorder*>(ctx);
        ++self->rejectCount;
        self->lastRejectStatus = errResp.statusCode;
        self->lastRejectBody = std::string(errResp.bodyAsStringView());
    }
};

} // namespace

TEST(StreamManagerTest, EnforcesMaxPayloadGuardWith413ProblemDetails) {
    DispatchRecorder recorder {};
    StreamManager mgr {};
    ASSERT_TRUE(mgr.init(&DispatchRecorder::onRequest, &recorder));
    mgr.setGuardCallbacks(&DispatchRecorder::onReject, nullptr);
    mgr.setConnectionContext(101, 16U); // Max 16 bytes body

    // Stream 1: within 16-byte limit -> reaches app handler
    mgr.onStreamBegin(1);
    mgr.onHeader(1, ":method", "POST");
    mgr.onHeader(1, ":path", "/ok");
    const std::string small = "12345678";
    mgr.onDataChunk(1, reinterpret_cast<const std::byte*>(small.data()), small.size());
    mgr.onRequestComplete(1);
    EXPECT_EQ(recorder.appCallCount, 1);
    EXPECT_EQ(recorder.rejectCount, 0);

    // Stream 3: exceeds 16-byte limit -> blocked from app handler, emits 413 PAYLOAD_TOO_LARGE
    mgr.onStreamBegin(3);
    mgr.onHeader(3, ":method", "POST");
    mgr.onHeader(3, ":path", "/too-big");
    const std::string oversized = "0123456789ABCDEF_OVERFLOW";
    mgr.onDataChunk(3, reinterpret_cast<const std::byte*>(oversized.data()), oversized.size());
    mgr.onRequestComplete(3);

    EXPECT_EQ(recorder.appCallCount, 1);
    EXPECT_EQ(recorder.rejectCount, 1);
    EXPECT_EQ(recorder.lastRejectStatus, 413);
    EXPECT_NE(recorder.lastRejectBody.find("PAYLOAD_TOO_LARGE"), std::string::npos);

    mgr.onStreamClose(1, 0U);
    mgr.onStreamClose(3, 0U);
    EXPECT_EQ(mgr.activeStreamCount(), 0U);
}
