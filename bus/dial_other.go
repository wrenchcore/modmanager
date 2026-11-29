//go:build !windows

package bus

import (
	"context"
	"io"
	"net"
	"os"
)

// Outside Windows a program is a development tool beside a game in Wine, whose pipes it cannot open; it reaches the
// router's development port instead, which Wrenchcore SDK's router opens when its folder holds dev-addr.txt.
func dialRouter(ctx context.Context) (io.ReadWriteCloser, error) {
	var d net.Dialer
	return d.DialContext(ctx, "tcp", DevAddr())
}

// DevAddr is where tools outside Wine reach the router: DevAddrVariable, or DefaultDevAddr.
func DevAddr() string {
	if addr := os.Getenv(DevAddrVariable); addr != "" {
		return addr
	}
	return DefaultDevAddr
}
