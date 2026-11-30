#include "democue/protocol/envelope.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

#include "democue/protocol/errors.h"
#include "democue_test/schema.h"

namespace {

namespace proto = democue::proto;
using json = nlohmann::ordered_json;
using democue::test::load_schema;
using democue::test::matches_schema;
using democue::test::valid_envelope;

std::string printed(const json& envelope) {
  return proto::finish(envelope, std::chrono::steady_clock::now()) + '\n';
}

constexpr std::int64_t kNowMs = 1200;

proto::Meta observe_meta() {
  return {.command = "observe", .session_id = "s-20261130-091500", .now_ms = kNowMs};
}

proto::Error engine_error() { return {.code = proto::ErrorCode::kEngineError, .message = "m"}; }

TEST(EnvelopeTest, EveryErrorCodeIsASchemaValidEnvelopeWithItsExitCode) {
  // design.md 8.1: only these three are retryable, and only INVALID_ARGUMENT exits 2.
  const std::set<std::string> retryable{
      "ENGINE_UNREACHABLE",
      "SOURCE_UNAVAILABLE",
      "RANGE_IN_FUTURE",
  };
  for (std::size_t i = 0; i < proto::kErrors.size(); ++i) {
    const auto code = static_cast<proto::ErrorCode>(i);
    const json envelope = proto::envelope(
        observe_meta(), proto::Error{.code = code, .message = "m", .details = {{"flag", "at"}}});
    const std::string name = envelope.at("error").at("code");
    EXPECT_TRUE(valid_envelope(printed(envelope)));
    EXPECT_EQ(envelope.at("error").at("retryable"), retryable.contains(name)) << name;
    EXPECT_EQ(proto::exit_code(envelope), name == "INVALID_ARGUMENT" ? 2 : 1) << name;
  }
}

TEST(EnvelopeTest, SuccessExitsZeroAndCarriesItsData) {
  const json envelope = proto::envelope(observe_meta(), democue::test::minimal_observe_data());
  EXPECT_TRUE(valid_envelope(printed(envelope)));
  EXPECT_EQ(proto::exit_code(envelope), 0);
  EXPECT_EQ(envelope.at("data"), democue::test::minimal_observe_data());
  EXPECT_EQ(envelope.at("meta").at("engine_version"), DEMOCUE_EXPECTED_VERSION);
}

// Argument errors are found before any session or engine is known.
TEST(EnvelopeTest, ArgumentErrorWithoutCommandOrSessionIsValid) {
  const json envelope =
      proto::envelope({}, proto::Error{.code = proto::ErrorCode::kInvalidArgument, .message = "m"});
  EXPECT_TRUE(valid_envelope(printed(envelope)));
  EXPECT_EQ(proto::exit_code(envelope), 2);
}

TEST(EnvelopeTest, FinishSetsElapsedSinceProcessStart) {
  const auto started = std::chrono::steady_clock::now() - std::chrono::milliseconds(250);
  const auto line =
      json::parse(proto::finish(proto::envelope(observe_meta(), json::object()), started));
  EXPECT_GE(line.at("meta").at("elapsed_ms").get<int>(), 250);
}

TEST(EnvelopeTest, FinishAddsElapsedWhenALineLacksIt) {
  json envelope = proto::envelope(observe_meta(), democue::test::minimal_observe_data());
  envelope.at("meta").erase("elapsed_ms");
  EXPECT_TRUE(valid_envelope(printed(envelope)));
}

TEST(EnvelopeTest, SchemaRejectsEnvelopesThatContradictOk) {
  json both = proto::envelope(observe_meta(), json::object());
  both.at("error") = proto::envelope(observe_meta(), engine_error()).at("error");
  EXPECT_FALSE(valid_envelope(printed(both)));

  json failed_with_data = proto::envelope(observe_meta(), engine_error());
  failed_with_data.at("data") = json::object();
  EXPECT_FALSE(valid_envelope(printed(failed_with_data)));

  json unknown_code = proto::envelope(observe_meta(), engine_error());
  unknown_code.at("error").at("code") = "TIMEOUT";
  EXPECT_FALSE(valid_envelope(printed(unknown_code)));
}

TEST(EnvelopeTest, OutputMustBeExactlyOneLine) {
  const std::string line = printed(proto::envelope(observe_meta(), json::object()));
  EXPECT_FALSE(valid_envelope(line.substr(0, line.size() - 1)));
  EXPECT_FALSE(valid_envelope(line + line));
}

// The schema's error.code enum is a hand-synced copy of kErrors.
TEST(EnvelopeTest, SchemaErrorNamesEqualTheErrorTable) {
  const auto names =
      load_schema("envelope.json").at("$defs").at("Error").at("properties").at("code").at("enum");
  std::vector<std::string> table;
  table.reserve(proto::kErrors.size());
  for (const auto& e : proto::kErrors) {
    table.emplace_back(e.name);
  }
  EXPECT_EQ(names.get<std::vector<std::string>>(), table);
}

TEST(EnvelopeTest, CrossFileRefsResolveToDefs) {
  const nlohmann::json timestamp{{"$ref", "defs.json#/$defs/Timestamp"}};
  EXPECT_TRUE(matches_schema(timestamp, {{"t_ms", 0}, {"wall", "2026-11-28T11:30:10.000Z"}}));
  EXPECT_TRUE(matches_schema(timestamp, {{"t_ms", 190350}, {"wall", nullptr}}));
  EXPECT_FALSE(matches_schema(timestamp, {{"t_ms", 0}}));
  EXPECT_FALSE(matches_schema(timestamp, {{"t_ms", 0}, {"wall", "yesterday"}}));
}

}  // namespace
