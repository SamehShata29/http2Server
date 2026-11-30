/**
 * @file Http2ModelsTest.cpp
 * @brief Unit tests for Http2ServerConfig, Http2Request, and Http2Response.
 */

#include "Http2Request.hpp"
#include "Http2Response.hpp"
#include "Http2ServerConfig.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <string_view>

TEST(Http2ServerConfigTest, ValidatesEndpointConfiguration) {
    Http2ServerConfig cfg {};
    EXPECT_FALSE(cfg.isValid());

    cfg.tcpConfig.bindAddress = "127.0.0.1";
    cfg.tcpConfig.port = 8080;
    EXPECT_TRUE(cfg.isValid());
}

TEST(Http2RequestTest, PseudoHeadersArenaBodyAccumulationAndReset) {
    Http2Request req {};
    req.reserve(1024, 2048);
    req.reset(5);

    EXPECT_EQ(req.streamId, 5);
    EXPECT_TRUE(req.method().empty());
    EXPECT_TRUE(req.path().empty());
    EXPECT_EQ(req.headerCount(), 0U);
    EXPECT_EQ(req.bodySize(), 0U);

    EXPECT_TRUE(req.setMethod("POST"));
    EXPECT_TRUE(req.setPath("/nsmf-pdusession/v1/sm-contexts"));
    EXPECT_TRUE(req.setScheme("http"));
    EXPECT_TRUE(req.setAuthority("127.0.0.1:8080"));

    EXPECT_TRUE(req.appendHeader("content-type", "application/json"));
    EXPECT_TRUE(req.appendHeader("3gpp-sbi-max-rsp-time", "1000"));
    ASSERT_EQ(req.headerCount(), 2U);

    EXPECT_EQ(req.method(), "POST");
    EXPECT_EQ(req.path(), "/nsmf-pdusession/v1/sm-contexts");
    EXPECT_EQ(req.scheme(), "http");
    EXPECT_EQ(req.authority(), "127.0.0.1:8080");
    EXPECT_EQ(req.headerAt(0).name, "content-type");
    EXPECT_EQ(req.headerAt(0).value, "application/json");
    EXPECT_EQ(req.findHeader("3gpp-sbi-max-rsp-time"), "1000");
    EXPECT_TRUE(req.findHeader("missing").empty());
    EXPECT_TRUE(req.headerAt(2).name.empty());

    const std::string c1 = R"({"supi":"imsi-00101",)";
    const std::string c2 = R"("pduSessionId":1})";
    EXPECT_TRUE(req.appendBody(nullptr, 0));
    EXPECT_TRUE(req.appendBody(reinterpret_cast<const std::byte*>(c1.data()), c1.size()));
    EXPECT_TRUE(req.appendBody(reinterpret_cast<const std::byte*>(c2.data()), c2.size()));
    EXPECT_EQ(req.bodyAsStringView(), R"({"supi":"imsi-00101","pduSessionId":1})");

    while (req.headerCount() < Http2Request::kMaxHeaders) {
        EXPECT_TRUE(req.appendHeader("x-k", "v"));
    }
    EXPECT_FALSE(req.appendHeader("x-overflow", "1"));

    req.reset(9);
    EXPECT_EQ(req.streamId, 9);
    EXPECT_TRUE(req.method().empty());
    EXPECT_TRUE(req.path().empty());
    EXPECT_EQ(req.headerCount(), 0U);
    EXPECT_EQ(req.bodySize(), 0U);
}

TEST(Http2ResponseTest, HeadersCopiedAndStaticBodyAndReset) {
    Http2Response resp {};
    resp.reserve(1024, 2048);

    EXPECT_EQ(resp.statusCode, 200);
    EXPECT_EQ(resp.headerCount(), 0U);
    EXPECT_EQ(resp.bodySize(), 0U);

    for (std::size_t i = 0; i < Http2Response::kMaxCustomHeaders; ++i) {
        EXPECT_TRUE(resp.addHeader("x-hdr", "val"));
    }
    EXPECT_EQ(resp.headerCount(), Http2Response::kMaxCustomHeaders);
    EXPECT_FALSE(resp.addHeader("x-overflow", "1"));

    {
        std::string localPayload = R"({"result":"created"})";
        EXPECT_TRUE(resp.setBody(localPayload));
        std::fill(localPayload.begin(), localPayload.end(), 'Z');
    }
    EXPECT_EQ(resp.bodyAsStringView(), R"({"result":"created"})");

    constexpr std::string_view kStaticJson = R"({"static":true})";
    resp.setBodyStatic(kStaticJson);
    EXPECT_EQ(resp.bodyAsStringView(), kStaticJson);

    resp.statusCode = 201;
    resp.reset();
    EXPECT_EQ(resp.statusCode, 200);
    EXPECT_EQ(resp.headerCount(), 0U);
    EXPECT_EQ(resp.bodySize(), 0U);
}
