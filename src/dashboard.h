#pragma once

#include <string>
#include <vector>

namespace taskforge {

// A file of the web dashboard, compiled in from dashboard/.
struct DashboardFile {
    std::string path;  // as requested, such as "/app.js"
    std::string content_type;
    std::string content;
};

const std::vector<DashboardFile>& dashboard_files();

}  // namespace taskforge
