package livekit_test

import (
	"testing"

	"doscord/server/internal/infrastructure/identity"
	"doscord/server/internal/infrastructure/livekit"
)

func TestLiveKitConfigurationRequireCompleteCredentialsAndSecureRemoteTransport(t *testing.T) {
	secret := identity.MustToken()
	api := "http://livekit:7880"

	ctrl, err := livekit.MakeLiveKit("", "", "", "")
	if err != nil || ctrl != nil {
		t.Fatalf("empty config should return (nil, nil), got (%v, %v)", ctrl, err)
	}

	for _, url := range []string{
		"wss://rtc.example.org",
		"wss://rtc.example.org:8443/",
		"ws://localhost:7880",
		"ws://127.0.0.1:7880",
		"ws://[::1]",
	} {
		signer, err := livekit.MakeLiveKit(url, "test", secret, api)
		if err != nil || signer == nil {
			t.Fatalf("valid URL %q rejected: %v", url, err)
		}
		if signer.URL() != url {
			t.Fatalf("URL mismatch: got %q want %q", signer.URL(), url)
		}
		signer.Close()
	}

	for _, badURL := range []string{
		"",
		"ws://rtc.example.org",
		"ws://localhost.example.org",
		"ws://localhost@host",
		"wss://host:0",
		"wss://host:65536",
		"wss://host/x",
		"wss://host?key=abc",
	} {
		if ctrl, err := livekit.MakeLiveKit(badURL, "test", secret, api); err == nil {
			ctrl.Close()
			t.Fatalf("expected error for invalid URL %q", badURL)
		}
	}

	if ctrl, err := livekit.MakeLiveKit("wss://host", "", secret, api); err == nil {
		ctrl.Close()
		t.Fatal("expected error for empty key")
	}
	if ctrl, err := livekit.MakeLiveKit("wss://host", "test", "", api); err == nil {
		ctrl.Close()
		t.Fatal("expected error for empty secret")
	}
	if ctrl, err := livekit.MakeLiveKit("wss://host", "test", secret[:31], api); err == nil {
		ctrl.Close()
		t.Fatal("expected error for short secret")
	}

	for _, badAPI := range []string{
		"",
		"http://public.example:7880",
		"http://livekit:7880@another",
		"http://127.0.0.1:0",
		"http://127.0.0.1:65536",
		"http://127.0.0.1:7880/other",
	} {
		if ctrl, err := livekit.MakeLiveKit("wss://host", "test", secret, badAPI); err == nil {
			ctrl.Close()
			t.Fatalf("expected error for invalid API %q", badAPI)
		}
	}
}
