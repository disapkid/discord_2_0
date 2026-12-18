#pragma once
#include <filesystem>
#include <iostream>
#include <cstdlib>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <fstream>
#include <string>
#include <stdexcept>

namespace identity {
inline std::string hex(const unsigned char* data, size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        s += digits[data[i] >> 4];
        s += digits[data[i] & 15];
    }
    return s;
}

inline std::string token() {
    unsigned char data[32];
    if (RAND_bytes(data, sizeof data) != 1)
        throw std::runtime_error("RAND_bytes failed");
    return hex(data, sizeof data);
}

inline std::string digest(const std::string& value) {
    unsigned char bytes[SHA256_DIGEST_LENGTH];
    if (!SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), bytes))
        throw std::runtime_error("SHA256 failed");
    return hex(bytes, sizeof bytes);
}

inline bool equal(const std::string& a, const std::string& b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

inline std::string passwordHash(const std::string& password, const std::string& salt) {
    unsigned char bytes[32];
    if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                          reinterpret_cast<const unsigned char*>(salt.data()), static_cast<int>(salt.size()),
                          600000, EVP_sha256(), sizeof bytes, bytes) != 1)
        throw std::runtime_error("PBKDF2 failed");
    return salt + "$" + hex(bytes, sizeof bytes);
}

inline std::string env(const char* key, std::string fallback = {}) {
    const char* value = std::getenv(key);
    return value && *value ? value : fallback;
}

inline std::string invitation(const std::string& db) {
    auto code = env("KRUG_INVITE");
    if (code.empty()) {
        auto path = db + ".invite";
        if (std::filesystem::exists(path)) {
            std::ifstream(path) >> code;
        } else {
            code = token().substr(0, 24);
            std::ofstream out(path);
            out << code << '\n';
            out.close();
            if (!out)
                throw std::runtime_error("Cannot save invite " + path);
        }
        std::cout << "Код приглашения хранится в " << path << std::endl;
    }
    if (code.size() < 12 || code.size() > 128 ||
        code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
            std::string::npos)
        throw std::runtime_error("KRUG_INVITE must have 12–128 letters, digits, - or _");
    return code;
}
} // namespace identity
