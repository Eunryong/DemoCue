#include "dev_analyze.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

#include "analyze.h"
#include "democue/compare/report.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "models.h"

namespace democue::dev {

void run_dev_analyze(const proto::AnalyzeArgs& args, const daemon::ModelFiles& files) {
  auto failed = daemon::check_analysis_inputs(args);
  if (!failed) {
    failed = daemon::run_analysis(args, args.out, {.files = files, .load = daemon::load_models});
  }
  if (failed) {
    throw std::runtime_error(failed->message);
  }
  write_report(args.out, compare::kThresholds, args.query.include_ok);
}

void write_report(const std::filesystem::path& dir, const compare::Thresholds& thresholds,
                  bool include_ok) {
  const proto::ReportArgs every_item{
      .query =
          {
              .types = {},
              .min_severity = 0,
              .include_ok = include_ok,
              .limit = std::numeric_limits<std::int64_t>::max(),
          },
      .cursor = std::nullopt,
      .out = {},  // the session directory is known; no session list is read
  };
  // Built before the file is opened, so a failure leaves an earlier report.json as it was. With no
  // cursor, only unreadable logs make the reply an error.
  const proto::Reply reply = daemon::report_of(dir, thresholds, every_item);
  if (const auto* error = std::get_if<proto::Error>(&reply)) {
    throw std::runtime_error(error->message);
  }
  const std::string text = std::get<nlohmann::ordered_json>(reply).dump();
  const std::filesystem::path file = dir / "report.json";
  std::ofstream out(file);
  out << text << '\n';
  out.close();  // a failure to flush shows only after close
  if (!out) {
    throw std::runtime_error("cannot write " + file.string());
  }
  std::cout << "report\t" << file.string() << '\n';
}

}  // namespace democue::dev
