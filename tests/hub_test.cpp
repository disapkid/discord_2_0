#include "application/hub.hpp"
#include "infrastructure/runtime.hpp"
#include "infrastructure/sqlite_store.hpp"
#include <gtest/gtest.h>
#include <ctime>
#include <functional>
#include <map>

namespace {
class TestFiles final : public Attachments {
  public:
    std::map<std::string, std::string> files;
    std::function<void()> afterWrite;
    int writes = 0;

    void save(const std::string& id, const std::string& data) override {
        ++writes;
        files.emplace(id, data);
        if (afterWrite)
            afterWrite();
    }
    void remove(const std::string& id) override { files.erase(id); }
};

class AttachmentTest : public testing::Test {
  protected:
    SqliteStore db{":memory:"};
    TestFiles storage;
    Hub hub{db, storage, "Тест", identity::token(), false};
    const int owner = db.addUser("Иван", "unused");
    const int sender = db.addUser("Анна", "unused");
    const int recipient = db.addUser("Елена", "unused");
    const int channel = db.openDM(sender, recipient).at("id");
    const std::string sid = session(sender);

    std::string session(int user) {
        auto id = identity::digest(identity::token());
        db.saveSession(user, id, std::time(nullptr) + Session::lifetime);
        return id;
    }

    int upload() { return hub.upload(sid, channel, 0, "фото", "first", "test.bin", "data"); }
};

TEST_F(AttachmentTest, OnlyParticipantsMayReadPrivateFiles) {
    const auto outsider = session(owner);
    EXPECT_THROW(hub.upload(outsider, channel, 0, "", "other", "x", "file"), UserError);
    EXPECT_EQ(storage.writes, 0);
    upload();
    ASSERT_EQ(storage.files.size(), 1u);
    const auto id = storage.files.begin()->first;
    EXPECT_TRUE(hub.canDownload(sid, id));
    EXPECT_TRUE(hub.canDownload(session(recipient), id));
    EXPECT_FALSE(hub.canDownload(outsider, id));
    hub.logout(sid);
    EXPECT_FALSE(hub.canDownload(sid, id));
}

TEST_F(AttachmentTest, RetryKeepsOnlyOriginalFileAndMessage) {
    const int original = upload();
    const auto files = storage.files;
    EXPECT_EQ(upload(), original);
    EXPECT_EQ(storage.files, files);
    EXPECT_EQ(db.history(channel).size(), 1u);
}

TEST_F(AttachmentTest, SignOutDuringWriteRollsBackUpload) {
    storage.afterWrite = [&] { hub.logout(sid); };
    EXPECT_THROW(upload(), UserError);
    EXPECT_EQ(storage.writes, 1);
    EXPECT_TRUE(storage.files.empty());
    EXPECT_TRUE(db.history(channel).empty());
}

TEST_F(AttachmentTest, InterruptedWriteRemovesPartialFileAndAllowsRetry) {
    storage.afterWrite = [] { throw std::runtime_error("write failed"); };
    EXPECT_THROW(upload(), std::runtime_error);
    EXPECT_TRUE(storage.files.empty());
    EXPECT_TRUE(db.history(channel).empty());
    storage.afterWrite = {};
    EXPECT_GT(upload(), 0);
    EXPECT_EQ(storage.files.size(), 1u);
}

TEST_F(AttachmentTest, InvalidReplyDoesNotLeaveAnOrphan) {
    EXPECT_THROW(hub.upload(sid, channel, 42, "", "other", "x", "file"), UserError);
    EXPECT_EQ(storage.writes, 1);
    EXPECT_TRUE(storage.files.empty());
    EXPECT_TRUE(db.history(channel).empty());
}

TEST(LiveKitConfiguration, RequireCompleteCredentialsAndSecureRemoteTransport) {
    const auto secret = identity::token();
    const std::string api = "http://livekit:7880";
    EXPECT_EQ(makeLiveKit("", "", "", ""), nullptr);
    for (const auto* url : {"wss://rtc.example.org", "wss://rtc.example.org:8443/", "ws://localhost:7880",
                            "ws://127.0.0.1:7880", "ws://[::1]"}) {
        const auto signer = makeLiveKit(url, "test", secret, api);
        ASSERT_TRUE(signer);
        EXPECT_EQ(signer->url(), url);
    }
    for (const auto* url : {"", "ws://rtc.example.org", "ws://localhost.example.org", "ws://localhost@host",
                            "wss://host:0", "wss://host:65536", "wss://host/x", "wss://host?key=abc"})
        EXPECT_THROW(makeLiveKit(url, "test", secret, api), std::runtime_error) << url;
    EXPECT_THROW(makeLiveKit("wss://host", "", secret, api), std::runtime_error);
    EXPECT_THROW(makeLiveKit("wss://host", "test", "", api), std::runtime_error);
    EXPECT_THROW(makeLiveKit("wss://host", "test", secret.substr(0, 31), api), std::runtime_error);
    for (const auto* invalid : {"", "http://public.example:7880", "http://livekit:7880@another", "http://127.0.0.1:0",
                                "http://127.0.0.1:65536", "http://127.0.0.1:7880/other"})
        EXPECT_THROW(makeLiveKit("wss://host", "test", secret, invalid), std::runtime_error) << invalid;
}
} // namespace
