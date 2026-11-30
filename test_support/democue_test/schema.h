#pragma once

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace democue::test {

inline nlohmann::json load_schema(const std::string& file) {
  std::ifstream in(std::filesystem::path(DEMOCUE_SCHEMAS) / file);
  return nlohmann::json::parse(in);
}

// Validates against `schema`, resolving cross-file refs such as "defs.json#/$defs/Timestamp"
// from schemas/.
inline testing::AssertionResult matches_schema(const nlohmann::json& schema,
                                               const nlohmann::json& instance) {
  const auto loader = [](const nlohmann::json_uri& uri, nlohmann::json& value) {
    value = load_schema(std::filesystem::path(uri.path()).filename().string());
  };
  try {
    nlohmann::json_schema::json_validator validator(
        loader, nlohmann::json_schema::default_string_format_check);
    validator.set_root_schema(schema);
    validator.validate(instance);
  } catch (const std::exception& e) {
    return testing::AssertionFailure() << e.what() << " in " << instance.dump();
  }
  return testing::AssertionSuccess();
}

// The smallest data schemas/observe.json accepts, for tests of the envelope around a reply.
inline nlohmann::ordered_json minimal_observe_data() {
  return {
      {
          "scene",
          {
              {"scene_id", 0},
              {"started", {{"t_ms", 0}, {"wall", nullptr}}},
              {"stable", false},
              {"motion_level", 0},
              {"ocr_status", "none"},
              {"ocr_age_ms", nullptr},
          },
      },
      {"text_blocks", nlohmann::ordered_json::array()},
      {"full_text", ""},
      {"change_regions", nlohmann::ordered_json::array()},
      {"consistency", nlohmann::ordered_json::array()},
  };
}

// What a CLI command printed: exactly one envelope line (envelope.json), whose data on success
// also matches schemas/<command>.json when that file exists (design.md 8.1, CONTRIBUTING.md 4).
inline testing::AssertionResult valid_envelope(std::string_view printed) {
  if (!printed.ends_with('\n') || printed.find('\n') != printed.size() - 1) {
    return testing::AssertionFailure() << "not exactly one line: " << printed;
  }
  const auto envelope = nlohmann::json::parse(printed, nullptr, false);
  if (envelope.is_discarded()) {
    return testing::AssertionFailure() << "not JSON: " << printed;
  }
  if (const auto result = matches_schema(load_schema("envelope.json"), envelope); !result) {
    return result;
  }
  const auto& command = envelope.at("meta").at("command");
  const std::string data_schema = command.is_string() ? command.get<std::string>() + ".json" : "";
  if (!envelope.at("ok").get<bool>()) {
    return testing::AssertionSuccess();
  }
  if (!std::filesystem::exists(std::filesystem::path(DEMOCUE_SCHEMAS) / data_schema)) {
    return testing::AssertionFailure() << "no data schema for " << command;
  }
  return matches_schema(load_schema(data_schema), envelope.at("data"));
}

}  // namespace democue::test
