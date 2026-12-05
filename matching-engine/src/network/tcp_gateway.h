#ifndef CPPFIRST_TCP_GATEWAY_H
#define CPPFIRST_TCP_GATEWAY_H

#include "../orderbook/request_processor.h"
#include "token_bucket.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

struct RateLimitConfig {
    double capacity{10.0};
    double refill_rate{5.0};
};

struct GatewayConfig {
    RateLimitConfig per_connection_rate_limit{10.0, 5.0};
    RateLimitConfig per_account_rate_limit{50.0, 20.0};
    // Prototype credential store. Supply secrets out-of-band; never commit them.
    std::unordered_map<AccountId, std::string> account_credentials;
    std::size_t max_connections{256};
    std::size_t request_queue_capacity{1024};
};

class TcpGateway {
public:
    explicit TcpGateway(RequestProcessor& processor,
                        std::uint16_t port = 9000,
                        GatewayConfig config = {});
    void run();
    void stop() noexcept;

private:
    RequestProcessor& processor_;
    std::uint16_t port_;
    GatewayConfig config_;
    std::atomic<bool> stop_requested_{false};
    RequestId next_request_id_{1};
    std::uint64_t next_client_id_{1};
    class MatchingWorker* worker_{nullptr};
    std::unordered_map<AccountId, std::unique_ptr<TokenBucket>> account_limiters_;

    static constexpr std::size_t max_message_size = 4096;
    static constexpr std::size_t max_output_size = 64 * 1024;

    [[nodiscard]] bool process_line(struct ClientSession& client,
                                    const std::string& line,
                                    std::uint64_t client_sequence);
    [[nodiscard]] bool queue_ordered_response(struct ClientSession& client,
                                              std::uint64_t client_sequence,
                                              std::string response);
    [[nodiscard]] bool flush_output(struct ClientSession& client);
};

#endif // CPPFIRST_TCP_GATEWAY_H
