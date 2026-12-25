package main

import (
	"fmt"
	"os"

	"doscord/server/internal/application"
	"doscord/server/internal/infrastructure/files"
	"doscord/server/internal/infrastructure/identity"
	"doscord/server/internal/infrastructure/network"
	"doscord/server/internal/infrastructure/sqlite"
)

type systemIdentity struct{}

func (systemIdentity) Token() (string, error) { return identity.Token() }
func (systemIdentity) Digest(v string) string { return identity.Digest(v) }
func (systemIdentity) Equal(a, b string) bool { return identity.Equal(a, b) }
func (systemIdentity) PasswordHash(password, salt string) (string, error) {
	return identity.PasswordHash(password, salt)
}

func run() error {
	setUmask()
	settings, err := network.ReadSettings()
	if err != nil {
		return err
	}
	db, err := sqlite.Open(settings.Database)
	if err != nil {
		return err
	}
	defer db.Close()

	storage, err := files.NewFileStorage(settings.Database + ".files")
	if err != nil {
		return err
	}

	rtc, err := network.ReadLiveKit()
	if err != nil {
		return err
	}
	var rtcControl application.RtcControl
	if rtc != nil {
		defer rtc.Close()
		rtcControl = rtc
	}

	var id systemIdentity
	invite, err := network.Invitation(settings.Database, id)
	if err != nil {
		return err
	}

	hub := application.NewHub(db, storage, id, settings.Name, invite, settings.Closed, rtcControl)
	return network.Serve(settings, hub, storage, id)
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "Krug: %v\n", err)
		os.Exit(1)
	}
}
