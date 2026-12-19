#include "domain/call.hpp"
#include "domain/rules.hpp"
#include <gtest/gtest.h>
#include <chrono>

using namespace std::chrono_literals;
using domain::Call;
using domain::Codec;
using domain::Stream;

TEST(Access, ManagementAndBanPermissions) {
    EXPECT_FALSE(domain::canManageChannels("member"));
    EXPECT_TRUE(domain::canManageChannels("owner"));
    EXPECT_TRUE(domain::canManageChannels("admin"));
    EXPECT_FALSE(domain::canBan(3, "member", 4, "member"));
    EXPECT_TRUE(domain::canBan(2, "admin", 3, "member"));
    EXPECT_FALSE(domain::canBan(2, "admin", 3, "admin"));
    EXPECT_FALSE(domain::canBan(2, "admin", 1, "owner"));
    EXPECT_TRUE(domain::canBan(1, "owner", 2, "admin"));
    EXPECT_FALSE(domain::canBan(1, "owner", 1, "owner"));
    EXPECT_FALSE(domain::canManageChannels("unknown"));
    EXPECT_THROW(domain::validateRole("owner"), UserError);
    EXPECT_NO_THROW(domain::validateRole("admin"));
    EXPECT_NO_THROW(domain::validateRole("member"));
}

class InRoom : public testing::TestWithParam<int> {};

TEST_P(InRoom, RoutingRequiresMembershipSubscriptionAndCodecSupport) {
    const int room = GetParam();
    Call host, viewer;
    host.screen = host.screenAudio = host.camera = true;
    viewer.screenVP8 = true;
    EXPECT_FALSE(viewer.canWatch(host));
    host.room = room;
    viewer.room = room + 1;
    auto receives = [&](Stream stream, bool watching = true, Codec codec = Codec::Jpeg) {
        return viewer.canReceive(host, stream, codec, watching);
    };
    EXPECT_FALSE(viewer.canWatch(host));
    for (auto stream : {Stream::Voice, Stream::ScreenAudio, Stream::Camera, Stream::Screen})
        EXPECT_FALSE(receives(stream));
    viewer.room = room;
    EXPECT_TRUE(viewer.canWatch(host));
    EXPECT_TRUE(receives(Stream::Voice, false) && receives(Stream::Camera, false));
    EXPECT_TRUE(!receives(Stream::Screen, false) && !receives(Stream::ScreenAudio, false));
    EXPECT_TRUE(receives(Stream::Screen, true, Codec::Vp8));
    EXPECT_FALSE(receives(Stream::Screen, true, Codec::H264));
    viewer.screenH264 = true;
    EXPECT_TRUE(receives(Stream::Screen, true, Codec::H264));
    host.muted = true;
    EXPECT_TRUE(!receives(Stream::Voice) && receives(Stream::ScreenAudio));
    viewer.deaf = true;
    EXPECT_TRUE(!receives(Stream::ScreenAudio) && receives(Stream::Screen));
    viewer.deaf = false;
    host.deaf = true;
    EXPECT_FALSE(receives(Stream::ScreenAudio));
    host.screen = false;
    EXPECT_TRUE(!viewer.canWatch(host) && !receives(Stream::Screen));
}

INSTANTIATE_TEST_SUITE_P(VoiceAndDirectCalls, InRoom, testing::Values(-1, 13));

TEST(Limits, RateResetsAtWindowBoundary) {
    const domain::Time start{};
    domain::Rate limit(start);
    EXPECT_TRUE(limit.allow(2, 1s, start));
    EXPECT_TRUE(limit.allow(2, 1s, start + 1ms));
    EXPECT_FALSE(limit.allow(2, 1s, start + 999ms));
    EXPECT_TRUE(limit.allow(2, 1s, start + 1s));
}

TEST(Limits, RepairBudgetIsPerSenderAndRolling) {
    const domain::Time start{};
    Call host, other;
    EXPECT_TRUE(host.allowRepair(start));
    EXPECT_TRUE(host.allowRepair(start + 300ms));
    EXPECT_FALSE(host.allowRepair(start + 999ms));
    EXPECT_TRUE(other.allowRepair(start + 999ms));
    EXPECT_TRUE(host.allowRepair(start + 1000ms));
    EXPECT_FALSE(host.allowRepair(start + 1299ms));
    EXPECT_TRUE(host.allowRepair(start + 1300ms));
}

TEST(Validation, NamesAreCaseInsensitiveAndCountUnicodeCharacters) {
    EXPECT_EQ(domain::nameKey("ПРИВЕТ-YoЁ"), "привет-yoё");
    const auto name = std::string(23, 'a') + "🌙";
    EXPECT_EQ(domain::nameKey(name), name);
    EXPECT_THROW(domain::nameKey(name + "я"), UserError);
    EXPECT_THROW(domain::nameKey(std::string("X\0Y", 3)), UserError);
    for (auto invalid : {"", " Анна", "Анна\u00a0", "Ан\u200bна", "a\nb", "a\u202eb"})
        EXPECT_THROW(domain::nameKey(invalid), UserError) << invalid;
}

TEST(Validation, MessagesAllowLineBreaksButRequireVisibleContent) {
    EXPECT_NO_THROW(domain::validateText("первая\n\tвторая"));
    EXPECT_NO_THROW(domain::validateText(std::string(1999, 'a') + "🌙"));
    EXPECT_THROW(domain::validateText(std::string(2001, 'a')), UserError);
    EXPECT_THROW(domain::validateText("\t\n\u200b\u00a0"), UserError);
}

TEST(Validation, MalformedUtf8IsRejected) {
    EXPECT_TRUE(domain::validUtf8("Тест.bin 🌙"));
    EXPECT_TRUE(domain::validUtf8(""));
    for (auto invalid : {"\x80", "\xc0\xaf", "\xe0\x80\x80", "\xed\xa0\x80", "\xf0\x80\x80\x80",
                         "\xf4\x90\x80\x80", "\xf0\x9f"}) {
        EXPECT_FALSE(domain::validUtf8(invalid));
        EXPECT_THROW(domain::validateText(invalid), UserError);
        EXPECT_THROW(domain::nameKey(invalid), UserError);
    }
}

TEST(Validation, PasswordHasCharacterMinimumAndByteMaximum) {
    EXPECT_THROW(domain::validateCredentials("Анна", "примеря"), UserError);
    EXPECT_NO_THROW(domain::validateCredentials("Анна", "восемь12"));
    EXPECT_NO_THROW(domain::validateCredentials("Анна", std::string(256, 'x')));
    EXPECT_THROW(domain::validateCredentials("Анна", std::string(257, 'x')), UserError);
}

TEST(Validation, MessageIdentifiersAndReactions) {
    EXPECT_NO_THROW(domain::validateNonce(std::string(128, 'x')));
    EXPECT_THROW(domain::validateNonce(std::string(129, 'x')), UserError);
    EXPECT_THROW(domain::validateNonce(std::string("a\0b", 3)), UserError);
    EXPECT_THROW(domain::validateNonce(""), UserError);
    EXPECT_NO_THROW(domain::validateReaction("👍"));
    EXPECT_THROW(domain::validateReaction("👍👍"), UserError);
}
