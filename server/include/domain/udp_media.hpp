#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace domain::udp {

// Outer AEAD envelope (XChaCha20-Poly1305):
//   [0..1]   magic {'K', 'U'}
//   [2]      channel (1 = audio, 2 = video)
//   [3]      direction (1 = client->server, 2 = server->client)
//   [4..11]  udpId (uint64 LE, session routing id)
//   [12..19] counter (uint64 LE, monotonic per direction+channel)
//   [20..35] Poly1305 MAC (16 bytes)
//   [36..]   ciphertext
// The 24-byte nonce is bytes [0..19] followed by 4 zero bytes; AD is bytes [0..19].
inline constexpr char magic0 = 'K';
inline constexpr char magic1 = 'U';
inline constexpr std::size_t headerSize = 20;
inline constexpr std::size_t macSize = 16;
inline constexpr std::size_t overhead = headerSize + macSize;
inline constexpr std::size_t nonceSize = 24;
inline constexpr std::size_t keySize = 32;
inline constexpr std::size_t maxDatagram = 1200;
inline constexpr std::size_t maxPlaintext = maxDatagram - overhead;
inline constexpr std::size_t fragmentHeaderSize = 15;
inline constexpr std::size_t maxChunkSize = 1140;
inline constexpr std::size_t videoProbePlainSize = fragmentHeaderSize + maxChunkSize;
inline constexpr std::size_t maxMessageSize = 1024 * 1024 + 4;
inline constexpr std::uint16_t maxFragments = 1024;
inline constexpr std::size_t maxNackCount = 32;
inline constexpr std::size_t maxPorts = 16;

enum class Channel : std::uint8_t { Audio = 1, Video = 2 };
enum class Direction : std::uint8_t { ClientToServer = 1, ServerToClient = 2 };
enum class PacketType : std::uint8_t { Ping = 1, Pong = 2, Audio = 3, Fragment = 4, Nack = 5, Ack = 6 };

inline constexpr std::uint8_t flagNackable = 1;
inline constexpr std::uint8_t flagKey = 2;
inline constexpr std::uint8_t flagScreenAudio = 4;

inline constexpr std::uint8_t streamCamera = 1;
inline constexpr std::uint8_t streamScreen = 2;
inline constexpr std::uint8_t streamScreenAudio = 3;

struct PortConfig {
    bool enabled = true;
    std::vector<std::uint16_t> ports;
};

struct EnvelopeHeader {
    Channel channel = Channel::Audio;
    Direction direction = Direction::ClientToServer;
    std::uint64_t id = 0;
    std::uint64_t counter = 0;
};

struct ProbePacket {
    std::uint32_t clientToken = 0;
    std::uint32_t serverToken = 0;
};

struct AudioPacketView {
    std::uint32_t callId = 0;
    std::string_view data;
};

struct FragmentHeader {
    std::uint8_t flags = 0;
    std::uint32_t callId = 0;
    std::uint32_t msgId = 0;
    std::uint16_t index = 0;
    std::uint16_t count = 0;
    std::uint8_t streamKind = 0;
};

struct FragmentView {
    FragmentHeader header;
    std::string_view data;
};

struct NackPacket {
    std::uint32_t msgId = 0;
    std::vector<std::uint16_t> missing;
};

struct AssembledMessage {
    std::uint8_t flags = 0;
    std::uint8_t streamKind = 0;
    std::uint32_t callId = 0;
    std::uint32_t msgId = 0;
    std::string payload;
};

// Parse KRUG_UDP_PORTS: empty = auto/ephemeral, "off"/"none"/"0" = disabled,
// otherwise comma-separated ports or inclusive ranges (e.g. "8788-8795").
PortConfig parseUdpPorts(std::string_view spec);

bool decodeHex(std::string_view hex, std::uint8_t* out, std::size_t outLen);
std::string encodeHex(const std::uint8_t* data, std::size_t len);
std::optional<std::uint64_t> parseUdpId(std::string_view hex);
std::string formatUdpId(std::uint64_t id);

void writeEnvelopeHeader(std::uint8_t out[headerSize], const EnvelopeHeader& header);
std::optional<EnvelopeHeader> parseEnvelopeHeader(const std::uint8_t* data, std::size_t size);
void buildNonce(std::uint8_t nonce[nonceSize], const std::uint8_t header[headerSize]);

std::string buildPing(std::uint32_t clientToken, std::uint32_t serverToken = 0, std::size_t paddedSize = 0);
std::string buildPong(std::uint32_t clientToken, std::uint32_t serverToken, std::size_t paddedSize = 0);
std::optional<ProbePacket> parseProbe(std::string_view plaintext, PacketType expected);
std::string buildAck(std::uint32_t serverToken);
std::optional<std::uint32_t> parseAck(std::string_view plaintext);

std::string buildAudioPacket(std::uint32_t callId, std::string_view audio);
std::optional<AudioPacketView> parseAudioPacket(std::string_view plaintext);
std::uint16_t fragmentCountFor(std::size_t payloadSize);
std::string buildFragment(std::uint32_t callId, std::uint32_t msgId, std::uint8_t flags,
                          std::uint8_t streamKind, std::uint16_t index, std::uint16_t count,
                          std::string_view fullPayload);
std::optional<FragmentView> parseFragment(std::string_view plaintext);

std::string buildNack(const NackPacket& nack);
std::optional<NackPacket> parseNack(std::string_view plaintext);

// 256-packet sliding anti-replay window. Call check() before AEAD verification
// and accept() only after authentication succeeds.
class ReplayWindow {
    std::uint64_t highest = 0;
    std::array<std::uint64_t, 4> bits{};

  public:
    bool check(std::uint64_t counter) const;
    void accept(std::uint64_t counter);
    void reset();
};

// Bounded cache of recently transmitted nackable frames for selective retransmission.
class RetransmitCache {
    struct Entry {
        std::uint32_t callId = 0;
        std::uint32_t msgId = 0;
        std::uint8_t flags = 0;
        std::uint8_t streamKind = 0;
        std::uint16_t fragCount = 0;
        std::int64_t sentMs = 0;
        std::shared_ptr<const std::string> payload;
    };

    std::deque<Entry> entries;
    std::size_t bytes = 0;
    static constexpr std::size_t maxEntries = 24;
    static constexpr std::size_t maxBytes = 2 * 1024 * 1024;
    static constexpr std::int64_t maxAgeMs = 300;

    void evictFront();

  public:
    void store(std::uint32_t callId, std::uint32_t msgId, std::uint8_t flags, std::uint8_t streamKind,
               std::shared_ptr<const std::string> payload, std::int64_t nowMs);
    std::optional<std::string> fragment(std::uint32_t msgId, std::uint16_t index, std::int64_t nowMs) const;
    void prune(std::int64_t nowMs);
    void clear();
};

// Reassembles fragmented messages and produces selective NACK requests for missing chunks.
class Reassembler {
    struct Slot {
        std::uint8_t flags = 0;
        std::uint8_t streamKind = 0;
        std::uint32_t callId = 0;
        std::uint16_t count = 0;
        std::uint16_t received = 0;
        std::uint16_t maxIndex = 0;
        std::size_t storedBytes = 0;
        std::int64_t firstMs = 0;
        std::int64_t lastMs = 0;
        std::int64_t lastNackMs = 0;
        int nackRounds = 0;
        std::vector<std::string> chunks;
        std::vector<bool> present;
    };

    std::map<std::uint32_t, Slot> slots;
    std::deque<std::uint64_t> completed;
    std::size_t totalBytes = 0;
    std::uint32_t newestCallId = 0;
    std::map<std::uint8_t, std::uint32_t> newestByStream;
    bool hasNewest = false;

    static constexpr std::size_t maxSlots = 16;
    static constexpr std::size_t maxTotalBytes = 4 * 1024 * 1024;
    static constexpr std::size_t maxCompleted = 64;

    bool isCompleted(std::uint32_t callId, std::uint32_t id) const;
    void markCompleted(std::uint32_t callId, std::uint32_t id);
    void dropSlot(std::map<std::uint32_t, Slot>::iterator it);

  public:
    std::optional<AssembledMessage> push(const FragmentView& frag, std::int64_t nowMs);
    std::vector<NackPacket> collectNacks(std::int64_t nowMs);
    void clear();
};

} // namespace domain::udp
