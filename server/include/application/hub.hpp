#pragma once

#include "application/peer.hpp"
#include "application/store.hpp"
#include "domain/rules.hpp"
#include <map>
#include <mutex>
#include <set>

struct Session {
    int user;
    std::string token;
    static constexpr int lifetime = 30 * 24 * 3600;
};

struct RequestError : UserError {
    enum Reason { Unauthorized, Forbidden, RateLimited };
    Reason reason;
    RequestError(Reason reason, const char* message);
};

// Public operations serialize changes across persistent data and connected
// clients. Private operations assume that the caller already holds the lock.
class Hub {
  public:
    Hub(Store& store, Attachments& files, std::string name, std::string invite, bool closed,
        RtcControl* rtcControl = nullptr);
    Session authenticate(const Json& request, bool create);
    int currentUser(const std::string& sid);
    std::string invitation(const std::string& sid);
    void logout(const std::string& sid);
    int upload(const std::string& sid, int channel, int reply, const std::string& body,
               const std::string& nonce, const std::string& filename, const std::string& content);
    bool canDownload(const std::string& sid, const std::string& id);

    enum class Input { Text, Audio, Idle };
    bool join(Peer& peer);
    bool receive(Peer& peer, Input kind, std::string& data);
    void leave(Peer& peer);
    bool attach(const VideoConnection& video);
    bool receive(const VideoConnection& video, std::string data);
    void detach(const VideoConnection& video);

  private:
    std::mutex mutex;
    Store& db;
    Attachments& files;
    const std::string name, invite;
    const bool closed;
    std::set<Peer*> peers;
    domain::Rate auth, uploads;
    RtcControl* rtcControl;
    struct RtcRoom {
        std::string name;
        std::map<std::string, RtcControl::Sources> grants;
        bool h264 = false;
    };
    // Indexed by (call, screen host). Host zero denotes microphones and cameras.
    std::map<std::pair<int, int>, RtcRoom> rtcRooms;

    static std::int64_t now();
    bool registrationClosed();
    std::string role(int user);
    void check(int user, int channel);
    Json presence(const Peer& viewer);
    void updateRtcRooms(const Peer* selfUpdate);
    void rtcScreenFallback(Peer& peer, const std::string& name);
    void sendUsers(Peer& viewer);
    void usersChanged(const Peer* selfUpdate = nullptr);
    void channelsChanged(int channel = 0, Peer* initiator = nullptr);
    void broadcast(int channel, const Json& event, Peer* skip = nullptr);
    void message(const Json& item);
    void command(Peer& peer, const std::string& raw);
    void dispatch(Peer& peer, const Json& cmd);
    void setBanned(const Peer& actor, int id, bool banned);
    void manageChannel(Peer& actor, const std::string& type, int id, const Json& cmd);

    Peer* lookup(const VideoConnection& video);
    void disconnectPeer(Peer& peer);
    void disconnectVideo(Peer& peer);
    void leaveVideoRoom(Peer& peer);
    void clearAudience(Peer& sender);
    void stopScreenAudio(Peer& sender);
    void discardSentVideo(const Peer& sender, int kind = 0);
    void watch(Peer& viewer, int id);
    void screenRepair(const Peer& viewer, const Json& cmd);
    void changeVoice(Peer& peer, const Json& cmd);
    void relay(Peer& sender, std::string frame, bool video);
};
