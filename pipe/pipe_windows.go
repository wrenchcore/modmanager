// Package pipe opens Windows named pipes the way Wine lets them be opened, for the programs the mod manager starts.
package pipe

import (
	"context"
	"log"
	"net"
	"os"
	"time"

	"github.com/Microsoft/go-winio"
)

// Access rights a client asks for: a one-way pipe refuses a client that asks for the other way too.
const (
	Read      = 0x80000000 // GENERIC_READ
	Write     = 0x40000000 // GENERIC_WRITE
	ReadWrite = Read | Write
)

// Under Wine, a client that opens a pipe while its server creates the first instance has hung for good, out of
// reach of any deadline the open itself takes, and every later open in that process hung too (seen in the game). An open
// that takes longer than this ends the program with RestartCode, on which the mod manager starts it again.
const openTimeout = 2 * time.Second

// RestartCode is the exit code the mod manager restarts a program on; see native/launch.h.
const RestartCode = 75

type opened struct {
	conn net.Conn
	err  error
}

// Dial opens the client end of the pipe at path; it fails at once when no server listens.
func Dial(ctx context.Context, path string, access uint32) (net.Conn, error) {
	done := make(chan opened, 1)
	go func() {
		// A busy instance is waited for this long; a missing server fails at once.
		dialCtx, cancel := context.WithTimeout(context.Background(), openTimeout)
		defer cancel()
		conn, err := winio.DialPipeAccess(dialCtx, path, access)
		done <- opened{conn, err}
	}()
	select {
	case o := <-done:
		return o.conn, o.err
	case <-ctx.Done():
		go closeLate(done)
		return nil, ctx.Err()
	case <-time.After(openTimeout + time.Second):
		log.Printf("opening %s hung; restarting", path)
		os.Exit(RestartCode)
		return nil, nil
	}
}

func closeLate(done chan opened) {
	if o := <-done; o.conn != nil {
		_ = o.conn.Close()
	}
}
