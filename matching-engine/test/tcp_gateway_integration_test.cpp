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
#include <utility>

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

        static GatewayConfig default_config() {
            GatewayConfig config;
            config.account_credentials.emplace(1, "test-secret-1");
            for (AccountId account = 1000; account < 1012; ++account)
                config.account_credentials.emplace(account, "test-secret-" + std::to_string(account));
            return config;
        }

        explicit TcpGatewayIntegrationTest(GatewayConfig config = default_config())
            : gateway(processor, port, std::move(config)) {}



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

        int connect_authenticated_client(AccountId account = 1,
                                         const std::string& secret = "test-secret-1") {
            const int fd = connect_client();
            send_bytes(fd, "AUTH " + std::to_string(account) + " " + secret + "\n");
            EXPECT_EQ(receive_line(fd), "OK AUTHENTICATED");
            return fd;
        }
    };

    TEST_F(TcpGatewayIntegrationTest, AcceptsValidOrder) {
        const int client = connect_authenticated_client();

        send_bytes(client, "NEW 1 1 BUY 10500 10\n");

        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, ProcessesMultipleCommandsOnOneConnection) {
        const int client = connect_authenticated_client();

        send_bytes(client, "NEW 1 1 BUY 10500 10\n"
                   "CANCEL 1 1\n");

        EXPECT_EQ(receive_line(client), "OK");
        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, HandlesCommandSplitAcrossMultipleWrites) {
        const int client = connect_authenticated_client();

        send_bytes(client, "NEW 1 1 BUY ");
        std::this_thread::sleep_for(20ms);

        send_bytes(client, "10500 10\n");

        EXPECT_EQ(receive_line(client), "OK");

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, RejectsMalformedCommand) {
        const int client = connect_authenticated_client();

        send_bytes(client, "THIS IS NOT A VALID COMMAND\n");

        const std::string response = receive_line(client);

        EXPECT_TRUE(response.starts_with("ERROR PARSE_ERROR:"))
      << "Unexpected response: " << response;

        ::close(client);
    }

    TEST_F(TcpGatewayIntegrationTest, HandlesClientDisconnectAndReconnect) {
        const int first_client = connect_client();

        ::close(first_client);

        const int second_client = connect_authenticated_client();

        send_bytes(second_client, "NEW 1 2 SELL 10600 5\n");

        EXPECT_EQ(receive_line(second_client), "OK");

        ::close(second_client);
    }

    TEST_F(TcpGatewayIntegrationTest, RejectsMessageExceedingMaximumSize) {
        const int client = connect_authenticated_client();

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
                const int client = connect_authenticated_client();

                ready_clients.fetch_add(1);

                while (!start.load()) {
                    std::this_thread::yield();
                }

                const auto request_start = std::chrono::steady_clock::now();

                const std::string command = "NEW 1 " +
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

TEST_F(TcpGatewayIntegrationTest, SlowClientDoesNotBlockOtherClients) {
    const int slow_client = connect_authenticated_client();
    send_bytes(slow_client, "NEW 1 5000 BUY ");

    std::this_thread::sleep_for(50ms);

    const int normal_client = connect_authenticated_client();
    send_bytes(normal_client, "NEW 1 5001 BUY 10500 10\n");

    pollfd client_poll{};
    client_poll.fd = normal_client;
    client_poll.events = POLLIN;
    const int ready = ::poll(&client_poll, 1, 1000);

    EXPECT_EQ(ready, 1) << "A partial command from another client blocked this client";
    if (ready == 1) EXPECT_EQ(receive_line(normal_client), "OK");

    ::close(slow_client);
    ::close(normal_client);
}

TEST_F(TcpGatewayIntegrationTest, EnforcesPerConnectionRateLimit) {
    const int client = connect_authenticated_client();

    // AUTH consumed one token, leaving nine command tokens.
    for (int i = 0; i < 9; ++i) {
        const std::string command =
                "NEW 1 " + std::to_string(1000 + i) +
                " BUY 10500 10\n";

        send_bytes(client, command);
        EXPECT_EQ(receive_line(client), "OK");
    }

    // The next immediate command must be rejected.
    send_bytes(client, "NEW 1 1009 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    // Wait for at least one token to be replenished.
    std::this_thread::sleep_for(250ms);

    send_bytes(client, "NEW 1 1010 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "OK");

    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, MalformedMessagesConsumeRateLimitTokens) {
    const int client = connect_authenticated_client();

    // AUTH plus eight valid messages consume nine tokens.
    for (int i = 0; i < 8; ++i) {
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
    send_bytes(client, "NEW 1 3008 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, RejectsUnauthenticatedCommands) {
    const int client = connect_client();
    send_bytes(client, "NEW 1 7000 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "ERROR AUTH_REQUIRED");
    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, RejectsCommandForDifferentAccount) {
    const int client = connect_authenticated_client(1, "test-secret-1");
    send_bytes(client, "NEW 1001 7001 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "ERROR ACCOUNT_ID_MISMATCH");
    ::close(client);
}

TEST(TcpGatewayConfigurationTest, RejectsInvalidRateLimitConfiguration) {
    RequestProcessor processor;

    GatewayConfig invalid_capacity;
    invalid_capacity.account_credentials.emplace(1, "secret");
    invalid_capacity.per_connection_rate_limit = RateLimitConfig{0.0, 5.0};
    EXPECT_THROW(TcpGateway(processor, 9000, invalid_capacity), std::invalid_argument);

    GatewayConfig invalid_refill;
    invalid_refill.account_credentials.emplace(1, "secret");
    invalid_refill.per_account_rate_limit = RateLimitConfig{10.0, -1.0};
    EXPECT_THROW(TcpGateway(processor, 9000, invalid_refill), std::invalid_argument);

    GatewayConfig invalid_queue_capacity;
    invalid_queue_capacity.account_credentials.emplace(1, "secret");
    invalid_queue_capacity.request_queue_capacity = 0;
    EXPECT_THROW(TcpGateway(processor, 9000, invalid_queue_capacity), std::invalid_argument);
}

class AccountRateLimitGatewayTest : public TcpGatewayIntegrationTest {
protected:
    AccountRateLimitGatewayTest()
        : TcpGatewayIntegrationTest([] {
            GatewayConfig config;
            config.per_connection_rate_limit = RateLimitConfig{20.0, 0.0};
            config.per_account_rate_limit = RateLimitConfig{2.0, 0.0};
            config.account_credentials.emplace(1, "test-secret-1");
            config.account_credentials.emplace(2, "test-secret-2");
            return config;
        }()) {}
};

TEST_F(AccountRateLimitGatewayTest, AccountLimitPersistsAcrossReconnectsAndIsPerAccount) {
    const int first = connect_authenticated_client(1, "test-secret-1");
    send_bytes(first, "NEW 1 8001 BUY 10500 1\n");
    EXPECT_EQ(receive_line(first), "OK");
    send_bytes(first, "NEW 1 8002 BUY 10500 1\n");
    EXPECT_EQ(receive_line(first), "OK");
    ::close(first);

    // Account 2 has an independent bucket.
    const int other_account = connect_authenticated_client(2, "test-secret-2");
    send_bytes(other_account, "NEW 2 8003 BUY 10500 1\n");
    EXPECT_EQ(receive_line(other_account), "OK");
    ::close(other_account);

    // Reconnecting as account 1 does not reset its account-level allowance.
    const int reconnected = connect_authenticated_client(1, "test-secret-1");
    send_bytes(reconnected, "NEW 1 8004 BUY 10500 1\n");
    EXPECT_EQ(receive_line(reconnected), "ERROR ACCOUNT_RATE_LIMIT_EXCEEDED");
    ::close(reconnected);
}

class SmallRateLimitGatewayTest : public TcpGatewayIntegrationTest {
protected:
    SmallRateLimitGatewayTest()
        : TcpGatewayIntegrationTest([] {
            GatewayConfig config;
            config.per_connection_rate_limit = RateLimitConfig{3.0, 1.0};
            config.per_account_rate_limit = RateLimitConfig{50.0, 20.0};
            config.account_credentials.emplace(1, "test-secret-1");
            return config;
        }()) {}
};

TEST_F(SmallRateLimitGatewayTest, UsesConfiguredRateLimit) {
    const int client = connect_authenticated_client();

    send_bytes(client, "NEW 1 4000 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "OK");

    send_bytes(client, "NEW 1 4001 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "OK");

    send_bytes(client, "NEW 1 4002 BUY 10500 10\n");
    EXPECT_EQ(receive_line(client), "ERROR RATE_LIMIT_EXCEEDED");

    ::close(client);
}
class OneSlotQueueGatewayTest : public TcpGatewayIntegrationTest {
protected:
    OneSlotQueueGatewayTest()
        : TcpGatewayIntegrationTest([] {
            GatewayConfig config;
            config.per_connection_rate_limit = RateLimitConfig{1000.0, 0.0};
            config.per_account_rate_limit = RateLimitConfig{1000.0, 0.0};
            config.account_credentials.emplace(1, "test-secret-1");
            config.request_queue_capacity = 1;
            return config;
        }()) {}
};

TEST_F(OneSlotQueueGatewayTest, PreservesResponseOrderWhenRequestQueueIsFull) {
    const int client = connect_authenticated_client();

    std::string batch;
    constexpr int command_count = 100;
    for (int i = 0; i < command_count; ++i) {
        // The first request creates the order. Subsequent requests either
        // encounter queue overload or deterministic duplicate-order rejection.
        batch += "NEW 1 99001 BUY 10500 1\n";
    }
    send_bytes(client, batch);

    int accepted = 0;
    int busy = 0;
    int duplicate = 0;
    for (int i = 0; i < command_count; ++i) {
        const std::string response = receive_line(client);
        if (response == "OK") ++accepted;
        else if (response == "ERROR SERVER_BUSY") ++busy;
        else if (response == "ERROR DUPLICATE_ORDER_ID") ++duplicate;
        else ADD_FAILURE() << "Unexpected response: " << response;

        if (i == 0) {
            EXPECT_EQ(response, "OK")
                << "A later immediate overload response overtook the first queued request";
        }
    }

    EXPECT_EQ(accepted, 1);
    EXPECT_EQ(accepted + busy + duplicate, command_count);
    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, HalfClosedClientStillReceivesQueuedResponses) {
    const int client = connect_authenticated_client();
    send_bytes(client, "NEW 1 99002 BUY 10500 1\n");
    ASSERT_EQ(::shutdown(client, SHUT_WR), 0);

    EXPECT_EQ(receive_line(client), "OK");
    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, DisconnectedClientCompletionIsNotSentToNextClient) {
    const int first = connect_authenticated_client();
    send_bytes(first, "NEW 1 99003 BUY 10500 1\n");
    ::close(first);

    const int second = connect_authenticated_client();
    send_bytes(second, "NEW 1 99004 BUY 10500 1\n");
    EXPECT_EQ(receive_line(second), "OK");
    ::close(second);
}
