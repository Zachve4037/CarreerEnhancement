#ifndef CPPFIRST_ORDER_H
#define CPPFIRST_ORDER_H
#include <cstdint>
#include <optional>

struct ExecutionEvent;
using OrderId = std::uint64_t;
using Price = std::int64_t;
using Quantity = std::uint64_t;
using Sequence = std::uint64_t;
using AccountId = std::uint64_t;

enum class Side { Buy, Sell };

enum class OrderStatus {
  New,
  Open,
  PartiallyFilled,
  Filled,
  Cancelled,
  Rejected
};

struct Order {
  OrderId id;
  Side side;
  Price price;
  Quantity quantity;
  Quantity filled_quantity;
  Sequence sequence;
  OrderStatus status;
  AccountId account_id;

  Order(OrderId order_id, Side order_side, Price order_price,
        Quantity order_quantity, Sequence order_sequence, AccountId order_account_id = 0)
      : id(order_id), side(order_side), price(order_price),
        quantity(order_quantity), filled_quantity(0), sequence(order_sequence),
        status(OrderStatus::New), account_id(order_account_id) {}

  [[nodiscard]]
  Quantity remaining_quantity() const noexcept {
    return quantity - filled_quantity;
  }

  [[nodiscard]] bool apply_fill(Quantity quantity_) {
    if (quantity_ <= remaining_quantity() && quantity_ != 0) {
      filled_quantity += quantity_;
    } else {
      return false;
    }
    if (remaining_quantity() == 0) {
      status = OrderStatus::Filled;
    } else {
      status = OrderStatus::PartiallyFilled;
    }
    return true;
  }
};

struct NewOrder {
  OrderId id;
  Side side;
  Price price;
  Quantity quantity;
  AccountId account_id;

  bool operator==(const NewOrder&) const = default;
};

struct CancelOrder {
  OrderId id;
  AccountId account_id;

  bool operator==(const CancelOrder&) const = default;
};

enum class ValidationError {
  InvalidOrderId,
  InvalidSide,
  InvalidPrice,
  InvalidQuantity,
  InvalidAccountId
};

[[nodiscard]]
inline std::optional<ValidationError> validate(const NewOrder &command) {
  if (command.id <= 0) {
    return ValidationError::InvalidOrderId;
  }
  if (command.account_id == 0) {
    return ValidationError::InvalidAccountId;
  }
  if (command.side != Side::Buy && command.side != Side::Sell) {
    return ValidationError::InvalidSide;
  }
  if (command.price <= 0) {
    return ValidationError::InvalidPrice;
  }
  if (command.quantity == 0) {
    return ValidationError::InvalidQuantity;
  }
  return std::nullopt;
}

[[nodiscard]]
inline std::optional<ValidationError> validate(const CancelOrder &command) {
  if (command.id == 0) {
    return ValidationError::InvalidOrderId;
  }
  if (command.account_id == 0) {
    return ValidationError::InvalidAccountId;
  }

  return std::nullopt;
}

#endif // CPPFIRST_ORDER_H
