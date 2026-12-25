package network

import (
	"context"
	"errors"
	"fmt"
	"net"
	"net/http"
	"os"
	"os/signal"
	"strconv"
	"syscall"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/infrastructure/files"
)

// Server wraps the HTTP/WebSocket listener for graceful lifecycle management in main and tests.
type Server struct {
	httpServer *http.Server
	handler    *Handler
	listener   net.Listener
	addr       string
}

// Start binds the TCP listener and begins serving HTTP and WebSocket traffic asynchronously.
func Start(settings Settings, hub *application.Hub, storage *files.FileStorage, id application.Identity) (*Server, error) {
	addr := net.JoinHostPort(settings.Host, strconv.Itoa(settings.Port))
	rawListener, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, err
	}
	listener := newLimitListener(rawListener, maxConnections)

	handler := NewHandler(hub, storage, id, settings.Origin)
	srv := &http.Server{
		Handler:           handler,
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       10 * time.Second,
		MaxHeaderBytes:    maxHeaderLines * maxHeaderLineBytes,
	}

	s := &Server{
		httpServer: srv,
		handler:    handler,
		listener:   listener,
		addr:       rawListener.Addr().String(),
	}
	go func() {
		_ = srv.Serve(listener)
	}()
	return s, nil
}

// Addr returns the actual bound host:port address.
func (s *Server) Addr() string {
	return s.addr
}

// Shutdown gracefully drains active HTTP requests, closes hijacked WebSockets, and closes listeners.
func (s *Server) Shutdown(ctx context.Context) error {
	err := s.httpServer.Shutdown(ctx)
	s.handler.CloseAllWebSockets()
	return err
}

// Serve runs the HTTP/WebSocket server until SIGINT or SIGTERM is received.
func Serve(settings Settings, hub *application.Hub, storage *files.FileStorage, id application.Identity) error {
	addr := net.JoinHostPort(settings.Host, strconv.Itoa(settings.Port))
	rawListener, err := net.Listen("tcp", addr)
	if err != nil {
		return err
	}
	listener := newLimitListener(rawListener, maxConnections)

	handler := NewHandler(hub, storage, id, settings.Origin)
	srv := &http.Server{
		Handler:           handler,
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       10 * time.Second,
		MaxHeaderBytes:    maxHeaderLines * maxHeaderLineBytes,
	}

	fmt.Printf("Доскорд · %s:%d\n", settings.Host, settings.Port)

	sigCh := make(chan os.Signal, 2)
	signal.Notify(sigCh, syscall.SIGINT, syscall.SIGTERM)
	defer signal.Stop(sigCh)

	errCh := make(chan error, 1)
	go func() {
		errCh <- srv.Serve(listener)
	}()

	select {
	case err := <-errCh:
		handler.CloseAllWebSockets()
		if errors.Is(err, http.ErrServerClosed) {
			return nil
		}
		return err
	case <-sigCh:
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		_ = srv.Shutdown(ctx)
		handler.CloseAllWebSockets()
		return nil
	}
}
