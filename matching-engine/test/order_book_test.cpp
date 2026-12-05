#include "../src/orderbook/order_book.h"
#include <gtest/gtest.h>

namespace {

Order make_order(OrderId id, Side side, Price price, Quantity quantity,
                 Sequence sequence = 1, AccountId account_id = 1001) {

  return Order{id, side, price, quantity, sequence, account_id};
}

OrderSnapshot make_snapshot_order(OrderId id, Side side, Price price,
                                  Quantity quantity, Quantity filled,
                                  Sequence sequence, OrderStatus status,
                                  AccountId account_id = 1001) {

  return OrderSnapshot{id,     side,     price,  quantity,
                       filled, sequence, status, account_id};
}

} // namespace

TEST(OrderBook, EmptyBookHasNoBestPrices) {
  const OrderBook book;
  EXPECT_FALSE(book.best_bid().has_value());
  EXPECT_FALSE(book.best_ask().has_value());
}

TEST(OrderBook, BestBidIsHighestBidPrice) {
  OrderBook book;
  ASSERT_TRUE(book.add_order(Side::Buy, 100, 2));
  ASSERT_TRUE(book.add_order(Side::Buy, 105, 3));
  ASSERT_TRUE(book.add_order(Side::Buy, 102, 4));
  EXPECT_EQ(book.best_bid(), 105);
}

TEST(OrderBook, BestAskIsLowestAskPrice) {
  OrderBook book;
  ASSERT_TRUE(book.add_order(Side::Sell, 110, 2));
  ASSERT_TRUE(book.add_order(Side::Sell, 103, 3));
  ASSERT_TRUE(book.add_order(Side::Sell, 107, 4));
  EXPECT_EQ(book.best_ask(), 103);
}

TEST(OrderBook, BidAndAskSidesAreIndependent) {
  OrderBook book;
  ASSERT_TRUE(book.add_order(Side::Buy, 105, 2));
  ASSERT_TRUE(book.add_order(Side::Sell, 106, 3));
  EXPECT_EQ(book.best_bid(), 105);
  EXPECT_EQ(book.best_ask(), 106);
}

TEST(OrderBook, AggregatesOrdersAtSamePrice) {
  OrderBook book;
  ASSERT_TRUE(book.add_order(Side::Sell, 105, 2));
  ASSERT_TRUE(book.add_order(Side::Sell, 105, 7));
  const PriceLevel *level = book.ask_level(105);
  ASSERT_NE(level, nullptr);
  EXPECT_EQ(level->total_quantity, 9);
  EXPECT_EQ(level->order_count, 2);
  EXPECT_EQ(book.ask_level_count(), 1);
}

TEST(OrderBook, RejectsInvalidPriceAndQuantity) {
  OrderBook book;
  EXPECT_FALSE(book.add_order(Side::Buy, 0, 1));
  EXPECT_FALSE(book.add_order(Side::Sell, -1, 1));
  EXPECT_FALSE(book.add_order(Side::Buy, 100, 0));
  EXPECT_FALSE(book.add_order(static_cast<Side>(99), 100, 1));
  EXPECT_EQ(book.bid_level_count(), 0);
  EXPECT_EQ(book.ask_level_count(), 0);
}

TEST(OrderBook, MissingPriceLevelReturnsNullptr) {
  OrderBook book;
  EXPECT_EQ(book.bid_level(100), nullptr);
  EXPECT_EQ(book.ask_level(100), nullptr);
}

TEST(OrderBook, PriceCrossing1) {
  OrderBook book;
  EXPECT_TRUE(book.prices_cross(Side::Buy, 10600, 10500));
}

TEST(OrderBook, PriceCrossing2) {
  OrderBook book;
  EXPECT_FALSE(book.prices_cross(Side::Buy, 10400, 10500));
}

TEST(OrderBook, PriceCrossing3) {
  OrderBook book;
  EXPECT_TRUE(book.prices_cross(Side::Sell, 10400, 10500));
}

TEST(OrderBook, PriceCrossing4) {
  OrderBook book;
  EXPECT_FALSE(book.prices_cross(Side::Sell, 10600, 10500));
}

TEST(OrderBook, Aplly_fill_partially_filled) {
  OrderBook book;
  Order order = Order(1, Side::Buy, 1, 10, 1, 1001);
  static_cast<void>(order.apply_fill(4));
  EXPECT_EQ(order.status, OrderStatus::PartiallyFilled);
}

TEST(OrderBook, Aplly_fill_filled) {
  OrderBook book;
  Order order = Order(1, Side::Buy, 1, 10, 1, 1001);
  static_cast<void>(order.apply_fill(10));
  EXPECT_EQ(order.status, OrderStatus::Filled);
}

TEST(OrderBook, Aplly_fill_zero_quantity) {
  OrderBook book;
  Order order = Order(1, Side::Buy, 1, 10, 1, 1001);
  EXPECT_FALSE(order.apply_fill(0));
}

TEST(OrderBook, Aplly_fill_overflow) {
  OrderBook book;
  Order order = Order(1, Side::Buy, 1, 10, 1, 1001);
  EXPECT_FALSE(order.apply_fill(11));
}

TEST(OrderBook, Order_in_index_after_insert) {
  OrderBook book;
  book.process_order(Order(101, Side::Buy, 1, 1, 1, 1001));
  EXPECT_TRUE(book.contains_order(101));
}

TEST(OrderBook, Order_in_index_after_partial_fill) {
  OrderBook book;
  book.process_order(Order(101, Side::Sell, 100, 5, 1, 1001));
  book.process_order(Order(102, Side::Buy, 100, 3, 2, 1001));
  EXPECT_TRUE(book.contains_order(101));
}

TEST(OrderBook, Id_disappear_after_fill) {
  OrderBook book;
  Order order1(101, Side::Sell, 100, 5, 1, 1001);
  Order order2(102, Side::Buy, 100, 5, 2, 1001);
  book.process_order(order1);
  EXPECT_TRUE(book.contains_order(101));
  book.process_order(order2);
  EXPECT_FALSE(book.contains_order(101));
}

TEST(OrderBook, Cancel_an_existing_order) {
  OrderBook book;
  Order order1(101, Side::Buy, 100, 5, 1, 1001);
  book.process_order(order1);
  EXPECT_TRUE(book.cancel_order(101));
}

TEST(OrderBook, Cancel_nonexistent_order) {
  OrderBook book;
  EXPECT_FALSE(book.cancel_order(101));
}

TEST(OrderBook, Cancel_one_of_two_orders_at_same_price) {
  OrderBook book;
  Order order1(101, Side::Buy, 100, 5, 1, 1001);
  Order order2(102, Side::Buy, 100, 5, 2, 1001);
  book.process_order(order1);
  book.process_order(order2);
  EXPECT_TRUE(book.cancel_order(101));
  EXPECT_TRUE(book.contains_order(102));
  EXPECT_FALSE(book.contains_order(101));
}

TEST(OrderBook, Cancel_the_only_at_price_level) {
  OrderBook book;
  Order order1(101, Side::Buy, 100, 5, 1, 1001);
  book.process_order(order1);
  EXPECT_EQ(book.bid_level_count(), 1);
  EXPECT_EQ(book.best_bid(), 100);
  EXPECT_TRUE(book.cancel_order(101));
  EXPECT_EQ(book.bid_level_count(), 0);
  EXPECT_EQ(book.best_bid(), std::nullopt);
}

TEST(OrderBook, Cancel_updates_total_quantity) {
  OrderBook book;

  book.process_order(Order(101, Side::Buy, 100, 5, 1, 1001));
  book.process_order(Order(102, Side::Buy, 100, 8, 2, 1001));
  EXPECT_EQ(book.bid_level(100)->total_quantity, 13);
  EXPECT_TRUE(book.cancel_order(101));
  EXPECT_EQ(book.bid_level(100)->total_quantity, 8);
}

TEST(OrderBook, Reject_duplicate_order_id) {
  OrderBook book;
  book.process_order(Order(101, Side::Buy, 100, 5, 1, 1001));
  book.process_order(Order(101, Side::Sell, 105, 5, 2, 1001));
  EXPECT_EQ(book.bid_level_count(), 1);
  EXPECT_EQ(book.ask_level_count(), 0);
}

TEST(OrderBook, Successful_replacement) {
  OrderBook book;

  book.process_order(Order(101, Side::Buy, 100, 10, 1, 1001));

  auto result = book.replace_order(101, Order(102, Side::Buy, 99, 15, 2, 1001));

  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(result->empty());

  EXPECT_FALSE(book.contains_order(101));
  EXPECT_TRUE(book.contains_order(102));

  EXPECT_EQ(book.bid_level_count(), 1);
  EXPECT_EQ(book.best_bid(), 99);
  EXPECT_EQ(book.bid_level(99)->total_quantity, 15);
}

TEST(OrderBook, Replacement_of_nonexistent_order) {
  OrderBook book;

  auto result = book.replace_order(101, Order(102, Side::Buy, 99, 15, 2, 1001));

  EXPECT_FALSE(result.has_value());
  EXPECT_FALSE(book.contains_order(101));
  EXPECT_FALSE(book.contains_order(102));
  EXPECT_EQ(book.bid_level_count(), 0);
}

TEST(OrderBook, Invalid_replacement_preserves_original) {
  OrderBook book;

  book.process_order(Order(101, Side::Buy, 100, 10, 1, 1001));

  auto result = book.replace_order(101, Order(102, Side::Buy, 0, 15, 2, 1001));

  EXPECT_FALSE(result.has_value());

  EXPECT_TRUE(book.contains_order(101));
  EXPECT_FALSE(book.contains_order(102));

  EXPECT_EQ(book.best_bid(), 100);
  EXPECT_EQ(book.bid_level(100)->total_quantity, 10);
}

TEST(OrderBook, Duplicate_replacement_id_is_rejected) {
  OrderBook book;

  book.process_order(Order(101, Side::Buy, 100, 10, 1, 1001));
  book.process_order(Order(102, Side::Sell, 110, 5, 2, 1001));

  auto result = book.replace_order(101, Order(102, Side::Buy, 99, 15, 3, 1001));

  EXPECT_FALSE(result.has_value());

  EXPECT_TRUE(book.contains_order(101));
  EXPECT_TRUE(book.contains_order(102));

  EXPECT_EQ(book.best_bid(), 100);
  EXPECT_EQ(book.best_ask(), 110);
}

TEST(OrderBook, Replacement_can_execute_immediately) {
  OrderBook book;

  book.process_order(Order(102, Side::Sell, 100, 5, 1, 1001));

  book.process_order(Order(101, Side::Buy, 90, 10, 2, 1001));

  auto result = book.replace_order(101, Order(103, Side::Buy, 100, 5, 3, 1001));

  ASSERT_TRUE(result.has_value());
  ASSERT_EQ(result->size(), 1);

  EXPECT_EQ((*result)[0].buy_order_id_, 103);
  EXPECT_EQ((*result)[0].sell_order_id_, 102);
  EXPECT_EQ((*result)[0].execution_price_, 100);
  EXPECT_EQ((*result)[0].executed_quantity_, 5);

  EXPECT_FALSE(book.contains_order(101));
  EXPECT_FALSE(book.contains_order(102));
  EXPECT_FALSE(book.contains_order(103));

  EXPECT_EQ(book.ask_level_count(), 0);
  EXPECT_EQ(book.bid_level_count(), 0);
}

TEST(OrderBookRestoreTest, RestoresValidSnapshot) {
  OrderBook original;

  const auto executions1 =
      original.process_order(make_order(1, Side::Buy, 100, 10));
  const auto executions2 =
      original.process_order(make_order(2, Side::Buy, 100, 5));
  const auto executions3 =
      original.process_order(make_order(3, Side::Sell, 110, 7));

  (void)executions1;
  (void)executions2;
  (void)executions3;

  const auto original_snapshot = original.snapshot();

  OrderBook restored;

  EXPECT_TRUE(restored.restore(original_snapshot));
  EXPECT_EQ(restored.snapshot(), original_snapshot);

  EXPECT_TRUE(restored.contains_order(1));
  EXPECT_TRUE(restored.contains_order(2));
  EXPECT_TRUE(restored.contains_order(3));
}

TEST(OrderBookRestoreTest, RejectsDuplicateOrderIds) {
  OrderBook target;

  const auto result = target.process_order(make_order(99, Side::Buy, 90, 3));
  (void)result;

  const auto before = target.snapshot();

  OrderBookSnapshot invalid_snapshot;

  invalid_snapshot.bids.push_back(PriceLevelSnapshot{
      Side::Buy,
      100,
      10,
      {make_snapshot_order(1, Side::Buy, 100, 5, 0, 1, OrderStatus::Open),
       make_snapshot_order(1, Side::Buy, 100, 5, 0, 2, OrderStatus::Open)}});

  EXPECT_FALSE(target.restore(invalid_snapshot));
  EXPECT_EQ(target.snapshot(), before);
  EXPECT_TRUE(target.contains_order(99));
}

TEST(OrderBookRestoreTest, RejectsOrderWithWrongPrice) {
  OrderBookSnapshot invalid_snapshot;

  invalid_snapshot.bids.push_back(PriceLevelSnapshot{
      Side::Buy,
      100,
      5,
      {make_snapshot_order(1, Side::Buy, 101, 5, 0, 1, OrderStatus::Open)}});

  OrderBook target;

  EXPECT_FALSE(target.restore(invalid_snapshot));
  EXPECT_TRUE(target.snapshot().bids.empty());
}

TEST(OrderBookDeltaTest, AddsOrder) {
  OrderBook book;

  OrderBookDelta delta{1,
                       {AddOrder{make_snapshot_order(1, Side::Buy, 100, 10, 0,
                                                     1, OrderStatus::Open)}}};

  EXPECT_TRUE(book.apply_delta(delta));
  EXPECT_TRUE(book.contains_order(1));

  const auto *level = book.bid_level(100);

  ASSERT_NE(level, nullptr);
  EXPECT_EQ(level->total_quantity, 10);
  EXPECT_EQ(level->order_count, 1);
}

TEST(OrderBookDeltaTest, UpdatesPartiallyFilledOrder) {
  OrderBook book;

  const auto result = book.process_order(make_order(1, Side::Buy, 100, 10));
  (void)result;

  OrderBookDelta delta{
      1,
      {UpdateOrder{make_snapshot_order(1, Side::Buy, 100, 10, 4, 1,
                                       OrderStatus::PartiallyFilled)}}};

  EXPECT_TRUE(book.apply_delta(delta));

  const auto *level = book.bid_level(100);

  ASSERT_NE(level, nullptr);
  EXPECT_EQ(level->total_quantity, 6);
  EXPECT_EQ(level->order_count, 1);

  const auto snapshot = book.snapshot();

  ASSERT_EQ(snapshot.bids.size(), 1);
  ASSERT_EQ(snapshot.bids[0].orders.size(), 1);

  EXPECT_EQ(snapshot.bids[0].orders[0].filled_quantity, 4);
  EXPECT_EQ(snapshot.bids[0].orders[0].status, OrderStatus::PartiallyFilled);
}

TEST(OrderBookDeltaTest, RemovesOrder) {
  OrderBook book;

  const auto result = book.process_order(make_order(1, Side::Buy, 100, 10));
  (void)result;

  OrderBookDelta delta{1, {RemoveOrder{1}}};

  EXPECT_TRUE(book.apply_delta(delta));
  EXPECT_FALSE(book.contains_order(1));
  EXPECT_EQ(book.bid_level_count(), 0);
}

TEST(OrderBookDeltaTest, AppliesMultipleOperationsInOrder) {
  OrderBook book;

  const auto result = book.process_order(make_order(1, Side::Buy, 100, 10));
  (void)result;

  OrderBookDelta delta{
      1,
      {UpdateOrder{make_snapshot_order(1, Side::Buy, 100, 10, 3, 1,
                                       OrderStatus::PartiallyFilled)},
       AddOrder{make_snapshot_order(2, Side::Buy, 100, 5, 0, 2,
                                    OrderStatus::Open)}}};

  EXPECT_TRUE(book.apply_delta(delta));

  const auto *level = book.bid_level(100);

  ASSERT_NE(level, nullptr);
  EXPECT_EQ(level->total_quantity, 12);
  EXPECT_EQ(level->order_count, 2);

  const auto snapshot = book.snapshot();

  ASSERT_EQ(snapshot.bids.size(), 1);
  ASSERT_EQ(snapshot.bids[0].orders.size(), 2);

  EXPECT_EQ(snapshot.bids[0].orders[0].id, 1);
  EXPECT_EQ(snapshot.bids[0].orders[1].id, 2);
}

TEST(OrderBookDeltaTest, RejectsInvalidDeltaWithoutChangingBook) {
  OrderBook book;

  const auto result = book.process_order(make_order(1, Side::Buy, 100, 10));
  (void)result;

  const auto before = book.snapshot();

  OrderBookDelta delta{1,
                       {AddOrder{make_snapshot_order(2, Side::Buy, 100, 5, 0, 2,
                                                     OrderStatus::Open)},
                        RemoveOrder{999}}};

  EXPECT_FALSE(book.apply_delta(delta));

  EXPECT_EQ(book.snapshot(), before);
  EXPECT_FALSE(book.contains_order(2));
  EXPECT_TRUE(book.contains_order(1));
}

TEST(OrderBookDeltaTest, RejectsDuplicateAddWithoutChangingBook) {
  OrderBook book;

  const auto result = book.process_order(make_order(1, Side::Buy, 100, 10));
  (void)result;

  const auto before = book.snapshot();

  OrderBookDelta delta{1,
                       {AddOrder{make_snapshot_order(1, Side::Buy, 100, 5, 0, 2,
                                                     OrderStatus::Open)}}};

  EXPECT_FALSE(book.apply_delta(delta));
  EXPECT_EQ(book.snapshot(), before);
}

TEST(OrderBook, ExecutionEventContainsBothAccountIds) {
  OrderBook book;

  book.process_order(Order{1, Side::Sell, 100, 10, 1, 2002});

  const auto executions =
      book.process_order(Order{2, Side::Buy, 100, 5, 2, 1001});

  ASSERT_EQ(executions.size(), 1);

  EXPECT_EQ(executions[0].buy_account_id_, 1001);
  EXPECT_EQ(executions[0].sell_account_id_, 2002);
}

TEST(OrderBookDeltaTest, RejectsAccountOwnershipChange) {
  OrderBook book;
  (void)book.process_order(make_order(1, Side::Buy, 100, 10, 1, 1001));
  const auto before = book.snapshot();
  const OrderBookDelta delta{
      1, {UpdateOrder{make_snapshot_order(1, Side::Buy, 100, 10, 3, 1,
                                         OrderStatus::PartiallyFilled, 2002)}}};

  EXPECT_FALSE(book.apply_delta(delta));
  EXPECT_EQ(book.snapshot(), before);
}

TEST(OrderBookRestoreTest, SnapshotPreservesAccountOwnership) {
  OrderBook original;

  original.process_order(Order{1, Side::Buy, 100, 10, 1, 1001});

  const auto saved = original.snapshot();

  OrderBook restored;
  ASSERT_TRUE(restored.restore(saved));

  const Order *order = restored.find_order(1);

  ASSERT_NE(order, nullptr);
  EXPECT_EQ(order->account_id, 1001);
}
