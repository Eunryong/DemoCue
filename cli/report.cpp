#include "report.h"

#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/wire.h"
#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/request.h"
#include "democue/protocol/runtime.h"

namespace democue::cli {

namespace {

proto::Reply report_of(const proto::Request& request, proto::Meta& meta) {
  auto runtime = proto::runtime_dir();
  if (auto* error = std::get_if<proto::Error>(&runtime)) {
    return std::move(*error);
  }
  auto found = proto::find_session(std::get<proto::RuntimeDir>(runtime), request.session);
  if (auto* error = std::get_if<proto::Error>(&found)) {
    return std::move(*error);
  }
  const auto& record = std::get<std::optional<proto::SessionRecord>>(found);
  if (!record) {
    return proto::Error{
        .code = proto::ErrorCode::kSessionNotStarted,
        .message = "no session record",
    };
  }
  meta.session_id = record->session_id;
  compare::SessionDir session;
  try {
    session = compare::read_session_dir(record->log_dir);
  } catch (const std::runtime_error& e) {
    return proto::Error{
        .code = proto::ErrorCode::kEngineError,
        .message = e.what(),
        .details = {{"path", record->log_dir}},
    };
  }
  const compare::Report report = compare::analyze_session(session, compare::kThresholds);
  return compare::report_reply(session, report, compare::kThresholds,
                               std::get<proto::ReportArgs>(request.args));
}

}  // namespace

nlohmann::ordered_json report_locally(const proto::Request& request, proto::Meta meta) {
  const proto::Reply reply = report_of(request, meta);
  return proto::envelope(meta, reply);
}

}  // namespace democue::cli
