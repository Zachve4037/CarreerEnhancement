#include "../src/orderbook/replay_log.h"
#include "random_order_stream.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

namespace {

[[nodiscard]]
replay_log::Recording make_recording(
    std::uint64_t seed,
    std::size_t operation_count) {

  replay_log::Recorder recorder(seed);
  RandomOrderStream stream(seed);

  for (std::size_t step = 0;
       step < operation_count;
       ++step) {

    const Sequence sequence =
        static_cast<Sequence>(step + 1);

    const RequestId request_id =
        50'000 + sequence;

    const ClientRequest request =
        stream.next(
            recorder
                .processor()
                .order_book());

    const auto result =
        recorder.record(
            request_id,
            sequence,
            request);

    EXPECT_TRUE(result.accepted)
        << "seed=" << seed
        << " step=" << step;
  }

  return recorder.finish();
}

} // namespace

TEST(
    ReplayLog,
    SameSeedProducesSameInputAndOutcomeChecksums) {

  constexpr std::uint64_t seed =
      0xc0ffee'2026ULL;

  const auto first =
      make_recording(seed, 1'500);

  const auto second =
      make_recording(seed, 1'500);

  EXPECT_EQ(
      first.input_checksum,
      second.input_checksum);

  EXPECT_EQ(
      first.outcome_checksum,
      second.outcome_checksum);

  EXPECT_EQ(
      first.records.size(),
      second.records.size());
}

TEST(
    ReplayLog,
    RecorderReplayerValidatesDeterministicReplay) {

  constexpr std::uint64_t seed =
      0x1234'5678'9abc'def0ULL;

  const auto recording =
      make_recording(seed, 2'000);

  const auto report =
      replay_log::Replayer::
          replay_and_validate(recording);

  EXPECT_TRUE(report.valid());

  EXPECT_EQ(
      report.error,
      replay_log::ReplayError::None);

  EXPECT_EQ(
      report.actual_input_checksum,
      recording.input_checksum);

  EXPECT_EQ(
      report.actual_outcome_checksum,
      recording.outcome_checksum);

  EXPECT_EQ(
      report.results.size(),
      recording.records.size());
}

TEST(ReplayLog, AccountChangesAlterEachCommandChecksum) {
  const std::vector<ClientRequest> commands{
      NewOrder{1, Side::Buy, 100, 5, 1001},
      CancelOrder{1, 1001},
      ReplaceOrder{1, NewOrder{2, Side::Buy, 99, 5, 1001}}};

  for (auto command : commands) {
    const auto before = replay_log::command_stream_checksum(42, {{1, 1, command}});
    std::visit([](auto &request) {
      if constexpr (requires { request.account_id; }) {
        request.account_id = 2002;
      } else {
        request.replacement.account_id = 2002;
      }
    }, command);
    EXPECT_NE(replay_log::command_stream_checksum(42, {{1, 1, command}}), before);
  }
}

TEST(ReplayLog, ChangedAccountIsDetectedBeforeReplay) {
  auto recording = make_recording(67890, 200);
  ++std::get<NewOrder>(recording.records.front().request).account_id;
  const auto report = replay_log::Replayer::replay_and_validate(recording);
  EXPECT_EQ(report.error, replay_log::ReplayError::InputChecksumMismatch);
  EXPECT_TRUE(report.results.empty());
}

TEST(ReplayLog, OutcomeChecksumIncludesExecutionAndSnapshotAccounts) {
  RequestProcessor processor;
  ASSERT_TRUE(processor.process(1, NewOrder{1, Side::Sell, 100, 5, 2002}).accepted);
  auto result = processor.process(2, NewOrder{2, Side::Buy, 100, 3, 1001});
  ASSERT_TRUE(result.accepted);
  ASSERT_EQ(result.executions.size(), 1);
  const auto original = replay_log::outcome_checksum({result}, processor);

  ++result.executions[0].buy_account_id_;
  EXPECT_NE(replay_log::outcome_checksum({result}, processor), original);
  --result.executions[0].buy_account_id_;
  ++result.executions[0].sell_account_id_;
  EXPECT_NE(replay_log::outcome_checksum({result}, processor), original);

  RequestProcessor first;
  RequestProcessor second;
  ASSERT_TRUE(first.process(1, NewOrder{1, Side::Buy, 100, 5, 1001}).accepted);
  ASSERT_TRUE(second.process(1, NewOrder{1, Side::Buy, 100, 5, 2002}).accepted);
  EXPECT_NE(replay_log::outcome_checksum({}, first),
            replay_log::outcome_checksum({}, second));
}

TEST(
    ReplayLog,
    ChangedSeedIsDetectedBeforeReplay) {

  auto recording =
      make_recording(12345, 200);

  ++recording.seed;

  const auto report =
      replay_log::Replayer::
          replay_and_validate(recording);

  EXPECT_FALSE(report.valid());

  EXPECT_EQ(
      report.error,
      replay_log::ReplayError::
          InputChecksumMismatch);

  EXPECT_TRUE(
      report.results.empty());
}

TEST(
    ReplayLog,
    ChangedCommandIsDetectedBeforeReplay) {

  auto recording =
      make_recording(67890, 200);

  ASSERT_FALSE(
      recording.records.empty());

  // First generated operation must be NEW because
  // the initial order book is empty.
  auto &first_order =
      std::get<NewOrder>(
          recording
              .records
              .front()
              .request);

  ++first_order.quantity;

  const auto report =
      replay_log::Replayer::
          replay_and_validate(recording);

  EXPECT_FALSE(report.valid());

  EXPECT_EQ(
      report.error,
      replay_log::ReplayError::
          InputChecksumMismatch);
}

TEST(
    ReplayLog,
    ChangedExpectedOutcomeChecksumIsDetectedAfterReplay) {

  auto recording =
      make_recording(24680, 200);

  // Simulate corrupted expected output metadata.
  recording.outcome_checksum ^= 1U;

  const auto report =
      replay_log::Replayer::
          replay_and_validate(recording);

  EXPECT_FALSE(report.valid());

  EXPECT_EQ(
      report.error,
      replay_log::ReplayError::
          OutcomeChecksumMismatch);

  EXPECT_EQ(
      report.results.size(),
      recording.records.size());
}


TEST(ReplayLog, CustomRiskConfigurationAndRejectionsReplayDeterministically) {
  const RiskConfig limits{5, 10};
  replay_log::Recorder recorder(1234, limits);

  const auto rejected = recorder.record(
      1, 1, NewOrder{101, Side::Buy, 100, 6, 1001});
  const auto accepted = recorder.record(
      2, 2, NewOrder{102, Side::Buy, 100, 5, 1001});

  EXPECT_FALSE(rejected.accepted);
  EXPECT_EQ(rejected.error, RequestError::MaxOrderSizeExceeded);
  EXPECT_TRUE(accepted.accepted);

  const auto recording = recorder.finish();
  EXPECT_EQ(recording.risk_config.max_order_size, 5U);
  EXPECT_EQ(recording.risk_config.max_position, 10U);

  const auto report = replay_log::Replayer::replay_and_validate(recording);
  EXPECT_TRUE(report.valid());
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_FALSE(report.results[0].accepted);
  EXPECT_EQ(report.results[0].error, RequestError::MaxOrderSizeExceeded);
  EXPECT_TRUE(report.results[1].accepted);
  ASSERT_EQ(report.audit_events.size(), 2U);
  EXPECT_EQ(report.audit_events[0].result.error,
            RequestError::MaxOrderSizeExceeded);
  EXPECT_EQ(report.audit_events[0].command_sequence, 1U);
}

TEST(ReplayLog, ChangingRiskConfigurationInvalidatesRecordingInputChecksum) {
  replay_log::Recorder recorder(1234, RiskConfig{5, 10});
  ASSERT_FALSE(recorder.record(
      1, 1, NewOrder{101, Side::Buy, 100, 6, 1001}).accepted);
  auto recording = recorder.finish();
  recording.risk_config.max_order_size = 6;

  const auto report = replay_log::Replayer::replay_and_validate(recording);
  EXPECT_EQ(report.error, replay_log::ReplayError::InputChecksumMismatch);
  EXPECT_TRUE(report.results.empty());
}
