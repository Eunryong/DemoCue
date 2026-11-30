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

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
#include "democue/compare/wire.h"
#include "democue/protocol/request.h"
#include "dev_run.h"

namespace democue::dev {

void run_dev_analyze(const DevAnalyzeArgs& args) {
  // Checked before the minutes-long pipeline run rather than when the inputs are saved after it.
  if (args.script) {
    if (!std::filesystem::is_regular_file(*args.script)) {
      throw std::runtime_error("cannot read " + args.script->string());
    }
    static_cast<void>(compare::read_script(*args.script));
  }
  run_dev_run({
      .input = args.video,
      .audio = args.tts_audio,
      .audio_offset_ms = args.tts_offset_ms,
      .speed = std::nullopt,
      .log_dir = args.out,
      .models = args.ocr,
      .model = args.whisper,
      .intents = {},  // offline comparison 1 runs on the whole script in compare, not on T5
  });
  compare::write_analyze_inputs(args.out,
                                {
                                    .video = args.video.string(),
                                    .tts_audio = args.tts_audio.has_value(),
                                    .tts_offset_ms = args.tts_offset_ms,
                                },
                                args.script);
  write_report(args.out, compare::kThresholds, args.include_ok);
}

void write_report(const std::filesystem::path& dir, const compare::Thresholds& thresholds,
                  bool include_ok) {
  const compare::SessionDir session = compare::read_session_dir(dir);
  const compare::Report report = compare::analyze_session(session, thresholds);
  const proto::ReportArgs every_item{
      .query =
          {
              .types = {},
              .min_severity = 0,
              .include_ok = include_ok,
              .limit = std::numeric_limits<std::int64_t>::max(),
          },
      .cursor = std::nullopt,
  };
  // Built before the file is opened, so a failure leaves an earlier report.json as it was. Only
  // a cursor can make the reply an error, and there is none.
  const std::string text = std::get<nlohmann::ordered_json>(
                               compare::report_reply(session, report, thresholds, every_item))
                               .dump();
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
