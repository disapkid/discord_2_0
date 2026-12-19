#include <gtest/gtest.h>
#include <httplib.h>
#include <WebSocketConnectionImpl.h>

namespace {
using Type = drogon::WebSocketMessageType;
using Code = httplib::ws::Opcode;

// Feed the actual linked Drogon parser one byte at a time so a partial
// control frame must also leave the fragmented application message intact.
void checkFragments(Code data, Code control, Type expectedData, Type expectedControl) {
    httplib::detail::BufferStream wire;
    ASSERT_TRUE(httplib::detail::write_websocket_frame(wire, data, "one", 3, false, true));
    ASSERT_TRUE(httplib::detail::write_websocket_frame(wire, control, "hi", 2, true, true));
    ASSERT_TRUE(httplib::detail::write_websocket_frame(wire, Code::Continuation, "two", 3, true, true));
    trantor::MsgBuffer buffer;
    drogon::WebSocketMessageParser parser{};
    int count = 0;
    for (char ch : wire.get_buffer()) {
        buffer.append(&ch, 1);
        ASSERT_TRUE(parser.parse(&buffer));
        std::string payload;
        Type received{};
        if (!parser.gotAll(payload, received))
            continue;
        EXPECT_EQ(received, count == 0 ? expectedControl : expectedData);
        EXPECT_EQ(payload, count == 0 ? "hi" : "onetwo");
        ++count;
    }
    EXPECT_EQ(count, 2);
}

TEST(WebSocketFrames, ControlFramesDoNotBreakFragmentedChatOrVideo) {
    checkFragments(Code::Text, Code::Ping, Type::Text, Type::Ping);
    checkFragments(Code::Binary, Code::Pong, Type::Binary, Type::Pong);
}
} // namespace
