#include "../src/network/matching_worker.h"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdint>
#include <utility>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <vector>

TEST(MatchingWorkerTest, ProcessesAcceptedRequestsInFifoOrderAndDrainsOnClose) {
    RequestProcessor processor;
    MatchingWorker worker(processor, 4, 4);

    ASSERT_TRUE(worker.try_submit(QueuedRequest{
        101, 11, 1, NewOrder{1001, Side::Buy, 10000, 1, 1}}));
    ASSERT_TRUE(worker.try_submit(QueuedRequest{
        101, 12, 2, NewOrder{1002, Side::Buy, 10001, 1, 1}}));
    ASSERT_TRUE(worker.try_submit(QueuedRequest{
        102, 13, 1, NewOrder{1003, Side::Sell, 11000, 1, 2}}));

    worker.stop_accepting();

    std::vector<RequestCompletion> completions;
    while (!worker.finished() || !worker.completions_empty()) {
        pollfd notification{worker.notification_fd(), POLLIN, 0};
        ASSERT_EQ(::poll(&notification, 1, 2000), 1)
            << "Timed out waiting for matching-worker completion";
        if (notification.revents & POLLIN) {
            std::uint64_t counter{};
            while (::read(worker.notification_fd(), &counter, sizeof(counter)) < 0 &&
                   errno == EINTR) {
            }
        }
        while (auto completion = worker.try_take_completion()) {
            completions.push_back(std::move(*completion));
        }
    }
    worker.join();

    ASSERT_EQ(completions.size(), 3U);
    EXPECT_EQ(completions[0].request_id, 11U);
    EXPECT_EQ(completions[1].request_id, 12U);
    EXPECT_EQ(completions[2].request_id, 13U);
    EXPECT_EQ(completions[0].client_sequence, 1U);
    EXPECT_EQ(completions[1].client_sequence, 2U);
    EXPECT_EQ(completions[2].client_sequence, 1U);
    EXPECT_TRUE(completions[0].result.accepted);
    EXPECT_TRUE(completions[1].result.accepted);
    EXPECT_TRUE(completions[2].result.accepted);
    EXPECT_EQ(processor.history().size(), 3U);
}

TEST(MatchingWorkerTest, RejectsSubmissionAfterShutdownBegins) {
    RequestProcessor processor;
    MatchingWorker worker(processor, 1, 1);
    worker.stop_accepting();

    EXPECT_FALSE(worker.try_submit(QueuedRequest{
        1, 1, 1, NewOrder{1, Side::Buy, 100, 1, 1}}));
    worker.join();
    EXPECT_TRUE(worker.finished());
}
