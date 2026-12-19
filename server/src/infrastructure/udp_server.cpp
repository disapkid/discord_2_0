#include "infrastructure/udp_server.hpp"
#include "application/hub.hpp"
#include "domain/call.hpp"
#include "monocypher/monocypher.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace {
using namespace domain::udp;

std::int64_t monotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void setNonBlockingCloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    const int fdFlags = ::fcntl(fd, F_GETFD, 0);
    if (fdFlags >= 0)
        ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
}

void tuneSocketBuffers(int fd) {
    for (int bytes : {4 * 1024 * 1024, 2 * 1024 * 1024, 1024 * 1024, 256 * 1024}) {
        if (::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof bytes) == 0)
            break;
    }
    for (int bytes : {4 * 1024 * 1024, 2 * 1024 * 1024, 1024 * 1024, 256 * 1024}) {
        if (::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof bytes) == 0)
            break;
    }
}

struct BoundSocket {
    int fd = -1;
    std::uint16_t port = 0;
};

BoundSocket bindUdpSocket(const std::string& host, std::uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* list = nullptr;
    const auto portStr = std::to_string(port);
    if (::getaddrinfo(host.empty() ? nullptr : host.c_str(), portStr.c_str(), &hints, &list) != 0 || !list)
        throw std::runtime_error("Cannot resolve UDP bind address " + host);

    int fd = -1;
    for (auto* ai = list; ai; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        setNonBlockingCloexec(fd);
        if (ai->ai_family == AF_INET6 && host == "::") {
            int off = 0;
            ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        }
        tuneSocketBuffers(fd);
        if (::bind(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(list);
    if (fd < 0)
        throw std::runtime_error("Cannot bind UDP " + host + ":" + portStr);

    sockaddr_storage bound{};
    socklen_t len = sizeof bound;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
        ::close(fd);
        throw std::runtime_error("Cannot read bound UDP port");
    }
    std::uint16_t actual = 0;
    if (bound.ss_family == AF_INET)
        actual = ntohs(reinterpret_cast<const sockaddr_in*>(&bound)->sin_port);
    else if (bound.ss_family == AF_INET6)
        actual = ntohs(reinterpret_cast<const sockaddr_in6*>(&bound)->sin6_port);
    if (!actual) {
        ::close(fd);
        throw std::runtime_error("Invalid bound UDP port");
    }
    return {fd, actual};
}

std::string sealDatagram(Channel channel, Direction direction, std::uint64_t id, std::uint64_t counter,
                         const std::array<std::uint8_t, keySize>& key, std::string_view plaintext) {
    if (plaintext.empty() || plaintext.size() > maxPlaintext)
        return {};
    std::string out(overhead + plaintext.size(), '\0');
    auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
    writeEnvelopeHeader(bytes, {channel, direction, id, counter});
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, bytes);
    crypto_aead_lock(bytes + overhead, bytes + headerSize, key.data(), nonce, bytes, headerSize,
                     reinterpret_cast<const std::uint8_t*>(plaintext.data()), plaintext.size());
    return out;
}

bool openDatagram(const std::uint8_t* raw, std::size_t size, const std::array<std::uint8_t, keySize>& key,
                  std::string& plaintext) {
    if (size <= overhead || size > maxDatagram)
        return false;
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, raw);
    const std::size_t plainSize = size - overhead;
    plaintext.resize(plainSize);
    if (crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plaintext.data()), raw + headerSize, key.data(),
                           nonce, raw, headerSize, raw + overhead, plainSize) != 0) {
        plaintext.clear();
        return false;
    }
    return true;
}

bool sameEndpoint(int fd1, const sockaddr_storage& a, socklen_t alen, int fd2, const sockaddr_storage& b,
                  socklen_t blen) {
    if (fd1 < 0 || fd1 != fd2 || !alen || !blen || a.ss_family != b.ss_family)
        return false;
    if (a.ss_family == AF_INET) {
        const auto* x = reinterpret_cast<const sockaddr_in*>(&a);
        const auto* y = reinterpret_cast<const sockaddr_in*>(&b);
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (a.ss_family == AF_INET6) {
        const auto* x = reinterpret_cast<const sockaddr_in6*>(&a);
        const auto* y = reinterpret_cast<const sockaddr_in6*>(&b);
        return x->sin6_port == y->sin6_port && x->sin6_scope_id == y->sin6_scope_id &&
               std::memcmp(&x->sin6_addr, &y->sin6_addr, sizeof x->sin6_addr) == 0;
    }
    return false;
}

struct Endpoint {
    int fd = -1;
    sockaddr_storage addr{};
    socklen_t len = 0;
    bool confirmed = false;
    std::int64_t confirmedAtMs = -100000;
    std::uint64_t confirmedCounter = 0;
    static constexpr std::int64_t ttlMs = 11000;

    int candFd = -1;
    sockaddr_storage candAddr{};
    socklen_t candLen = 0;
    std::uint32_t candToken = 0;
    std::uint32_t prevToken = 0;
    std::uint64_t rngState = 0;

    void seed(std::uint64_t s) { rngState = s ? s : 0x9e3779b97f4a7c15ULL; }

    std::uint32_t nextToken() {
        for (;;) {
            rngState += 0x9e3779b97f4a7c15ULL;
            std::uint64_t z = rngState;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            const auto t = static_cast<std::uint32_t>((z ^ (z >> 31)) & 0xffffffffULL);
            if (t != 0 && t != candToken && t != prevToken)
                return t;
        }
    }

    bool alive(std::int64_t nowMs) const {
        return confirmed && fd >= 0 && len > 0 && nowMs - confirmedAtMs <= ttlMs;
    }

    // Record an incoming Ping without promoting the endpoint to active media delivery.
    // Returns true if a previously alive endpoint was explicitly reset by the client.
    bool onPing(int socketFd, const sockaddr_storage& peerAddr, socklen_t peerLen, std::uint32_t echoedToken,
                std::uint64_t counter, std::int64_t nowMs, std::uint32_t& outToken) {
        bool lost = false;
        if (echoedToken == 0 && confirmed && counter > confirmedCounter) {
            lost = alive(nowMs);
            confirmed = false;
        }
        if (!sameEndpoint(candFd, candAddr, candLen, socketFd, peerAddr, peerLen)) {
            candFd = socketFd;
            candAddr = peerAddr;
            candLen = peerLen;
            prevToken = 0;
        } else {
            prevToken = candToken;
        }
        candToken = nextToken();
        outToken = candToken;
        return lost;
    }

    bool onAck(int socketFd, const sockaddr_storage& peerAddr, socklen_t peerLen, std::uint32_t token,
               std::uint64_t counter, std::int64_t nowMs) {
        if (!token)
            return false;
        if (!sameEndpoint(candFd, candAddr, candLen, socketFd, peerAddr, peerLen))
            return false;
        if (token != candToken && token != prevToken)
            return false;
        fd = socketFd;
        addr = peerAddr;
        len = peerLen;
        confirmed = true;
        confirmedAtMs = nowMs;
        confirmedCounter = counter;
        return true;
    }
};

struct ControlItem {
    Channel channel = Channel::Audio;
    int fd = -1;
    sockaddr_storage addr{};
    socklen_t len = 0;
    std::string plaintext;
};

struct ActiveVideoTx {
    int fd = -1;
    sockaddr_storage addr{};
    socklen_t addrLen = 0;
    int sender = 0;
    int kind = 0;
    std::uint32_t callId = 0;
    std::uint32_t msgId = 0;
    std::uint8_t flags = 0;
    std::uint8_t streamKind = 0;
    std::uint16_t fragCount = 0;
    std::uint16_t nextIndex = 0;
    VideoQueue::Packet payload;
};

struct UdpSession {
    std::uint64_t id = 0;
    std::array<std::uint8_t, keySize> key{};
    Endpoint audioEp, videoEp;
    bool videoWasAlive = false;
    ReplayWindow audioReplay, videoReplay;
    Reassembler audioReassembler, videoReassembler;
    std::uint64_t audioTxCounter = 1, videoTxCounter = 1;
    std::uint32_t audioMsgId = 1, videoMsgId = 1;
    std::uint32_t downlinkCallId = 0;
    ChatQueue audioOut;
    VideoQueue videoOut;
    std::optional<ActiveVideoTx> activeVideo;
    std::chrono::steady_clock::time_point nextVideoTx{};
    RetransmitCache videoCache;
    std::deque<ControlItem> probeOut;
    std::deque<ControlItem> nackOut;
    domain::Rate nackBudget;

    UdpSession() = default;
    UdpSession(const UdpSession&) = delete;
    UdpSession& operator=(const UdpSession&) = delete;
    ~UdpSession() { crypto_wipe(key.data(), key.size()); }

    void pushProbe(Channel ch, int fd, const sockaddr_storage& addr, socklen_t len, std::string plaintext) {
        if (fd < 0 || !len || plaintext.empty())
            return;
        if (probeOut.size() >= 32)
            probeOut.pop_front();
        probeOut.push_back({ch, fd, addr, len, std::move(plaintext)});
    }

    void pushNack(Channel ch, int fd, const sockaddr_storage& addr, socklen_t len, std::string plaintext) {
        if (fd < 0 || !len || plaintext.empty())
            return;
        if (nackOut.size() >= 96)
            nackOut.pop_front();
        nackOut.push_back({ch, fd, addr, len, std::move(plaintext)});
    }
};

struct TxTask {
    enum class Kind { None, Control, Audio, Video } kind = Kind::None;
    Channel channel = Channel::Audio;
    int fd = -1;
    sockaddr_storage addr{};
    socklen_t addrLen = 0;
    std::uint64_t id = 0;
    std::uint64_t baseCounter = 0;
    std::uint32_t callId = 0;
    std::uint32_t msgId = 0;
    std::uint8_t flags = 0;
    std::uint8_t streamKind = 0;
    std::uint16_t fragCount = 0;
    std::uint16_t startIndex = 0;
    std::uint16_t batchCount = 0;
    std::array<std::uint8_t, keySize> key{};
    std::string single;
    VideoQueue::Packet video;

    TxTask() = default;
    TxTask(TxTask&&) noexcept = default;
    TxTask& operator=(TxTask&&) noexcept = default;
    TxTask(const TxTask&) = delete;
    TxTask& operator=(const TxTask&) = delete;
    ~TxTask() { crypto_wipe(key.data(), key.size()); }
};

void sendRaw(int fd, const sockaddr_storage& addr, socklen_t len, const std::string& datagram) {
    if (fd < 0 || !len || datagram.empty())
        return;
    (void)::sendto(fd, datagram.data(), datagram.size(), 0, reinterpret_cast<const sockaddr*>(&addr), len);
}

} // namespace

struct UdpServer::Impl {
    std::vector<BoundSocket> sockets;
    int wakePipe[2]{-1, -1};
    mutable std::mutex mutex;
    std::condition_variable txCv;
    std::unordered_map<std::uint64_t, std::unique_ptr<UdpSession>> sessions;
    std::vector<std::uint64_t> order;
    std::size_t txCursor = 0;
    Hub* hub = nullptr;
    bool running = false;
    bool stopped = false;
    std::thread rxThread, txThread;

    Impl(const std::string& bindHost, const PortConfig& config) {
        if (!config.enabled)
            return;
        std::vector<std::uint16_t> targets = config.ports;
        if (targets.empty()) {
            // Auto-bind two ephemeral ports on loopback for local runs and tests.
            if (bindHost == "127.0.0.1" || bindHost == "::1" || bindHost == "localhost")
                targets = {0, 0};
            else
                return;
        }
        try {
            for (const auto p : targets)
                sockets.push_back(bindUdpSocket(bindHost, p));
            if (::pipe(wakePipe) != 0)
                throw std::runtime_error("Cannot create UDP wakeup pipe");
            setNonBlockingCloexec(wakePipe[0]);
            setNonBlockingCloexec(wakePipe[1]);
        } catch (...) {
            closeSockets();
            throw;
        }
    }

    ~Impl() {
        stop();
        closeSockets();
    }

    void closeSockets() {
        for (const auto& s : sockets)
            if (s.fd >= 0)
                ::close(s.fd);
        sockets.clear();
        for (int& fd : wakePipe) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }
    }

    void wakeRx() {
        if (wakePipe[1] >= 0) {
            const char b = 1;
            if (::write(wakePipe[1], &b, 1) < 0) {
            }
        }
    }

    void start(Hub& owner) {
        std::lock_guard lock(mutex);
        if (running || sockets.empty())
            return;
        hub = &owner;
        stopped = false;
        running = true;
        rxThread = std::thread([this] { rxLoop(); });
        txThread = std::thread([this] { txLoop(); });
    }

    void stop() {
        {
            std::lock_guard lock(mutex);
            if (!running)
                return;
            stopped = true;
            running = false;
        }
        wakeRx();
        txCv.notify_all();
        if (rxThread.joinable())
            rxThread.join();
        if (txThread.joinable())
            txThread.join();
        std::lock_guard lock(mutex);
        sessions.clear();
        order.clear();
        hub = nullptr;
    }

    void handleIncoming(int fd, const std::uint8_t* raw, std::size_t size, const sockaddr_storage& peerAddr,
                        socklen_t peerLen, std::int64_t nowMs) {
        const auto header = parseEnvelopeHeader(raw, size);
        if (!header || header->direction != Direction::ClientToServer)
            return;

        std::string delivered;
        std::uint32_t deliveredCallId = 0;
        bool deliverVideo = false;
        bool shouldDeliver = false;
        bool videoLost = false;
        bool notifyTx = false;
        Hub* targetHub = nullptr;

        {
            std::lock_guard lock(mutex);
            auto it = sessions.find(header->id);
            if (it == sessions.end())
                return;
            auto& s = *it->second;
            auto& replay = header->channel == Channel::Audio ? s.audioReplay : s.videoReplay;
            if (!replay.check(header->counter))
                return;
            std::string plaintext;
            if (!openDatagram(raw, size, s.key, plaintext))
                return;
            replay.accept(header->counter);
            auto& ep = header->channel == Channel::Audio ? s.audioEp : s.videoEp;

            const auto type = static_cast<PacketType>(plaintext[0]);
            if (type == PacketType::Ping) {
                if (const auto probe = parseProbe(plaintext, PacketType::Ping)) {
                    std::uint32_t serverToken = 0;
                    if (ep.onPing(fd, peerAddr, peerLen, probe->serverToken, header->counter, nowMs,
                                  serverToken) &&
                        header->channel == Channel::Video) {
                        s.videoWasAlive = false;
                        s.videoReassembler.clear();
                        s.activeVideo.reset();
                        s.nextVideoTx = {};
                        s.videoOut.discard(0, 0);
                        s.videoCache.clear();
                        videoLost = true;
                        targetHub = hub;
                    }
                    s.pushProbe(header->channel, fd, peerAddr, peerLen,
                                buildPong(probe->clientToken, serverToken, videoProbePlainSize));
                    notifyTx = true;
                }
            } else if (type == PacketType::Ack) {
                if (const auto token = parseAck(plaintext)) {
                    if (ep.onAck(fd, peerAddr, peerLen, *token, header->counter, nowMs)) {
                        if (header->channel == Channel::Video)
                            s.videoWasAlive = true;
                        s.pushProbe(header->channel, fd, peerAddr, peerLen, buildAck(*token));
                        notifyTx = true;
                    }
                }
            } else if (type == PacketType::Audio && header->channel == Channel::Audio) {
                if (const auto pkt = parseAudioPacket(plaintext)) {
                    delivered.assign(pkt->data.data(), pkt->data.size());
                    deliveredCallId = pkt->callId;
                    deliverVideo = false;
                    shouldDeliver = true;
                    targetHub = hub;
                }
            } else if (type == PacketType::Fragment) {
                if (const auto frag = parseFragment(plaintext)) {
                    const bool isVideo = header->channel == Channel::Video;
                    auto& reassembler = isVideo ? s.videoReassembler : s.audioReassembler;
                    if (auto assembled = reassembler.push(*frag, nowMs)) {
                        delivered = std::move(assembled->payload);
                        deliveredCallId = assembled->callId;
                        deliverVideo = isVideo;
                        shouldDeliver = true;
                        targetHub = hub;
                    }
                }
            } else if (type == PacketType::Nack && header->channel == Channel::Video) {
                if (s.videoEp.alive(nowMs)) {
                    if (const auto nack = parseNack(plaintext)) {
                        for (const auto idx : nack->missing) {
                            if (!s.nackBudget.allow(180))
                                break;
                            if (auto chunk = s.videoCache.fragment(nack->msgId, idx, nowMs)) {
                                s.pushNack(Channel::Video, s.videoEp.fd, s.videoEp.addr, s.videoEp.len,
                                           std::move(*chunk));
                                notifyTx = true;
                            }
                        }
                    }
                }
            }
        }

        if (notifyTx)
            txCv.notify_one();
        if (videoLost && targetHub)
            targetHub->udpVideoLost(header->id);
        if (shouldDeliver && targetHub)
            targetHub->receiveUdp(header->id, deliveredCallId, std::move(delivered), deliverVideo);
    }

    void collectUplinkNacks(std::int64_t nowMs) {
        bool notify = false;
        std::vector<std::uint64_t> lostVideo;
        Hub* targetHub = nullptr;
        {
            std::lock_guard lock(mutex);
            for (auto& [id, ptr] : sessions) {
                auto& s = *ptr;
                s.audioReassembler.collectNacks(nowMs);
                s.videoCache.prune(nowMs);
                if (!s.videoEp.alive(nowMs)) {
                    s.videoReassembler.clear();
                    s.activeVideo.reset();
                    s.nextVideoTx = {};
                    if (s.videoWasAlive) {
                        s.videoWasAlive = false;
                        s.videoOut.discard(0, 0);
                        s.videoCache.clear();
                        lostVideo.push_back(id);
                        targetHub = hub;
                    }
                    continue;
                }
                for (const auto& nack : s.videoReassembler.collectNacks(nowMs)) {
                    s.pushNack(Channel::Video, s.videoEp.fd, s.videoEp.addr, s.videoEp.len, buildNack(nack));
                    notify = true;
                }
            }
        }
        if (notify)
            txCv.notify_one();
        if (targetHub) {
            for (const auto id : lostVideo)
                targetHub->udpVideoLost(id);
        }
    }

    void rxLoop() {
        std::vector<pollfd> fds;
        fds.reserve(sockets.size() + 1);
        fds.push_back({wakePipe[0], POLLIN, 0});
        for (const auto& s : sockets)
            fds.push_back({s.fd, POLLIN, 0});

        std::uint8_t buffer[maxDatagram + 64]{};
        auto lastTick = monotonicMs();

        for (;;) {
            const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 10);
            if (ready < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (fds[0].revents & POLLIN) {
                char drain[32];
                while (::read(wakePipe[0], drain, sizeof drain) > 0) {}
                std::lock_guard lock(mutex);
                if (stopped)
                    return;
            }
            const auto nowMs = monotonicMs();
            for (std::size_t i = 1; i < fds.size(); ++i) {
                if (!(fds[i].revents & POLLIN))
                    continue;
                for (int burst = 0; burst < 64; ++burst) {
                    sockaddr_storage peerAddr{};
                    socklen_t peerLen = sizeof peerAddr;
                    const ssize_t n = ::recvfrom(fds[i].fd, buffer, sizeof buffer, 0,
                                                 reinterpret_cast<sockaddr*>(&peerAddr), &peerLen);
                    if (n <= 0)
                        break;
                    handleIncoming(fds[i].fd, buffer, static_cast<std::size_t>(n), peerAddr, peerLen, nowMs);
                }
            }
            if (nowMs - lastTick >= 10) {
                lastTick = nowMs;
                collectUplinkNacks(nowMs);
            }
            std::lock_guard lock(mutex);
            if (stopped)
                return;
        }
    }

    bool anyReadyWorkLocked(std::chrono::steady_clock::time_point now) const {
        for (const auto& [id, ptr] : sessions) {
            (void)id;
            const auto& s = *ptr;
            if (!s.probeOut.empty() || !s.nackOut.empty() || !s.audioOut.empty())
                return true;
            if ((s.activeVideo.has_value() || !s.videoOut.empty()) && now >= s.nextVideoTx)
                return true;
        }
        return false;
    }

    std::optional<std::chrono::steady_clock::time_point> nextVideoWakeLocked() const {
        std::optional<std::chrono::steady_clock::time_point> earliest;
        for (const auto& [id, ptr] : sessions) {
            (void)id;
            const auto& s = *ptr;
            if (!s.activeVideo.has_value() && s.videoOut.empty())
                continue;
            if (!earliest || s.nextVideoTx < *earliest)
                earliest = s.nextVideoTx;
        }
        return earliest;
    }

    TxTask takeNextLocked(std::chrono::steady_clock::time_point now, std::int64_t nowMs) {
        if (order.empty())
            return {};
        const std::size_t count = order.size();
        auto takeControl = [&](auto&& pickQueue) -> TxTask {
            for (std::size_t step = 0; step < count; ++step) {
                const std::size_t idx = (txCursor + step) % count;
                auto it = sessions.find(order[idx]);
                if (it == sessions.end())
                    continue;
                auto& s = *it->second;
                auto& q = pickQueue(s);
                while (!q.empty()) {
                    auto item = std::move(q.front());
                    q.pop_front();
                    if (item.fd < 0 || !item.len)
                        continue;
                    txCursor = (idx + 1) % count;
                    TxTask task;
                    task.kind = TxTask::Kind::Control;
                    task.id = s.id;
                    task.key = s.key;
                    task.channel = item.channel;
                    task.fd = item.fd;
                    task.addr = item.addr;
                    task.addrLen = item.len;
                    task.baseCounter =
                        item.channel == Channel::Audio ? s.audioTxCounter++ : s.videoTxCounter++;
                    task.single = std::move(item.plaintext);
                    return task;
                }
            }
            return {};
        };

        // Strict global priority across all peers: probes -> NACK/retransmits -> audio -> video batches.
        if (auto task = takeControl([](UdpSession& s) -> auto& { return s.probeOut; });
            task.kind != TxTask::Kind::None)
            return task;
        if (auto task = takeControl([](UdpSession& s) -> auto& { return s.nackOut; });
            task.kind != TxTask::Kind::None)
            return task;

        for (std::size_t step = 0; step < count; ++step) {
            const std::size_t idx = (txCursor + step) % count;
            auto it = sessions.find(order[idx]);
            if (it == sessions.end() || it->second->audioOut.empty())
                continue;
            auto& s = *it->second;
            auto item = s.audioOut.pop();
            if (!s.downlinkCallId || !s.audioEp.alive(nowMs)) {
                while (!s.audioOut.empty())
                    s.audioOut.pop();
                continue;
            }
            TxTask task;
            task.id = s.id;
            task.key = s.key;
            task.kind = TxTask::Kind::Audio;
            task.channel = Channel::Audio;
            task.fd = s.audioEp.fd;
            task.addr = s.audioEp.addr;
            task.addrLen = s.audioEp.len;
            task.callId = s.downlinkCallId;
            if (item.kind == ChatQueue::Kind::Voice) {
                task.fragCount = 0;
                task.baseCounter = s.audioTxCounter++;
                task.single = buildAudioPacket(task.callId, item.data);
            } else {
                const auto frags = fragmentCountFor(item.data.size());
                if (!frags)
                    continue;
                task.fragCount = frags;
                task.msgId = s.audioMsgId++;
                task.flags = flagScreenAudio;
                task.streamKind = streamScreenAudio;
                task.baseCounter = s.audioTxCounter;
                s.audioTxCounter += frags;
                task.single = std::move(item.data);
            }
            txCursor = (idx + 1) % count;
            return task;
        }

        for (std::size_t step = 0; step < count; ++step) {
            const std::size_t idx = (txCursor + step) % count;
            auto it = sessions.find(order[idx]);
            if (it == sessions.end())
                continue;
            auto& s = *it->second;
            if (!s.activeVideo.has_value() && s.videoOut.empty())
                continue;
            if (now < s.nextVideoTx)
                continue;
            if (!s.downlinkCallId || !s.videoEp.alive(nowMs)) {
                s.activeVideo.reset();
                s.nextVideoTx = {};
                s.videoOut.discard(0, 0);
                continue;
            }
            if (!s.activeVideo.has_value()) {
                auto pkt = s.videoOut.pop();
                if (!pkt || pkt->size() <= 4)
                    continue;
                const auto frags = fragmentCountFor(pkt->size());
                if (!frags)
                    continue;
                int senderId = 0;
                for (int b = 0; b < 4; ++b)
                    senderId |= static_cast<int>(static_cast<std::uint8_t>((*pkt)[static_cast<std::size_t>(b)]))
                                << (8 * b);
                const int kind = static_cast<std::uint8_t>((*pkt)[4]);
                const std::uint8_t streamKind = kind == 1 ? streamCamera : streamScreen;
                const bool predicted =
                    streamKind == streamScreen && pkt->size() > 14 &&
                    (pkt->compare(5, 4, "KH26") == 0 || pkt->compare(5, 4, "KVP8") == 0);
                const bool isKey = predicted && (*pkt)[9] == 1;
                const std::uint8_t flags =
                    (predicted ? flagNackable : std::uint8_t(0)) | (isKey ? flagKey : std::uint8_t(0));
                ActiveVideoTx av;
                av.fd = s.videoEp.fd;
                av.addr = s.videoEp.addr;
                av.addrLen = s.videoEp.len;
                av.sender = senderId;
                av.kind = kind;
                av.callId = s.downlinkCallId;
                av.msgId = s.videoMsgId++;
                av.flags = flags;
                av.streamKind = streamKind;
                av.fragCount = frags;
                av.nextIndex = 0;
                if (flags & flagNackable)
                    s.videoCache.store(av.callId, av.msgId, flags, streamKind, pkt, nowMs);
                av.payload = std::move(pkt);
                s.activeVideo = std::move(av);
            }
            auto& av = *s.activeVideo;
            const std::uint16_t start = av.nextIndex;
            const std::uint16_t batch = static_cast<std::uint16_t>(
                std::min<std::uint16_t>(16, static_cast<std::uint16_t>(av.fragCount - av.nextIndex)));
            av.nextIndex = static_cast<std::uint16_t>(av.nextIndex + batch);

            TxTask task;
            task.kind = TxTask::Kind::Video;
            task.id = s.id;
            task.key = s.key;
            task.channel = Channel::Video;
            task.fd = av.fd;
            task.addr = av.addr;
            task.addrLen = av.addrLen;
            task.callId = av.callId;
            task.msgId = av.msgId;
            task.flags = av.flags;
            task.streamKind = av.streamKind;
            task.fragCount = av.fragCount;
            task.startIndex = start;
            task.batchCount = batch;
            task.baseCounter = s.videoTxCounter;
            s.videoTxCounter += batch;
            task.video = av.payload;
            if (av.nextIndex >= av.fragCount) {
                s.activeVideo.reset();
                s.nextVideoTx = {};
            } else {
                s.nextVideoTx = now + std::chrono::microseconds(500);
            }
            txCursor = (idx + 1) % count;
            return task;
        }
        return {};
    }

    void txLoop() {
        for (;;) {
            TxTask task;
            {
                std::unique_lock lock(mutex);
                for (;;) {
                    const auto now = std::chrono::steady_clock::now();
                    if (stopped)
                        return;
                    if (anyReadyWorkLocked(now)) {
                        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                               now.time_since_epoch())
                                               .count();
                        task = takeNextLocked(now, nowMs);
                        break;
                    }
                    if (const auto wake = nextVideoWakeLocked()) {
                        txCv.wait_until(lock, *wake);
                    } else {
                        txCv.wait(lock, [&] {
                            return stopped || anyReadyWorkLocked(std::chrono::steady_clock::now()) ||
                                   nextVideoWakeLocked().has_value();
                        });
                    }
                }
            }
            if (task.kind == TxTask::Kind::None)
                continue;
            if (task.kind == TxTask::Kind::Control || (task.kind == TxTask::Kind::Audio && !task.fragCount)) {
                auto datagram = sealDatagram(task.channel, Direction::ServerToClient, task.id,
                                             task.baseCounter, task.key, task.single);
                sendRaw(task.fd, task.addr, task.addrLen, datagram);
            } else if (task.kind == TxTask::Kind::Audio) {
                for (std::uint16_t i = 0; i < task.fragCount; ++i) {
                    const auto plain = buildFragment(task.callId, task.msgId, task.flags, task.streamKind, i,
                                                     task.fragCount, task.single);
                    auto datagram = sealDatagram(Channel::Audio, Direction::ServerToClient, task.id,
                                                 task.baseCounter + i, task.key, plain);
                    sendRaw(task.fd, task.addr, task.addrLen, datagram);
                }
            } else if (task.kind == TxTask::Kind::Video && task.video) {
                for (std::uint16_t k = 0; k < task.batchCount; ++k) {
                    const auto fragIdx = static_cast<std::uint16_t>(task.startIndex + k);
                    const auto plain = buildFragment(task.callId, task.msgId, task.flags, task.streamKind,
                                                     fragIdx, task.fragCount, *task.video);
                    auto datagram = sealDatagram(Channel::Video, Direction::ServerToClient, task.id,
                                                 task.baseCounter + k, task.key, plain);
                    sendRaw(task.fd, task.addr, task.addrLen, datagram);
                }
            }
        }
    }
};

UdpServer::UdpServer(const std::string& bindHost, const PortConfig& config)
    : d(std::make_unique<Impl>(bindHost, config)) {}

UdpServer::~UdpServer() = default;

void UdpServer::start(Hub& hub) {
    d->start(hub);
}

void UdpServer::stop() {
    d->stop();
}

std::vector<std::uint16_t> UdpServer::ports() const {
    std::vector<std::uint16_t> result;
    result.reserve(d->sockets.size());
    for (const auto& s : d->sockets)
        result.push_back(s.port);
    return result;
}

void UdpServer::registerPeer(std::uint64_t udpId, const std::string& udpKeyHex) {
    if (!udpId || d->sockets.empty())
        return;
    auto session = std::make_unique<UdpSession>();
    session->id = udpId;
    if (!decodeHex(udpKeyHex, session->key.data(), session->key.size()))
        return;
    std::uint64_t keyMix = 0;
    std::memcpy(&keyMix, session->key.data() + 24, sizeof keyMix);
    const auto nowSeed = static_cast<std::uint64_t>(monotonicMs());
    session->audioEp.seed(udpId ^ keyMix ^ nowSeed);
    session->videoEp.seed((udpId * 0x9e3779b97f4a7c15ULL) ^ keyMix ^ (nowSeed << 17));
    std::lock_guard lock(d->mutex);
    const bool existed = d->sessions.count(udpId) != 0;
    d->sessions[udpId] = std::move(session);
    if (!existed)
        d->order.push_back(udpId);
}

void UdpServer::unregisterPeer(std::uint64_t udpId) {
    std::lock_guard lock(d->mutex);
    if (d->sessions.erase(udpId)) {
        d->order.erase(std::remove(d->order.begin(), d->order.end(), udpId), d->order.end());
        if (d->txCursor >= d->order.size())
            d->txCursor = 0;
    }
}

void UdpServer::resetCall(std::uint64_t udpId) {
    std::lock_guard lock(d->mutex);
    auto it = d->sessions.find(udpId);
    if (it == d->sessions.end())
        return;
    auto& s = *it->second;
    s.downlinkCallId = 0;
    s.audioReassembler.clear();
    s.videoReassembler.clear();
    while (!s.audioOut.empty())
        s.audioOut.pop();
    s.activeVideo.reset();
    s.nextVideoTx = {};
    s.videoOut.discard(0, 0);
    s.videoCache.clear();
}

bool UdpServer::sendAudio(std::uint64_t udpId, std::uint32_t callId, const std::string& data,
                          bool screenAudio) {
    if (!callId)
        return false;
    const auto nowMs = monotonicMs();
    std::lock_guard lock(d->mutex);
    auto it = d->sessions.find(udpId);
    if (it == d->sessions.end() || !it->second->audioEp.alive(nowMs))
        return false;
    it->second->downlinkCallId = callId;
    it->second->audioOut.push(data, screenAudio ? ChatQueue::Kind::ScreenAudio : ChatQueue::Kind::Voice);
    d->txCv.notify_one();
    return true;
}

bool UdpServer::sendVideo(std::uint64_t udpId, std::uint32_t callId, int sender, int kind,
                          const VideoQueue::Packet& packet, VideoQueue::Frame frame) {
    if (!callId)
        return false;
    const auto nowMs = monotonicMs();
    std::lock_guard lock(d->mutex);
    auto it = d->sessions.find(udpId);
    if (it == d->sessions.end() || !it->second->videoEp.alive(nowMs))
        return false;
    it->second->downlinkCallId = callId;
    it->second->videoOut.push(sender, kind, packet, frame);
    d->txCv.notify_one();
    return true;
}

void UdpServer::discardVideo(std::uint64_t udpId, int sender, int kind) {
    std::lock_guard lock(d->mutex);
    if (auto it = d->sessions.find(udpId); it != d->sessions.end()) {
        auto& s = *it->second;
        s.videoOut.discard(sender, kind);
        if (s.activeVideo.has_value() && (!sender || s.activeVideo->sender == sender) &&
            (!kind || s.activeVideo->kind == kind)) {
            s.activeVideo.reset();
            s.nextVideoTx = {};
        }
        if (!kind || kind == 2) {
            s.videoCache.clear();
            s.nackOut.erase(std::remove_if(s.nackOut.begin(), s.nackOut.end(),
                                           [](const ControlItem& item) {
                                               return item.channel == Channel::Video && !item.plaintext.empty() &&
                                                      static_cast<PacketType>(item.plaintext[0]) ==
                                                          PacketType::Fragment;
                                           }),
                            s.nackOut.end());
        }
    }
}

void UdpServer::discardScreenAudio(std::uint64_t udpId) {
    std::lock_guard lock(d->mutex);
    if (auto it = d->sessions.find(udpId); it != d->sessions.end())
        it->second->audioOut.discardScreenAudio();
}

bool UdpServer::videoActive(std::uint64_t udpId) const {
    const auto nowMs = monotonicMs();
    std::lock_guard lock(d->mutex);
    auto it = d->sessions.find(udpId);
    return it != d->sessions.end() && it->second->videoEp.alive(nowMs);
}
