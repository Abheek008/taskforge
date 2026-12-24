#include "taskforge/handler_registry.h"

#include <stdexcept>
#include <utility>

namespace taskforge {

void HandlerRegistry::add(const std::string& type, Handler handler) {
    if (type.empty()) {
        throw std::invalid_argument("handler type must not be empty");
    }
    if (!handler) {
        throw std::invalid_argument("handler for " + type + " is empty");
    }
    if (!handlers_.emplace(type, std::move(handler)).second) {
        throw std::invalid_argument("handler for " + type + " is already registered");
    }
}

std::vector<std::string> HandlerRegistry::types() const {
    std::vector<std::string> types;
    for (const auto& [type, handler] : handlers_) {
        types.push_back(type);
    }
    return types;
}

const Handler* HandlerRegistry::find(const std::string& type) const {
    const auto found = handlers_.find(type);
    return found == handlers_.end() ? nullptr : &found->second;
}

}  // namespace taskforge
