#include "tcp_gateway.h"

#include "matching_worker.h"
#include "../orderbook/command_parser.h"

#include <arpa/inet.h>
#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <map>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <sstream>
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

void drain_eventfd(int fd) noexcept {
    std::uint64_t value{};
    while (true) {
        const ssize_t result = ::read(fd, &value, sizeof(value));
        if (result == static_cast<ssize_t>(sizeof(value))) continue;
        if (result < 0 && errno == EINTR) continue;
        return;
    }
}

} // namespace

struct ClientSession {
    ClientSession(std::uint64_t logical_id, int socket, const RateLimitConfig& limits)
        : id(logical_id), fd(socket), connection_limiter(limits.capacity, limits.refill_rate) {}

    std::uint64_t id;
    int fd;
    std::string input;
    std::string output;
    std::size_t output_offset{0};
    bool drop{false};
    std::uint64_t next_client_sequence{1};
    std::uint64_t next_response_sequence{1};
    std::size_t pending_response_bytes{0};
    std::map<std::uint64_t, std::string> ordered_responses;
    std::optional<std::uint64_t> close_after_sequence;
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
    if (config_.request_queue_capacity == 0) {
        throw std::invalid_argument("request_queue_capacity must be greater than zero");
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

bool TcpGateway::queue_ordered_response(ClientSession& client,
                                        std::uint64_t client_sequence,
                                        std::string response) {
    if (client_sequence < client.next_response_sequence ||
        client.ordered_responses.contains(client_sequence)) {
        return false;
    }

    const std::size_t output_pending = client.output.size() - client.output_offset;
    if (output_pending + client.pending_response_bytes + response.size() > max_output_size) {
        return false;
    }

    client.pending_response_bytes += response.size();
    client.ordered_responses.emplace(client_sequence, std::move(response));

    while (true) {
        auto next = client.ordered_responses.find(client.next_response_sequence);
        if (next == client.ordered_responses.end()) break;

        std::string ready = std::move(next->second);
        client.pending_response_bytes -= ready.size();
        client.ordered_responses.erase(next);
        if (client.output_offset != 0) {
            client.output.erase(0, client.output_offset);
            client.output_offset = 0;
        }
        client.output += std::move(ready);
        ++client.next_response_sequence;
    }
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

bool TcpGateway::process_line(ClientSession& client, const std::string& line,
                              std::uint64_t client_sequence) {
    if (!client.connection_limiter.try_consume()) {
        return queue_ordered_response(client, client_sequence, "ERROR RATE_LIMIT_EXCEEDED\n");
    }

    if (!client.account_id) {
        AccountId account_id{};
        std::string credential;
        if (!parse_auth_line(line, account_id, credential)) {
            return queue_ordered_response(client, client_sequence, "ERROR AUTH_REQUIRED\n");
        }
        const auto found = config_.account_credentials.find(account_id);
        if (found == config_.account_credentials.end() || found->second != credential) {
            return queue_ordered_response(client, client_sequence, "ERROR AUTH_FAILED\n");
        }
        client.account_id = account_id;
        client.account_limiter = account_limiters_.at(account_id).get();
        return queue_ordered_response(client, client_sequence, "OK AUTHENTICATED\n");
    }

    if (line.starts_with("AUTH ")) {
        return queue_ordered_response(client, client_sequence, "ERROR ALREADY_AUTHENTICATED\n");
    }
    if (client.account_limiter == nullptr || !client.account_limiter->try_consume()) {
        return queue_ordered_response(client, client_sequence, "ERROR ACCOUNT_RATE_LIMIT_EXCEEDED\n");
    }

    const CommandResult parsed = parse_command(line);
    if (const auto* error = std::get_if<CommandError>(&parsed)) {
        return queue_ordered_response(client, client_sequence,
            "ERROR PARSE_ERROR: " + std::string(error_message(*error)) + "\n");
    }

    const Command& command = std::get<Command>(parsed);
    const AccountId session_account = *client.account_id;
    const bool command_account_matches = std::visit(
        [session_account](const auto& value) { return value.account_id == session_account; },
        command);
    if (!command_account_matches) {
        return queue_ordered_response(client, client_sequence, "ERROR ACCOUNT_ID_MISMATCH\n");
    }

    if (worker_ == nullptr) {
        return queue_ordered_response(client, client_sequence, "ERROR SERVER_UNAVAILABLE\n");
    }
    if (next_request_id_ == 0 || next_request_id_ == UINT64_MAX) {
        return queue_ordered_response(client, client_sequence, "ERROR REQUEST_ID_EXHAUSTED\n");
    }

    const ClientRequest request = std::visit(
        [](const auto& value) -> ClientRequest { return value; }, command);
    QueuedRequest queued{client.id, next_request_id_, client_sequence, request};
    if (!worker_->try_submit(std::move(queued))) {
        // Never wait for queue capacity here: this function runs on the one
        // gateway event-loop thread responsible for every connected client.
        return queue_ordered_response(client, client_sequence, "ERROR SERVER_BUSY\n");
    }

    ++next_request_id_;
    return true; // Response is sent asynchronously when the worker completes.
}

void TcpGateway::run() {
    if (worker_ != nullptr) {
        throw std::logic_error("TcpGateway::run() is already active");
    }
    stop_requested_.store(false);
    const int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        throw std::runtime_error("socket() failed: " + std::string(std::strerror(errno)));
    }

    std::vector<std::unique_ptr<ClientSession>> clients;
    std::unique_ptr<MatchingWorker> worker;
    bool shutdown_started = false;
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

        worker = std::make_unique<MatchingWorker>(
            processor_, config_.request_queue_capacity, config_.request_queue_capacity);
        worker_ = worker.get();

        while (true) {
            if (stop_requested_.load() && !shutdown_started) {
                shutdown_started = true;
                worker->stop_accepting();
            }

            std::vector<pollfd> poll_fds;
            std::vector<ClientSession*> polled_clients;
            poll_fds.reserve(clients.size() + 2);
            polled_clients.reserve(clients.size());

            int listener_index = -1;
            if (!shutdown_started) {
                listener_index = static_cast<int>(poll_fds.size());
                poll_fds.push_back({server_fd, POLLIN, 0});
            }
            const int notification_index = static_cast<int>(poll_fds.size());
            poll_fds.push_back({worker->notification_fd(), POLLIN, 0});

            for (const auto& client : clients) {
                if (!client || client->drop) continue;
                short events = 0;
                if (!shutdown_started && !client->close_after_sequence.has_value()) events |= POLLIN;
                if (client->output_offset < client->output.size()) events |= POLLOUT;
                poll_fds.push_back({client->fd, events, 0});
                polled_clients.push_back(client.get());
            }

            const int ready = ::poll(poll_fds.data(), poll_fds.size(), 100);
            if (ready < 0) {
                if (errno == EINTR) continue;
                throw std::runtime_error("poll() failed: " + std::string(std::strerror(errno)));
            }

            if (!stop_requested_.load() && listener_index >= 0 &&
                (poll_fds[static_cast<std::size_t>(listener_index)].revents & POLLIN)) {
                while (true) {
                    const int fd = ::accept(server_fd, nullptr, nullptr);
                    if (fd < 0) {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        throw std::runtime_error("accept() failed: " + std::string(std::strerror(errno)));
                    }
                    if (clients.size() >= config_.max_connections || !set_non_blocking(fd) ||
                        next_client_id_ == 0 || next_client_id_ == UINT64_MAX) {
                        ::close(fd);
                        continue;
                    }
                    clients.push_back(std::make_unique<ClientSession>(
                        next_client_id_++, fd, config_.per_connection_rate_limit));
                }
            }

            if (poll_fds[static_cast<std::size_t>(notification_index)].revents & POLLIN) {
                drain_eventfd(worker->notification_fd());
                while (auto completion = worker->try_take_completion()) {
                    const auto found = std::find_if(clients.begin(), clients.end(),
                        [&completion](const auto& client) {
                            return client && client->id == completion->client_id;
                        });
                    if (found == clients.end()) {
                        continue; // Client disconnected; never route by a reused fd.
                    }

                    ClientSession& client = **found;
                    bool queued = false;
                    if (completion->internal_error) {
                        queued = queue_ordered_response(client, completion->client_sequence,
                            "ERROR INTERNAL_PROCESSING_ERROR\n");
                    } else if (!completion->result.accepted) {
                        queued = queue_ordered_response(client, completion->client_sequence,
                            "ERROR " + std::string(request_error_message(completion->result.error)) + "\n");
                    } else {
                        queued = queue_ordered_response(client, completion->client_sequence, "OK\n");
                    }
                    if (!queued) client.drop = true;
                }
            }

            for (std::size_t i = 0; i < polled_clients.size(); ++i) {
                ClientSession& client = *polled_clients[i];
                const short revents = poll_fds[static_cast<std::size_t>(
                    (listener_index >= 0 ? 1 : 0) + 1 + static_cast<int>(i))].revents;
                if (client.drop) continue;
                bool keep = true;

                if (revents & (POLLERR | POLLNVAL)) keep = false;
                if (keep && !shutdown_started && (revents & POLLIN)) {
                    char buffer[2048];
                    bool stop_reading = false;
                    while (true) {
                        if (stop_requested_.load()) {
                            stop_reading = true;
                            break;
                        }
                        const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                        if (received > 0) {
                            for (ssize_t j = 0; j < received && keep; ++j) {
                                if (buffer[j] == '\n') {
                                    if (!client.input.empty() && client.input.back() == '\r')
                                        client.input.pop_back();
                                    if (client.next_client_sequence == UINT64_MAX) {
                                        keep = false;
                                    } else {
                                        const std::uint64_t sequence = client.next_client_sequence++;
                                        keep = process_line(client, client.input, sequence);
                                    }
                                    client.input.clear();
                                } else {
                                    client.input.push_back(buffer[j]);
                                    if (client.input.size() > max_message_size) {
                                        if (client.next_client_sequence == UINT64_MAX) {
                                            keep = false;
                                        } else {
                                            const std::uint64_t sequence = client.next_client_sequence++;
                                            keep = queue_ordered_response(client, sequence,
                                                "ERROR MESSAGE_TOO_LONG\n");
                                            client.close_after_sequence = sequence;
                                        }
                                        stop_reading = true;
                                        break;
                                    }
                                }
                            }
                            if (!keep || stop_reading) break;
                            continue;
                        }
                        if (received == 0) {
                            if (client.next_response_sequence < client.next_client_sequence ||
                                client.output_offset < client.output.size() ||
                                !client.ordered_responses.empty())
                                client.close_after_sequence = client.next_client_sequence - 1;
                            else
                                keep = false;
                        } else if (errno == EINTR) {
                            continue;
                        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                            keep = false;
                        }
                        break;
                    }
                }

                if (keep && (revents & POLLOUT)) keep = flush_output(client);
                // A completion may have arrived after pollfd construction.
                if (keep && client.output_offset < client.output.size())
                    keep = flush_output(client);
                if (keep && client.close_after_sequence.has_value() &&
                    client.next_response_sequence > *client.close_after_sequence &&
                    client.output_offset == client.output.size() &&
                    client.ordered_responses.empty()) keep = false;
                if (keep && (revents & POLLHUP) && !(revents & POLLIN)) {
                    if (client.next_response_sequence < client.next_client_sequence ||
                        client.output_offset < client.output.size() ||
                        !client.ordered_responses.empty())
                        client.close_after_sequence = client.next_client_sequence - 1;
                    else
                        keep = false;
                }
                if (!keep) client.drop = true;
            }

            for (auto it = clients.begin(); it != clients.end();) {
                if (*it && (*it)->drop) {
                    ::close((*it)->fd);
                    it = clients.erase(it);
                } else {
                    ++it;
                }
            }

            if (shutdown_started && worker->finished()) {
                // The worker sets finished only after publishing its final result.
                // Drain once more to cover the notification racing with this check.
                while (auto completion = worker->try_take_completion()) {
                    const auto found = std::find_if(clients.begin(), clients.end(),
                        [&completion](const auto& client) {
                            return client && client->id == completion->client_id;
                        });
                    if (found == clients.end()) continue;
                    const std::string response = completion->internal_error
                        ? "ERROR INTERNAL_PROCESSING_ERROR\n"
                        : (completion->result.accepted
                            ? "OK\n"
                            : "ERROR " + std::string(request_error_message(completion->result.error)) + "\n");
                    if (!queue_ordered_response(**found, completion->client_sequence, response))
                        (**found).drop = true;
                }
                if (worker->completions_empty()) break;
            }
        }

        // Best-effort final flush. Accepted requests have been processed and
        // their completions routed; a peer that stopped reading cannot hold
        // server shutdown indefinitely.
        for (auto& client : clients) {
            if (client && client->output_offset < client->output.size())
                (void)flush_output(*client);
        }
        worker->join();
        worker_ = nullptr;
        worker.reset();
    } catch (...) {
        worker_ = nullptr;
        if (worker) worker.reset(); // Destructor closes channels and joins safely.
        for (auto& client : clients) if (client) ::close(client->fd);
        ::close(server_fd);
        throw;
    }

    for (auto& client : clients) if (client) ::close(client->fd);
    ::close(server_fd);
}

void TcpGateway::stop() noexcept { stop_requested_.store(true); }
