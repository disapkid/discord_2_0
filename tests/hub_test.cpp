#include "application/hub.hpp"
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

class FakeUdpTransport final : public UdpTransport {
  public:
    bool audioActiveFlag = false;
    bool videoActiveFlag = false;
    int resets = 0;
    std::vector<std::pair<std::uint64_t, std::string>> sentAudios;
    std::vector<std::pair<std::uint64_t, std::string>> sentVideos;

    std::vector<std::uint16_t> ports() const override { return {8788, 8789}; }
    void registerPeer(std::uint64_t, const std::string&) override {}
    void unregisterPeer(std::uint64_t) override {}
    void resetCall(std::uint64_t) override { ++resets; }
    bool sendAudio(std::uint64_t udpId, std::uint32_t callId, const std::string& data, bool) override {
        if (!audioActiveFlag || !callId)
            return false;
        sentAudios.emplace_back(udpId, data);
        return true;
    }
    bool sendVideo(std::uint64_t udpId, std::uint32_t callId, int, int, const VideoQueue::Packet& packet,
                   VideoQueue::Frame) override {
        if (!videoActiveFlag || !callId || !packet)
            return false;
        sentVideos.emplace_back(udpId, *packet);
        return true;
    }
    void discardVideo(std::uint64_t, int, int) override {}
    void discardScreenAudio(std::uint64_t) override {}
    bool videoActive(std::uint64_t) const override { return videoActiveFlag; }
};

class MemoryOutbox final : public Outbox {
  public:
    bool stopped = false;
    std::vector<std::string> texts;
    std::vector<std::string> audios;
    std::vector<std::string> videos;

    void push(const std::string& data, ChatQueue::Kind kind = ChatQueue::Kind::Text) override {
        if (kind == ChatQueue::Kind::Text)
            texts.push_back(data);
        else
            audios.push_back(data);
    }
    void pushVideo(int, int, const VideoQueue::Packet& packet, VideoQueue::Frame) override {
        if (packet)
            videos.push_back(*packet);
    }
    void discardVideo(int, int) override {}
    void discardScreenAudio() override {}
    void stop() override { stopped = true; }
    bool done() override { return stopped; }
};

TEST(HubUdpVideo, ActiveUdpPreservesSubscriptionAcrossFallbackSocketDropAndReconnect) {
    SqliteStore db(":memory:");
    TestFiles storage;
    FakeUdpTransport fakeUdp;
    Hub hub(db, storage, "Тест", identity::token(), false, &fakeUdp);

    const int hostId = db.addUser("Ведущий", "unused");
    const int viewerId = db.addUser("Зритель", "unused");
    const auto makeSession = [&](int user) {
        auto id = identity::digest(identity::token());
        db.saveSession(user, id, std::time(nullptr) + Session::lifetime);
        return id;
    };

    MemoryOutbox hostOut, viewerOut;
    Peer host(hostOut, makeSession(hostId));
    Peer viewer(viewerOut, makeSession(viewerId));
    ASSERT_TRUE(hub.join(host));
    ASSERT_TRUE(hub.join(viewer));

    MemoryOutbox hostVideoOut, viewerVideoOut1, viewerVideoOut2;
    VideoConnection hostVideo{hostVideoOut, host.sessionId, host.videoKey};
    VideoConnection viewerVideo1{viewerVideoOut1, viewer.sessionId, viewer.videoKey};
    VideoConnection viewerVideo2{viewerVideoOut2, viewer.sessionId, viewer.videoKey};
    ASSERT_TRUE(hub.attach(hostVideo));
    ASSERT_TRUE(hub.attach(viewerVideo1));

    fakeUdp.videoActiveFlag = true;
    std::string hostJoin = Json{{"type", "voice"}, {"active", true}, {"room", -1}, {"screen", true}}.dump();
    std::string viewerJoin = Json{{"type", "voice"}, {"active", true}, {"room", -1}}.dump();
    std::string watchCmd = Json{{"type", "watch"}, {"id", host.id}}.dump();
    ASSERT_TRUE(hub.receive(host, Hub::Input::Text, hostJoin));
    ASSERT_TRUE(hub.receive(viewer, Hub::Input::Text, viewerJoin));
    ASSERT_TRUE(hub.receive(viewer, Hub::Input::Text, watchCmd));
    ASSERT_EQ(viewer.watching, &host);
    ASSERT_NE(host.udpCallId, 0u);

    // Detaching only the fallback /video WebSocket while UDP video is active must keep watching intact.
    hub.detach(viewerVideo1);
    EXPECT_TRUE(viewerVideoOut1.stopped);
    EXPECT_EQ(viewer.watching, &host);
    fakeUdp.sentVideos.clear();
    ASSERT_TRUE(hub.receiveUdp(host.udpId, host.udpCallId, std::string("\2frame-after-ws-drop"), true));
    ASSERT_EQ(fakeUdp.sentVideos.size(), 1u);
    EXPECT_EQ(fakeUdp.sentVideos[0].first, viewer.udpId);
    EXPECT_EQ(fakeUdp.sentVideos[0].second.substr(4), std::string("\2frame-after-ws-drop"));

    // Reconnecting /video WebSocket while UDP is active must also preserve the subscription.
    ASSERT_TRUE(hub.attach(viewerVideo2));
    EXPECT_EQ(viewer.watching, &host);
    fakeUdp.sentVideos.clear();
    ASSERT_TRUE(hub.receiveUdp(host.udpId, host.udpCallId, std::string("\2frame-after-ws-reconnect"), true));
    ASSERT_EQ(fakeUdp.sentVideos.size(), 1u);
    EXPECT_EQ(fakeUdp.sentVideos[0].first, viewer.udpId);
    EXPECT_EQ(fakeUdp.sentVideos[0].second.substr(4), std::string("\2frame-after-ws-reconnect"));

    // Dropping the last video transport (/video detached + UDP video lost) must clear watching.
    hub.detach(viewerVideo2);
    EXPECT_EQ(viewer.watching, &host);
    fakeUdp.videoActiveFlag = false;
    hub.udpVideoLost(viewer.udpId);
    EXPECT_EQ(viewer.watching, nullptr);
    fakeUdp.sentVideos.clear();
    viewerVideoOut2.videos.clear();
    ASSERT_TRUE(hub.receiveUdp(host.udpId, host.udpCallId, std::string("\2frame-after-all-lost"), true));
    EXPECT_TRUE(fakeUdp.sentVideos.empty());
    EXPECT_TRUE(viewerVideoOut2.videos.empty());

    hub.leave(viewer);
    hub.leave(host);
}

TEST(HubUdpVideo, DelayedPrivateCallPacketIsDroppedAfterSwitchingToPublicRoom) {
    SqliteStore db(":memory:");
    TestFiles storage;
    FakeUdpTransport fakeUdp;
    fakeUdp.audioActiveFlag = true;
    fakeUdp.videoActiveFlag = true;
    Hub hub(db, storage, "Тест", identity::token(), false, &fakeUdp);

    const int aliceId = db.addUser("Алиса", "unused");
    const int bobId = db.addUser("Боб", "unused");
    const int carolId = db.addUser("Кэрол", "unused");
    const int dm = db.openDM(aliceId, bobId).at("id");
    const auto makeSession = [&](int user) {
        auto id = identity::digest(identity::token());
        db.saveSession(user, id, std::time(nullptr) + Session::lifetime);
        return id;
    };

    MemoryOutbox aliceOut, bobOut, carolOut;
    Peer alice(aliceOut, makeSession(aliceId));
    Peer bob(bobOut, makeSession(bobId));
    Peer carol(carolOut, makeSession(carolId));
    ASSERT_TRUE(hub.join(alice));
    ASSERT_TRUE(hub.join(bob));
    ASSERT_TRUE(hub.join(carol));

    // Alice and Bob enter a private DM call while Carol listens in public voice room -1.
    std::string joinDm = Json{{"type", "voice"}, {"active", true}, {"room", dm}, {"camera", true}}.dump();
    std::string joinPublic = Json{{"type", "voice"}, {"active", true}, {"room", -1}, {"camera", true}}.dump();
    ASSERT_TRUE(hub.receive(alice, Hub::Input::Text, joinDm));
    ASSERT_TRUE(hub.receive(bob, Hub::Input::Text, joinDm));
    ASSERT_TRUE(hub.receive(carol, Hub::Input::Text, joinPublic));
    const std::uint32_t privateCallId = alice.udpCallId;
    ASSERT_NE(privateCallId, 0u);

    // Alice leaves the DM call and enters public room -1 (Commands on /ws overtake an earlier UDP packet).
    std::string leaveCall = Json{{"type", "voice"}, {"active", false}}.dump();
    ASSERT_TRUE(hub.receive(alice, Hub::Input::Text, leaveCall));
    EXPECT_EQ(alice.udpCallId, 0u);
    ASSERT_TRUE(hub.receive(alice, Hub::Input::Text, joinPublic));
    const std::uint32_t publicCallId = alice.udpCallId;
    ASSERT_NE(publicCallId, 0u);
    ASSERT_NE(publicCallId, privateCallId);

    fakeUdp.sentAudios.clear();
    fakeUdp.sentVideos.clear();
    carolOut.audios.clear();

    const std::string privateVoice(960, 'p');
    const std::string publicVoice(960, 'g');
    // Delayed UDP voice and camera packets from the private DM call must be rejected before relay.
    EXPECT_FALSE(hub.receiveUdp(alice.udpId, privateCallId, privateVoice, false));
    EXPECT_FALSE(hub.receiveUdp(alice.udpId, privateCallId, std::string("\1private-cam"), true));
    EXPECT_FALSE(hub.receiveUdp(alice.udpId, 0, privateVoice, false));
    EXPECT_TRUE(fakeUdp.sentAudios.empty());
    EXPECT_TRUE(fakeUdp.sentVideos.empty());
    EXPECT_TRUE(carolOut.audios.empty());

    // Subsequent UDP packets carrying the new public callId are delivered exclusively to Carol in room -1.
    EXPECT_TRUE(hub.receiveUdp(alice.udpId, publicCallId, publicVoice, false));
    EXPECT_TRUE(hub.receiveUdp(alice.udpId, publicCallId, std::string("\1public-cam"), true));
    ASSERT_EQ(fakeUdp.sentAudios.size(), 1u);
    EXPECT_EQ(fakeUdp.sentAudios[0].first, carol.udpId);
    EXPECT_EQ(fakeUdp.sentAudios[0].second.substr(4), publicVoice);
    ASSERT_EQ(fakeUdp.sentVideos.size(), 1u);
    EXPECT_EQ(fakeUdp.sentVideos[0].first, carol.udpId);
    EXPECT_EQ(fakeUdp.sentVideos[0].second.substr(4), std::string("\1public-cam"));

    hub.leave(carol);
    hub.leave(bob);
    hub.leave(alice);
}

TEST(HubUdpVideo, DeletingVoiceRoomResetsUdpCallStateAndRejectsFurtherMedia) {
    SqliteStore db(":memory:");
    TestFiles storage;
    FakeUdpTransport fakeUdp;
    fakeUdp.audioActiveFlag = true;
    Hub hub(db, storage, "Тест", identity::token(), false, &fakeUdp);

    const int ownerId = db.addUser("Владелец", "unused");
    const int memberId = db.addUser("Участник", "unused");
    const auto makeSession = [&](int user) {
        auto id = identity::digest(identity::token());
        db.saveSession(user, id, std::time(nullptr) + Session::lifetime);
        return id;
    };

    MemoryOutbox ownerOut, memberOut;
    Peer owner(ownerOut, makeSession(ownerId));
    Peer member(memberOut, makeSession(memberId));
    ASSERT_TRUE(hub.join(owner));
    ASSERT_TRUE(hub.join(member));

    std::string createVoice = Json{{"type", "createVoice"}, {"name", "Временная"}}.dump();
    ASSERT_TRUE(hub.receive(owner, Hub::Input::Text, createVoice));
    const auto rooms = db.voiceRooms();
    int tempRoom = 0;
    for (const auto& r : rooms)
        if (r.at("name") == "Временная")
            tempRoom = r.at("id").get<int>();
    ASSERT_LT(tempRoom, 0);

    std::string joinTemp = Json{{"type", "voice"}, {"active", true}, {"room", tempRoom}}.dump();
    ASSERT_TRUE(hub.receive(owner, Hub::Input::Text, joinTemp));
    ASSERT_TRUE(hub.receive(member, Hub::Input::Text, joinTemp));
    const auto memberCallId = member.udpCallId;
    ASSERT_NE(memberCallId, 0u);
    const int resetsBefore = fakeUdp.resets;

    std::string deleteVoice = Json{{"type", "deleteChannel"}, {"id", tempRoom}}.dump();
    ASSERT_TRUE(hub.receive(owner, Hub::Input::Text, deleteVoice));
    EXPECT_EQ(owner.udpCallId, 0u);
    EXPECT_EQ(member.udpCallId, 0u);
    EXPECT_GE(fakeUdp.resets, resetsBefore + 2);
    EXPECT_FALSE(hub.receiveUdp(member.udpId, memberCallId, std::string(960, 'v'), false));

    hub.leave(member);
    hub.leave(owner);
}
} // namespace
