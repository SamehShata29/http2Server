/**
 * @file nghttp2EngineTest.cpp
 * @brief Unit tests for server-side NgHttp2Engine verifying lifecycle, guards, framing, multiplexing, and fragmentation.
 */

#include "nghttp2/nghttp2EngineTest.hpp"
#include "mocks/MockHttp2Engine.hpp"

#include <array>
#include <string>
#include <vector>

namespace {

constexpr std::array<Http2HeaderField, 2> makeDefaultResponseHeaders(std::string_view status = "200") {
    return {{
        {":status", status},
        {"content-type", "application/json"},
    }};
}

} // namespace

TEST_F(NgHttp2EngineTest, UninitializedStateRejectsAllOperations) {
    EXPECT_FALSE(engine.isAlive());
    EXPECT_EQ(engine.listener(), nullptr);

    const auto headers = makeDefaultResponseHeaders();
    EXPECT_FALSE(engine.submitResponse(1, headers.data(), headers.size()));

    const std::byte sample {0x00};
    EXPECT_FALSE(engine.feedData(&sample, 1));

    const std::byte* outData = reinterpret_cast<const std::byte*>(0x1);
    EXPECT_EQ(engine.popOutboundData(outData), 0U);
    EXPECT_EQ(outData, nullptr);
}

TEST_F(NgHttp2EngineTest, InitFailsWhenListenerIsNull) {
    EXPECT_FALSE(engine.init(nullptr));
    EXPECT_FALSE(engine.isAlive());
    EXPECT_EQ(engine.listener(), nullptr);
}

TEST_F(NgHttp2EngineTest, InitQueuesInitialServerSettingsFrame) {
    ASSERT_TRUE(engine.init(&listener));
    EXPECT_TRUE(engine.isAlive());
    EXPECT_EQ(engine.listener(), &listener);

    const std::byte* out = nullptr;
    const std::size_t len = engine.popOutboundData(out);

    // Server connection preface starts directly with a 9-byte HTTP/2 SETTINGS frame header (type == 0x04).
    ASSERT_GE(len, 9U);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(static_cast<std::uint8_t>(out[3]), 0x04U);
}

TEST_F(NgHttp2EngineTest, RejectsInvalidClientConnectionPrefaceMagic) {
    ASSERT_TRUE(engine.init(&listener));
    constexpr std::string_view kHttp1Request = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    EXPECT_FALSE(engine.feedData(
        reinterpret_cast<const std::byte*>(kHttp1Request.data()), kHttp1Request.size()));
}

TEST_F(NgHttp2EngineTest, SubmitResponseValidatesArguments) {
    ASSERT_TRUE(engine.init(&listener));
    const auto headers = makeDefaultResponseHeaders();

    EXPECT_FALSE(engine.submitResponse(0, headers.data(), headers.size()));
    EXPECT_FALSE(engine.submitResponse(-1, headers.data(), headers.size()));
    EXPECT_FALSE(engine.submitResponse(1, nullptr, headers.size()));
    EXPECT_FALSE(engine.submitResponse(1, headers.data(), 0));
    EXPECT_FALSE(engine.submitResponse(1, headers.data(), headers.size(), nullptr, 16));
}

TEST_F(NgHttp2EngineTest, GetRoundTripDecodesRequestAndSendsResponse) {
    ASSERT_TRUE(engine.init(&listener));
    listener.autoResponderEngine = &engine;
    listener.autoStatus = "200";
    listener.autoHeaders = {
        {"content-type", "application/json"},
        {"x-nf-id", "smf-01"}
    };
    listener.autoBody = R"({"healthy":true})";

    const std::int32_t sid = client.submitRequest("GET", "/api/v1/health");
    ASSERT_EQ(sid, 1);

    exchangeFrames();

    ASSERT_TRUE(listener.streams.contains(1));
    const RecordedServerStreamEvents& reqEv = listener.streams.at(1);
    EXPECT_TRUE(reqEv.began);
    EXPECT_TRUE(reqEv.requestCompleted);
    EXPECT_TRUE(reqEv.closed);
    EXPECT_EQ(reqEv.errorCode, 0U);
    EXPECT_EQ(reqEv.findHeader(":method"), "GET");
    EXPECT_EQ(reqEv.findHeader(":path"), "/api/v1/health");

    ASSERT_TRUE(client.responses.contains(1));
    const auto& resp = client.responses.at(1);
    EXPECT_TRUE(resp.closed);
    EXPECT_EQ(resp.errorCode, 0U);
    EXPECT_EQ(resp.findHeader(":status"), "200");
    EXPECT_EQ(resp.findHeader("content-type"), "application/json");
    EXPECT_EQ(resp.findHeader("x-nf-id"), "smf-01");
    EXPECT_EQ(resp.body, R"({"healthy":true})");
}

TEST_F(NgHttp2EngineTest, PostResponseCopiesTransientBodySafelyBeforeStreaming) {
    ASSERT_TRUE(engine.init(&listener));
    // Disable auto-responder so we manually submit a transient stack/local payload.
    listener.autoResponderEngine = nullptr;

    const std::string reqPayload = R"({"dnn":"internet","sst":1})";
    const std::int32_t sid = client.submitRequest(
        "POST", "/nsmf-pdusession/v1/sm-contexts", reqPayload, {{"content-type", "application/json"}});
    ASSERT_EQ(sid, 1);

    pumpServerToClient();
    pumpClientToServer();

    ASSERT_TRUE(listener.streams.contains(1));
    ASSERT_TRUE(listener.streams.at(1).requestCompleted);
    EXPECT_EQ(listener.streams.at(1).body, reqPayload);

    const std::string expectedReply = R"({"smContextRef":"urn:uuid:1234-5678"})";
    {
        std::string transientReply = expectedReply;
        const auto hdrs = makeDefaultResponseHeaders("201");
        ASSERT_TRUE(engine.submitResponse(
            1,
            hdrs.data(),
            hdrs.size(),
            reinterpret_cast<const std::byte*>(transientReply.data()),
            transientReply.size()));
        std::fill(transientReply.begin(), transientReply.end(), 'X');
    }

    exchangeFrames();

    ASSERT_TRUE(client.responses.contains(1));
    EXPECT_TRUE(client.responses.at(1).closed);
    EXPECT_EQ(client.responses.at(1).findHeader(":status"), "201");
    EXPECT_EQ(client.responses.at(1).body, expectedReply);
}

TEST_F(NgHttp2EngineTest, SupportsResponseHeaderListsLargerThanStackFastPath) {
    ASSERT_TRUE(engine.init(&listener));
    listener.autoResponderEngine = &engine;
    listener.autoHeaders.clear();
    for (int i = 0; i < 36; ++i) {
        listener.autoHeaders.emplace_back("x-custom-hdr-" + std::to_string(i), "val-" + std::to_string(i));
    }

    ASSERT_EQ(client.submitRequest("GET", "/many-headers"), 1);
    exchangeFrames();

    ASSERT_TRUE(client.responses.contains(1));
    // 1 (:status) + 36 custom headers = 37 headers
    EXPECT_EQ(client.responses.at(1).headers.size(), 37U);
    EXPECT_TRUE(client.responses.at(1).closed);
}

TEST_F(NgHttp2EngineTest, MultiplexesConcurrentInFlightClientStreams) {
    ASSERT_TRUE(engine.init(&listener));
    listener.autoResponderEngine = &engine;
    listener.echoRequestBody = true;

    const std::string b1 = "payload-stream-one";
    const std::string b3 = "payload-stream-three";

    ASSERT_EQ(client.submitRequest("POST", "/echo", b1), 1);
    ASSERT_EQ(client.submitRequest("POST", "/echo", b3), 3);

    exchangeFrames();

    ASSERT_TRUE(client.responses.contains(1));
    ASSERT_TRUE(client.responses.contains(3));
    EXPECT_EQ(client.responses.at(1).body, b1);
    EXPECT_EQ(client.responses.at(3).body, b3);
    EXPECT_TRUE(client.responses.at(1).closed);
    EXPECT_TRUE(client.responses.at(3).closed);
}

TEST_F(NgHttp2EngineTest, ReassemblesClientFramesFedByteByByte) {
    ASSERT_TRUE(engine.init(&listener));
    listener.autoResponderEngine = &engine;
    listener.echoRequestBody = true;

    ASSERT_EQ(client.submitRequest("POST", "/frag", "fragmented-client-body"), 1);

    pumpServerToClient();

    const std::vector<std::byte> wireBytes = client.popToServer();
    ASSERT_FALSE(wireBytes.empty());
    for (const std::byte singleByte : wireBytes) {
        ASSERT_TRUE(engine.feedData(&singleByte, 1));
    }

    exchangeFrames();

    ASSERT_TRUE(client.responses.contains(1));
    EXPECT_TRUE(client.responses.at(1).closed);
    EXPECT_EQ(client.responses.at(1).body, "fragmented-client-body");
}

TEST_F(NgHttp2EngineTest, ResetClearsSessionAndFreesInFlightResponseBodies) {
    ASSERT_TRUE(engine.init(&listener));
    ASSERT_EQ(client.submitRequest("GET", "/pending"), 1);
    pumpServerToClient();
    pumpClientToServer();

    const auto hdrs = makeDefaultResponseHeaders("200");
    const std::string body(32768, 'A');
    ASSERT_TRUE(engine.submitResponse(
        1, hdrs.data(), hdrs.size(), reinterpret_cast<const std::byte*>(body.data()), body.size()));

    // Reset before draining outbound DATA frames: must release StreamBodyBuffer cleanly.
    engine.reset();
    EXPECT_FALSE(engine.isAlive());
    EXPECT_EQ(engine.listener(), nullptr);

    ASSERT_TRUE(engine.init(&listener));
    EXPECT_TRUE(engine.isAlive());
}

TEST_F(NgHttp2EngineTest, WorksWithGoogleMockInterfaces) {
    ::testing::StrictMock<MockHttp2Engine> mockEngine;
    ::testing::NiceMock<MockHttp2EngineListener> mockListener;

    EXPECT_CALL(mockEngine, init(&mockListener)).WillOnce(::testing::Return(true));
    EXPECT_CALL(mockEngine, isAlive()).WillOnce(::testing::Return(true));

    EXPECT_TRUE(mockEngine.init(&mockListener));
    EXPECT_TRUE(mockEngine.isAlive());
}
