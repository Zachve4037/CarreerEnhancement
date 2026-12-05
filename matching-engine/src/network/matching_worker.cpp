#include "matching_worker.h"

#include <cerrno>
#include <cstdint>
#include <stdexcept>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

MatchingWorker::MatchingWorker(RequestProcessor& processor,
                               std::size_t request_capacity,
                               std::size_t completion_capacity)
    : processor_(processor),
      requests_(request_capacity),
      completions_(completion_capacity) {
    notification_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notification_fd_ < 0) {
        throw std::runtime_error("eventfd() failed");
    }

    try {
        thread_ = std::thread(&MatchingWorker::run, this);
    } catch (...) {
        ::close(notification_fd_);
        notification_fd_ = -1;
        throw;
    }
}

MatchingWorker::~MatchingWorker() {
    abort_and_join();
    if (notification_fd_ >= 0) {
        ::close(notification_fd_);
    }
}

bool MatchingWorker::try_submit(QueuedRequest request) {
    return requests_.try_push(std::move(request));
}

std::optional<RequestCompletion> MatchingWorker::try_take_completion() {
    return completions_.try_pop();
}

void MatchingWorker::stop_accepting() noexcept {
    requests_.close();
}

void MatchingWorker::join() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

void MatchingWorker::notify_gateway() noexcept {
    const std::uint64_t one = 1;
    while (true) {
        const ssize_t written = ::write(notification_fd_, &one, sizeof(one));
        if (written == static_cast<ssize_t>(sizeof(one))) {
            return;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        // EAGAIN means the eventfd counter is already readable/saturated; the
        // queued completion remains available for the gateway to drain.
        return;
    }
}

void MatchingWorker::run() noexcept {
    while (auto queued = requests_.wait_pop()) {
        RequestCompletion completion;
        completion.client_id = queued->client_id;
        completion.request_id = queued->request_id;
        completion.client_sequence = queued->client_sequence;

        try {
            completion.result = processor_.process(
                queued->request_id, queued->request);
        } catch (...) {
            // Do not allow an exception to escape the thread entry point.
            // This is an infrastructure failure, not a business rejection,
            // so it is deliberately not inserted into the processor audit log.
            completion.internal_error = true;
        }

        if (!completions_.wait_push(std::move(completion))) {
            // The completion channel is only closed during abnormal teardown.
            break;
        }
        notify_gateway();
    }

    finished_.store(true);
    notify_gateway();
}

void MatchingWorker::abort_and_join() noexcept {
    requests_.close();
    // In destructor/error teardown, unblock a worker waiting for completion
    // capacity. Normal gateway shutdown drains completions before destruction.
    completions_.close();
    if (thread_.joinable()) {
        thread_.join();
    }
}
