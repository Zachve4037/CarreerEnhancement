#include "../src/orderbook/request_processor.h"
#include <gtest/gtest.h>

// ------------------------------------------------------------
// Existing idempotency tests
// ------------------------------------------------------------

TEST(RequestProcessor, Repeated_new_request_is_not_processed_twice) {
    RequestProcessor processor;
    ClientRequest request = NewOrder{101, Side::Buy, 100, 5, 1001};

    auto first = processor.process(5001, request);
    auto second = processor.process(5001, request);

    EXPECT_TRUE(first.accepted);
    EXPECT_TRUE(second.accepted);
    EXPECT_TRUE(processor.order_book().contains_order(101));
    ASSERT_NE(processor.order_book().find_order(101), nullptr);
    EXPECT_EQ(processor.order_book().find_order(101)->account_id, 1001);
    ASSERT_NE(processor.order_book().bid_level(100), nullptr);
    EXPECT_EQ(processor.order_book().bid_level(100)->total_quantity, 5);
    EXPECT_EQ(first.executions.size(), second.executions.size());
}

TEST(RequestProcessor, Repeated_cancel_request_returns_cached_result) {
    RequestProcessor processor;

    ASSERT_TRUE(processor.process(
        5001, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);

    ClientRequest request = CancelOrder{101, 1001};

    auto first = processor.process(5002, request);
    auto second = processor.process(5002, request);

    EXPECT_TRUE(first.accepted);
    EXPECT_TRUE(second.accepted);
    EXPECT_FALSE(processor.order_book().contains_order(101));
    EXPECT_EQ(processor.order_book().bid_level_count(), 0);
}

TEST(RequestProcessor, Account_cannot_cancel_another_accounts_order) {
    RequestProcessor processor;
    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);

    const auto result = processor.process(2, CancelOrder{101, 2002});
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::AccountOwnershipViolation);
    EXPECT_TRUE(processor.order_book().contains_order(101));
}

TEST(RequestProcessor, Account_cannot_replace_another_accounts_order) {
    RequestProcessor processor;
    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);

    const auto result = processor.process(
        2, ReplaceOrder{101, NewOrder{102, Side::Buy, 99, 5, 2002}});
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::AccountOwnershipViolation);
    EXPECT_TRUE(processor.order_book().contains_order(101));
    EXPECT_FALSE(processor.order_book().contains_order(102));
}

TEST(RequestProcessor, Repeated_replace_request_is_not_processed_twice) {
    RequestProcessor processor;

    ASSERT_TRUE(processor.process(
        5001, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);

    ClientRequest request = ReplaceOrder{
        101, NewOrder{102, Side::Buy, 99, 15, 1001}
    };

    auto first = processor.process(5002, request);
    auto second = processor.process(5002, request);

    EXPECT_TRUE(first.accepted);
    EXPECT_TRUE(second.accepted);
    EXPECT_FALSE(processor.order_book().contains_order(101));
    EXPECT_TRUE(processor.order_book().contains_order(102));
    ASSERT_NE(processor.order_book().find_order(102), nullptr);
    EXPECT_EQ(processor.order_book().find_order(102)->account_id, 1001);

    ASSERT_NE(processor.order_book().bid_level(99), nullptr);
    EXPECT_EQ(processor.order_book().bid_level(99)->total_quantity, 15);
}

TEST(RequestProcessor, Reusing_request_id_with_different_payload_is_rejected) {
    RequestProcessor processor;

    auto first = processor.process(
        5001, NewOrder{101, Side::Buy, 100, 5, 1001});

    auto second = processor.process(
        5001, NewOrder{102, Side::Buy, 105, 10, 1001});

    EXPECT_TRUE(first.accepted);
    EXPECT_FALSE(second.accepted);
    EXPECT_EQ(
        second.error,
        RequestError::DuplicateRequestIdWithDifferentPayload);

    EXPECT_TRUE(processor.order_book().contains_order(101));
    EXPECT_FALSE(processor.order_book().contains_order(102));
}

TEST(RequestProcessor, Repeated_rejected_request_returns_cached_rejection) {
    RequestProcessor processor;
    ClientRequest request = NewOrder{101, Side::Buy, 0, 5, 1001};

    auto first = processor.process(5001, request);
    auto second = processor.process(5001, request);

    EXPECT_FALSE(first.accepted);
    EXPECT_FALSE(second.accepted);
    EXPECT_EQ(first.error, RequestError::InvalidPrice);
    EXPECT_EQ(second.error, RequestError::InvalidPrice);
    EXPECT_FALSE(processor.order_book().contains_order(101));
}

// ------------------------------------------------------------
// Command ordering tests
// ------------------------------------------------------------

TEST(RequestProcessor, Rejects_command_that_arrives_out_of_order) {
    RequestProcessor processor;

    // Sequence 2 arrives before sequence 1.
    auto result = processor.process(
        5002, 2, NewOrder{102, Side::Buy, 100, 5, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::OutOfOrderCommand);
    EXPECT_FALSE(processor.order_book().contains_order(102));

    // Sequence 1 can still be processed.
    auto first = processor.process(
        5001, 1, NewOrder{101, Side::Buy, 100, 5, 1001});

    EXPECT_TRUE(first.accepted);

    // Sequence 2 can now be retried.
    auto second = processor.process(
        5002, 2, NewOrder{102, Side::Buy, 100, 10, 1001});

    EXPECT_TRUE(second.accepted);
    EXPECT_TRUE(processor.order_book().contains_order(102));
}

TEST(RequestProcessor, Rejected_domain_command_still_consumes_sequence) {
    RequestProcessor processor;

    auto cancel = processor.process(
        5001, 1, CancelOrder{999, 1001});

    EXPECT_FALSE(cancel.accepted);
    EXPECT_EQ(cancel.error, RequestError::UnknownOrder);

    auto new_order = processor.process(
        5002, 2, NewOrder{101, Side::Buy, 100, 5, 1001});

    EXPECT_TRUE(new_order.accepted);
}

// ------------------------------------------------------------
// Replay tests
// ------------------------------------------------------------

TEST(RequestProcessor, Replaying_history_reproduces_final_book_state) {
    RequestProcessor original;

    ASSERT_TRUE(original.process(
        5001, 1, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);

    ASSERT_TRUE(original.process(
        5002, 2, NewOrder{102, Side::Sell, 110, 5, 1001}).accepted);

    ASSERT_TRUE(original.process(
        5003, 3, CancelOrder{101, 1001}).accepted);

    ASSERT_TRUE(original.process(
        5004, 4, NewOrder{103, Side::Buy, 105, 7, 1001}).accepted);

    RequestProcessor replayed;
    const auto replay_results = replayed.replay(original.history());

    ASSERT_EQ(replay_results.size(), original.history().size());

    EXPECT_EQ(
        replayed.order_book().best_bid(),
        original.order_book().best_bid());

    EXPECT_EQ(
        replayed.order_book().best_ask(),
        original.order_book().best_ask());

    EXPECT_EQ(
        replayed.order_book().bid_level_count(),
        original.order_book().bid_level_count());

    EXPECT_EQ(
        replayed.order_book().ask_level_count(),
        original.order_book().ask_level_count());

    ASSERT_NE(replayed.order_book().bid_level(105), nullptr);
    ASSERT_NE(original.order_book().bid_level(105), nullptr);

    EXPECT_EQ(
        replayed.order_book().bid_level(105)->total_quantity,
        original.order_book().bid_level(105)->total_quantity);
}

TEST(RequestProcessor, Replay_reproduces_execution_events) {
    RequestProcessor original;

    ASSERT_TRUE(original.process(
        5001, 1, NewOrder{101, Side::Sell, 100, 10, 2002}).accepted);

    auto result = original.process(
        5002, 2, NewOrder{102, Side::Buy, 100, 5, 1001});

    ASSERT_TRUE(result.accepted);
    ASSERT_EQ(result.executions.size(), 1);

    RequestProcessor replayed;
    const auto replay_results = replayed.replay(original.history());

    ASSERT_EQ(replay_results.size(), 2);
    ASSERT_EQ(replay_results[1].executions.size(), 1);

    const auto& original_event = result.executions[0];
    const auto& replayed_event = replay_results[1].executions[0];

    EXPECT_EQ(original_event.buy_account_id_, 1001);
    EXPECT_EQ(original_event.sell_account_id_, 2002);
    EXPECT_EQ(replayed_event.buy_account_id_, original_event.buy_account_id_);
    EXPECT_EQ(replayed_event.sell_account_id_, original_event.sell_account_id_);
    EXPECT_EQ(replayed_event.buy_order_id_, original_event.buy_order_id_);
    EXPECT_EQ(replayed_event.sell_order_id_, original_event.sell_order_id_);
    EXPECT_EQ(replayed_event.execution_price_, original_event.execution_price_);
    EXPECT_EQ(
        replayed_event.executed_quantity_,
        original_event.executed_quantity_);
}

TEST(RequestProcessor, Replay_preserves_rejected_commands) {
    RequestProcessor original;

    auto rejected = original.process(
        5001, 1, CancelOrder{999, 1001});

    ASSERT_FALSE(rejected.accepted);
    ASSERT_EQ(rejected.error, RequestError::UnknownOrder);

    ASSERT_TRUE(original.process(
        5002, 2, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);

    RequestProcessor replayed;
    const auto results = replayed.replay(original.history());

    ASSERT_EQ(results.size(), 2);
    EXPECT_FALSE(results[0].accepted);
    EXPECT_EQ(results[0].error, RequestError::UnknownOrder);
    EXPECT_TRUE(results[1].accepted);
}

// ------------------------------------------------------------
// Determinism and error taxonomy
// ------------------------------------------------------------

TEST(RequestProcessor, Cancel_and_replace_produce_deterministic_results) {
    RequestProcessor first;
    RequestProcessor second;

    const std::vector<ClientRequest> commands{
        NewOrder{101, Side::Buy, 100, 10, 1001},
        ReplaceOrder{101, NewOrder{102, Side::Buy, 99, 15, 1001}},
        CancelOrder{102, 1001}
    };

    RequestId request_id = 1;

    for (const auto& command : commands) {
        const auto first_result = first.process(request_id, command);
        const auto second_result = second.process(request_id, command);

        EXPECT_EQ(first_result.accepted, second_result.accepted);
        EXPECT_EQ(first_result.error, second_result.error);
        EXPECT_EQ(
            first_result.executions.size(),
            second_result.executions.size());

        ++request_id;
    }

    EXPECT_EQ(first.order_book().best_bid(),
              second.order_book().best_bid());

    EXPECT_EQ(first.order_book().best_ask(),
              second.order_book().best_ask());

    EXPECT_EQ(first.order_book().bid_level_count(),
              second.order_book().bid_level_count());

    EXPECT_EQ(first.order_book().ask_level_count(),
              second.order_book().ask_level_count());
}

TEST(RequestProcessor, Reports_unknown_order_error) {
    RequestProcessor processor;

    const auto result = processor.process(
        5001, CancelOrder{999, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::UnknownOrder);
}

TEST(RequestProcessor, Reports_invalid_quantity_error) {
    RequestProcessor processor;

    const auto result = processor.process(
        5001, NewOrder{101, Side::Buy, 100, 0, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::InvalidQuantity);
}

TEST(RequestProcessor, Rejects_zero_request_id) {
    RequestProcessor processor;

    const auto result = processor.process(
        0, NewOrder{101, Side::Buy, 100, 5, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::InvalidRequestId);
}

TEST(RequestProcessor, Rejects_missing_account_id_for_each_command_type) {
    const std::vector<ClientRequest> commands{
        NewOrder{101, Side::Buy, 100, 5, 0},
        CancelOrder{101, 0},
        ReplaceOrder{101, NewOrder{102, Side::Buy, 100, 5, 0}}};

    for (const auto& command : commands) {
        RequestProcessor processor;
        ASSERT_TRUE(processor.process(1, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);
        const auto before = processor.order_book().snapshot();
        const auto result = processor.process(2, command);
        EXPECT_FALSE(result.accepted);
        EXPECT_EQ(result.error, RequestError::InvalidAccountId);
        EXPECT_EQ(processor.order_book().snapshot(), before);
        EXPECT_EQ(processor.next_command_sequence(), 3);
    }
}

TEST(RequestProcessor, Account_change_is_a_different_retry_payload) {
    const std::vector<ClientRequest> commands{
        NewOrder{102, Side::Buy, 99, 5, 1001},
        CancelOrder{101, 1001},
        ReplaceOrder{101, NewOrder{102, Side::Buy, 99, 5, 1001}}};

    for (auto command : commands) {
        RequestProcessor processor;
        ASSERT_TRUE(processor.process(1, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);
        ASSERT_TRUE(processor.process(2, command).accepted);
        const auto before = processor.order_book().snapshot();
        std::visit([](auto& request) {
            if constexpr (requires { request.account_id; }) {
                request.account_id = 2002;
            } else {
                request.replacement.account_id = 2002;
            }
        }, command);
        const auto result = processor.process(2, command);
        EXPECT_FALSE(result.accepted);
        EXPECT_EQ(result.error, RequestError::DuplicateRequestIdWithDifferentPayload);
        EXPECT_EQ(processor.order_book().snapshot(), before);
    }
}


// ------------------------------------------------------------
// Pre-trade risk controls and deterministic audit events
// ------------------------------------------------------------

TEST(RequestProcessorRiskTest, RejectsOrderAboveConfiguredMaximumSize) {
    RequestProcessor processor(RiskConfig{5, 20});

    const auto result = processor.process(
        1, NewOrder{101, Side::Buy, 100, 6, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::MaxOrderSizeExceeded);
    EXPECT_FALSE(processor.order_book().contains_order(101));
}

TEST(RequestProcessorRiskTest, EnforcesLongPositionIncludingRestingBuyOrders) {
    RequestProcessor processor(RiskConfig{10, 15});

    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);

    const auto result = processor.process(
        2, NewOrder{102, Side::Buy, 99, 6, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::PositionLimitExceeded);
    EXPECT_FALSE(processor.order_book().contains_order(102));
}

TEST(RequestProcessorRiskTest, EnforcesShortPositionIncludingRestingSellOrders) {
    RequestProcessor processor(RiskConfig{10, 15});

    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Sell, 100, 10, 1001}).accepted);

    const auto result = processor.process(
        2, NewOrder{102, Side::Sell, 101, 6, 1001});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::PositionLimitExceeded);
}

TEST(RequestProcessorRiskTest, FilledQuantityMovesPositionButRemainingOrderStillConsumesRisk) {
    RequestProcessor processor(RiskConfig{10, 10});

    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);
    ASSERT_TRUE(processor.process(
        2, NewOrder{201, Side::Sell, 100, 4, 2002}).accepted);

    EXPECT_EQ(processor.position(1001), 4);
    EXPECT_EQ(processor.position(2002), -4);

    // Account 1001 has position +4 and six remaining buy units: its total
    // potential long exposure is still 10, so another unit would exceed it.
    const auto rejected = processor.process(
        3, NewOrder{102, Side::Buy, 99, 1, 1001});
    EXPECT_FALSE(rejected.accepted);
    EXPECT_EQ(rejected.error, RequestError::PositionLimitExceeded);

    // Build the equivalent short-side case: account 3003 rests a sell order
    // of 10, then account 4004 buys 4, leaving six sell units open.
    ASSERT_TRUE(processor.process(
        4, NewOrder{301, Side::Sell, 110, 10, 3003}).accepted);
    ASSERT_TRUE(processor.process(
        5, NewOrder{401, Side::Buy, 110, 4, 4004}).accepted);
    EXPECT_EQ(processor.position(3003), -4);
    const auto seller_rejected = processor.process(
        6, NewOrder{302, Side::Sell, 111, 1, 3003});
    EXPECT_FALSE(seller_rejected.accepted);
    EXPECT_EQ(seller_rejected.error, RequestError::PositionLimitExceeded);
}

TEST(RequestProcessorRiskTest, CancelReleasesOpenOrderRisk) {
    RequestProcessor processor(RiskConfig{10, 10});

    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);
    ASSERT_TRUE(processor.process(
        2, CancelOrder{101, 1001}).accepted);

    const auto next = processor.process(
        3, NewOrder{102, Side::Buy, 100, 10, 1001});
    EXPECT_TRUE(next.accepted);
}

TEST(RequestProcessorRiskTest, ReplaceExcludesOldOrderFromPositionProjection) {
    RequestProcessor processor(RiskConfig{10, 10});

    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 10, 1001}).accepted);

    const auto replaced = processor.process(
        2, ReplaceOrder{101, NewOrder{102, Side::Buy, 99, 10, 1001}});

    EXPECT_TRUE(replaced.accepted);
    EXPECT_FALSE(processor.order_book().contains_order(101));
    EXPECT_TRUE(processor.order_book().contains_order(102));
}

TEST(RequestProcessorAuditTest, RecordsDeterministicRiskRejection) {
    RequestProcessor processor(RiskConfig{5, 20});
    const ClientRequest request = NewOrder{101, Side::Buy, 100, 6, 1001};

    const auto first = processor.process(5001, request);
    const auto retry = processor.process(5001, request);

    EXPECT_FALSE(first.accepted);
    EXPECT_FALSE(retry.accepted);
    EXPECT_EQ(first.error, RequestError::MaxOrderSizeExceeded);
    EXPECT_EQ(retry.error, RequestError::MaxOrderSizeExceeded);
    ASSERT_EQ(processor.audit_log().size(), 1U);

    const auto& event = processor.audit_log().front();
    EXPECT_EQ(event.request_id, 5001U);
    EXPECT_EQ(event.command_sequence, 1U);
    EXPECT_EQ(event.account_id, 1001U);
    EXPECT_FALSE(event.result.accepted);
    EXPECT_EQ(event.result.error, RequestError::MaxOrderSizeExceeded);
}

TEST(RequestProcessorAuditTest, AuditSequenceIncludesAcceptedAndRejectedCommands) {
    RequestProcessor processor(RiskConfig{5, 20});

    const auto rejected = processor.process(
        1, NewOrder{101, Side::Buy, 100, 6, 1001});
    const auto accepted = processor.process(
        2, NewOrder{102, Side::Buy, 100, 5, 1001});

    EXPECT_FALSE(rejected.accepted);
    EXPECT_TRUE(accepted.accepted);
    ASSERT_EQ(processor.audit_log().size(), 2U);
    EXPECT_EQ(processor.audit_log()[0].command_sequence, 1U);
    EXPECT_EQ(processor.audit_log()[1].command_sequence, 2U);
    EXPECT_EQ(processor.audit_log()[0].result.error,
              RequestError::MaxOrderSizeExceeded);
    EXPECT_TRUE(processor.audit_log()[1].result.accepted);
}

TEST(RequestProcessorRiskTest, RejectsInvalidRiskConfiguration) {
    EXPECT_THROW((RequestProcessor(RiskConfig{0, 10})), std::invalid_argument);
    EXPECT_THROW((RequestProcessor(RiskConfig{11, 10})), std::invalid_argument);
}


TEST(RequestProcessorAuditTest, ReplayReproducesRiskRejectionAndAuditOrdering) {
    const RiskConfig limits{5, 10};
    RequestProcessor original(limits);
    ASSERT_FALSE(original.process(
        1, NewOrder{101, Side::Buy, 100, 6, 1001}).accepted);
    ASSERT_TRUE(original.process(
        2, NewOrder{102, Side::Buy, 100, 5, 1001}).accepted);

    RequestProcessor replayed(limits);
    const auto replay_results = replayed.replay(original.history());

    ASSERT_EQ(replay_results.size(), 2U);
    EXPECT_FALSE(replay_results[0].accepted);
    EXPECT_EQ(replay_results[0].error, RequestError::MaxOrderSizeExceeded);
    EXPECT_TRUE(replay_results[1].accepted);
    ASSERT_EQ(replayed.audit_log().size(), 2U);
    EXPECT_EQ(replayed.audit_log()[0].command_sequence, 1U);
    EXPECT_EQ(replayed.audit_log()[1].command_sequence, 2U);
    EXPECT_EQ(replayed.audit_log()[0].result.error,
              original.audit_log()[0].result.error);
    EXPECT_EQ(replayed.order_book().snapshot(), original.order_book().snapshot());
}

TEST(RequestProcessorRiskTest, AppliesMaximumOrderSizeToReplacement) {
    RequestProcessor processor(RiskConfig{5, 10});
    ASSERT_TRUE(processor.process(
        1, NewOrder{101, Side::Buy, 100, 5, 1001}).accepted);

    const auto result = processor.process(
        2, ReplaceOrder{101, NewOrder{102, Side::Buy, 99, 6, 1001}});

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.error, RequestError::MaxOrderSizeExceeded);
    EXPECT_TRUE(processor.order_book().contains_order(101));
    EXPECT_FALSE(processor.order_book().contains_order(102));
}
