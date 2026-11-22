#ifndef CPPFIRST_MESSAGE_CHANNEL_SIMULATOR_H
#define CPPFIRST_MESSAGE_CHANNEL_SIMULATOR_H

#include "order_book_subscriber.h"

#include <cstddef>
#include <deque>
#include <optional>
#include <utility>

class MessageChannelSimulator {
public:
  explicit MessageChannelSimulator(OrderBookSubscriber &subscriber)
      : subscriber_(subscriber) {}

  void enqueue(const OrderBookDelta &delta) { pending_.push_back(delta); }

  [[nodiscard]] bool drop_next() {
    if (pending_.empty()) {
      return false;
    }

    pending_.pop_front();
    return true;
  }

  [[nodiscard]] std::optional<SubscriberResult> deliver_next() {
    if (pending_.empty()) {
      return std::nullopt;
    }

    const OrderBookDelta delta = std::move(pending_.front());
    pending_.pop_front();

    return subscriber_.on_delta(delta);
  }

  [[nodiscard]] std::optional<SubscriberResult> deliver_at(std::size_t index) {
    if (index >= pending_.size()) {
      return std::nullopt;
    }

    const auto it =
        pending_.begin() +
        static_cast<std::deque<OrderBookDelta>::difference_type>(index);

    const OrderBookDelta delta = std::move(*it);
    pending_.erase(it);

    return subscriber_.on_delta(delta);
  }

  [[nodiscard]] std::optional<std::pair<SubscriberResult, SubscriberResult>>
  duplicate_next() {
    if (pending_.empty()) {
      return std::nullopt;
    }

    const OrderBookDelta delta = std::move(pending_.front());
    pending_.pop_front();

    const SubscriberResult first = subscriber_.on_delta(delta);
    const SubscriberResult second = subscriber_.on_delta(delta);

    return std::pair{first, second};
  }

  [[nodiscard]] std::size_t pending_count() const noexcept {
    return pending_.size();
  }

private:
  OrderBookSubscriber &subscriber_;
  std::deque<OrderBookDelta> pending_;
};

#endif
