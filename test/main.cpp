/**
 * @file main.cpp
 * @brief GoogleMock / GoogleTest entry point for HTTP/2 server unit tests.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

int main(int argc, char** argv) {
    ::testing::InitGoogleMock(&argc, argv);
    return RUN_ALL_TESTS();
}
