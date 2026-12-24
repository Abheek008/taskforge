#pragma once

#include <cstdint>
#include <string>

#include <pqxx/pqxx>

namespace taskforge {

struct NewJob {
    std::string queue{"default"};
    std::string type;
    std::string payload{"{}"};
    int max_attempts{3};
};

class JobRepository {
public:
    explicit JobRepository(const std::string& connection_string);

    std::int64_t enqueue(const NewJob& job);

private:
    pqxx::connection connection_;
};

}  // namespace taskforge
