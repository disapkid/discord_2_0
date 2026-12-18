#include "application/audience.hpp"
#include "protocol/video_packet.hpp"
#include <gtest/gtest.h>

namespace {
QJsonObject participant(int id, int room, bool modern) {
    return {{"id", id}, {"room", room}, {"screenHD", modern}, {"screenVP8", true}, {"screenH264", modern}};
}

class AudienceTest : public testing::Test {
  protected:
    QJsonObject host = participant(1, -1, true);
    const QJsonObject viewer = participant(2, -1, true);
    const QJsonObject legacy = participant(3, -1, false);
    const QJsonObject outside = participant(4, -2, false);

    void SetUp() override { host["screen"] = true; }
};

TEST_F(AudienceTest, WaitsForFirstSubscriberAndIgnoresIdleParticipants) {
    const auto idle = screen::negotiate({host, viewer, legacy}, {}, host, -1, true);
    EXPECT_TRUE(idle.confirmed);
    EXPECT_FALSE(idle.watching);
    EXPECT_FALSE(idle.firstViewer);

    const auto before = host;
    host["screenViewers"] = QJsonArray{2};
    const auto live = screen::negotiate({host, viewer, legacy}, {before, viewer, legacy}, host, -1, true);
    EXPECT_TRUE(live.watching);
    EXPECT_TRUE(live.firstViewer);
    EXPECT_TRUE(live.newViewer);
    EXPECT_TRUE(live.hd);
    EXPECT_TRUE(live.h264);
}

TEST_F(AudienceTest, SecondSubscriberConstrainsCodecsOnlyWhileWatching) {
    host["screenViewers"] = QJsonArray{2};
    const auto before = host;
    host["screenViewers"] = QJsonArray{2, 3};
    const auto mixed = screen::negotiate({host, viewer, legacy}, {before}, host, -1, true);
    EXPECT_TRUE(mixed.newViewer);
    EXPECT_FALSE(mixed.firstViewer);
    EXPECT_FALSE(mixed.hd);
    EXPECT_FALSE(mixed.h264);
    EXPECT_TRUE(mixed.vp8);

    const auto restored = screen::negotiate({before, viewer, legacy}, {host}, before, -1, true);
    EXPECT_FALSE(restored.newViewer);
    EXPECT_TRUE(restored.h264);
}

TEST_F(AudienceTest, LegacyServerUsesRoomMembership) {
    const auto group = screen::negotiate({host, viewer, outside}, {host, viewer}, host, -1, false);
    EXPECT_TRUE(group.watching);
    EXPECT_FALSE(group.newViewer);
    EXPECT_TRUE(group.h264);
    const auto joined = screen::negotiate({host, viewer, legacy}, {host, viewer}, host, -1, false);
    EXPECT_TRUE(joined.newViewer);
    EXPECT_FALSE(joined.h264);
}

TEST(VideoPacket, RequiresPayloadAndDistinguishesKeyframes) {
    auto packet = QByteArray::fromHex("024b4832360101000000");
    EXPECT_FALSE(screen::isPredictedVideo(packet));
    packet.append('x');
    EXPECT_TRUE(screen::isH264(packet));
    EXPECT_FALSE(screen::isVp8(packet));
    EXPECT_TRUE(screen::isKeyframe(packet));
    packet[5] = 0;
    EXPECT_FALSE(screen::isKeyframe(packet));
    packet.replace(1, 4, "KVP8");
    EXPECT_TRUE(screen::isVp8(packet));
    packet[0] = 1;
    EXPECT_FALSE(screen::isPredictedVideo(packet));
}
} // namespace
