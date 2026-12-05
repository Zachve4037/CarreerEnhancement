include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
)

FetchContent_MakeAvailable(googletest)

find_package(Threads REQUIRED)

add_executable(bounded_queue_test bounded_queue_test.cpp)
target_link_libraries(bounded_queue_test PRIVATE GTest::gtest_main Threads::Threads)

add_executable(matching_worker_test
    matching_worker_test.cpp
    ../src/network/matching_worker.cpp
)
target_link_libraries(matching_worker_test
    PRIVATE GTest::gtest_main matching_engine_orderbook Threads::Threads)

# Existing unit tests.
add_executable(command_parser_test
    command_parser_test.cpp
    order_book_test.cpp
    request_processor_test.cpp
    random_order_stream.h
    replay_log_test.cpp
    binary_protocol_test.cpp
    order_book_subscriber_test.cpp
)

target_link_libraries(command_parser_test
    PRIVATE
        GTest::gtest_main
        matching_engine_orderbook
        matching_engine_protocol
)

# Real TCP socket integration tests.
add_executable(tcp_gateway_integration_test
    tcp_gateway_integration_test.cpp
    ../src/network/tcp_gateway.cpp
    ../src/network/matching_worker.cpp
    token_bucket_test.cpp
)

target_link_libraries(tcp_gateway_integration_test
    PRIVATE
        GTest::gtest_main
        matching_engine_orderbook
        Threads::Threads
)

include(GoogleTest)

gtest_discover_tests(command_parser_test)
gtest_discover_tests(bounded_queue_test)
gtest_discover_tests(matching_worker_test)
gtest_discover_tests(tcp_gateway_integration_test)
