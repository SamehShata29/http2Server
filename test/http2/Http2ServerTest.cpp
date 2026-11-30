/**
 * @file Http2ServerTest.cpp
 * @brief End-to-end unit tests for Http2Server over ephemeral loopback TCP sockets.
 */

#include "Http2Server.hpp"
#include "mocks/MockHttp2Server.hpp"

#include <gtest/gtest.h>
#include <nghttp2/nghttp2.h>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unordered_map>
#include <unistd.h>
#include <vector>

namespace {

/**
 * @brief Lightweight synchronous loopback HTTP/2 (h2c) test client using libnghttp2.
 */
class LoopbackH2Client {
public:
    struct Response {
        int status {0};
        std::string contentType {};
        std::string body {};
        bool closed {false};
    };

    bool connectTo(std::uint16_t port) {
        m_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (m_fd < 0) {
            return false;
        }

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);

        if (::connect(m_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(m_fd);
            m_fd = -1;
            return false;
        }

        nghttp2_session_callbacks* cbs = nullptr;
        nghttp2_session_callbacks_new(&cbs);
        nghttp2_session_callbacks_set_on_header_callback(cbs, &onHeader);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cbs, &onDataChunk);
        nghttp2_session_callbacks_set_on_stream_close_callback(cbs, &onStreamClose);
        nghttp2_session_client_new(&m_session, cbs, this);
        nghttp2_session_callbacks_del(cbs);

        nghttp2_submit_settings(m_session, NGHTTP2_FLAG_NONE, nullptr, 0);
        m_authority = "127.0.0.1:" + std::to_string(port);
        return flushOut();
    }

    ~LoopbackH2Client() {
        close();
    }

    void close() {
        if (m_session) {
            nghttp2_session_del(m_session);
            m_session = nullptr;
        }
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }

    std::int32_t submit(std::string_view method,
                        std::string_view path,
                        std::string_view contentType = {},
                        std::string_view body = {}) {
        std::vector<nghttp2_nv> nvs {};
        auto addNv = [&](std::string_view k, std::string_view v) {
            nvs.push_back(nghttp2_nv {
                const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(k.data())),
                const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(v.data())),
                k.size(),
                v.size(),
                NGHTTP2_NV_FLAG_NONE
            });
        };

        addNv(":method", method);
        addNv(":path", path);
        addNv(":scheme", "http");
        addNv(":authority", m_authority);
        if (!contentType.empty()) {
            addNv("content-type", contentType);
        }

        nghttp2_data_provider2 prd {};
        const nghttp2_data_provider2* prdPtr = nullptr;

        if (!body.empty()) {
            auto payload = std::make_unique<ReqBody>();
            payload->data = std::string(body);
            prd.source.ptr = payload.get();
            prd.read_callback = &onReadBody;
            prdPtr = &prd;

            const std::int32_t sid =
                nghttp2_submit_request2(m_session, nullptr, nvs.data(), nvs.size(), prdPtr, nullptr);
            if (sid > 0) {
                m_reqBodies[sid] = std::move(payload);
            }
            return flushOut() ? sid : -1;
        }

        const std::int32_t sid =
            nghttp2_submit_request2(m_session, nullptr, nvs.data(), nvs.size(), nullptr, nullptr);
        return (sid > 0 && flushOut()) ? sid : -1;
    }

    bool waitForStreams(std::size_t expectedClosedCount) {
        uint8_t buf[8192];
        while (m_closedCount < expectedClosedCount) {
            const ssize_t n = ::recv(m_fd, buf, sizeof(buf), 0);
            if (n <= 0) {
                return false;
            }
            if (nghttp2_session_mem_recv2(m_session, buf, static_cast<std::size_t>(n)) < 0) {
                return false;
            }
            if (!flushOut()) {
                return false;
            }
        }
        return true;
    }

    std::unordered_map<std::int32_t, Response> responses {};

private:
    struct ReqBody {
        std::string data {};
        std::size_t offset {0};
    };

    int m_fd {-1};
    nghttp2_session* m_session {nullptr};
    std::string m_authority {};
    std::size_t m_closedCount {0};
    std::unordered_map<std::int32_t, std::unique_ptr<ReqBody>> m_reqBodies {};

    bool flushOut() {
        const uint8_t* out = nullptr;
        while (const nghttp2_ssize n = nghttp2_session_mem_send2(m_session, &out)) {
            if (n < 0) {
                return false;
            }
            if (::send(m_fd, out, static_cast<std::size_t>(n), MSG_NOSIGNAL) <= 0) {
                return false;
            }
        }
        return true;
    }

    static int onHeader(nghttp2_session*,
                        const nghttp2_frame* frame,
                        const uint8_t* name,
                        size_t namelen,
                        const uint8_t* value,
                        size_t valuelen,
                        uint8_t,
                        void* userData) {
        if (frame->hd.type != NGHTTP2_HEADERS) {
            return 0;
        }
        auto* self = static_cast<LoopbackH2Client*>(userData);
        Response& r = self->responses[frame->hd.stream_id];
        const std::string_view k(reinterpret_cast<const char*>(name), namelen);
        const std::string_view v(reinterpret_cast<const char*>(value), valuelen);
        if (k == ":status") {
            r.status = std::atoi(std::string(v).c_str());
        } else if (k == "content-type") {
            r.contentType = std::string(v);
        }
        return 0;
    }

    static int onDataChunk(nghttp2_session*,
                           uint8_t,
                           int32_t streamId,
                           const uint8_t* data,
                           size_t len,
                           void* userData) {
        auto* self = static_cast<LoopbackH2Client*>(userData);
        self->responses[streamId].body.append(reinterpret_cast<const char*>(data), len);
        return 0;
    }

    static int onStreamClose(nghttp2_session*,
                             int32_t streamId,
                             uint32_t,
                             void* userData) {
        auto* self = static_cast<LoopbackH2Client*>(userData);
        self->responses[streamId].closed = true;
        ++self->m_closedCount;
        self->m_reqBodies.erase(streamId);
        return 0;
    }

    static nghttp2_ssize onReadBody(nghttp2_session*,
                                    int32_t,
                                    uint8_t* buf,
                                    size_t length,
                                    uint32_t* dataFlags,
                                    nghttp2_data_source* source,
                                    void*) {
        auto* b = static_cast<ReqBody*>(source->ptr);
        const std::size_t rem = b->data.size() - b->offset;
        const std::size_t toCopy = std::min(length, rem);
        if (toCopy > 0) {
            std::memcpy(buf, b->data.data() + b->offset, toCopy);
            b->offset += toCopy;
        }
        if (b->offset >= b->data.size()) {
            *dataFlags |= NGHTTP2_DATA_FLAG_EOF;
        }
        return static_cast<nghttp2_ssize>(toCopy);
    }
};

struct TestAppContext {
    std::atomic<int> totalRequests {0};

    static void handleRequest(void* ctx,
                              const Http2Request& req,
                              Http2Response& resp) noexcept {
        auto* self = static_cast<TestAppContext*>(ctx);
        self->totalRequests.fetch_add(1, std::memory_order_release);

        if (req.method() == "POST") {
            resp.statusCode = 201;
            (void)resp.addHeader("content-type", "text/plain");
            const std::string reply = std::string(req.method()) + " " +
                                      std::string(req.path()) + " [" +
                                      std::string(req.authority()) + "] " +
                                      std::string(req.bodyAsStringView());
            (void)resp.setBody(reply);
            return;
        }

        resp.statusCode = 200;
        (void)resp.addHeader("content-type", "text/plain");
        const std::string reply = std::string(req.method()) + " " +
                                  std::string(req.path()) + " [" +
                                  std::string(req.authority()) + "]";
        (void)resp.setBody(reply);
    }
};

} // namespace

TEST(Http2ServerTest, UnstartedServerRejectsInvalidConfigAndNullCallback) {
    Http2ServerConfig badCfg {};
    Http2Server concreteServer(badCfg);
    IHttp2Server& server = concreteServer;

    EXPECT_FALSE(server.isRunning());
    EXPECT_EQ(server.activeConnections(), 0U);
    EXPECT_EQ(server.activeStreams(), 0U);
    EXPECT_FALSE(server.start(&TestAppContext::handleRequest, nullptr));

    Http2ServerConfig validCfg {};
    validCfg.tcpConfig.bindAddress = "127.0.0.1";
    validCfg.tcpConfig.allowEphemeralPort = true;
    Http2Server nullCbServer(validCfg);
    EXPECT_FALSE(nullCbServer.start(nullptr, nullptr));
    EXPECT_TRUE(nullCbServer.stop());

    ::testing::StrictMock<MockHttp2Server> mockServer;
    EXPECT_CALL(mockServer, isRunning()).WillOnce(::testing::Return(false));
    EXPECT_FALSE(mockServer.isRunning());
}

TEST(Http2ServerTest, EndToEndMultiplexedStreamsAndMultipleConcurrentClients) {
    Http2ServerConfig cfg {};
    cfg.tcpConfig.bindAddress = "127.0.0.1";
    cfg.tcpConfig.allowEphemeralPort = true;
    cfg.tcpConfig.maxConnections = 16;

    TestAppContext app {};
    Http2Server server(cfg);
    ASSERT_TRUE(server.start(&TestAppContext::handleRequest, &app));
    EXPECT_TRUE(server.isRunning());
    ASSERT_NE(server.localPort(), 0);

    // Send malformed HTTP/1.1 bytes on a rogue TCP socket: server must isolate & close ONLY this peer.
    {
        const int rogueFd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ASSERT_GE(rogueFd, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(server.localPort());
        ASSERT_EQ(::connect(rogueFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
        const char badMagic[] = "GET / HTTP/1.1\r\n\r\n";
        (void)::send(rogueFd, badMagic, sizeof(badMagic) - 1, MSG_NOSIGNAL);
        ::close(rogueFd);
    }

    // Two concurrent HTTP/2 clients executing multiplexed GET + POST streams simultaneously.
    LoopbackH2Client clientA {};
    LoopbackH2Client clientB {};
    ASSERT_TRUE(clientA.connectTo(server.localPort()));
    ASSERT_TRUE(clientB.connectTo(server.localPort()));

    const std::int32_t a1 = clientA.submit("GET", "/nnrf-nfm/v1/nf-instances");
    const std::int32_t a3 = clientA.submit(
        "POST", "/nsmf-pdusession/v1/sm-contexts", "application/json", R"({"dnn":"internet"})");

    const std::int32_t b1 = clientB.submit(
        "POST", "/namf-comm/v1/ue-contexts", "application/json", R"({"ueId":"imsi-001"})");

    ASSERT_EQ(a1, 1);
    ASSERT_EQ(a3, 3);
    ASSERT_EQ(b1, 1);

    ASSERT_TRUE(clientA.waitForStreams(2));
    ASSERT_TRUE(clientB.waitForStreams(1));

    const std::string expectedAuth = "127.0.0.1:" + std::to_string(server.localPort());

    EXPECT_EQ(clientA.responses[1].status, 200);
    EXPECT_EQ(clientA.responses[1].body, "GET /nnrf-nfm/v1/nf-instances [" + expectedAuth + "]");

    EXPECT_EQ(clientA.responses[3].status, 201);
    EXPECT_EQ(clientA.responses[3].body,
              "POST /nsmf-pdusession/v1/sm-contexts [" + expectedAuth + R"(] {"dnn":"internet"})");

    EXPECT_EQ(clientB.responses[1].status, 201);
    EXPECT_EQ(clientB.responses[1].body,
              "POST /namf-comm/v1/ue-contexts [" + expectedAuth + R"(] {"ueId":"imsi-001"})");

    EXPECT_EQ(app.totalRequests.load(std::memory_order_acquire), 3);
    EXPECT_EQ(server.activeStreams(), 0U);

    clientA.close();
    clientB.close();

    EXPECT_TRUE(server.stop());
    EXPECT_FALSE(server.isRunning());
}
