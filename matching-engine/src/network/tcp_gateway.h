#ifndef CPPFIRST_TCP_GATEWAY_H
#define CPPFIRST_TCP_GATEWAY_H

#include "../orderbook/request_processor.h"
#include <cstdint>
#include <string>
#include <atomic>

struct RateLimitConfig {
  double capacity{10.0};
  double refill_rate{5.0};
};

class TcpGateway{
public:
  explicit TcpGateway(RequestProcessor& processor, std::uint16_t port = 9000, RateLimitConfig rate_limit = {});
  // starts the server. this function runs until an error occurs
  // or the process is interrupted
  void run();

  void stop() noexcept;
private:
  static constexpr std::size_t max_message_size = 4096;

  RequestProcessor& processor_;
  std::uint16_t port_;
  RateLimitConfig rate_limit_;

  RequestId next_requeist_id_{1};
  std::atomic<bool> stop_requested_{false};

  void handle_client(int client_fd);

  [[nodiscard]]
  bool process_line(int client_fd, const std::string& line);

  [[nodiscard]]
  static std::string make_response(
    std::string_view line,
    RequestProcessor& processor,
    RequestId request_id);

  [[nodiscard]]
  static bool send_all(int socket_fd, std::string_view message);
};

#endif // CPPFIRST_TCP_GATEWAY_H
