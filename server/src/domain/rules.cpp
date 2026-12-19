#include "domain/rules.hpp"
#include <algorithm>
#include <iterator>

namespace domain {
namespace {
unsigned readCodePoint(std::string_view s, size_t& pos) {
    const auto first = static_cast<unsigned char>(s[pos++]);
    if (first < 0x80)
        return first;
    const auto invalid = "Некорректный текст UTF-8";
    if (first < 0xc2 || first > 0xf4)
        throw UserError(invalid);
    const int extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    unsigned cp = first & (0x3f >> extra);
    for (int i = 0; i < extra; ++i) {
        if (pos == s.size())
            throw UserError(invalid);
        const auto c = static_cast<unsigned char>(s[pos++]);
        if ((c & 0xc0) != 0x80)
            throw UserError(invalid);
        cp = (cp << 6) | (c & 63);
    }
    if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) || (cp >= 0xd800 && cp <= 0xdfff) ||
        cp > 0x10ffff)
        throw UserError(invalid);
    return cp;
}

bool space(unsigned c) {
    return c <= 0x20 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200d) || c == 0x2028 ||
           c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x2060 || c == 0x3000 || c == 0xfeff;
}

void validate(const std::string& s, bool name) {
    size_t count = 0;
    bool visible = false;
    for (size_t pos = 0; pos < s.size();) {
        const auto c = readCodePoint(s, pos);
        if (++count > (name ? 24u : 2000u))
            throw UserError(name ? "В имени может быть до 24 символов"
                                 : "В сообщении может быть до 2000 символов");
        const bool lineBreak = c == '\n' || c == '\r' || c == '\t';
        if ((c < 32 && (name || !lineBreak)) || (c >= 0x7f && c <= 0x9f) || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069) ||
            (name && (c == 0x061c || c == 0x200b || c == 0x200e || c == 0x200f || c == 0x2028 ||
                      c == 0x2029 || c == 0x2060 || c == 0xfeff)))
            throw UserError("В тексте есть недопустимые символы");
        if (!space(c))
            visible = true;
        else if (name && (count == 1 || pos == s.size()))
            throw UserError("Уберите пробелы по краям имени");
    }
    if (!visible)
        throw UserError(name ? "Введите имя" : "Введите сообщение");
}

} // namespace

bool validUtf8(std::string_view text) {
    try {
        for (size_t pos = 0; pos < text.size();)
            readCodePoint(text, pos);
        return true;
    } catch (const UserError&) {
        return false;
    }
}

void validateText(const std::string& text) {
    validate(text, false);
}

// Use the same mapping for names and case-insensitive message search.
std::string folded(std::string name) {
    for (size_t pos = 0; pos < name.size();) {
        unsigned c = readCodePoint(name, pos);
        if (c >= 'A' && c <= 'Z') {
            name[pos - 1] = static_cast<char>(c + 32);
        } else if ((c >= 0x410 && c <= 0x42f) || c == 0x401) {
            c = c == 0x401 ? 0x451 : c + 32;
            name[pos - 2] = static_cast<char>(0xc0 | (c >> 6));
            name[pos - 1] = static_cast<char>(0x80 | (c & 63));
        }
    }
    return name;
}

std::string nameKey(const std::string& name) {
    validate(name, true);
    return folded(name);
}

void validateCredentials(const std::string& user, const std::string& password) {
    const auto startsCodePoint = [](unsigned char c) { return (c & 0xc0) != 0x80; };
    if (user.empty() || user.size() > 96 || password.size() > 256 ||
        std::count_if(password.begin(), password.end(), startsCodePoint) < 8)
        throw UserError("Введите имя и пароль от 8 символов (до 256 байт).");
}

void validateNonce(const std::string& nonce) {
    if (nonce.empty() || nonce.size() > 128 || nonce.find('\0') != std::string::npos)
        throw UserError("Некорректный идентификатор сообщения");
}

void validateReaction(std::string_view emoji) {
    constexpr std::string_view allowed[] = {"👍", "❤️", "😂", "🔥", "🎉", "👀", "😢", "👎", "🚀", "✅"};
    if (std::find(std::begin(allowed), std::end(allowed), emoji) == std::end(allowed))
        throw UserError("Неизвестная реакция.");
}

void validateRole(std::string_view role) {
    if (role != "admin" && role != "member")
        throw UserError("Недопустимая роль");
}

bool canManageChannels(std::string_view role) {
    return role == "admin" || role == "owner";
}

bool canBan(int actor, std::string_view role, int target, std::string_view targetRole) {
    return actor != target && targetRole != "owner" &&
           (role == "owner" || (role == "admin" && targetRole == "member"));
}
} // namespace domain
