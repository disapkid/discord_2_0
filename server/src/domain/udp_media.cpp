#include "domain/udp_media.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace domain::udp {
namespace {

void writeLe16(std::uint8_t* dst, std::uint16_t v) {
    dst[0] = static_cast<std::uint8_t>(v & 0xffu);
    dst[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
}

void writeLe32(std::uint8_t* dst, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
        dst[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xffu);
}

void writeLe64(std::uint8_t* dst, std::uint64_t v) {
    for (int i = 0; i < 8; ++i)
        dst[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xffu);
}

std::uint16_t readLe16(const std::uint8_t* src) {
    return static_cast<std::uint16_t>(src[0]) | (static_cast<std::uint16_t>(src[1]) << 8);
}

std::uint32_t readLe32(const std::uint8_t* src) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
        v |= static_cast<std::uint32_t>(src[i]) << (8 * i);
    return v;
}

std::uint64_t readLe64(const std::uint8_t* src) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v |= static_cast<std::uint64_t>(src[i]) << (8 * i);
    return v;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.remove_suffix(1);
    return s;
}

std::uint16_t parsePortNumber(std::string_view token) {
    token = trim(token);
    if (token.empty() || token.size() > 5 || (token.size() > 1 && token.front() == '0'))
        throw std::runtime_error("Invalid KRUG_UDP_PORTS");
    int value = 0;
    for (char c : token) {
        if (c < '0' || c > '9')
            throw std::runtime_error("Invalid KRUG_UDP_PORTS");
        value = value * 10 + (c - '0');
    }
    if (value < 1024 || value > 65535)
        throw std::runtime_error("KRUG_UDP_PORTS must use ports 1024-65535");
    return static_cast<std::uint16_t>(value);
}

int hexNibble(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

bool idNewer(std::uint32_t a, std::uint32_t b) {
    return static_cast<std::int32_t>(a - b) > 0;
}

} // namespace

PortConfig parseUdpPorts(std::string_view spec) {
    spec = trim(spec);
    if (spec.empty())
        return {true, {}};
    if (spec == "0" || spec == "off" || spec == "OFF" || spec == "none" || spec == "NONE")
        return {false, {}};
    PortConfig config{true, {}};
    auto addPort = [&](std::uint16_t port) {
        if (std::find(config.ports.begin(), config.ports.end(), port) != config.ports.end())
            return;
        if (config.ports.size() >= maxPorts)
            throw std::runtime_error("KRUG_UDP_PORTS supports at most 16 ports");
        config.ports.push_back(port);
    };
    while (!spec.empty()) {
        const auto comma = spec.find(',');
        const auto item = trim(comma == std::string_view::npos ? spec : spec.substr(0, comma));
        if (item.empty())
            throw std::runtime_error("Invalid KRUG_UDP_PORTS");
        const auto dash = item.find('-');
        if (dash == std::string_view::npos) {
            addPort(parsePortNumber(item));
        } else {
            if (item.find('-', dash + 1) != std::string_view::npos)
                throw std::runtime_error("Invalid KRUG_UDP_PORTS range");
            const auto first = parsePortNumber(item.substr(0, dash));
            const auto last = parsePortNumber(item.substr(dash + 1));
            if (last < first || static_cast<std::size_t>(last - first + 1) > maxPorts)
                throw std::runtime_error("Invalid KRUG_UDP_PORTS range");
            for (std::uint32_t p = first; p <= last; ++p)
                addPort(static_cast<std::uint16_t>(p));
        }
        if (comma == std::string_view::npos)
            break;
        spec.remove_prefix(comma + 1);
        if (trim(spec).empty())
            throw std::runtime_error("Invalid KRUG_UDP_PORTS");
    }
    if (config.ports.empty())
        throw std::runtime_error("Invalid KRUG_UDP_PORTS");
    return config;
}

bool decodeHex(std::string_view hex, std::uint8_t* out, std::size_t outLen) {
    if (hex.size() != outLen * 2)
        return false;
    for (std::size_t i = 0; i < outLen; ++i) {
        const int hi = hexNibble(hex[2 * i]);
        const int lo = hexNibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string encodeHex(const std::uint8_t* data, std::size_t len) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        s.push_back(digits[data[i] >> 4]);
        s.push_back(digits[data[i] & 15u]);
    }
    return s;
}

std::optional<std::uint64_t> parseUdpId(std::string_view hex) {
    std::uint8_t bytes[8]{};
    if (!decodeHex(hex, bytes, sizeof bytes))
        return std::nullopt;
    const auto id = readLe64(bytes);
    if (!id)
        return std::nullopt;
    return id;
}

std::string formatUdpId(std::uint64_t id) {
    std::uint8_t bytes[8]{};
    writeLe64(bytes, id);
    return encodeHex(bytes, sizeof bytes);
}

void writeEnvelopeHeader(std::uint8_t out[headerSize], const EnvelopeHeader& header) {
    out[0] = static_cast<std::uint8_t>(magic0);
    out[1] = static_cast<std::uint8_t>(magic1);
    out[2] = static_cast<std::uint8_t>(header.channel);
    out[3] = static_cast<std::uint8_t>(header.direction);
    writeLe64(out + 4, header.id);
    writeLe64(out + 12, header.counter);
}

std::optional<EnvelopeHeader> parseEnvelopeHeader(const std::uint8_t* data, std::size_t size) {
    if (!data || size < overhead + 1 || size > maxDatagram)
        return std::nullopt;
    if (data[0] != static_cast<std::uint8_t>(magic0) || data[1] != static_cast<std::uint8_t>(magic1))
        return std::nullopt;
    const auto ch = data[2];
    const auto dir = data[3];
    if ((ch != static_cast<std::uint8_t>(Channel::Audio) && ch != static_cast<std::uint8_t>(Channel::Video)) ||
        (dir != static_cast<std::uint8_t>(Direction::ClientToServer) &&
         dir != static_cast<std::uint8_t>(Direction::ServerToClient)))
        return std::nullopt;
    EnvelopeHeader h;
    h.channel = static_cast<Channel>(ch);
    h.direction = static_cast<Direction>(dir);
    h.id = readLe64(data + 4);
    h.counter = readLe64(data + 12);
    if (!h.id || !h.counter)
        return std::nullopt;
    return h;
}

void buildNonce(std::uint8_t nonce[nonceSize], const std::uint8_t header[headerSize]) {
    std::memcpy(nonce, header, headerSize);
    std::memset(nonce + headerSize, 0, nonceSize - headerSize);
}

std::string buildPing(std::uint32_t clientToken, std::uint32_t serverToken, std::size_t paddedSize) {
    const std::size_t size = std::clamp<std::size_t>(paddedSize, 9, maxPlaintext);
    std::string out(size, '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Ping);
    writeLe32(p + 1, clientToken);
    writeLe32(p + 5, serverToken);
    return out;
}

std::string buildPong(std::uint32_t clientToken, std::uint32_t serverToken, std::size_t paddedSize) {
    const std::size_t size = std::clamp<std::size_t>(paddedSize, 9, maxPlaintext);
    std::string out(size, '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Pong);
    writeLe32(p + 1, clientToken);
    writeLe32(p + 5, serverToken);
    return out;
}

std::optional<ProbePacket> parseProbe(std::string_view plaintext, PacketType expected) {
    if (plaintext.size() < 9 || plaintext.size() > maxPlaintext ||
        static_cast<std::uint8_t>(plaintext[0]) != static_cast<std::uint8_t>(expected))
        return std::nullopt;
    const auto* p = reinterpret_cast<const std::uint8_t*>(plaintext.data());
    return ProbePacket{readLe32(p + 1), readLe32(p + 5)};
}

std::string buildAck(std::uint32_t serverToken) {
    if (!serverToken)
        return {};
    std::string out(5, '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Ack);
    writeLe32(p + 1, serverToken);
    return out;
}

std::optional<std::uint32_t> parseAck(std::string_view plaintext) {
    if (plaintext.size() != 5 ||
        static_cast<std::uint8_t>(plaintext[0]) != static_cast<std::uint8_t>(PacketType::Ack))
        return std::nullopt;
    const auto token = readLe32(reinterpret_cast<const std::uint8_t*>(plaintext.data()) + 1);
    if (!token)
        return std::nullopt;
    return token;
}

std::string buildAudioPacket(std::uint32_t callId, std::string_view audio) {
    if (!callId || audio.empty() || audio.size() + 5 > maxPlaintext)
        return {};
    std::string out(5 + audio.size(), '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Audio);
    writeLe32(p + 1, callId);
    std::memcpy(p + 5, audio.data(), audio.size());
    return out;
}

std::optional<AudioPacketView> parseAudioPacket(std::string_view plaintext) {
    if (plaintext.size() <= 5 || plaintext.size() > maxPlaintext)
        return std::nullopt;
    const auto* p = reinterpret_cast<const std::uint8_t*>(plaintext.data());
    if (p[0] != static_cast<std::uint8_t>(PacketType::Audio))
        return std::nullopt;
    const auto callId = readLe32(p + 1);
    if (!callId)
        return std::nullopt;
    return AudioPacketView{callId, plaintext.substr(5)};
}

std::uint16_t fragmentCountFor(std::size_t payloadSize) {
    if (payloadSize == 0 || payloadSize > maxMessageSize)
        return 0;
    const auto count = (payloadSize + maxChunkSize - 1) / maxChunkSize;
    if (count > maxFragments)
        return 0;
    return static_cast<std::uint16_t>(count);
}

std::string buildFragment(std::uint32_t callId, std::uint32_t msgId, std::uint8_t flags,
                          std::uint8_t streamKind, std::uint16_t index, std::uint16_t count,
                          std::string_view fullPayload) {
    if (!callId || !count || count > maxFragments || index >= count)
        return {};
    const std::size_t offset = static_cast<std::size_t>(index) * maxChunkSize;
    if (offset >= fullPayload.size())
        return {};
    const std::size_t len = std::min(maxChunkSize, fullPayload.size() - offset);
    std::string out(fragmentHeaderSize + len, '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Fragment);
    p[1] = flags;
    writeLe32(p + 2, callId);
    writeLe32(p + 6, msgId);
    writeLe16(p + 10, index);
    writeLe16(p + 12, count);
    p[14] = streamKind;
    std::memcpy(p + fragmentHeaderSize, fullPayload.data() + offset, len);
    return out;
}

std::optional<FragmentView> parseFragment(std::string_view plaintext) {
    if (plaintext.size() <= fragmentHeaderSize || plaintext.size() > maxPlaintext)
        return std::nullopt;
    const auto* p = reinterpret_cast<const std::uint8_t*>(plaintext.data());
    if (p[0] != static_cast<std::uint8_t>(PacketType::Fragment))
        return std::nullopt;
    FragmentHeader h;
    h.flags = p[1];
    h.callId = readLe32(p + 2);
    h.msgId = readLe32(p + 6);
    h.index = readLe16(p + 10);
    h.count = readLe16(p + 12);
    h.streamKind = p[14];
    if (!h.callId || !h.count || h.count > maxFragments || h.index >= h.count)
        return std::nullopt;
    const auto data = plaintext.substr(fragmentHeaderSize);
    if (data.empty() || data.size() > maxChunkSize)
        return std::nullopt;
    return FragmentView{h, data};
}

std::string buildNack(const NackPacket& nack) {
    if (nack.missing.empty() || nack.missing.size() > maxNackCount)
        return {};
    std::string out(6 + nack.missing.size() * 2, '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    p[0] = static_cast<std::uint8_t>(PacketType::Nack);
    writeLe32(p + 1, nack.msgId);
    p[5] = static_cast<std::uint8_t>(nack.missing.size());
    for (std::size_t i = 0; i < nack.missing.size(); ++i)
        writeLe16(p + 6 + i * 2, nack.missing[i]);
    return out;
}

std::optional<NackPacket> parseNack(std::string_view plaintext) {
    if (plaintext.size() < 8 || plaintext.size() > maxPlaintext)
        return std::nullopt;
    const auto* p = reinterpret_cast<const std::uint8_t*>(plaintext.data());
    if (p[0] != static_cast<std::uint8_t>(PacketType::Nack))
        return std::nullopt;
    const std::size_t count = p[5];
    if (!count || count > maxNackCount || plaintext.size() != 6 + count * 2)
        return std::nullopt;
    NackPacket nack;
    nack.msgId = readLe32(p + 1);
    nack.missing.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = readLe16(p + 6 + i * 2);
        if (index >= maxFragments)
            return std::nullopt;
        nack.missing.push_back(index);
    }
    return nack;
}

bool ReplayWindow::check(std::uint64_t counter) const {
    if (!counter)
        return false;
    if (!highest || counter > highest)
        return true;
    const std::uint64_t diff = highest - counter;
    if (diff >= 256)
        return false;
    return (bits[diff / 64] & (std::uint64_t(1) << (diff % 64))) == 0;
}

void ReplayWindow::accept(std::uint64_t counter) {
    if (!counter)
        return;
    if (!highest) {
        highest = counter;
        bits = {1, 0, 0, 0};
        return;
    }
    if (counter > highest) {
        const std::uint64_t shift = counter - highest;
        if (shift >= 256) {
            bits = {1, 0, 0, 0};
        } else {
            const auto wordShift = static_cast<int>(shift / 64);
            const auto bitShift = static_cast<unsigned>(shift % 64);
            for (int i = 3; i >= 0; --i) {
                std::uint64_t value = 0;
                if (i >= wordShift)
                    value = bits[static_cast<std::size_t>(i - wordShift)] << bitShift;
                if (bitShift > 0 && i > wordShift)
                    value |= bits[static_cast<std::size_t>(i - wordShift - 1)] >> (64 - bitShift);
                bits[static_cast<std::size_t>(i)] = value;
            }
            bits[0] |= 1;
        }
        highest = counter;
        return;
    }
    const std::uint64_t diff = highest - counter;
    if (diff < 256)
        bits[diff / 64] |= std::uint64_t(1) << (diff % 64);
}

void ReplayWindow::reset() {
    highest = 0;
    bits = {};
}

void RetransmitCache::evictFront() {
    if (entries.empty())
        return;
    bytes -= entries.front().payload ? entries.front().payload->size() : 0;
    entries.pop_front();
}

void RetransmitCache::store(std::uint32_t callId, std::uint32_t msgId, std::uint8_t flags,
                            std::uint8_t streamKind, std::shared_ptr<const std::string> payload,
                            std::int64_t nowMs) {
    if (!callId || !payload || payload->empty() || payload->size() > maxBytes)
        return;
    const auto count = fragmentCountFor(payload->size());
    if (!count)
        return;
    prune(nowMs);
    while (entries.size() >= maxEntries || bytes + payload->size() > maxBytes) {
        if (entries.empty())
            return;
        evictFront();
    }
    bytes += payload->size();
    entries.push_back({callId, msgId, flags, streamKind, count, nowMs, std::move(payload)});
}

std::optional<std::string> RetransmitCache::fragment(std::uint32_t msgId, std::uint16_t index,
                                                     std::int64_t nowMs) const {
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (it->msgId != msgId)
            continue;
        if (nowMs - it->sentMs > maxAgeMs || index >= it->fragCount || !it->payload)
            return std::nullopt;
        return buildFragment(it->callId, it->msgId, it->flags, it->streamKind, index, it->fragCount,
                             *it->payload);
    }
    return std::nullopt;
}

void RetransmitCache::prune(std::int64_t nowMs) {
    while (!entries.empty() && nowMs - entries.front().sentMs > maxAgeMs)
        evictFront();
}

void RetransmitCache::clear() {
    entries.clear();
    bytes = 0;
}

bool Reassembler::isCompleted(std::uint32_t callId, std::uint32_t id) const {
    const auto key = (static_cast<std::uint64_t>(callId) << 32) | id;
    return std::find(completed.begin(), completed.end(), key) != completed.end();
}

void Reassembler::markCompleted(std::uint32_t callId, std::uint32_t id) {
    const auto key = (static_cast<std::uint64_t>(callId) << 32) | id;
    if (completed.size() >= maxCompleted)
        completed.pop_front();
    completed.push_back(key);
}

void Reassembler::dropSlot(std::map<std::uint32_t, Slot>::iterator it) {
    totalBytes -= it->second.storedBytes;
    slots.erase(it);
}

std::optional<AssembledMessage> Reassembler::push(const FragmentView& frag, std::int64_t nowMs) {
    const auto& h = frag.header;
    if (!h.callId || !h.count || h.count > maxFragments || h.index >= h.count || frag.data.empty() ||
        frag.data.size() > maxChunkSize)
        return std::nullopt;
    if (hasNewest && idNewer(newestCallId, h.callId))
        return std::nullopt;
    if (isCompleted(h.callId, h.msgId))
        return std::nullopt;
    if (!hasNewest || newestCallId != h.callId) {
        newestCallId = h.callId;
        hasNewest = true;
        newestByStream.clear();
        for (auto cur = slots.begin(); cur != slots.end();) {
            if (cur->second.callId != h.callId)
                dropSlot(cur++);
            else
                ++cur;
        }
    }
    const auto newestIt = newestByStream.find(h.streamKind);
    if (newestIt != newestByStream.end() && idNewer(newestIt->second, h.msgId) &&
        (newestIt->second - h.msgId) > 128)
        return std::nullopt;
    if (newestIt == newestByStream.end() || idNewer(h.msgId, newestIt->second))
        newestByStream[h.streamKind] = h.msgId;
    if (h.count == 1) {
        markCompleted(h.callId, h.msgId);
        if (h.flags & flagKey) {
            for (auto cur = slots.begin(); cur != slots.end();) {
                if (cur->second.callId == h.callId && cur->second.streamKind == h.streamKind &&
                    idNewer(h.msgId, cur->first))
                    dropSlot(cur++);
                else
                    ++cur;
            }
        }
        return AssembledMessage{h.flags, h.streamKind, h.callId, h.msgId, std::string(frag.data)};
    }
    auto it = slots.find(h.msgId);
    if (it != slots.end() && it->second.callId != h.callId) {
        dropSlot(it);
        it = slots.end();
    }
    if (it == slots.end()) {
        while (slots.size() >= maxSlots) {
            auto oldest = std::min_element(slots.begin(), slots.end(), [](const auto& a, const auto& b) {
                return a.second.firstMs < b.second.firstMs;
            });
            dropSlot(oldest);
        }
        Slot slot;
        slot.flags = h.flags;
        slot.streamKind = h.streamKind;
        slot.callId = h.callId;
        slot.count = h.count;
        slot.firstMs = slot.lastMs = nowMs;
        slot.chunks.resize(h.count);
        slot.present.resize(h.count, false);
        it = slots.emplace(h.msgId, std::move(slot)).first;
    }
    auto& slot = it->second;
    if (slot.count != h.count || slot.flags != h.flags || slot.streamKind != h.streamKind ||
        slot.callId != h.callId)
        return std::nullopt;
    if (slot.present[h.index])
        return std::nullopt;
    while (totalBytes + frag.data.size() > maxTotalBytes && slots.size() > 1) {
        auto victim = slots.end();
        for (auto cur = slots.begin(); cur != slots.end(); ++cur) {
            if (cur == it)
                continue;
            if (victim == slots.end() || cur->second.firstMs < victim->second.firstMs)
                victim = cur;
        }
        if (victim == slots.end())
            break;
        dropSlot(victim);
    }
    if (totalBytes + frag.data.size() > maxTotalBytes)
        return std::nullopt;
    slot.chunks[h.index].assign(frag.data.data(), frag.data.size());
    slot.present[h.index] = true;
    slot.received++;
    slot.maxIndex = std::max(slot.maxIndex, h.index);
    slot.storedBytes += frag.data.size();
    totalBytes += frag.data.size();
    slot.lastMs = nowMs;

    if (slot.received < slot.count)
        return std::nullopt;

    if (slot.storedBytes > maxMessageSize) {
        dropSlot(it);
        return std::nullopt;
    }
    std::string joined;
    joined.reserve(slot.storedBytes);
    for (const auto& chunk : slot.chunks)
        joined.append(chunk);
    const auto flags = slot.flags;
    const auto streamKind = slot.streamKind;
    const auto callId = slot.callId;
    dropSlot(it);
    markCompleted(callId, h.msgId);
    // If a keyframe completed, discard older incomplete frames for the same stream.
    if (flags & flagKey) {
        for (auto cur = slots.begin(); cur != slots.end();) {
            if (cur->second.callId == callId && cur->second.streamKind == streamKind &&
                idNewer(h.msgId, cur->first))
                dropSlot(cur++);
            else
                ++cur;
        }
    }
    return AssembledMessage{flags, streamKind, callId, h.msgId, std::move(joined)};
}

std::vector<NackPacket> Reassembler::collectNacks(std::int64_t nowMs) {
    std::vector<NackPacket> requests;
    for (auto it = slots.begin(); it != slots.end();) {
        auto& slot = it->second;
        const std::int64_t idleTtl = (slot.flags & flagKey) ? 220 : 120;
        constexpr std::int64_t maxTtl = 1000;
        if (nowMs - slot.lastMs > idleTtl || nowMs - slot.firstMs > maxTtl) {
            dropSlot(it++);
            continue;
        }
        if (!(slot.flags & flagNackable) || slot.nackRounds >= 2) {
            ++it;
            continue;
        }
        const auto newestIt = newestByStream.find(slot.streamKind);
        const bool newerArrived = hasNewest && newestCallId == slot.callId &&
                                  newestIt != newestByStream.end() && idNewer(newestIt->second, it->first);
        const bool quietTail = nowMs - slot.lastMs >= 12;
        const bool due = slot.nackRounds == 0 ? (newerArrived || quietTail || nowMs - slot.firstMs >= 6)
                                              : (nowMs - slot.lastNackMs >= 30);
        if (!due) {
            ++it;
            continue;
        }
        const std::uint16_t upper =
            (newerArrived || quietTail)
                ? slot.count
                : (slot.maxIndex >= 2 ? static_cast<std::uint16_t>(slot.maxIndex - 1) : std::uint16_t(0));
        NackPacket nack;
        nack.msgId = it->first;
        for (std::uint16_t i = 0; i < upper && nack.missing.size() < maxNackCount; ++i)
            if (!slot.present[i])
                nack.missing.push_back(i);
        if (!nack.missing.empty()) {
            slot.lastNackMs = nowMs;
            ++slot.nackRounds;
            requests.push_back(std::move(nack));
        }
        ++it;
    }
    return requests;
}

void Reassembler::clear() {
    slots.clear();
    completed.clear();
    totalBytes = 0;
    newestCallId = 0;
    newestByStream.clear();
    hasNewest = false;
}

} // namespace domain::udp
