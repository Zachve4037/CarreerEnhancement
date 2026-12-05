#include "../src/network/bounded_queue.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

TEST(BoundedQueueTest, RejectsZeroCapacity) {
    EXPECT_THROW((BoundedQueue<int>(0)), std::invalid_argument);
}

TEST(BoundedQueueTest, PreservesFifoOrder) {
    BoundedQueue<int> queue(3);
    ASSERT_TRUE(queue.try_push(10));
    ASSERT_TRUE(queue.try_push(20));
    ASSERT_TRUE(queue.try_push(30));
    EXPECT_EQ(queue.wait_pop(), 10);
    EXPECT_EQ(queue.wait_pop(), 20);
    EXPECT_EQ(queue.wait_pop(), 30);
}

TEST(BoundedQueueTest, RejectsPushWhenFullWithoutBlocking) {
    BoundedQueue<int> queue(1);
    ASSERT_TRUE(queue.try_push(1));
    EXPECT_FALSE(queue.try_push(2));
    EXPECT_EQ(queue.size(), 1U);
}

TEST(BoundedQueueTest, TryPopReturnsEmptyWhenQueueIsEmpty) {
    BoundedQueue<int> queue(2);
    EXPECT_FALSE(queue.try_pop().has_value());
}

TEST(BoundedQueueTest, CloseRejectsNewItemsButAllowsExistingItemsToDrain) {
    BoundedQueue<int> queue(2);
    ASSERT_TRUE(queue.try_push(7));
    queue.close();
    EXPECT_TRUE(queue.closed());
    EXPECT_FALSE(queue.try_push(8));
    EXPECT_EQ(queue.wait_pop(), 7);
    EXPECT_FALSE(queue.wait_pop().has_value());
}

TEST(BoundedQueueTest, CloseWakesBlockedConsumer) {
    BoundedQueue<int> queue(1);
    std::atomic<bool> returned_empty{false};
    std::thread consumer([&] {
        returned_empty.store(!queue.wait_pop().has_value());
    });
    queue.close();
    consumer.join();
    EXPECT_TRUE(returned_empty.load());
}

TEST(BoundedQueueTest, SupportsMoveOnlyValues) {
    BoundedQueue<std::unique_ptr<int>> queue(1);
    ASSERT_TRUE(queue.try_push(std::make_unique<int>(42)));
    auto value = queue.wait_pop();
    ASSERT_TRUE(value.has_value());
    ASSERT_NE(*value, nullptr);
    EXPECT_EQ(**value, 42);
}

TEST(BoundedQueueTest, MultipleProducersAndConsumersTransferAllItems) {
    constexpr int producer_count = 3;
    constexpr int items_per_producer = 200;
    BoundedQueue<int> queue(32);
    std::atomic<int> consumed{0};
    std::vector<std::thread> consumers;
    for (int i = 0; i < 2; ++i) {
        consumers.emplace_back([&] {
            while (queue.wait_pop().has_value()) {
                consumed.fetch_add(1);
            }
        });
    }

    std::vector<std::thread> producers;
    for (int p = 0; p < producer_count; ++p) {
        producers.emplace_back([&, p] {
            for (int i = 0; i < items_per_producer; ++i) {
                while (!queue.try_push(p * items_per_producer + i)) {
                    std::this_thread::yield();
                }
            }
        });
    }
    for (auto& producer : producers) producer.join();
    queue.close();
    for (auto& consumer : consumers) consumer.join();

    EXPECT_EQ(consumed.load(), producer_count * items_per_producer);
}


TEST(BoundedQueueTest, BlockingProducerWakesWhenConsumerFreesCapacity) {
    BoundedQueue<int> queue(1);
    ASSERT_TRUE(queue.try_push(1));

    std::atomic<bool> pushed{false};
    std::thread producer([&] {
        pushed.store(queue.wait_push(2));
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(pushed.load());
    EXPECT_EQ(queue.wait_pop(), 1);
    producer.join();

    EXPECT_TRUE(pushed.load());
    EXPECT_EQ(queue.wait_pop(), 2);
}

TEST(BoundedQueueTest, ClosingQueueWakesBlockedProducer) {
    BoundedQueue<int> queue(1);
    ASSERT_TRUE(queue.try_push(1));

    std::atomic<bool> pushed{true};
    std::thread producer([&] {
        pushed.store(queue.wait_push(2));
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    queue.close();
    producer.join();

    EXPECT_FALSE(pushed.load());
    EXPECT_EQ(queue.wait_pop(), 1);
    EXPECT_FALSE(queue.wait_pop().has_value());
}
