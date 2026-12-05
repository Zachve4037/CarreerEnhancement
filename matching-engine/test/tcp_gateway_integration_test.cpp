#include "../src/network/tcp_gateway.h"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
    using namespace std::chrono_literals;

    // Find an available TCP port on the loopback interface.
    std::uint16_t find_available_port() {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);

        if (fd < 0) {
            throw std::runtime_error("socket() failed");
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;

        if (::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0) {
            ::close(fd);
            throw std::runtime_error("bind() failed");
        }

        socklen_t address_length = sizeof(address);

        if (::getsockname(fd, reinterpret_cast<sockaddr *>(&address),
                          &address_length) < 0) {
            ::close(fd);
            throw std::runtime_error("getsockname() failed");
        }

        const std::uint16_t port = ntohs(address.sin_port);
        ::close(fd);

        return port;
    }

    int connect_to_gateway(std::uint16_t port) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);

        if (fd < 0) {
            throw std::runtime_error("socket() failed");
        }

        timeval timeout{};
        timeout.tv_sec = 2;
        timeout.tv_usec = 0;

        (void) ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        if (::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) <
            0) {
            ::close(fd);
            throw std::runtime_error("connect() failed");
        }

        return fd;
    }

    void send_bytes(int fd, const std::string &data) {
        std::size_t sent_total = 0;

        while (sent_total < data.size()) {
            const ssize_t sent = ::send(fd, data.data() + sent_total,
                                        data.size() - sent_total, MSG_NOSIGNAL);

            if (sent < 0) {
                if (errno == EINTR) {
                    continue;
                }

                throw std::runtime_error("send() failed");
            }

            if (sent == 0) {
                throw std::runtime_error("send() returned zero");
            }

            sent_total += static_cast<std::size_t>(sent);
        }
    }

    std::string receive_line(int fd) {
        std::string result;
        char character{};

        while (true) {
            const ssize_t received = ::recv(fd, &character, 1, 0);

            if (received < 0) {
                if (errno == EINTR) {
                    continue;
                }

                throw std::runtime_error("recv() failed or timed out");
            }

            if (received == 0) {
                throw std::runtime_error("Connection closed unexpectedly");
            }

            if (character == '\n') {
                return result;
            }

            result.push_back(character);
        }
    }

    class TcpGatewayIntegrationTest : public ::testing::Test {
    protected:
        RequestProcessor processor;
        std::uint16_t port{find_available_port()};
        TcpGateway gateway;
        std::thread server_thread;

        explicit TcpGatewayIntegrationTest(
            RateLimitConfig config = {})
            : gateway(processor, port, config) {
        }


        void SetUp() override {
            server_thread = std::thread([this]() { gateway.run(); });

            // Wait until the server is listening.
            bool connected = false;

            for (int attempt = 0; attempt < 100; ++attempt) {
                try {
                    const int fd = connect_to_gateway(port);
                    ::close(fd);
                    connected = true;
                    break;
                } catch (const std::runtime_error &) {
                    std::this_thread::sleep_for(10ms);
                }
            }

            ASSERT_TRUE(connected) << "Gateway did not start listening";
        }

        void TearDown() override {
            gateway.stop();

            if (server_thread.joinable()) {
                server_thread.join();
            }
        }

        int connect_client() { return connect_to_gateway(port); }
    };

    TEST_F(TcpGatewayIntegrationTest, AcceptsValidOrder) {
        const int client = connect_client();

        send_bytes(client, "NEW 1 1 BUY 10500 10\n");

        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, ProcessesMultipleCommandsOnOneConnection) {
        const int client = connect_client();

        send_bytes(client, "NEW 1 1 BUY 10500 10\n"
                   "CANCEL 1 1\n");

        EXPECT_EQ(receive_line(client), "OK");
        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, HandlesCommandSplitAcrossMultipleWrites) {
        const int client = connect_client();

        send_bytes(client, "NEW 1 1 BUY ");
        std::this_thread::sleep_for(20ms);

        send_bytes(client, "10500 10\n");

        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, RejectsMalformedCommand) {
        const int client = connect_client();

        send_bytes(client, "THIS IS NOT A VALID COMMAND\n");

        const std::string response = receive_line(client);

        EXPECT_TRUE(response.starts_with("ERROR PARSE_ERROR:"))
      << "Unexpected response: " << response;

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, HandlesClientDisconnectAndReconnect) {
        const int first_client = connect_client();

        ::close(first_client);

        const int second_client = connect_client();

        send_bytes(second_client, "NEW 1 2 SELL 10600 5\n");

        EXPECT_EQ(receive_line(second_client), "OK");

        ::close(second_client);
    }

    TEST_F(TcpGatewayIntegrationTest, RejectsMessageExceedingMaximumSize) {
        const int client = connect_client();

        const std::string oversized_message(4097, 'A');

        send_bytes(client, oversized_message);

        EXPECT_EQ(receive_line(client), "ERROR MESSAGE_TOO_LONG");

        ::close(client);
    }
} // namespace

TEST_F(TcpGatewayIntegrationTest, HandlesBurstOfConcurrentClients) {
    constexpr int client_count = 12;

    std::atomic<int> ready_clients{0};
    std::atomic<bool> start{false};

    std::vector<std::string> responses(client_count);
    std::vector<long long> latencies_ms(client_count, 0);
    std::vector<std::string> errors(client_count);

    std::vector<std::thread> clients;
    clients.reserve(client_count);

    const auto test_start = std::chrono::steady_clock::now();

    for (int i = 0; i < client_count; ++i) {
        clients.emplace_back([&, i]() {
            try {
                const int client = connect_client();

                ready_clients.fetch_add(1);

                while (!start.load()) {
                    std::this_thread::yield();
                }

                const auto request_start = std::chrono::steady_clock::now();

                const std::string command = "NEW " + std::to_string(1000 + i) + " " +
                                            std::to_string(2000 + i) +
                                            " BUY 10500 10\n";

                send_bytes(client, command);
                responses[i] = receive_line(client);

                const auto request_end = std::chrono::steady_clock::now();

                latencies_ms[i] = std::chrono::duration_cast<std::chrono::milliseconds>(
                            request_end - request_start)
                        .count();

                ::close(client);
            } catch (const std::exception &error) {
                errors[i] = error.what();
            }
        });
    }

    // Wait until all clients are connected and ready.
    const auto ready_deadline = std::chrono::steady_clock::now() + 3s;

    while (ready_clients.load() < client_count &&
           std::chrono::steady_clock::now() < ready_deadline) {
        std::this_thread::sleep_for(1ms);
    }

    const bool all_ready = ready_clients.load() == client_count;

    // Release all clients at approximately the same time.
    start.store(true);

    for (auto &client: clients) {
        if (client.joinable()) {
            client.join();
        }
    }

    ASSERT_TRUE(all_ready) << "Not all clients connected before the deadline";

    for (int i = 0; i < client_count; ++i) {
        EXPECT_TRUE(errors[i].empty())
        << "Client " << i << " failed: " << errors[i];

        EXPECT_EQ(responses[i], "OK")
        << "Client " << i << " received: " << responses[i];
    }

    std::sort(latencies_ms.begin(), latencies_ms.end());

    const auto total_time = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - test_start)
            .count();

    const long long p50 = latencies_ms[client_count / 2];
    const long long p95 =
            latencies_ms[static_cast<std::size_t>(std::ceil(client_count * 0.95)) -
                         1];

    std::cout << "\n--- Gateway burst test ---\n"
            << "Clients: " << client_count << '\n'
            << "Total time: " << total_time << " ms\n"
            << "P50 response latency: " << p50 << " ms\n"
            << "P95 response latency: " << p95 << " ms\n";
}

TEST_F(TcpGatewayIntegrationTest, SlowClientBlocksOtherClients) {
    // Client A connects and starts sending a command,
    // but deliberately does not finish it.
    const int slow_client = connect_client();

    send_bytes(slow_client, "NEW 1 5000 BUY ");

    // Give the server time to enter recv() again,
    // waiting for the rest of the command.
    std::this_thread::sleep_for(100ms);

    // Client B connects and sends a complete command.
    const int normal_client = connect_client();

    send_bytes(normal_client, "NEW 1 5001 BUY 10500 10\n");

    // Check whether B receives anything while A is still connected.
    pollfd client_poll{};
    client_poll.fd = normal_client;
    client_poll.events = POLLIN;

    const int ready = ::poll(&client_poll, 1, 200);

    EXPECT_EQ(ready, 0) << "Expected the slow client to block the gateway, "
                         "but the second client received data";

    // Disconnect A. The server should now leave handle_client()
    // and accept B.
    ::close(slow_client);

    EXPECT_EQ(receive_line(normal_client), "OK");

    ::close(normal_client);
}


TEST_F(TcpGatewayIntegrationTest, EnforcesPerConnectionRateLimit) {
    const int client = connect_client();

    // Consume all 10 initial tokens.
    for (int i = 0; i < 10; ++i) {
        const std::string command =
                "NEW 1 " + std::to_string(1000 + i) +
                " BUY 10500 10\n";

        send_bytes(client, command);
        EXPECT_EQ(receive_line(client), "OK");
    }

    // The eleventh immediate message must be rejected.
    send_bytes(client, "NEW 1 1010 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    // Wait for at least one token to be replenished.
    std::this_thread::sleep_for(250ms);

    send_bytes(client, "NEW 1 1011 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "OK");

    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, MalformedMessagesConsumeRateLimitTokens) {
    const int client = connect_client();

    // Nine valid messages consume nine tokens.
    for (int i = 0; i < 9; ++i) {
        const std::string command =
                "NEW 1 " + std::to_string(3000 + i) +
                " BUY 10500 10\n";

        send_bytes(client, command);
        EXPECT_EQ(receive_line(client), "OK");
    }

    // The malformed command consumes the tenth token.
    send_bytes(client, "INVALID COMMAND\n");

    EXPECT_TRUE(
        receive_line(client).starts_with("ERROR PARSE_ERROR:"));

    // No tokens remain.
    send_bytes(client, "NEW 1 3010 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    ::close(client);
}

TEST(TcpGatewayConfigurationTest, RejectsInvalidRateLimitConfiguration) {
    RequestProcessor processor;

    EXPECT_THROW(
        TcpGateway(processor, 9000, RateLimitConfig{0.0, 5.0}),
        std::invalid_argument);

    EXPECT_THROW(
        TcpGateway(processor, 9000, RateLimitConfig{10.0, -1.0}),
        std::invalid_argument);
}

class SmallRateLimitGatewayTest : public TcpGatewayIntegrationTest {
protected:
    SmallRateLimitGatewayTest()
        : TcpGatewayIntegrationTest(RateLimitConfig{2.0, 1.0}) {
    }
};

TEST_F(SmallRateLimitGatewayTest, UsesConfiguredRateLimit) {
    const int client = connect_client();

    send_bytes(client, "NEW 1 4000 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "OK");

    send_bytes(client, "NEW 1 4001 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "OK");

    send_bytes(client, "NEW 1 4002 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    ::close(client);
}