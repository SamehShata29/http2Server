/**
 * @file StreamManagerTest.cpp
 * @brief Unit tests for server-side O(1) StreamManager demultiplexing, validation, and slot lifecycle.
 */

#include "StreamManager.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace {

struct CapturedRequest {
    std::int32_t streamId {-1};
    std::string method {};
    std::string path {};
    std::string contentType {};
    std::string body {};
};

struct DispatchRecorder {
    int callCount {0};
    std::unordered_map<std::int32_t, CapturedRequest> byStream {};

    static void onRequest(void* ctx,
                          const Http2Request& req,
                          Http2Response& resp) noexcept {
        auto* self = static_cast<DispatchRecorder*>(ctx);
        ++self->callCount;
        self->byStream[req.streamId] = CapturedRequest {
            req.streamId,
            std::string(req.method()),
            std::string(req.path()),
            std::string(req.findHeader("content-type")),
            std::string(req.bodyAsStringView())
        };
        resp.statusCode = 200;
        (void)resp.addHeader("content-type", "application/json");
        (void)resp.setBody(R"({"ack":true})");
    }
};

} // namespace

TEST(StreamManagerTest, RejectsInvalidOrEvenStreamIdsAndSlotCollisions) {
    DispatchRecorder recorder {};
    StreamManager mgr {};
    ASSERT_TRUE(mgr.init(&DispatchRecorder::onRequest, &recorder));
    EXPECT_EQ(mgr.activeStreamCount(), 0U);

    // Non-positive and even stream IDs must be ignored.
    mgr.onStreamBegin(0);
    mgr.onStreamBegin(-1);
    mgr.onStreamBegin(2);
    mgr.onStreamBegin(4);
    EXPECT_EQ(mgr.activeStreamCount(), 0U);

    mgr.onStreamBegin(1);
    EXPECT_EQ(mgr.activeStreamCount(), 1U);

    // Colliding stream ID mapping to occupied slot 0 (1 + 2 * kMaxSlots) is safely ignored.
    const auto collidingId = static_cast<std::int32_t>(1 + (2 * StreamManager::kMaxSlots));
    mgr.onStreamBegin(collidingId);
    mgr.onHeader(collidingId, ":method", "DELETE");
    mgr.onRequestComplete(collidingId);
    EXPECT_EQ(mgr.activeStreamCount(), 1U);
    EXPECT_EQ(recorder.callCount, 0);
}

TEST(StreamManagerTest, DemultiplexesInterleavedStreamsAndIgnoresAbortedStream) {
    DispatchRecorder recorder {};
    StreamManager mgr {};
    ASSERT_TRUE(mgr.init(&DispatchRecorder::onRequest, &recorder));

    mgr.onStreamBegin(1);
    mgr.onStreamBegin(3);
    mgr.onStreamBegin(5);
    EXPECT_EQ(mgr.activeStreamCount(), 3U);

    // Interleave headers and DATA chunks across Stream 3 and Stream 1; finish Stream 3 first.
    mgr.onHeader(3, ":method", "POST");
    mgr.onHeader(1, ":method", "GET");
    mgr.onHeader(3, ":path", "/orders");
    mgr.onHeader(1, ":path", "/health");
    mgr.onHeader(3, "content-type", "application/json");

    const std::string b3PartA = R"({"qty":)";
    const std::string b3PartB = R"(42})";
    mgr.onDataChunk(3, reinterpret_cast<const std::byte*>(b3PartA.data()), b3PartA.size());

    // Stream 5 resets (RST_STREAM) before END_STREAM -> must NEVER invoke RequestCallback!
    mgr.onHeader(5, ":method", "POST");
    mgr.onStreamClose(5, 8U);
    EXPECT_EQ(mgr.activeStreamCount(), 2U);
    EXPECT_EQ(recorder.callCount, 0);

    mgr.onDataChunk(3, reinterpret_cast<const std::byte*>(b3PartB.data()), b3PartB.size());
    mgr.onRequestComplete(3);
    EXPECT_EQ(recorder.callCount, 1);
    ASSERT_TRUE(recorder.byStream.contains(3));
    EXPECT_EQ(recorder.byStream.at(3).method, "POST");
    EXPECT_EQ(recorder.byStream.at(3).path, "/orders");
    EXPECT_EQ(recorder.byStream.at(3).contentType, "application/json");
    EXPECT_EQ(recorder.byStream.at(3).body, R"({"qty":42})");

    mgr.onStreamClose(3, 0U);
    EXPECT_EQ(mgr.activeStreamCount(), 1U);

    mgr.onRequestComplete(1);
    EXPECT_EQ(recorder.callCount, 2);
    ASSERT_TRUE(recorder.byStream.contains(1));
    EXPECT_EQ(recorder.byStream.at(1).method, "GET");
    EXPECT_EQ(recorder.byStream.at(1).path, "/health");

    mgr.onStreamClose(1, 0U);
    EXPECT_EQ(mgr.activeStreamCount(), 0U);

    // Slot 0 is now free for wrap-around stream IDs.
    const auto wrapId = static_cast<std::int32_t>(1 + (2 * StreamManager::kMaxSlots));
    mgr.onStreamBegin(wrapId);
    EXPECT_EQ(mgr.activeStreamCount(), 1U);

    mgr.clear();
    EXPECT_EQ(mgr.activeStreamCount(), 0U);
}
