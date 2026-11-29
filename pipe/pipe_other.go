//go:build !windows

package pipe

import (
	"context"
	"errors"
	"net"
)

// Access rights, as on Windows.
const (
	Read      = 0x80000000
	Write     = 0x40000000
	ReadWrite = Read | Write
)

var errNotWindows = errors.New("named pipes need Windows")

// Dial fails: named pipes exist only on Windows. RestartCode has no counterpart here: only a program in Wine opens a
// pipe that can hang.
func Dial(context.Context, string, uint32) (net.Conn, error) { return nil, errNotWindows }
