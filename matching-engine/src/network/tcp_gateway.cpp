#include "tcp_gateway.h"

#include "../../../src/7_week_networking_and_protocol_framing/frame.h"
#include "../orderbook/command_parser.h"
#include "token_bucket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <stdexcept>
#include <unistd.h>
#include <variant>
#include <poll.h>
#include <cmath>

namespace {
    const char *request_error_message(RequestError error) noexcept {
        switch (error) {
            case RequestError::None:
                return "NONE";
            case RequestError::InvalidRequestId:
                return "INVALID_REQUEST_ID";
            case RequestError::DuplicateRequestIdWithDifferentPayload:
                return "DUPLICATE_REQUEST_ID";
            case RequestError::OutOfOrderCommand:
                return "OUT_OF_ORDER_COMMAND";
            case RequestError::InvalidOrderId:
                return "INVALID_ORDER_ID";
            case RequestError::InvalidSide:
                return "INVALID_SIDE";
            case RequestError::InvalidPrice:
                return "INVALID_PRICE";
            case RequestError::InvalidQuantity:
                return "INVALID_QUANTITY";
            case RequestError::DuplicateOrderId:
                return "DUPLICATE_ORDER_ID";
            case RequestError::UnknownOrder:
                return "UNKNOWN_ORDER";
            case RequestError::ReplacementFailed:
                return "REPLACEMENT_FAILED";
            case RequestError::InvalidAccountId:
                return "INVALID_ACCOUNT_ID";
        }

        return "UNKNOWN_ERROR";
    }
} // namespace

TcpGateway::TcpGateway(RequestProcessor &processor, std::uint16_t port, RateLimitConfig rate_limit)
    : processor_(processor), port_(port), rate_limit_(rate_limit) {
    if (!std::isfinite(rate_limit_.capacity) ||
        !std::isfinite(rate_limit_.refill_rate) ||
        rate_limit_.capacity <= 0.0 ||
        rate_limit_.refill_rate < 0.0) {
        throw std::invalid_argument("Invalid rate limit configuration");
    }
}

void TcpGateway::run() {
    stop_requested_.store(false);
    const int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd < 0) {
        throw std::runtime_error("socket() failed: " +
                                 std::string(std::strerror(errno)));
    }

    try {
        int reuse_address = 1;

        if (::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_address,
                         sizeof(reuse_address)) < 0) {
            throw std::runtime_error("setsockopt() failed");
        }

        sockaddr_in server_address{};
        server_address.sin_family = AF_INET;
        server_address.sin_port = htons(port_);

        if (::inet_pton(AF_INET, "127.0.0.1", &server_address.sin_addr) != 1) {
            throw std::runtime_error("inet_pton() failed");
        }

        if (::bind(server_fd, reinterpret_cast<sockaddr *>(&server_address),
                   sizeof(server_address)) < 0) {
            throw std::runtime_error("bind() failed: " +
                                     std::string(std::strerror(errno)));
        }

        if (::listen(server_fd, 16) < 0) {
            throw std::runtime_error("listen() failed: " +
                                     std::string(std::strerror(errno)));
        }

        while (!stop_requested_.load()) {
            pollfd server_poll{};
            server_poll.fd = server_fd;
            server_poll.events = POLLIN;

            const int ready = ::poll(&server_poll, 1, 100);

            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }

                throw std::runtime_error("poll() failed: " +
                                         std::string(std::strerror(errno)));
            }

            if (ready == 0) {
                continue;
            }

            if ((server_poll.revents & POLLIN) == 0) {
                continue;
            }

            const int client_fd = ::accept(server_fd, nullptr, nullptr);

            if (client_fd < 0) {
                if (errno == EINTR) {
                    continue;
                }

                throw std::runtime_error("accept() failed: " +
                                         std::string(std::strerror(errno)));
            }

            handle_client(client_fd);
            ::close(client_fd);
        }
    } catch (...) {
        ::close(server_fd);
        throw;
    }
}

void TcpGateway::handle_client(int client_fd) {
    char buffer[1024];
    std::string pending_data;
    // Each client connection gets its own independent rate limit.
    TokenBucket rate_limiter{
        rate_limit_.capacity,
        rate_limit_.refill_rate
    };

    while (true) {
        const ssize_t received =
                ::recv(client_fd, buffer, sizeof(buffer), 0);

        if (received == 0) {
            return;
        }

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }

        for (ssize_t i = 0; i < received; ++i) {
            const char character = buffer[i];

            if (character == '\n') {
                if (!pending_data.empty() && pending_data.back() == '\r') {
                    pending_data.pop_back();
                }

                // Every complete message consumes a token,
                // including messages that later fail parsing.
                if (!rate_limiter.try_consume()) {
                    if (!send_all(client_fd, "ERROR RATE_LIMIT_EXCEEDED\n")) {
                        return;
                    }

                    pending_data.clear();
                    continue;
                }

                if (!process_line(client_fd, pending_data)) {
                    return;
                }

                pending_data.clear();
                continue;
            }

            pending_data.push_back(character);

            if (pending_data.size() > max_message_size) {
                (void) send_all(client_fd, "ERROR MESSAGE_TOO_LONG\n");
                return;
            }
        }
    }
}


bool TcpGateway::process_line(int client_fd, const std::string &line) {
    const CommandResult parsed = parse_command(line);

    if (const auto *error = std::get_if<CommandError>(&parsed)) {
        const std::string response =
                "ERROR PARSE_ERROR: " + std::string(error_message(*error)) + "\n";

        return send_all(client_fd, response);
    }

    const Command &command = std::get<Command>(parsed);

    const ClientRequest request = std::visit(
        [](const auto &parsed_command) -> ClientRequest {
            return parsed_command;
        },
        command);

    const RequestResult result = processor_.process(next_requeist_id_++, request);

    if (!result.accepted) {
        const std::string response =
                "ERROR " + std::string(request_error_message(result.error)) + "\n";

        return send_all(client_fd, response);
    }

    return send_all(client_fd, "OK\n");
}

bool TcpGateway::send_all(int socket_fd, std::string_view message) {
    std::size_t total_sent = 0;

    while (total_sent < message.size()) {
        const ssize_t sent = ::send(socket_fd, message.data() + total_sent,
                                    message.size() - total_sent, MSG_NOSIGNAL);

        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }

        if (sent == 0) {
            return false;
        }

        total_sent += static_cast<std::size_t>(sent);
    }

    return true;
}

void TcpGateway::stop() noexcept { stop_requested_.store(true); }
