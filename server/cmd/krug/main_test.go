package main_test

import (
	"bytes"
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"testing"
	"time"
)

func TestBinaryStartsAndServesHealth(t *testing.T) {
	tmp := t.TempDir()
	bin := filepath.Join(tmp, "krug")
	if runtime.GOOS == "windows" {
		bin += ".exe"
	}
	build := exec.Command("go", "build", "-buildvcs=false", "-o", bin, ".")
	if out, err := build.CombinedOutput(); err != nil {
		t.Fatalf("go build failed: %v\n%s", err, string(out))
	}

	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := ln.Addr().(*net.TCPAddr).Port
	_ = ln.Close()

	dbPath := filepath.Join(tmp, "test.sqlite")
	invite := "smokeInvite0123456789"
	cmd := exec.Command(bin)
	cmd.Dir = tmp
	env := make([]string, 0, len(os.Environ())+5)
	for _, kv := range os.Environ() {
		if !strings.HasPrefix(kv, "KRUG_") {
			env = append(env, kv)
		}
	}
	cmd.Env = append(env,
		"KRUG_BIND=127.0.0.1",
		"KRUG_PORT="+strconv.Itoa(port),
		"KRUG_DB="+dbPath,
		"KRUG_INVITE="+invite,
		"KRUG_NAME=Тест",
	)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start krug: %v", err)
	}
	defer func() {
		_ = cmd.Process.Kill()
		_ = cmd.Wait()
	}()

	origin := fmt.Sprintf("http://127.0.0.1:%d", port)
	client := &http.Client{Timeout: 2 * time.Second}
	deadline := time.Now().Add(8 * time.Second)
	for time.Now().Before(deadline) {
		resp, err := client.Get(origin + "/health")
		if err == nil {
			_ = resp.Body.Close()
			if resp.StatusCode == 200 && resp.Header.Get("X-Krug") == "1" {
				// Quick register smoke check against the real binary.
				body, _ := json.Marshal(map[string]string{
					"name":     "Владелец",
					"password": "password1234",
					"invite":   invite,
				})
				req, _ := http.NewRequest(http.MethodPost, origin+"/api/register", bytes.NewReader(body))
				req.Header.Set("Origin", origin)
				req.Header.Set("Content-Type", "application/json")
				reg, err := client.Do(req)
				if err != nil {
					t.Fatalf("register failed: %v", err)
				}
				_ = reg.Body.Close()
				if reg.StatusCode != 200 {
					t.Fatalf("register status=%d want 200", reg.StatusCode)
				}
				return
			}
		}
		time.Sleep(30 * time.Millisecond)
	}
	t.Fatal("krug binary did not answer /health in time")
}
