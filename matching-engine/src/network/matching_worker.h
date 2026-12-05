#ifndef CPPFIRST_MATCHING_WORKER_H
#define CPPFIRST_MATCHING_WORKER_H

#include "../orderbook/request_processor.h"
#include "bounded_queue.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>

struct QueuedRequest {
    std::uint64_t client_id{0};
    RequestId request_id{0};
    std::uint64_t client_sequence{0};
    ClientRequest request;
};

struct RequestCompletion {
    std::uint64_t client_id{0};
    RequestId request_id{0};
    std::uint64_t client_sequence{0};
    RequestResult result;
    bool internal_error{false};
};

// Owns the only thread allowed to mutate RequestProcessor state. The gateway
// submits without waiting; completed results are returned through a bounded
// queue and an eventfd notification.
class MatchingWorker {
public:
    MatchingWorker(RequestProcessor& processor,
                   std::size_t request_capacity,
                   std::size_t completion_capacity);
    ~MatchingWorker();

    MatchingWorker(const MatchingWorker&) = delete;
    MatchingWorker& operator=(const MatchingWorker&) = delete;

    [[nodiscard]] bool try_submit(QueuedRequest request);
    [[nodiscard]] int notification_fd() const noexcept { return notification_fd_; }
    [[nodiscard]] std::optional<RequestCompletion> try_take_completion();
    void stop_accepting() noexcept;
    void join();
    [[nodiscard]] bool finished() const noexcept { return finished_.load(); }
    [[nodiscard]] bool completions_empty() const { return completions_.size() == 0; }

private:
    RequestProcessor& processor_;
    BoundedQueue<QueuedRequest> requests_;
    BoundedQueue<RequestCompletion> completions_;
    int notification_fd_{-1};
    std::thread thread_;
    std::atomic<bool> finished_{false};

    void run() noexcept;
    void notify_gateway() noexcept;
    void abort_and_join() noexcept;
};

#endif // CPPFIRST_MATCHING_WORKER_H
