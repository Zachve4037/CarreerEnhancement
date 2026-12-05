#include "../src/orderbook/command_parser.h"
#include <gtest/gtest.h>

TEST(CommandParser, ParsesBuyOrder) {
    const auto result = parse_command("NEW 1001 1 BUY 10500 10");

    ASSERT_TRUE(std::holds_alternative<Command>(result));

    const auto& command = std::get<Command>(result);
    ASSERT_TRUE(std::holds_alternative<NewOrder>(command));

    const auto& order = std::get<NewOrder>(command);
    EXPECT_EQ(order.account_id, 1001);
    EXPECT_EQ(order.id, 1);
    EXPECT_EQ(order.side, Side::Buy);
    EXPECT_EQ(order.price, 10500);
    EXPECT_EQ(order.quantity, 10);
}

TEST(CommandParser, ParsesSellOrder) {
    const auto result = parse_command("NEW 1002 2 SELL 10600 5");

    ASSERT_TRUE(std::holds_alternative<Command>(result));

    const auto& order = std::get<NewOrder>(std::get<Command>(result));

    EXPECT_EQ(order.account_id, 1002);
    EXPECT_EQ(order.id, 2);
    EXPECT_EQ(order.side, Side::Sell);
    EXPECT_EQ(order.price, 10600);
    EXPECT_EQ(order.quantity, 5);
}

TEST(CommandParser, ParsesCancelOrder) {
    const auto result = parse_command("CANCEL 1001 42");

    ASSERT_TRUE(std::holds_alternative<Command>(result));

    const auto& command = std::get<Command>(result);
    ASSERT_TRUE(std::holds_alternative<CancelOrder>(command));

    const auto& cancel = std::get<CancelOrder>(command);

    EXPECT_EQ(cancel.account_id, 1001);
    EXPECT_EQ(cancel.id, 42);
}

TEST(CommandParser, RejectsEmptyInput) {
    const auto result = parse_command("   ");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result), CommandError::EmptyInput);
}

TEST(CommandParser, RejectsUnknownCommand) {
    const auto result = parse_command("DELETE 1");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::UnknownCommand);
}

TEST(CommandParser, RejectsInvalidPrice) {
    const auto result = parse_command("NEW 1001 1 BUY 0 10");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::InvalidPrice);
}

TEST(CommandParser, RejectsInvalidAccountId) {
    const auto result = parse_command("NEW 0 1 BUY 10500 10");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::InvalidAccountId);
}

TEST(CommandParser, RejectsInvalidCancelAccountId) {
    const auto result = parse_command("CANCEL 0 42");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::InvalidAccountId);
}

TEST(CommandParser, RejectsMissingArgument) {
    const auto result = parse_command("NEW 1001 1 BUY 10500");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::MissingArgument);
}

TEST(CommandParser, RejectsExtraArgument) {
    const auto result = parse_command("CANCEL 1001 1 extra");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::UnexpectedArgument);
}

TEST(CommandParser, RejectsMalformedNumber) {
    const auto result = parse_command("NEW abc 1 BUY 10500 10");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::InvalidInteger);
}

TEST(CommandParser, RejectsOldProtocolWithoutAccountId) {
    const auto result = parse_command("NEW 1 BUY 10500 10");

    ASSERT_TRUE(std::holds_alternative<CommandError>(result));
    EXPECT_EQ(std::get<CommandError>(result),
              CommandError::MissingArgument);
}
