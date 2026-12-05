#include "message_channel_simulator.h"

#include <gtest/gtest.h>
namespace {
Order make_order(OrderId id, Side side, Price price, Quantity quantity,
                 Sequence sequence) {
  return Order{id, side, price, quantity, sequence, 1001};
}

void initialize_subscriber(const OrderBookPublisher &publisher,
                           OrderBookSubscriber &subscriber) {
  const SubscriberResult result = subscriber.on_snapshot(publisher.snapshot());

  EXPECT_EQ(result, SubscriberResult::SnapshotApplied);
  EXPECT_EQ(subscriber.state(), SubscriberState::Synchronized);
}
} // namespace

TEST(OrderBookSubscriberTest, StartsUninitialized) {
  OrderBookSubscriber subscriber;

  EXPECT_EQ(subscriber.state(), SubscriberState::Uninitialized);
  EXPECT_EQ(subscriber.on_delta(OrderBookDelta{1, {}}),
            SubscriberResult::NotInitialized);
}

TEST(OrderBookSubscriberTest, AppliesNormalUpdates) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;

  initialize_subscriber(publisher, subscriber);

  const auto delta =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));

  ASSERT_TRUE(delta.has_value());
  EXPECT_EQ(delta->sequence, 1);

  EXPECT_EQ(subscriber.on_delta(*delta), SubscriberResult::Applied);
  EXPECT_EQ(subscriber.last_sequence(), 1);
  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
  ASSERT_NE(subscriber.book().find_order(1), nullptr);
  EXPECT_EQ(subscriber.book().find_order(1)->account_id, 1001);
}

TEST(OrderBookSubscriberTest, DetectsDroppedMessage) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  MessageChannelSimulator channel{subscriber};

  const auto first =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));
  const auto second =
      publisher.submit_order(make_order(2, Side::Buy, 99, 5, 2));

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());

  channel.enqueue(*first);
  channel.enqueue(*second);

  ASSERT_TRUE(channel.drop_next());

  const auto result = channel.deliver_next();

  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, SubscriberResult::GapDetected);
  EXPECT_EQ(subscriber.state(), SubscriberState::AwaitingSnapshot);
  EXPECT_EQ(subscriber.last_sequence(), 0);
}

TEST(OrderBookSubscriberTest, IgnoresDuplicateMessage) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  MessageChannelSimulator channel{subscriber};

  const auto delta =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));

  ASSERT_TRUE(delta.has_value());
  channel.enqueue(*delta);

  const auto results = channel.duplicate_next();

  ASSERT_TRUE(results.has_value());
  EXPECT_EQ(results->first, SubscriberResult::Applied);
  EXPECT_EQ(results->second, SubscriberResult::IgnoredStale);

  EXPECT_EQ(subscriber.last_sequence(), 1);
  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
}

TEST(OrderBookSubscriberTest, DetectsOutOfOrderMessages) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  MessageChannelSimulator channel{subscriber};

  const auto first =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));
  const auto second =
      publisher.submit_order(make_order(2, Side::Buy, 99, 5, 2));

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());

  channel.enqueue(*first);
  channel.enqueue(*second);

  const auto result = channel.deliver_at(1);

  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, SubscriberResult::GapDetected);

  const auto ignored = channel.deliver_next();

  ASSERT_TRUE(ignored.has_value());
  EXPECT_EQ(*ignored, SubscriberResult::AwaitingSnapshot);
  EXPECT_EQ(subscriber.state(), SubscriberState::AwaitingSnapshot);
}

TEST(OrderBookSubscriberTest, RecoversUsingFreshSnapshot) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  const auto first =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));
  const auto second =
      publisher.submit_order(make_order(2, Side::Buy, 99, 5, 2));

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());

  EXPECT_EQ(subscriber.on_delta(*second), SubscriberResult::GapDetected);

  EXPECT_EQ(subscriber.state(), SubscriberState::AwaitingSnapshot);

  EXPECT_EQ(subscriber.on_snapshot(publisher.snapshot()),
            SubscriberResult::SnapshotApplied);

  EXPECT_EQ(subscriber.state(), SubscriberState::Synchronized);
  EXPECT_EQ(subscriber.last_sequence(), 2);
  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());

  const auto third =
      publisher.submit_order(make_order(3, Side::Sell, 110, 4, 3));

  ASSERT_TRUE(third.has_value());
  EXPECT_EQ(subscriber.on_delta(*third), SubscriberResult::Applied);
  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
}

TEST(OrderBookSubscriberTest, RejectsStaleSnapshot) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  const auto delta =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));

  ASSERT_TRUE(delta.has_value());
  EXPECT_EQ(subscriber.on_delta(*delta), SubscriberResult::Applied);

  const SequencedSnapshot stale_snapshot{0, OrderBookSnapshot{}};

  EXPECT_EQ(subscriber.on_snapshot(stale_snapshot),
            SubscriberResult::SnapshotRejectedStale);

  EXPECT_EQ(subscriber.last_sequence(), 1);
  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
}

TEST(OrderBookSubscriberTest, ReplicatesPartialFillAndRemoval) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  const auto resting =
      publisher.submit_order(make_order(1, Side::Sell, 100, 5, 1));

  ASSERT_TRUE(resting.has_value());
  EXPECT_EQ(subscriber.on_delta(*resting), SubscriberResult::Applied);

  const auto partial_fill =
      publisher.submit_order(make_order(2, Side::Buy, 100, 3, 2));

  ASSERT_TRUE(partial_fill.has_value());
  EXPECT_EQ(subscriber.on_delta(*partial_fill), SubscriberResult::Applied);

  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());

  const auto complete_fill =
      publisher.submit_order(make_order(3, Side::Buy, 100, 3, 3));

  ASSERT_TRUE(complete_fill.has_value());
  EXPECT_EQ(subscriber.on_delta(*complete_fill), SubscriberResult::Applied);

  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
}

TEST(OrderBookSubscriberTest, ReplicatesCancellation) {
  OrderBookPublisher publisher;
  OrderBookSubscriber subscriber;
  initialize_subscriber(publisher, subscriber);

  const auto added =
      publisher.submit_order(make_order(1, Side::Buy, 100, 10, 1));

  ASSERT_TRUE(added.has_value());
  EXPECT_EQ(subscriber.on_delta(*added), SubscriberResult::Applied);

  const auto cancelled = publisher.cancel_order(1);

  ASSERT_TRUE(cancelled.has_value());
  EXPECT_EQ(subscriber.on_delta(*cancelled), SubscriberResult::Applied);

  EXPECT_EQ(subscriber.book().snapshot(), publisher.book().snapshot());
}
