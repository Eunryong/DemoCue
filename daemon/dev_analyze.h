#pragma once

#include <filesystem>

#include "democue/compare/report.h"
#include "democue/protocol/request.h"
#include "models.h"

namespace democue::dev {

// Offline analysis (design.md 8.9, 9.7, D-29 A) into `args.out` itself, as democue analyze runs
// it, then report.json as write_report writes it with args.query.include_ok. Throws on any error.
void run_dev_analyze(const proto::AnalyzeArgs& args, const daemon::ModelFiles& files);

// Builds report.json in a finished session log directory from the logs alone, so thresholds can be
// tried again without OCR or ASR. Prints the report's path.
void write_report(const std::filesystem::path& dir, const compare::Thresholds& thresholds,
                  bool include_ok);

}  // namespace democue::dev
