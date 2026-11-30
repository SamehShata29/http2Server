#ifndef MOCK_HTTP2_SERVER_HPP_
#define MOCK_HTTP2_SERVER_HPP_

#include "IHttp2Server.hpp"

#include <gmock/gmock.h>

#include <cstddef>

/**
 * @file MockHttp2Server.hpp
 * @brief GoogleMock test double for IHttp2Server.
 */

class MockHttp2Server : public IHttp2Server {
public:
    ~MockHttp2Server() override = default;

    MOCK_METHOD(bool,
                start,
                (RequestCallback callback, void* userContext),
                (noexcept, override));

    MOCK_METHOD(bool, isRunning, (), (const, noexcept, override));

    MOCK_METHOD(std::size_t, activeConnections, (), (const, noexcept, override));

    MOCK_METHOD(std::size_t, activeStreams, (), (const, noexcept, override));

    MOCK_METHOD(bool, stop, (), (noexcept, override));
};

#endif // MOCK_HTTP2_SERVER_HPP_
