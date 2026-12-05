#ifndef CPPFIRST_ORDER_BOOK_H
#define CPPFIRST_ORDER_BOOK_H

#include "order.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

struct PriceLevel {
  Quantity total_quantity{0};
  std::size_t order_count{0};
  std::list<Order> orders;
};

struct ExecutionEvent {
  OrderId buy_order_id_;
  OrderId sell_order_id_;
  AccountId buy_account_id_;
  AccountId sell_account_id_;
  Price execution_price_;
  Quantity executed_quantity_;
};

struct OrderLocation {
  Side side;
  Price price;
  std::list<Order>::iterator order_it;
};

struct OrderSnapshot {
  OrderId id;
  Side side;
  Price price;
  Quantity quantity;
  Quantity filled_quantity;
  Sequence sequence;
  OrderStatus status;
  AccountId account_id;

  [[nodiscard]] Quantity remaining_quantity() const noexcept {
    return quantity - filled_quantity;
  }

  bool operator==(const OrderSnapshot &) const = default;
};

struct PriceLevelSnapshot {
  Side side;
  Price price;
  Quantity total_quantity;
  std::vector<OrderSnapshot> orders;

  bool operator==(const PriceLevelSnapshot &) const = default;
};

struct OrderBookSnapshot {
  std::vector<PriceLevelSnapshot> bids;
  std::vector<PriceLevelSnapshot> asks;

  bool operator==(const OrderBookSnapshot &) const = default;
};

struct AddOrder {
  OrderSnapshot order;
};

struct UpdateOrder {
  OrderSnapshot order;
};

struct RemoveOrder {
  OrderId order_id;
};

using OrderBookOperation = std::variant<AddOrder, UpdateOrder, RemoveOrder>;

struct OrderBookDelta {
  Sequence sequence;
  std::vector<OrderBookOperation> operations;
};

class OrderBook {
public:
  [[nodiscard]] bool add_order(Side side, Price price, Quantity quantity) {
    if (price <= 0 || quantity == 0 ||
        (side != Side::Buy && side != Side::Sell)) {
      return false;
    }

    if (side == Side::Buy) {
      auto &level = bids_[price];
      level.total_quantity += quantity;
      ++level.order_count;
    } else {
      auto &level = asks_[price];
      level.total_quantity += quantity;
      ++level.order_count;
    }

    return true;
  }

  [[nodiscard]] std::optional<Price> best_bid() const noexcept {
    if (bids_.empty()) {
      return std::nullopt;
    }
    return bids_.begin()->first;
  }

  [[nodiscard]] std::optional<Price> best_ask() const noexcept {
    if (asks_.empty()) {
      return std::nullopt;
    }
    return asks_.begin()->first;
  }

  [[nodiscard]] const PriceLevel *bid_level(Price price) const noexcept {
    const auto it = bids_.find(price);
    return it == bids_.end() ? nullptr : &it->second;
  }

  [[nodiscard]] const PriceLevel *ask_level(Price price) const noexcept {
    const auto it = asks_.find(price);
    return it == asks_.end() ? nullptr : &it->second;
  }

  [[nodiscard]] std::size_t bid_level_count() const noexcept {
    return bids_.size();
  }

  [[nodiscard]] std::size_t ask_level_count() const noexcept {
    return asks_.size();
  }

  [[nodiscard]] static bool prices_cross(Side side, Price incoming_price,
                                         Price resting_price) noexcept {
    return (side == Side::Buy && incoming_price >= resting_price) ||
           (side == Side::Sell && incoming_price <= resting_price);
  }

  [[nodiscard]] std::optional<Price>
  best_opposite_price(Side side) const noexcept {
    if (side == Side::Buy && !asks_.empty()) {
      return asks_.begin()->first;
    }

    if (side == Side::Sell && !bids_.empty()) {
      return bids_.begin()->first;
    }

    return std::nullopt;
  }

  [[nodiscard]] std::optional<ExecutionEvent> execute_event(Order &incoming,
                                                            Order &resting) {
    if (incoming.side == resting.side ||
        !prices_cross(incoming.side, incoming.price, resting.price)) {
      return std::nullopt;
    }

    const Quantity incoming_remaining = incoming.remaining_quantity();
    const Quantity resting_remaining = resting.remaining_quantity();

    if (incoming_remaining == 0 || resting_remaining == 0) {
      return std::nullopt;
    }

    const Quantity executed_quantity =
        std::min(incoming_remaining, resting_remaining);

    if (!incoming.apply_fill(executed_quantity) ||
        !resting.apply_fill(executed_quantity)) {
      return std::nullopt;
    }

    const OrderId buy_id =
        incoming.side == Side::Buy ? incoming.id : resting.id;
    const OrderId sell_id =
        incoming.side == Side::Sell ? incoming.id : resting.id;
    const AccountId buy_account_id =
        incoming.side == Side::Buy ? incoming.account_id : resting.account_id;
    const AccountId sell_account_id =
        incoming.side == Side::Sell ? incoming.account_id : resting.account_id;

    return ExecutionEvent{buy_id,          sell_id,       buy_account_id,
                          sell_account_id, resting.price, executed_quantity};
  }

  [[nodiscard]] std::vector<ExecutionEvent> match_order(Order &incoming) {
    std::vector<ExecutionEvent> executions;

    if (incoming.side == Side::Buy) {
      match_against(incoming, asks_, executions);
    } else {
      match_against(incoming, bids_, executions);
    }

    return executions;
  }

  [[nodiscard]] std::vector<ExecutionEvent> process_order(Order incoming) {
    if (!is_valid_order(incoming)) {
      return {};
    }

    auto executions = match_order(incoming);

    if (incoming.remaining_quantity() == 0) {
      return executions;
    }

    if (incoming.filled_quantity == 0) {
      incoming.status = OrderStatus::Open;
    }

    if (incoming.side == Side::Buy) {
      auto &level = bids_[incoming.price];

      level.total_quantity += incoming.remaining_quantity();
      ++level.order_count;

      level.orders.push_back(std::move(incoming));

      auto order_it = std::prev(level.orders.end());

      order_index_.emplace(order_it->id,
                           OrderLocation{Side::Buy, order_it->price, order_it});
    } else {
      auto &level = asks_[incoming.price];

      level.total_quantity += incoming.remaining_quantity();
      ++level.order_count;

      level.orders.push_back(std::move(incoming));

      auto order_it = std::prev(level.orders.end());

      order_index_.emplace(
          order_it->id, OrderLocation{Side::Sell, order_it->price, order_it});
    }

    return executions;
  }

  [[nodiscard]] bool cancel_order(OrderId id) {
    auto index_it = order_index_.find(id);
    if (index_it == order_index_.end()) {
      return false;
    }
    const OrderLocation location = index_it->second;

    if (location.side == Side::Buy) {
      auto level_it = bids_.find(location.price);

      if (level_it == bids_.end()) {
        return false;
      }

      auto &level = level_it->second;

      level.total_quantity -= location.order_it->remaining_quantity();
      --level.order_count;

      level.orders.erase(location.order_it);
      order_index_.erase(index_it);

      if (level.orders.empty()) {
        bids_.erase(level_it);
      }
    } else {
      auto level_it = asks_.find(location.price);

      if (level_it == asks_.end()) {
        return false;
      }

      auto &level = level_it->second;

      level.total_quantity -= location.order_it->remaining_quantity();
      --level.order_count;

      level.orders.erase(location.order_it);
      order_index_.erase(index_it);

      if (level.orders.empty()) {
        asks_.erase(level_it);
      }
    }
    return true;
  }

  [[nodiscard]] std::optional<std::vector<ExecutionEvent>>
  replace_order(OrderId old_id, Order replacement) {
    if (!contains_order(old_id)) {
      return std::nullopt;
    }

    const NewOrder command{replacement.id, replacement.side, replacement.price,
                           replacement.quantity, replacement.account_id};

    if (validate(command).has_value()) {
      return std::nullopt;
    }

    if (contains_order(replacement.id)) {
      return std::nullopt;
    }

    if (!cancel_order(old_id)) {
      return std::nullopt;
    }

    return process_order(replacement);
  }

  /// Just a helper function for the tests
  [[nodiscard]] bool contains_order(OrderId id) const {
    return order_index_.contains(id);
  }

  [[nodiscard]] OrderBookSnapshot snapshot() const {
    OrderBookSnapshot result;
    result.bids.reserve(bids_.size());
    result.asks.reserve(asks_.size());

    append_snapshot_side(bids_, Side::Buy, result.bids);
    append_snapshot_side(asks_, Side::Sell, result.asks);

    return result;
  }

  [[nodiscard]] bool restore(const OrderBookSnapshot &snapshot) {
    decltype(bids_) restored_bids;
    decltype(asks_) restored_asks;
    decltype(order_index_) restored_order_index;

    const auto restore_side = [&](const std::vector<PriceLevelSnapshot> &levels,
                                  Side expected_side,
                                  auto &destination) -> bool {
      for (const auto &level_snapshot : levels) {
        if (level_snapshot.side != expected_side || level_snapshot.price <= 0 ||
            level_snapshot.orders.empty()) {
          return false;
        }

        auto [level_it, inserted] =
            destination.try_emplace(level_snapshot.price);

        if (!inserted) {
          return false;
        }

        auto &level = level_it->second;

        for (const auto &saved_order : level_snapshot.orders) {
          if (saved_order.id == 0 || saved_order.side != expected_side ||
              saved_order.price != level_snapshot.price ||
              saved_order.quantity == 0 ||
              saved_order.filled_quantity >= saved_order.quantity) {
            return false;
          }

          const bool valid_status =
              (saved_order.status == OrderStatus::Open &&
               saved_order.filled_quantity == 0) ||
              (saved_order.status == OrderStatus::PartiallyFilled &&
               saved_order.filled_quantity > 0);

          if (!valid_status) {
            return false;
          }

          const Quantity remaining = saved_order.remaining_quantity();

          if (remaining >
              std::numeric_limits<Quantity>::max() - level.total_quantity) {
            return false;
          }

          Order order{saved_order.id, saved_order.side, saved_order.price,
                      saved_order.quantity, saved_order.sequence, saved_order.account_id};

          order.filled_quantity = saved_order.filled_quantity;
          order.status = saved_order.status;

          level.orders.push_back(std::move(order));

          auto order_it = std::prev(level.orders.end());

          const auto [index_it, index_inserted] = restored_order_index.emplace(
              order_it->id,
              OrderLocation{expected_side, order_it->price, order_it});

          if (!index_inserted) {
            return false;
          }

          level.total_quantity += remaining;
        }

        level.order_count = level.orders.size();
      }

      return true;
    };

    if (!restore_side(snapshot.bids, Side::Buy, restored_bids) ||
        !restore_side(snapshot.asks, Side::Sell, restored_asks)) {
      return false;
    }

    bids_.swap(restored_bids);
    asks_.swap(restored_asks);
    order_index_.swap(restored_order_index);

    return true;
  }

  [[nodiscard]] bool apply_delta(const OrderBookDelta &delta) {
    OrderBook candidate;

    if (!candidate.restore(snapshot())) {
      return false;
    }

    const auto is_active_order = [](const OrderSnapshot &order) {
      if (order.id == 0 || order.price <= 0 || order.quantity == 0 ||
          order.filled_quantity >= order.quantity ||
          (order.side != Side::Buy && order.side != Side::Sell)) {
        return false;
      }

      return (order.status == OrderStatus::Open &&
              order.filled_quantity == 0) ||
             (order.status == OrderStatus::PartiallyFilled &&
              order.filled_quantity > 0);
    };

    for (const auto &operation : delta.operations) {
      if (const auto *add = std::get_if<AddOrder>(&operation)) {
        const auto &saved = add->order;

        if (!is_active_order(saved) || candidate.contains_order(saved.id)) {
          return false;
        }

        Order order{saved.id, saved.side, saved.price, saved.quantity,
                    saved.sequence, saved.account_id};

        order.filled_quantity = saved.filled_quantity;
        order.status = saved.status;

        const auto add_to_book = [&](auto &book) {
          auto &level = book[saved.price];

          const Quantity remaining = saved.remaining_quantity();

          if (remaining >
              std::numeric_limits<Quantity>::max() - level.total_quantity) {
            return false;
          }

          level.orders.push_back(std::move(order));
          auto order_it = std::prev(level.orders.end());

          level.total_quantity += remaining;
          ++level.order_count;

          candidate.order_index_.emplace(
              saved.id, OrderLocation{saved.side, saved.price, order_it});

          return true;
        };

        const bool inserted = saved.side == Side::Buy
                                  ? add_to_book(candidate.bids_)
                                  : add_to_book(candidate.asks_);

        if (!inserted) {
          return false;
        }
      } else if (const auto *update = std::get_if<UpdateOrder>(&operation)) {
        const auto &saved = update->order;

        if (!is_active_order(saved)) {
          return false;
        }

        auto index_it = candidate.order_index_.find(saved.id);

        if (index_it == candidate.order_index_.end()) {
          return false;
        }

        const OrderLocation &location = index_it->second;
        Order &existing = *location.order_it;

        // An update must not change order identity,
        // account, price, quantity, side or FIFO priority.
        if (existing.side != saved.side || existing.price != saved.price ||
            existing.quantity != saved.quantity ||
            existing.sequence != saved.sequence ||
            existing.account_id != saved.account_id) {
          return false;
        }

        const auto update_in_book = [&](auto &book) {
          auto level_it = book.find(saved.price);

          if (level_it == book.end()) {
            return false;
          }

          auto &level = level_it->second;

          const Quantity old_remaining = existing.remaining_quantity();

          const Quantity new_remaining = saved.remaining_quantity();

          if (level.total_quantity < old_remaining) {
            return false;
          }

          const Quantity quantity_without_order =
              level.total_quantity - old_remaining;

          if (new_remaining >
              std::numeric_limits<Quantity>::max() - quantity_without_order) {
            return false;
          }

          level.total_quantity = quantity_without_order + new_remaining;

          existing.filled_quantity = saved.filled_quantity;
          existing.status = saved.status;

          return true;
        };

        bool updated = false;

        if (saved.side == Side::Buy) {
          updated = update_in_book(candidate.bids_);
        } else if (saved.side == Side::Sell) {
          updated = update_in_book(candidate.asks_);
        }

        if (!updated) {
          return false;
        }
      }

      // ---------------------------------------------------------
      // REMOVE ORDER
      // ---------------------------------------------------------
      else if (const auto *remove = std::get_if<RemoveOrder>(&operation)) {
        if (!candidate.cancel_order(remove->order_id)) {
          return false;
        }
      }
    }

    // All operations succeeded. Commit the new state.
    bids_.swap(candidate.bids_);
    asks_.swap(candidate.asks_);
    order_index_.swap(candidate.order_index_);

    return true;
  }

  [[nodiscard]] const Order* find_order(OrderId id) const noexcept {
    const auto index_it = order_index_.find(id);

    if (index_it == order_index_.end()) {
      return nullptr;
    }

    return &(*index_it->second.order_it);
  }

private:
  std::map<Price, PriceLevel, std::greater<Price>> bids_;
  std::map<Price, PriceLevel, std::less<Price>> asks_;
  std::unordered_map<OrderId, OrderLocation> order_index_;

  template <typename Book>
  static void append_snapshot_side(const Book &book, Side side,
                                   std::vector<PriceLevelSnapshot> &out) {

    for (const auto &[price, level] : book) {
      PriceLevelSnapshot level_snapshot;
      level_snapshot.side = side;
      level_snapshot.price = price;
      level_snapshot.total_quantity = level.total_quantity;
      level_snapshot.orders.reserve(level.orders.size());

      for (const auto &order : level.orders) {
        level_snapshot.orders.push_back(
            OrderSnapshot{order.id, order.side, order.price, order.quantity,
                          order.filled_quantity, order.sequence, order.status,
                          order.account_id});
      }

      out.push_back(std::move(level_snapshot));
    }
  }

  template <typename Book>
  void match_against(Order &incoming, Book &opposite_book,
                     std::vector<ExecutionEvent> &executions) {

    while (incoming.remaining_quantity() > 0) {
      const auto best_price = best_opposite_price(incoming.side);

      if (!best_price ||
          !prices_cross(incoming.side, incoming.price, *best_price)) {
        break;
      }

      auto level_it = opposite_book.find(*best_price);

      if (level_it == opposite_book.end()) {
        break;
      }

      auto &level = level_it->second;
      auto &resting_orders = level.orders;

      if (resting_orders.empty()) {
        opposite_book.erase(level_it);
        continue;
      }

      Order &resting = resting_orders.front();
      const auto execution = execute_event(incoming, resting);

      if (!execution) {
        break;
      }

      executions.push_back(*execution);

      level.total_quantity -= execution->executed_quantity_;

      if (resting.status == OrderStatus::Filled) {
        order_index_.erase(resting.id);
        resting_orders.pop_front();
        --level.order_count;
      }

      if (resting_orders.empty()) {
        opposite_book.erase(level_it);
      }
    }
  }

  [[nodiscard]] bool is_valid_order(const Order &order) const {
    return order.id != 0 && !order_index_.contains(order.id) &&
           order.price > 0 && order.quantity > 0 &&
           (order.side == Side::Buy || order.side == Side::Sell);
  }
};

#endif
