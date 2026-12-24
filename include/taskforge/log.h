#pragma once

#include <string>

namespace taskforge {

// Sends TaskForge's logs to stderr as one JSON object per line. `level` is
// debug, info, warning or error. Call once, before starting anything.
//
// Without this, the same objects go through spdlog's default logger, so a
// program that uses the library keeps control of its own logging.
void configure_logging(const std::string& level);

}  // namespace taskforge
