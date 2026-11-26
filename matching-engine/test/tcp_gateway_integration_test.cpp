//
// Created by zachvem on 26-Nov-26.
//
#include "../src/network/tcp_gateway.h"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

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

    if (::bind(fd, reinterpret_cast<sockaddr*>(&address),
               sizeof(address)) < 0) {
        ::close(fd);
        throw std::runtime_error("bind() failed");
    }

    socklen_t address_length = sizeof(address);

    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address),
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

    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                       &timeout, sizeof(timeout));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&address),
                  sizeof(address)) < 0) {
        ::close(fd);
        throw std::runtime_error("connect() failed");
    }

    return fd;
}

void send_bytes(int fd, const std::string& data) {
    std::size_t sent_total = 0;

    while (sent_total < data.size()) {
        const ssize_t sent = ::send(
            fd,
            data.data() + sent_total,
            data.size() - sent_total,
            MSG_NOSIGNAL
        );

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
    TcpGateway gateway{processor, port};
    std::thread server_thread;

    void SetUp() override {
        server_thread = std::thread([this]() {
            gateway.run();
        });

        // Wait until the server is listening.
        bool connected = false;

        for (int attempt = 0; attempt < 100; ++attempt) {
            try {
                const int fd = connect_to_gateway(port);
                ::close(fd);
                connected = true;
                break;
            } catch (const std::runtime_error&) {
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

    int connect_client() {
        return connect_to_gateway(port);
    }
};

TEST_F(TcpGatewayIntegrationTest, AcceptsValidOrder) {
    const int client = connect_client();

    send_bytes(client, "NEW 1 BUY 10500 10\n");

    EXPECT_EQ(receive_line(client), "OK");

    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, ProcessesMultipleCommandsOnOneConnection) {
    const int client = connect_client();

    send_bytes(
        client,
        "NEW 1 BUY 10500 10\n"
        "CANCEL 1\n"
    );

    EXPECT_EQ(receive_line(client), "OK");
    EXPECT_EQ(receive_line(client), "OK");

    ::close(client);
}

TEST_F(TcpGatewayIntegrationTest, HandlesCommandSplitAcrossMultipleWrites) {
    const int client = connect_client();

    send_bytes(client, "NEW 1 BUY ");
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

    // Disconnect without sending anything.
    ::close(first_client);

    // The server should accept another client.
    const int second_client = connect_client();

    send_bytes(second_client, "NEW 2 SELL 10600 5\n");

    EXPECT_EQ(receive_line(second_client), "OK");

    ::close(second_client);
}

TEST_F(TcpGatewayIntegrationTest, RejectsMessageExceedingMaximumSize) {
    const int client = connect_client();

    const std::string oversized_message(4097, 'A');

    send_bytes(client, oversized_message);

    EXPECT_EQ(
        receive_line(client),
        "ERROR MESSAGE_TOO_LONG"
    );

    ::close(client);
}

} // namespace
