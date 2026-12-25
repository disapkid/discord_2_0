package network

import (
	"net"
	"net/http"
	"sync"
)

const (
	maxConnections     = 80
	maxHeaderLines     = 100
	maxHeaderLineBytes = 8192
	maxHTTPWorkers     = 4
	maxHTTPQueued      = 16
	maxHTTPInflight    = maxHTTPWorkers + maxHTTPQueued
)

// limitListener caps concurrent accepted TCP connections without leaking goroutines.
type limitListener struct {
	net.Listener
	sem       chan struct{}
	closeOnce sync.Once
	done      chan struct{}
}

func newLimitListener(l net.Listener, limit int) *limitListener {
	return &limitListener{
		Listener: l,
		sem:      make(chan struct{}, limit),
		done:     make(chan struct{}),
	}
}

func (l *limitListener) acquire() bool {
	select {
	case <-l.done:
		return false
	case l.sem <- struct{}{}:
		return true
	}
}

func (l *limitListener) release() {
	<-l.sem
}

func (l *limitListener) Accept() (net.Conn, error) {
	if !l.acquire() {
		return nil, net.ErrClosed
	}
	c, err := l.Listener.Accept()
	if err != nil {
		l.release()
		return nil, err
	}
	return &limitConn{Conn: c, release: l.release}, nil
}

func (l *limitListener) Close() error {
	err := l.Listener.Close()
	l.closeOnce.Do(func() { close(l.done) })
	return err
}

type limitConn struct {
	net.Conn
	once    sync.Once
	release func()
}

func (c *limitConn) Close() error {
	err := c.Conn.Close()
	c.once.Do(c.release)
	return err
}

// checkHeaderLimits enforces the HTTP hardening rules (<=100 header lines, <=8192 bytes/line incl. CRLF,
// no duplicate Origin or Transfer-Encoding). Returns 0 if valid, or HTTP status code (400 / 403).
func checkHeaderLimits(r *http.Request) int {
	if len(r.Header.Values("Origin")) > 1 {
		return http.StatusForbidden
	}
	if len(r.TransferEncoding) > 1 {
		return http.StatusBadRequest
	}
	count := 0
	if r.Host != "" {
		count++
		if len("Host: ")+len(r.Host)+2 > maxHeaderLineBytes {
			return http.StatusBadRequest
		}
	}
	count += len(r.TransferEncoding)
	for k, vals := range r.Header {
		count += len(vals)
		if count > maxHeaderLines {
			return http.StatusBadRequest
		}
		for _, v := range vals {
			if len(k)+2+len(v)+2 > maxHeaderLineBytes {
				return http.StatusBadRequest
			}
		}
	}
	if count > maxHeaderLines {
		return http.StatusBadRequest
	}
	return 0
}
