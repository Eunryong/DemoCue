#include <iostream>
#include <iterator>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "democue/protocol/envelope.h"
#include "democue/protocol/errors.h"
#include "democue/protocol/runtime.h"
#include "fake_engines.h"
#include "models.h"
#include "server.h"

// democued's `serve` with the fake engines, for end-to-end tests of the real CLI. Its models
// directory is <runtime dir>/models, where a test can put fakes::kFailLoadMarker.
// NOLINTNEXTLINE(bugprone-exception-escape): only bad_alloc escapes, and then dying is right
int main(int argc, char** argv) {
  const std::vector<std::string_view> args(argv, std::next(argv, argc));
  const auto runtime = democue::proto::runtime_dir();
  if (args.size() < 2 || args.at(1) != "serve" ||
      std::holds_alternative<democue::proto::Error>(runtime)) {
    std::cerr << "usage: democued serve --listen-fd <fd> --lock-fd <fd> | --conn-fd <fd>\n";
    return democue::proto::kExitArgument;
  }
  const auto& dir = std::get<democue::proto::RuntimeDir>(runtime).dir;
  return democue::daemon::run_serve(std::span(args).subspan(2),
                                    democue::daemon::model_files(dir / "models"),
                                    democue::daemon::fakes::load_fake_engines);
}
