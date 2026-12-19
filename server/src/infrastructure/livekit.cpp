#include "infrastructure/runtime.hpp"
#include "application/protocol.hpp"
#include <httplib.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <iostream>
#include <map>
#include <mutex>
#include <regex>
#include <thread>
#include <stdexcept>
#include <utility>

namespace {
using std::string;
using namespace std::chrono_literals;

string base64Url(const string& input) {
    string result(4 * ((input.size() + 2) / 3) + 1, '\0');
    const auto len = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(result.data()),
                                     reinterpret_cast<const unsigned char*>(input.data()), input.size());
    if (len < 0)
        throw std::runtime_error("Base64 encoding failed");
    result.resize(len);
    while (!result.empty() && result.back() == '=')
        result.pop_back();
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    return result;
}

class LiveKit final : public RtcControl {
    const string endpoint, key, secret, api;
    struct Job {
        string room;
        int attempt;
    };
    using Clock = std::chrono::steady_clock;
    std::mutex mutex;
    std::condition_variable changed;
    std::multimap<Clock::time_point, Job> pending;
    bool stopping = false, overflow = false;
    std::thread worker;

    string sign(Json claims) const {
        claims["iss"] = key;
        static const auto header = base64Url(R"({"alg":"HS256","typ":"JWT"})");
        const auto data = header + "." + base64Url(claims.dump());
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned size = 0;
        if (!HMAC(EVP_sha256(), secret.data(), secret.size(),
                  reinterpret_cast<const unsigned char*>(data.data()), data.size(), mac, &size))
            throw std::runtime_error("LiveKit token signing failed");
        return data + "." + base64Url(string(reinterpret_cast<char*>(mac), size));
    }
    bool deleteRoom(const string& room) const {
        // Twirp DeleteRoom requires roomCreate. Never send that grant to a client.
        const auto now = std::time(nullptr);
        const auto token = sign({{"nbf", now - 5}, {"exp", now + 15}, {"video", {{"roomCreate", true}}}});
        httplib::Client client(api);
        client.set_follow_location(false);
        client.set_connection_timeout(250ms);
        client.set_read_timeout(500ms);
        client.set_write_timeout(500ms);
        client.set_max_timeout(900ms);
        client.set_payload_max_length(16384);
        const auto response =
            client.Post("/twirp/livekit.RoomService/DeleteRoom", {{"Authorization", "Bearer " + token}},
                        Json{{"room", room}}.dump(), "application/json");
        if (!response)
            return false;
        if (response->status == 404) {
            const auto body = Json::parse(response->body, nullptr, false);
            return body.is_object() && body.value("code", "") == "not_found";
        }
        return response->status == 200;
    }

    void enqueue(Job job) {
        std::lock_guard lock(mutex);
        if (pending.size() >= 128) {
            overflow = true;
            if (job.attempt)
                return;
            pending.erase(pending.begin());
        }
        const auto when = Clock::now() + 150ms * job.attempt;
        pending.emplace(when, std::move(job));
        changed.notify_one();
    }

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return stopping || !pending.empty(); });
            if (stopping)
                return;
            const auto due = pending.begin()->first;
            if (due > Clock::now()) {
                changed.wait_until(lock, due);
                continue;
            }
            auto job = std::move(pending.begin()->second);
            pending.erase(pending.begin());
            const bool dropped = std::exchange(overflow, false);
            lock.unlock();
            if (dropped)
                std::cerr << "LiveKit: очередь закрытия комнат переполнена.\n";
            try {
                if (deleteRoom(job.room))
                    continue;
            } catch (const std::exception&) {
                // A retry must not log privileged request headers or endpoint responses.
            }
            if (++job.attempt < 3)
                enqueue(std::move(job));
            else
                std::cerr << "LiveKit: не удалось закрыть прежнюю комнату.\n";
        }
    }

  public:
    LiveKit(string endpoint, string key, string secret, string api)
        : endpoint(std::move(endpoint)), key(std::move(key)), secret(std::move(secret)), api(std::move(api)),
          worker([this] { run(); }) {}

    ~LiveKit() override {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        worker.join();
    }

    const string& url() const override { return endpoint; }
    void retire(const string& room) override { enqueue({room, 0}); }

    string issue(const string& room, int user, bool subscribe, const Sources& publish,
                 std::int64_t now) const override {
        // LiveKit grants publishing, subscribing and data access by default.
        Json video{{"roomJoin", true},
                   {"room", room},
                   {"canSubscribe", subscribe},
                   {"canPublish", !publish.empty()},
                   {"canPublishData", false}};
        if (!publish.empty())
            video["canPublishSources"] = publish;
        return sign({{"sub", std::to_string(user)},
                     {"nbf", now - 5},
                     {"exp", now + 90},
                     {"video", std::move(video)}});
    }
};
} // namespace

std::unique_ptr<RtcControl> makeLiveKit(string url, string key, string secret, string api) {
    if (url.empty() && key.empty() && secret.empty() && api.empty())
        return nullptr;
    std::smatch parts;
    if (url.size() > 320 ||
        !std::regex_match(
            url, parts, std::regex(R"((ws|wss)://([a-zA-Z0-9.-]+|\[[a-fA-F0-9:]+\])(?::([0-9]{1,5}))?/?)")) ||
        (parts[1] == "ws" && parts[2] != "127.0.0.1" && parts[2] != "localhost" && parts[2] != "[::1]") ||
        (parts[3].matched && (std::stoi(parts[3]) < 1 || std::stoi(parts[3]) > 65535)))
        throw std::runtime_error("KRUG_LIVEKIT_URL must use wss://host[:port] or loopback ws://");
    if (key.empty() || key.size() > 128 ||
        key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
            string::npos)
        throw std::runtime_error("Invalid KRUG_LIVEKIT_KEY");
    if (secret.size() < 32 || secret.size() > 512 ||
        !std::all_of(secret.begin(), secret.end(), [](unsigned char c) { return c > 32 && c < 127; }))
        throw std::runtime_error("Invalid KRUG_LIVEKIT_SECRET");
    if (api != "http://livekit:7880" &&
        (!std::regex_match(api, parts, std::regex(R"(http://127\.0\.0\.1:([0-9]{1,5}))")) ||
         std::stoi(parts[1]) < 1 || std::stoi(parts[1]) > 65535))
        throw std::runtime_error("KRUG_LIVEKIT_API must point to LiveKit in Compose or on loopback");
    return std::make_unique<LiveKit>(std::move(url), std::move(key), std::move(secret), std::move(api));
}
