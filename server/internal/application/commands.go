package application

import (
	"errors"

	"doscord/server/internal/domain"
)

func (h *Hub) setBanned(actor *Peer, id int, banned bool) error {
	actorRole, err := h.role(actor.ID)
	if err != nil {
		return err
	}
	targetRole, err := h.role(id)
	if err != nil {
		return err
	}
	if !domain.CanBan(actor.ID, actorRole, id, targetRole) {
		return domain.NewUserError("Нет прав на блокировку или разблокировку этого участника.")
	}
	if err := h.db.SetBanned(id, banned); err != nil {
		return err
	}
	if banned {
		for p := range h.peers {
			if p.ID == id {
				h.disconnectPeer(p)
			}
		}
	}
	h.usersChanged(nil)
	return nil
}

func (h *Hub) manageChannel(p *Peer, op string, id int, cmd CommandObject) error {
	actorRole, err := h.role(p.ID)
	if err != nil {
		return err
	}
	if !domain.CanManageChannels(actorRole) {
		return domain.NewUserError("Управлять каналами могут только администраторы.")
	}
	if op == "create" {
		name, err := cmd.Text("name")
		if err != nil {
			return err
		}
		ch, err := h.db.AddChannel(name)
		if err != nil {
			return err
		}
		h.channelsChanged(ch.ID, p)
		return nil
	}
	if op == "createVoice" {
		name, err := cmd.Text("name")
		if err != nil {
			return err
		}
		if _, err := h.db.AddVoiceRoom(name); err != nil {
			return err
		}
		h.channelsChanged(0, nil)
		return nil
	}
	if id == 0 {
		return domain.NewUserError("Канал недоступен.")
	}
	if id > 0 {
		canRead, err := h.db.CanRead(p.ID, id)
		if err != nil {
			return err
		}
		if !canRead {
			return domain.NewUserError("Канал недоступен.")
		}
		isDM, err := h.db.IsDM(id)
		if err != nil {
			return err
		}
		if isDM {
			return domain.NewUserError("Канал недоступен.")
		}
	}
	if op == "renameChannel" {
		name, err := cmd.Text("name")
		if err != nil {
			return err
		}
		if err := h.db.RenameChannel(id, name); err != nil {
			return err
		}
		h.channelsChanged(0, nil)
		return nil
	}

	removed, err := h.db.DeleteChannel(id)
	if err != nil {
		return err
	}
	for _, fileID := range removed {
		h.files.Remove(fileID)
	}
	ended := false
	if id < 0 {
		for peer := range h.peers {
			if peer.Call.Room == id {
				h.leaveVideoRoom(peer)
				peer.Call.Room = 0
				peer.Call.Muted = false
				peer.Call.Deaf = false
				peer.Call.ScreenHD = false
				peer.Call.ScreenVP8 = false
				peer.Call.ScreenH264 = false
				ended = true
			}
		}
	}
	h.channelsChanged(0, nil)
	if ended {
		h.usersChanged(nil)
	}
	return nil
}

func (h *Hub) dispatch(p *Peer, cmd CommandObject, op string) error {
	ch, err := cmd.Number("channel", 0)
	if err != nil {
		return err
	}
	id, err := cmd.Number("id", 0)
	if err != nil {
		return err
	}

	switch op {
	case "voice":
		return h.changeVoice(p, cmd)
	case "rtcRefresh":
		h.sendUsers(p)
		return nil
	case "rtcFallback":
		rtcID, err := cmd.Text("rtcId")
		if err != nil {
			return err
		}
		if p.Call.Room != 0 && p.RTCID != "" && rtcID == p.RTCID {
			if !p.RTC {
				h.sendUsers(p)
				return nil
			}
			p.RTC = false
			h.usersChanged(nil)
		}
		return nil
	case "watch":
		if _, ok := cmd["id"]; !ok || id < 0 {
			return domain.NewUserError("Укажите участника для просмотра.")
		}
		return h.watch(p, id)
	case "ban":
		banned, err := cmd.RequireBool("banned")
		if err != nil {
			return err
		}
		return h.setBanned(p, id, banned)
	case "role":
		r, err := h.role(p.ID)
		if err != nil {
			return err
		}
		if r != "owner" {
			return domain.NewUserError("Только владелец назначает роли.")
		}
		banned, err := h.db.IsBanned(id)
		if err != nil {
			return err
		}
		if banned {
			return domain.NewUserError("Сначала разблокируйте участника.")
		}
		newRole, err := cmd.Text("role")
		if err != nil {
			return err
		}
		if err := h.db.SetRole(id, newRole); err != nil {
			return err
		}
		h.usersChanged(nil)
		return nil
	case "create", "createVoice", "renameChannel", "deleteChannel":
		return h.manageChannel(p, op, id, cmd)
	case "dm":
		dm, err := h.db.OpenDM(p.ID, id)
		if err != nil {
			return err
		}
		h.channelsChanged(dm.ID, p)
		return nil
	case "history", "search", "pins":
		if err := h.check(p.ID, ch); err != nil {
			return err
		}
		before, err := cmd.Number("before", 0)
		if err != nil {
			return err
		}
		query, err := cmd.Text("query")
		if err != nil {
			return err
		}
		var list []Message
		switch op {
		case "history":
			list, err = h.db.History(ch, before)
		case "search":
			list, err = h.db.Search(p.ID, ch, query)
		case "pins":
			list, err = h.db.Pins(ch)
		}
		if err != nil {
			return err
		}
		p.Send(struct {
			Type     string    `json:"type"`
			Channel  int       `json:"channel"`
			Before   int       `json:"before"`
			Query    string    `json:"query"`
			Messages []Message `json:"messages"`
		}{
			Type:     op,
			Channel:  ch,
			Before:   before,
			Query:    query,
			Messages: list,
		})
		return nil
	case "typing":
		if err := h.check(p.ID, ch); err != nil {
			return err
		}
		h.broadcast(ch, struct {
			Type    string `json:"type"`
			Channel int    `json:"channel"`
			User    int    `json:"user"`
		}{
			Type:    "typing",
			Channel: ch,
			User:    p.ID,
		}, p)
		return nil
	case "post":
		if err := h.check(p.ID, ch); err != nil {
			return err
		}
		body, err := cmd.Text("body")
		if err != nil {
			return err
		}
		nonce, err := cmd.Text("nonce")
		if err != nil {
			return err
		}
		reply, err := cmd.Number("reply", 0)
		if err != nil {
			return err
		}
		item, err := h.db.Post(p.ID, ch, body, nonce, reply, nil)
		if err != nil {
			return err
		}
		h.message(item)
		return nil
	default:
		msgCh, err := h.db.ChannelOf(id)
		if err != nil {
			return err
		}
		if err := h.check(p.ID, msgCh); err != nil {
			return err
		}
		switch op {
		case "edit":
			body, err := cmd.Text("body")
			if err != nil {
				return err
			}
			item, err := h.db.Edit(p.ID, id, body)
			if err != nil {
				return err
			}
			h.message(item)
			return nil
		case "delete":
			res, err := h.db.Erase(p.ID, id)
			if err != nil {
				return err
			}
			if res.File != nil && res.File.ID != "" {
				h.files.Remove(res.File.ID)
			}
			h.broadcast(msgCh, struct {
				Type    string `json:"type"`
				Channel int    `json:"channel"`
				ID      int    `json:"id"`
			}{
				Type:    "deleted",
				Channel: msgCh,
				ID:      id,
			}, nil)
			return nil
		case "react":
			emoji, err := cmd.Text("emoji")
			if err != nil {
				return err
			}
			if err := domain.ValidateReaction(emoji); err != nil {
				return err
			}
			item, err := h.db.React(p.ID, id, emoji)
			if err != nil {
				return err
			}
			h.message(item)
			return nil
		case "pin":
			isDM, err := h.db.IsDM(msgCh)
			if err != nil {
				return err
			}
			if !isDM {
				r, err := h.role(p.ID)
				if err != nil {
					return err
				}
				if r == "member" {
					return domain.NewUserError("Закреплять могут только администраторы.")
				}
			}
			item, err := h.db.Pin(id)
			if err != nil {
				return err
			}
			h.message(item)
			return nil
		default:
			return domain.NewUserError("Неизвестная команда.")
		}
	}
}

func (h *Hub) command(p *Peer, raw []byte) {
	var nonce, op string
	sendErr := func(what string) {
		p.Send(struct {
			Type  string `json:"type"`
			Error string `json:"error"`
			Nonce string `json:"nonce"`
			Op    string `json:"op"`
		}{
			Type:  "error",
			Error: what,
			Nonce: nonce,
			Op:    op,
		})
	}

	cmd, err := ParseJSON(raw)
	if err != nil {
		if domain.IsUserError(err) {
			sendErr(err.Error())
		} else {
			sendErr("Некорректная команда.")
		}
		return
	}
	op, err = cmd.Text("type")
	if err != nil {
		sendErr("Некорректная команда.")
		return
	}
	// Stale or redundant decoder feedback must not consume the chat quota.
	if op == "screenRepair" {
		h.screenRepair(p, cmd)
		return
	}
	nonce, err = cmd.Text("nonce")
	if err != nil {
		sendErr("Некорректная команда.")
		return
	}
	if !p.Chat.AllowNow(35) {
		sendErr("Слишком много запросов. Подождите секунду.")
		return
	}
	if err := h.dispatch(p, cmd, op); err != nil {
		var ue *domain.UserError
		if errors.As(err, &ue) {
			sendErr(ue.Error())
		} else if errors.Is(err, ErrBadJSON) {
			sendErr("Некорректная команда.")
		} else {
			sendErr("Некорректная команда.")
		}
	}
}
