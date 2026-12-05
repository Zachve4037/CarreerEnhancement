#include "tcp_gateway.h"

#include "token_bucket.h"
#include "../orderbook/command_parser.h"

#include <arpa/inet.h>
#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <sstream>
#include <unordered_map>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

namespace {

const char* request_error_message(RequestError error) noexcept {
    switch (error) {
    case RequestError::None: return "NONE";
    case RequestError::InvalidRequestId: return "INVALID_REQUEST_ID";
    case RequestError::DuplicateRequestIdWithDifferentPayload: return "DUPLICATE_REQUEST_ID";
    case RequestError::OutOfOrderCommand: return "OUT_OF_ORDER_COMMAND";
    case RequestError::InvalidOrderId: return "INVALID_ORDER_ID";
    case RequestError::InvalidSide: return "INVALID_SIDE";
    case RequestError::InvalidPrice: return "INVALID_PRICE";
    case RequestError::InvalidQuantity: return "INVALID_QUANTITY";
    case RequestError::DuplicateOrderId: return "DUPLICATE_ORDER_ID";
    case RequestError::UnknownOrder: return "UNKNOWN_ORDER";
    case RequestError::ReplacementFailed: return "REPLACEMENT_FAILED";
    case RequestError::InvalidAccountId: return "INVALID_ACCOUNT_ID";
    case RequestError::AccountOwnershipViolation: return "ACCOUNT_OWNERSHIP_VIOLATION";
    case RequestError::MaxOrderSizeExceeded: return "MAX_ORDER_SIZE_EXCEEDED";
    case RequestError::PositionLimitExceeded: return "POSITION_LIMIT_EXCEEDED";
    }
    return "UNKNOWN_ERROR";
}

bool set_non_blocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool parse_auth_line(const std::string& line, AccountId& account_id,
                     std::string& credential) {
    std::istringstream input(line);
    std::string command;
    std::string account_text;
    std::string extra;
    if (!(input >> command >> account_text >> credential) || (input >> extra) || command != "AUTH") {
        return false;
    }
    const auto [end, error] = std::from_chars(
        account_text.data(), account_text.data() + account_text.size(), account_id);
    return error == std::errc{} && end == account_text.data() + account_text.size() && account_id != 0;
}

} // namespace

struct ClientSession {
    explicit ClientSession(int socket, const RateLimitConfig& limits)
        : fd(socket), connection_limiter(limits.capacity, limits.refill_rate) {}

    int fd;
    std::string input;
    std::string output;
    std::size_t output_offset{0};
    bool close_after_write{false};
    std::optional<AccountId> account_id;
    TokenBucket connection_limiter;
    TokenBucket* account_limiter{nullptr};
};

TcpGateway::TcpGateway(RequestProcessor& processor, std::uint16_t port,
                       GatewayConfig config)
    : processor_(processor), port_(port), config_(std::move(config)) {
    const auto valid_limit = [](const RateLimitConfig& limit) {
        return std::isfinite(limit.capacity) && std::isfinite(limit.refill_rate) &&
               limit.capacity >= 1.0 && limit.refill_rate >= 0.0;
    };
    if (!valid_limit(config_.per_connection_rate_limit) ||
        !valid_limit(config_.per_account_rate_limit)) {
        throw std::invalid_argument("Invalid rate limit configuration");
    }
    if (config_.max_connections == 0) {
        throw std::invalid_argument("max_connections must be greater than zero");
    }
    for (const auto& [account, secret] : config_.account_credentials) {
        if (account == 0 || secret.empty()) {
            throw std::invalid_argument("Account IDs and credentials must be non-empty");
        }
        account_limiters_.emplace(account, std::make_unique<TokenBucket>(
            config_.per_account_rate_limit.capacity,
            config_.per_account_rate_limit.refill_rate));
    }
}

bool TcpGateway::queue_response(ClientSession& client, std::string response) {
    const std::size_t pending = client.output.size() - client.output_offset;
    if (pending + response.size() > max_output_size) {
        return false;
    }
    if (client.output_offset != 0) {
        client.output.erase(0, client.output_offset);
        client.output_offset = 0;
    }
    client.output += std::move(response);
    return true;
}

bool TcpGateway::flush_output(ClientSession& client) {
    while (client.output_offset < client.output.size()) {
        const ssize_t sent = ::send(client.fd,
            client.output.data() + client.output_offset,
            client.output.size() - client.output_offset, MSG_NOSIGNAL);
        if (sent > 0) {
            client.output_offset += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
        return false;
    }
    client.output.clear();
    client.output_offset = 0;
    return true;
}

bool TcpGateway::process_line(ClientSession& client, const std::string& line) {
    if (!client.connection_limiter.try_consume()) {
        return queue_response(client, "ERROR RATE_LIMIT_EXCEEDED\n");
    }

    if (!client.account_id) {
        AccountId account_id{};
        std::string credential;
        if (!parse_auth_line(line, account_id, credential)) {
            return queue_response(client, "ERROR AUTH_REQUIRED\n");
        }
        const auto found = config_.account_credentials.find(account_id);
        if (found == config_.account_credentials.end() || found->second != credential) {
            return queue_response(client, "ERROR AUTH_FAILED\n");
        }
        client.account_id = account_id;
        client.account_limiter = account_limiters_.at(account_id).get();
        return queue_response(client, "OK AUTHENTICATED\n");
    }

    if (line.starts_with("AUTH ")) {
        return queue_response(client, "ERROR ALREADY_AUTHENTICATED\n");
    }
    if (client.account_limiter == nullptr || !client.account_limiter->try_consume()) {
        return queue_response(client, "ERROR ACCOUNT_RATE_LIMIT_EXCEEDED\n");
    }

    const CommandResult parsed = parse_command(line);
    if (const auto* error = std::get_if<CommandError>(&parsed)) {
        return queue_response(client,
            "ERROR PARSE_ERROR: " + std::string(error_message(*error)) + "\n");
    }

    const Command& command = std::get<Command>(parsed);
    const AccountId session_account = *client.account_id;
    const bool command_account_matches = std::visit(
        [session_account](const auto& value) { return value.account_id == session_account; },
        command);
    if (!command_account_matches) {
        return queue_response(client, "ERROR ACCOUNT_ID_MISMATCH\n");
    }

    const ClientRequest request = std::visit(
        [](const auto& value) -> ClientRequest { return value; }, command);
    const RequestResult result = processor_.process(next_request_id_++, request);
    if (!result.accepted) {
        return queue_response(client,
            "ERROR " + std::string(request_error_message(result.error)) + "\n");
    }
    return queue_response(client, "OK\n");
}

void TcpGateway::run() {
    stop_requested_.store(false);
    const int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        throw std::runtime_error("socket() failed: " + std::string(std::strerror(errno)));
    }

    std::vector<std::unique_ptr<ClientSession>> clients;
    try {
        int reuse_address = 1;
        if (::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_address,
                         sizeof(reuse_address)) < 0) {
            throw std::runtime_error("setsockopt() failed");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port_);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(server_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
            throw std::runtime_error("bind() failed: " + std::string(std::strerror(errno)));
        }
        if (::listen(server_fd, static_cast<int>(config_.max_connections)) < 0 ||
            !set_non_blocking(server_fd)) {
            throw std::runtime_error("listen/non-blocking setup failed: " +
                                     std::string(std::strerror(errno)));
        }

        while (!stop_requested_.load()) {
            std::vector<pollfd> poll_fds;
            poll_fds.reserve(clients.size() + 1);
            poll_fds.push_back({server_fd, POLLIN, 0});
            for (const auto& client : clients) {
                short events = POLLIN;
                if (client->output_offset < client->output.size()) events |= POLLOUT;
                poll_fds.push_back({client->fd, events, 0});
            }

            const int ready = ::poll(poll_fds.data(), poll_fds.size(), 100);
            if (ready < 0) {
                if (errno == EINTR) continue;
                throw std::runtime_error("poll() failed: " + std::string(std::strerror(errno)));
            }

            if (poll_fds[0].revents & POLLIN) {
                while (true) {
                    const int fd = ::accept(server_fd, nullptr, nullptr);
                    if (fd < 0) {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        throw std::runtime_error("accept() failed: " + std::string(std::strerror(errno)));
                    }
                    if (clients.size() >= config_.max_connections || !set_non_blocking(fd)) {
                        ::close(fd);
                        continue;
                    }
                    clients.push_back(std::make_unique<ClientSession>(
                        fd, config_.per_connection_rate_limit));
                }
            }

            // poll_fds[0] is the listener; client entries correspond to the
            // clients present at poll() time. Newly accepted clients start next iteration.
            const std::size_t polled_clients = poll_fds.size() - 1;
            for (std::size_t i = 0; i < polled_clients && i < clients.size(); ++i) {
                ClientSession& client = *clients[i];
                const short revents = poll_fds[i + 1].revents;
                bool keep = true;

                if (revents & (POLLERR | POLLNVAL)) keep = false;
                if (keep && (revents & POLLIN)) {
                    char buffer[2048];
                    bool stop_reading = false;
                    while (true) {
                        const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                        if (received > 0) {
                            for (ssize_t j = 0; j < received && keep; ++j) {
                                if (buffer[j] == '\n') {
                                    if (!client.input.empty() && client.input.back() == '\r')
                                        client.input.pop_back();
                                    keep = process_line(client, client.input);
                                    client.input.clear();
                                } else {
                                    client.input.push_back(buffer[j]);
                                    if (client.input.size() > max_message_size) {
                                        keep = queue_response(client, "ERROR MESSAGE_TOO_LONG\n");
                                        client.close_after_write = true;
                                        stop_reading = true;
                                        break;
                                    }
                                }
                            }
                            if (!keep || stop_reading) break;
                            continue;
                        }
                        if (received == 0) {
                            if (client.output_offset < client.output.size())
                                client.close_after_write = true;
                            else
                                keep = false;
                        }
                        else if (errno == EINTR) continue;
                        else if (errno != EAGAIN && errno != EWOULDBLOCK) keep = false;
                        break;
                    }
                }
                if (keep && (revents & POLLOUT)) keep = flush_output(client);
                // Also attempt to flush newly queued replies immediately.
                if (keep && client.output_offset < client.output.size())
                    keep = flush_output(client);
                if (keep && client.close_after_write &&
                    client.output_offset == client.output.size()) keep = false;
                if (keep && (revents & POLLHUP) && !(revents & POLLIN)) {
                    if (client.output_offset < client.output.size())
                        client.close_after_write = true;
                    else
                        keep = false;
                }
                if (!keep) {
                    ::close(client.fd);
                    clients[i].reset();
                }
            }
            clients.erase(std::remove(clients.begin(), clients.end(), nullptr), clients.end());

        }
    } catch (...) {
        for (auto& client : clients) if (client) ::close(client->fd);
        ::close(server_fd);
        throw;
    }

    for (auto& client : clients) if (client) ::close(client->fd);
    ::close(server_fd);
}

void TcpGateway::stop() noexcept { stop_requested_.store(true); }
