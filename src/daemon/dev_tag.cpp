#include "dev_tag.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <ratio>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "democue/morphs.h"
#include "democue/shared/log_names.h"
#include "democue/shared/units.h"
#include "democue/shared/wire_name.h"
#include "democue/speech.h"
#include "ocr_eval.h"

namespace democue::dev {

namespace {

namespace fs = std::filesystem;
// Keeps each line's key order, so a re-tagged log reads like one the daemon wrote.
using json = nlohmann::ordered_json;

// Tags `line`, a final, and returns the time `tag` took in ms.
double retag(json& line, const TagMorphs& tag) {
  json& logged = line.at("words");
  std::vector<Word> words;
  words.reserve(logged.size());
  for (const json& w : logged) {
    words.push_back({
        .text = w.at("text").get<std::string>(),
        .t_start_ms = 0,
        .t_end_ms = 0,
        .prob = 0,
        .morphs = {},
    });
  }
  const auto start = std::chrono::steady_clock::now();
  tag(words);
  const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
  for (std::size_t i = 0; i < words.size(); ++i) {
    json morphs = json::array();
    for (const Morph& m : words.at(i).morphs) {
      morphs.push_back(json::array({m.form, m.tag, m.begin, m.end}));  // as democued logs them
    }
    logged.at(i).update(json{{"morphs", std::move(morphs)}});
  }
  return took.count();
}

}  // namespace

std::vector<double> retag_morphs(const fs::path& dir, const TagMorphs& tag) {
  const fs::path file = dir / "utterances.jsonl";
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error("cannot read " + file.string());
  }
  std::string text;
  std::vector<double> ms;
  int number = 0;
  for (std::string line; std::getline(in, line);) {
    ++number;
    try {
      json u = json::parse(line);
      if (u.at("status").get<std::string>() == wire_name(UtteranceStatus::kFinal)) {
        ms.push_back(retag(u, tag));
        line = u.dump();
      }
    } catch (const std::exception& e) {
      throw std::runtime_error(file.string() + ":" + std::to_string(number) + ": " + e.what());
    }
    text += line + '\n';
  }
  in.close();
  // Written beside the log and renamed over it, so a failed write leaves the log as it was.
  const fs::path part = fs::path(file) += ".part";
  std::ofstream out(part);
  out << text;
  out.close();
  if (!out) {
    throw std::runtime_error("cannot write " + part.string());
  }
  fs::rename(part, file);
  return ms;
}

void run_dev_tag(const fs::path& dir, const fs::path& kiwi) {
  const KiwiTagger tagger(kiwi);
  const std::vector<double> ms =
      retag_morphs(dir, [&tagger](std::span<Word> words) { tagger.tag(words); });
  std::cout << "finals\t" << ms.size() << '\n';
  if (!ms.empty()) {
    std::cout << "tag_ms\tp50 " << percentile(ms, kP50) << "\tp95 " << percentile(ms, kP95)
              << "\tmax " << std::ranges::max(ms) << '\n';
  }
}

}  // namespace democue::dev
