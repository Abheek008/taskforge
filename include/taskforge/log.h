#pragma once

#include <string>

namespace taskforge {

// Sends TaskForge's logs to stderr. `level` is debug, info, warning or error.
// `format` is "json" for one JSON object per line, "text" for sentences, or
// "auto" for sentences in a terminal and JSON everywhere else. Call once,
// before starting anything.
//
// Without this, the JSON objects go through spdlog's default logger, so a
// program that uses the library keeps control of its own logging.
void configure_logging(const std::string& level, const std::string& format = "json");

}  // namespace taskforge
