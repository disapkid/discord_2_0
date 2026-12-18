#include "application/protocol.hpp"
#include "domain/rules.hpp"

namespace protocol {
using std::string;
Json parse(const string& raw) {
    if (raw.size() > 16384)
        throw UserError("Слишком большой запрос.");
    return Json::parse(raw, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 4)
            throw UserError("Неверная структура запроса.");
        return true;
    });
}

int number(const Json& o, const char* key, int fallback) {
    if (!o.contains(key))
        return fallback;
    const auto& n = o.at(key);
    if (!n.is_number_integer() || n < -2147483647 || n > 2147483647)
        throw UserError("Неверный номер.");
    return n.get<int>();
}

string text(const Json& o, const char* key) {
    return o.value(key, string{});
}

} // namespace protocol
