// Package bus is the one transport between the processes around the game: the mod manager, Wrenchcore SDK, mods
// and tools. A router (Router; Wrenchcore SDK's wrenchcore-bus.exe runs one) passes frames between connections;
// each connection may serve named services and call any other, open streams and publish events to topics. The frame
// and its kinds are in native/bus.h too, for the C side.
package bus

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
)

// Kind is what a frame carries.
type Kind byte

// The kinds, as native/bus.h numbers them.
const (
	// KindHello is a connection's first frame, {"services": [...], "topics": [...]}; the router answers it with
	// {"name": "<connection>"}.
	KindHello Kind = 1
	// KindCall asks the service To for {"m": method, "a": argument}.
	KindCall Kind = 2
	// KindReply answers a call, {"r": result} or {"e": error}; it also ends a stream that failed before its first value.
	KindReply Kind = 3
	// KindPush is one value of a stream, {"r": value}.
	KindPush Kind = 4
	// KindEnd ends a stream, {} or {"e": error}.
	KindEnd Kind = 5
	// KindCancel tells the service To that the caller no longer waits for call ID.
	KindCancel Kind = 6
	// KindEvent publishes its body to the topic To.
	KindEvent Kind = 7
)

// Pipe is where the router listens; see ConnectMutex for how it is opened.
const Pipe = `\\.\pipe\wrenchcore`

// DevAddrVariable names the environment variable that moves tools outside Wine off DefaultDevAddr.
const DevAddrVariable = "WRENCHCORE_BUS_DEV_ADDR"

// DefaultDevAddr is where tools outside Wine reach the router.
const DefaultDevAddr = "127.0.0.1:47231"

// maxFrame bounds a frame, so a broken peer cannot make the other side allocate without end.
const maxFrame = 64 << 20

// Frame is one message on the bus.
type Frame struct {
	Kind Kind
	// To is a service for a call or a cancel, a connection for an answer, a topic for an event.
	To string
	// From is the sender's connection; the router sets it.
	From string
	// ID is the caller's number for a call and everything that answers it.
	ID   uint64
	Body []byte
}

// writeFrame writes f as u32 length (of the rest), kind, to, from, id, body; little-endian throughout.
func writeFrame(w io.Writer, f Frame) error {
	if len(f.To) > 255 || len(f.From) > 255 {
		return errors.New("bus: a name has at most 255 bytes")
	}
	size := 1 + 1 + len(f.To) + 1 + len(f.From) + 8 + len(f.Body)
	if size > maxFrame {
		return fmt.Errorf("bus: a frame of %d bytes is over %d", size, maxFrame)
	}
	buf := make([]byte, 4, 4+size)
	binary.LittleEndian.PutUint32(buf, uint32(size))
	buf = append(buf, byte(f.Kind), byte(len(f.To)))
	buf = append(buf, f.To...)
	buf = append(buf, byte(len(f.From)))
	buf = append(buf, f.From...)
	buf = binary.LittleEndian.AppendUint64(buf, f.ID)
	buf = append(buf, f.Body...)
	_, err := w.Write(buf)
	return err
}

func readFrame(r io.Reader) (Frame, error) {
	var head [4]byte
	if _, err := io.ReadFull(r, head[:]); err != nil {
		return Frame{}, err
	}
	size := binary.LittleEndian.Uint32(head[:])
	if size > maxFrame {
		return Frame{}, fmt.Errorf("bus: a frame of %d bytes is over %d", size, maxFrame)
	}
	data := make([]byte, size)
	if _, err := io.ReadFull(r, data); err != nil {
		return Frame{}, err
	}
	var f Frame
	ok := len(data) >= 2
	if ok {
		f.Kind = Kind(data[0])
		f.To, data, ok = name(data[1:])
	}
	if ok {
		f.From, data, ok = name(data)
	}
	if !ok || len(data) < 8 {
		return Frame{}, errors.New("bus: a frame is cut short")
	}
	f.ID = binary.LittleEndian.Uint64(data)
	f.Body = data[8:]
	return f, nil
}

func name(data []byte) (string, []byte, bool) {
	if len(data) < 1 || len(data) < 1+int(data[0]) {
		return "", nil, false
	}
	n := int(data[0])
	return string(data[1 : 1+n]), data[1+n:], true
}
