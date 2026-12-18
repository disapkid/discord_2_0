#pragma once

#include <nlohmann/json.hpp>
#include <string>

using Json = nlohmann::json;

namespace protocol {
Json parse(const std::string& raw);
int number(const Json& o, const char* key, int fallback = 0);
std::string text(const Json& o, const char* key);
} // namespace protocol
