#include "application/ports.hpp"
#include <stdexcept>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
namespace identity {
static std::string hex(const unsigned char* data, size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        s += digits[data[i] >> 4];
        s += digits[data[i] & 15];
    }
    return s;
}

std::string token() {
    unsigned char data[32];
    if (RAND_bytes(data, sizeof data) != 1)
        throw std::runtime_error("RAND_bytes failed");
    return hex(data, sizeof data);
}

std::string digest(const std::string& value) {
    unsigned char bytes[SHA256_DIGEST_LENGTH];
    if (!SHA256(reinterpret_cast<const unsigned char*>(value.data()), value.size(), bytes))
        throw std::runtime_error("SHA256 failed");
    return hex(bytes, sizeof bytes);
}

bool equal(const std::string& a, const std::string& b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::string passwordHash(const std::string& password, const std::string& salt) {
    unsigned char bytes[32];
    if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                          reinterpret_cast<const unsigned char*>(salt.data()), static_cast<int>(salt.size()),
                          600000, EVP_sha256(), sizeof bytes, bytes) != 1)
        throw std::runtime_error("PBKDF2 failed");
    return salt + "$" + hex(bytes, sizeof bytes);
}

} // namespace identity
