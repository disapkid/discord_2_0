#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

struct UserError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

namespace domain {
std::string folded(std::string text);
std::string nameKey(const std::string& name);
bool validUtf8(std::string_view text);
void validateText(const std::string& text);
void validateCredentials(const std::string& user, const std::string& password);
void validateNonce(const std::string& nonce);
void validateReaction(std::string_view emoji);
void validateRole(std::string_view role);
bool canManageChannels(std::string_view role);
bool canBan(int actor, std::string_view role, int target, std::string_view targetRole);
} // namespace domain
