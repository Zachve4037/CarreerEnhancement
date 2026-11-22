#ifndef CPPFIRST_ORDER_BOOK_SUBSCRIBER_H
#define CPPFIRST_ORDER_BOOK_SUBSCRIBER_H

#include "order_book_publisher.h"

#include <limits>

enum class SubscriberState {
    Uninitialized,
    Synchronized,
    AwaitingSnapshot
};

enum class SubscriberResult {
    SnapshotApplied,
    SnapshotRejectedStale,
    SnapshotInvalid,
    Applied,
    IgnoredStale,
    GapDetected,
    InvalidDelta,
    NotInitialized,
    AwaitingSnapshot
};

class OrderBookSubscriber {
public:
    [[nodiscard]] SubscriberResult
    on_snapshot(const SequencedSnapshot& incoming) {
        if (state_ != SubscriberState::Uninitialized &&
            incoming.sequence < last_sequence_) {
            return SubscriberResult::SnapshotRejectedStale;
        }

        if (!book_.restore(incoming.snapshot)) {
            state_ = SubscriberState::AwaitingSnapshot;
            return SubscriberResult::SnapshotInvalid;
        }

        last_sequence_ = incoming.sequence;
        state_ = SubscriberState::Synchronized;

        return SubscriberResult::SnapshotApplied;
    }

    [[nodiscard]] SubscriberResult
    on_delta(const OrderBookDelta& delta) {
        if (state_ == SubscriberState::Uninitialized) {
            return SubscriberResult::NotInitialized;
        }

        if (state_ == SubscriberState::AwaitingSnapshot) {
            return SubscriberResult::AwaitingSnapshot;
        }

        if (delta.sequence <= last_sequence_) {
            return SubscriberResult::IgnoredStale;
        }

        if (last_sequence_ == std::numeric_limits<Sequence>::max() ||
            delta.sequence != last_sequence_ + 1) {
            state_ = SubscriberState::AwaitingSnapshot;
            return SubscriberResult::GapDetected;
        }

        if (!book_.apply_delta(delta)) {
            state_ = SubscriberState::AwaitingSnapshot;
            return SubscriberResult::InvalidDelta;
        }

        last_sequence_ = delta.sequence;
        return SubscriberResult::Applied;
    }

    [[nodiscard]] SubscriberState state() const noexcept {
        return state_;
    }

    [[nodiscard]] Sequence last_sequence() const noexcept {
        return last_sequence_;
    }

    [[nodiscard]] const OrderBook& book() const noexcept {
        return book_;
    }

private:
    OrderBook book_;
    Sequence last_sequence_{0};
    SubscriberState state_{SubscriberState::Uninitialized};
};

#endif
