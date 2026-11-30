#include "dev_analyze.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

#include "democue/compare/report.h"
#include "democue/compare/session_dir.h"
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
  const compare::Units units = session.script.empty()
                                   ? compare::Units{compare::HeardSentences{}}
                                   : compare::Units{compare::ScriptLines{session.script}};
  const compare::Report report = compare::analyze(session.snapshot, units, thresholds);
  // Built before the file is opened, so a failure leaves an earlier report.json as it was.
  const std::string text = compare::report_json(session, report, thresholds, include_ok);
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
