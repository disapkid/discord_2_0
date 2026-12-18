#undef NDEBUG
#include "domain/call.hpp"
#include "domain/rules.hpp"
#include <cassert>
#include <chrono>

using namespace std::chrono_literals;
using domain::Call;
using domain::Codec;
using domain::Stream;

static void access() {
    assert(!domain::canManageChannels("member"));
    assert(domain::canManageChannels("owner"));
    assert(domain::canManageChannels("admin"));
    assert(!domain::canBan(3, "member", 4, "member"));
    assert(domain::canBan(2, "admin", 3, "member"));
    assert(!domain::canBan(2, "admin", 3, "admin"));
    assert(!domain::canBan(2, "admin", 1, "owner"));
    assert(domain::canBan(1, "owner", 2, "admin"));
    assert(!domain::canBan(1, "owner", 1, "owner"));
    assert(domain::nameKey("ПРИВЕТ-YoЁ") == "привет-yoё");
}

static void streams(int room) {
    Call host, viewer;
    host.screen = host.screenAudio = host.camera = true;
    viewer.screenVP8 = true;
    assert(!viewer.canWatch(host));
    host.room = room;
    viewer.room = room + 1;
    auto receives = [&](Stream stream, bool watching = true, Codec codec = Codec::Jpeg) {
        return viewer.canReceive(host, stream, codec, watching);
    };
    assert(!viewer.canWatch(host));
    for (auto stream : {Stream::Voice, Stream::ScreenAudio, Stream::Camera, Stream::Screen})
        assert(!receives(stream));
    viewer.room = room;
    assert(viewer.canWatch(host));
    assert(receives(Stream::Voice, false) && receives(Stream::Camera, false));
    assert(!receives(Stream::Screen, false) && !receives(Stream::ScreenAudio, false));
    assert(receives(Stream::Screen, true, Codec::Vp8));
    assert(!receives(Stream::Screen, true, Codec::H264));
    viewer.screenH264 = true;
    assert(receives(Stream::Screen, true, Codec::H264));
    host.muted = true;
    assert(!receives(Stream::Voice) && receives(Stream::ScreenAudio));
    viewer.deaf = true;
    assert(!receives(Stream::ScreenAudio) && receives(Stream::Screen));
    viewer.deaf = false;
    host.deaf = true;
    assert(!receives(Stream::ScreenAudio));
    host.screen = false;
    assert(!viewer.canWatch(host) && !receives(Stream::Screen));
}

static void budgets() {
    const domain::Time start{};
    domain::Rate limit(start);
    assert(limit.allow(2, 1s, start));
    assert(limit.allow(2, 1s, start + 1ms));
    assert(!limit.allow(2, 1s, start + 999ms));
    assert(limit.allow(2, 1s, start + 1s));
    Call host, other;
    assert(host.allowRepair(start));
    assert(host.allowRepair(start + 300ms));
    assert(!host.allowRepair(start + 999ms));
    assert(other.allowRepair(start + 999ms));
    assert(host.allowRepair(start + 1000ms));
    assert(!host.allowRepair(start + 1299ms));
    assert(host.allowRepair(start + 1300ms));
}

int main() {
    access();
    streams(-1); // public voice room
    streams(13); // private call
    budgets();
}
