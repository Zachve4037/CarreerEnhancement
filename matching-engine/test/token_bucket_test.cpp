#include "../src/network/token_bucket.h"

#include <gtest/gtest.h>

#include <chrono>

namespace {

    using namespace std::chrono_literals;
    using Clock = TokenBucket::Clock;

    TEST(TokenBucketTest, StartsWithFullCapacity) {
        const auto start = Clock::time_point{};
        TokenBucket bucket{10.0, 5.0, start};

        for (int i = 0; i < 10; ++i) {
            EXPECT_TRUE(bucket.try_consume(start));
        }

        EXPECT_FALSE(bucket.try_consume(start));
    }

    TEST(TokenBucketTest, RefillsAfterElapsedTime) {
        const auto start = Clock::time_point{};
        TokenBucket bucket{10.0, 5.0, start};

        for (int i = 0; i < 10; ++i) {
            ASSERT_TRUE(bucket.try_consume(start));
        }

        EXPECT_FALSE(bucket.try_consume(start));

        // 250 ms at 5 tokens/second replenishes 1.25 tokens.
        const auto later = start + 250ms;

        EXPECT_TRUE(bucket.try_consume(later));
        EXPECT_FALSE(bucket.try_consume(later));
    }

    TEST(TokenBucketTest, DoesNotExceedCapacity) {
        const auto start = Clock::time_point{};
        TokenBucket bucket{10.0, 5.0, start};

        // Wait long enough that the bucket would refill beyond capacity.
        const auto later = start + 10s;

        for (int i = 0; i < 10; ++i) {
            EXPECT_TRUE(bucket.try_consume(later));
        }

        EXPECT_FALSE(bucket.try_consume(later));
    }

    TEST(TokenBucketTest, AccumulatesFractionalTokens) {
        const auto start = Clock::time_point{};
        TokenBucket bucket{1.0, 5.0, start};

        ASSERT_TRUE(bucket.try_consume(start));
        EXPECT_FALSE(bucket.try_consume(start));

        EXPECT_FALSE(bucket.try_consume(start + 100ms));
        EXPECT_TRUE(bucket.try_consume(start + 200ms));
    }

    TEST(TokenBucketTest, IgnoresBackwardTimeMovement) {
        const auto start = Clock::time_point{};
        TokenBucket bucket{1.0, 5.0, start};

        ASSERT_TRUE(bucket.try_consume(start));

        EXPECT_FALSE(bucket.try_consume(start - 1s));
        EXPECT_FALSE(bucket.try_consume(start));
        EXPECT_TRUE(bucket.try_consume(start + 200ms));
    }

} // namespace
