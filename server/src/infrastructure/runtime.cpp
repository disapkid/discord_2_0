#include "infrastructure/runtime.hpp"
#include "domain/rules.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>

namespace fs = std::filesystem;
using std::string;

static std::string env(const char* key, std::string fallback = {}) {
    const char* value = std::getenv(key);
    return value && *value ? value : fallback;
}

std::unique_ptr<RtcControl> readLiveKit() {
    return makeLiveKit(env("KRUG_LIVEKIT_URL"), env("KRUG_LIVEKIT_KEY"), env("KRUG_LIVEKIT_SECRET"),
                       env("KRUG_LIVEKIT_API"));
}

std::string invitation(const std::string& db) {
    auto code = env("KRUG_INVITE");
    if (code.empty()) {
        auto path = db + ".invite";
        if (std::filesystem::exists(path)) {
            std::ifstream(path) >> code;
        } else {
            code = identity::token().substr(0, 24);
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

Settings readSettings() {
    const auto origin = env("KRUG_ORIGIN");
    const auto host = env("KRUG_BIND", "127.0.0.1");
    if (host != "127.0.0.1" && host != "::1" && origin.empty())
        throw std::runtime_error("Set KRUG_ORIGIN for non-loopback HTTP behind HTTPS");
    const int port = std::stoi(env("KRUG_PORT", "8787"));
    if (port < 1 || port > 65535)
        throw std::runtime_error("Invalid KRUG_PORT");
    if (!origin.empty() && (origin.rfind("https://", 0) != 0 || origin.find('/', 8) != string::npos))
        throw std::runtime_error("KRUG_ORIGIN must be https://host[:port] without a trailing slash");
    const auto registration = env("KRUG_REGISTRATION", "open");
    if (registration != "open" && registration != "closed")
        throw std::runtime_error("KRUG_REGISTRATION must be open or closed");
    return {host,
            origin,
            env("KRUG_DB", "krug.sqlite"),
            env("KRUG_NAME", "Доскорд"),
            port,
            registration == "closed"};
}

FileStorage::FileStorage(string directory) : directory(std::move(directory)) {
    fs::create_directories(this->directory);
}

string FileStorage::pathFor(const string& id) const {
    if (id.size() != 64 || id.find_first_not_of("0123456789abcdef") != string::npos)
        return {};
    return directory + "/" + id;
}

void FileStorage::save(const string& id, const string& data) {
    std::ofstream out(pathFor(id), std::ios::binary);
    out.write(data.data(), data.size());
    out.close();
    if (!out)
        throw UserError("Не удалось сохранить файл.");
}

void FileStorage::remove(const string& id) {
    const auto path = pathFor(id);
    if (path.empty())
        return;
    std::error_code ec;
    fs::remove(path, ec);
    if (ec)
        std::cerr << "Attachment removal failed: " << ec.message() << '\n';
}
