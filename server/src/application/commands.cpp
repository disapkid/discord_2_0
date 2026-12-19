#include "application/hub.hpp"

using protocol::number;
using protocol::parse;
using protocol::text;
using std::string;

void Hub::setBanned(const Peer& actor, int id, bool banned) {
    const auto actorRole = role(actor.id), targetRole = role(id);
    if (!domain::canBan(actor.id, actorRole, id, targetRole))
        throw UserError("Нет прав на блокировку или разблокировку этого участника.");
    db.setBanned(id, banned);
    if (banned)
        for (auto* p : peers)
            if (p->id == id)
                disconnectPeer(*p);
    usersChanged();
}

void Hub::manageChannel(Peer& p, const string& type, int id, const Json& cmd) {
    const auto actor = role(p.id);
    if (!domain::canManageChannels(actor))
        throw UserError("Управлять каналами могут только администраторы.");
    if (type == "create") {
        channelsChanged(db.addChannel(text(cmd, "name")).at("id"), &p);
        return;
    }
    if (type == "createVoice") {
        db.addVoiceRoom(text(cmd, "name"));
        return channelsChanged();
    }
    if (!id || (id > 0 && (!db.canRead(p.id, id) || db.isDM(id))))
        throw UserError("Канал недоступен.");
    if (type == "renameChannel") {
        db.renameChannel(id, text(cmd, "name"));
        return channelsChanged();
    }

    const auto removed = db.deleteChannel(id);
    for (const auto& file : removed)
        files.remove(file.get<string>());
    bool ended = false;
    if (id < 0)
        for (auto* peer : peers)
            if (peer->call.room == id) {
                leaveVideoRoom(*peer);
                peer->call.room = 0;
                peer->call.muted = peer->call.deaf = peer->call.screenHD = peer->call.screenVP8 =
                    peer->call.screenH264 = false;
                ended = true;
            }
    channelsChanged();
    if (ended)
        usersChanged();
}

void Hub::dispatch(Peer& p, const Json& cmd) {
    const auto type = text(cmd, "type");
    int ch = number(cmd, "channel"), id = number(cmd, "id");
    if (type == "voice")
        return changeVoice(p, cmd);
    if (type == "rtcRefresh")
        return sendUsers(p);
    if (type == "rtcScreenFallback")
        return rtcScreenFallback(p, text(cmd, "name"));
    if (type == "rtcFallback") {
        if (p.call.room && !p.rtcId.empty() && text(cmd, "rtcId") == p.rtcId) {
            if (!p.rtc)
                return sendUsers(p);
            p.rtc = false;
            usersChanged();
        }
        return;
    }
    if (type == "watch") {
        if (!cmd.contains("id") || id < 0)
            throw UserError("Укажите участника для просмотра.");
        return watch(p, id);
    }
    if (type == "ban") {
        setBanned(p, id, cmd.at("banned").get<bool>());
    } else if (type == "role") {
        if (role(p.id) != "owner")
            throw UserError("Только владелец назначает роли.");
        if (db.isBanned(id))
            throw UserError("Сначала разблокируйте участника.");
        db.setRole(id, text(cmd, "role"));
        usersChanged();
    } else if (type == "create" || type == "createVoice" || type == "renameChannel" ||
               type == "deleteChannel") {
        manageChannel(p, type, id, cmd);
    } else if (type == "dm") {
        channelsChanged(db.openDM(p.id, id).at("id"), &p);
    } else if (type == "history" || type == "search" || type == "pins") {
        check(p.id, ch);
        int before = number(cmd, "before");
        auto query = text(cmd, "query");
        Json list = type == "history"  ? db.history(ch, before)
                    : type == "search" ? db.search(p.id, ch, query)
                                       : db.pins(ch);
        p.send({{"type", type}, {"channel", ch}, {"before", before}, {"query", query}, {"messages", list}});
    } else if (type == "typing") {
        check(p.id, ch);
        broadcast(ch, {{"type", "typing"}, {"channel", ch}, {"user", p.id}}, &p);
    } else if (type == "post") {
        check(p.id, ch);
        message(db.post(p.id, ch, text(cmd, "body"), text(cmd, "nonce"), number(cmd, "reply")));
    } else {
        ch = db.channelOf(id);
        check(p.id, ch);
        if (type == "edit")
            message(db.edit(p.id, id, text(cmd, "body")));
        else if (type == "delete") {
            auto result = db.erase(p.id, id);
            if (result["file"].is_object())
                files.remove(text(result["file"], "id"));
            broadcast(ch, {{"type", "deleted"}, {"channel", ch}, {"id", id}});
        } else if (type == "react") {
            auto reaction = text(cmd, "emoji");
            domain::validateReaction(reaction);
            message(db.react(p.id, id, reaction));
        } else if (type == "pin") {
            if (!db.isDM(ch) && role(p.id) == "member")
                throw UserError("Закреплять могут только администраторы.");
            message(db.pin(id));
        } else
            throw UserError("Неизвестная команда.");
    }
}

void Hub::command(Peer& p, const string& raw) {
    string nonce, type;
    auto error = [&](string what) {
        p.send({{"type", "error"}, {"error", what}, {"nonce", nonce}, {"op", type}});
    };
    try {
        auto cmd = parse(raw);
        type = text(cmd, "type");
        // Stale or redundant decoder feedback must not consume the chat quota.
        if (type == "screenRepair")
            return screenRepair(p, cmd);
        nonce = text(cmd, "nonce");
        if (!p.chat.allow(35))
            throw UserError("Слишком много запросов. Подождите секунду.");
        dispatch(p, cmd);
    } catch (const UserError& e) {
        error(e.what());
    } catch (const Json::exception&) {
        error("Некорректная команда.");
    }
}
