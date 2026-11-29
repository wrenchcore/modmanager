package bus

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"runtime"

	"github.com/Microsoft/go-winio"
	"golang.org/x/sys/windows"

	"github.com/wrenchcore/modmanager/pipe"
)

// Under Wine a client that opens a pipe while its server creates an instance is given an open pipe nobody ever
// accepts (seen in the game: of five mods starting with it, one sent its hello into such a pipe and waited for good). So
// the router makes one instance at a time and sets ReadyEvent while it waits, unconnected; clients open one at a
// time, under ConnectMutex, each only while ReadyEvent is set, and let the next go once the router set AcceptedEvent
// for it. An open then never meets an instance being made.
//
// The router owns AliveMutex for as long as it runs, so a client waiting for AcceptedEvent also learns of a router that
// died before setting it: the mutex is abandoned then, and the client gives up its turn instead of holding
// ConnectMutex for good.
const (
	ReadyEvent    = `Local\wrenchcore-bus-ready`
	AcceptedEvent = `Local\wrenchcore-bus-accepted`
	ConnectMutex  = `Local\wrenchcore-bus-connect`
	AliveMutex    = `Local\wrenchcore-bus-alive`
)

// mutexAccess is what a client needs to wait on AliveMutex and release it when the wait took it.
const mutexAccess = windows.SYNCHRONIZE | 0x0001 // MUTEX_MODIFY_STATE

// waitStep is how often a wait looks at its context, in milliseconds.
const waitStep = 200

func event(name string, manualReset uint32) (windows.Handle, error) {
	p, err := windows.UTF16PtrFromString(name)
	if err != nil {
		return 0, err
	}
	h, err := windows.CreateEvent(nil, manualReset, 0, p)
	if err != nil && !errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
		return 0, err
	}
	return h, nil
}

// wait waits for h until ctx ends; a mutex left by a process that died counts as taken.
func wait(ctx context.Context, h windows.Handle) error {
	for {
		state, err := windows.WaitForSingleObject(h, waitStep)
		if err != nil {
			return err
		}
		if state == windows.WAIT_OBJECT_0 || state == windows.WAIT_ABANDONED {
			return nil
		}
		if ctx.Err() != nil {
			return ctx.Err()
		}
	}
}

// waitAccepted waits for the router to set accepted for this client, or for AliveMutex to tell that the router died
// first. On the caller's locked thread, which owns the mutex when the wait takes it.
func waitAccepted(ctx context.Context, accepted windows.Handle) error {
	name, err := windows.UTF16PtrFromString(AliveMutex)
	if err != nil {
		return err
	}
	alive, err := windows.OpenMutex(mutexAccess, false, name)
	if err != nil {
		return fmt.Errorf("the router is not running: %w", err)
	}
	defer windows.CloseHandle(alive)
	for {
		state, err := windows.WaitForMultipleObjects([]windows.Handle{accepted, alive}, false, waitStep)
		if err != nil {
			return err
		}
		switch state {
		case windows.WAIT_OBJECT_0:
			return nil
		case windows.WAIT_OBJECT_0 + 1, windows.WAIT_ABANDONED + 1:
			_ = windows.ReleaseMutex(alive)
			return errors.New("the router ended before it accepted")
		}
		if ctx.Err() != nil {
			return ctx.Err()
		}
	}
}

// dialRouter opens the router's pipe in its turn; see ConnectMutex.
func dialRouter(ctx context.Context) (io.ReadWriteCloser, error) {
	// A mutex is owned by the thread whose wait took it, and only that thread can release it: the goroutine stays on
	// one thread from the wait for ConnectMutex to its release.
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	name, err := windows.UTF16PtrFromString(ConnectMutex)
	if err != nil {
		return nil, err
	}
	mutex, err := windows.CreateMutex(nil, false, name)
	if err != nil && !errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
		return nil, err
	}
	defer windows.CloseHandle(mutex)
	ready, err := event(ReadyEvent, 1)
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(ready)
	accepted, err := event(AcceptedEvent, 0)
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(accepted)

	if err := wait(ctx, mutex); err != nil {
		return nil, err
	}
	defer windows.ReleaseMutex(mutex)
	// A client that died between its open and its turn's end left an acceptance nobody took.
	_ = windows.ResetEvent(accepted)
	if state, _ := windows.WaitForSingleObject(ready, 0); state != windows.WAIT_OBJECT_0 {
		log.Print("bus: waiting for the router's pipe")
	}
	if err := wait(ctx, ready); err != nil {
		return nil, fmt.Errorf("waiting for the router: %w", err)
	}
	conn, err := pipe.Dial(ctx, Pipe, pipe.ReadWrite)
	if err != nil {
		return nil, err
	}
	if err := waitAccepted(ctx, accepted); err != nil {
		_ = conn.Close()
		return nil, fmt.Errorf("waiting for the router to accept: %w", err)
	}
	return conn, nil
}

// Listener is the router's end of Pipe; see ConnectMutex.
type Listener struct {
	ready, accepted windows.Handle
}

// holdAlive takes AliveMutex for the rest of the process, on a thread kept for it: Windows abandons a mutex only when
// the thread holding it ends, which then happens only with the router.
func holdAlive() error {
	held := make(chan error, 1)
	go func() {
		runtime.LockOSThread()
		name, err := windows.UTF16PtrFromString(AliveMutex)
		var h windows.Handle
		if err == nil {
			h, err = windows.CreateMutex(nil, false, name)
			if errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
				err = nil
			}
		}
		// A client may hold it a moment, having seen the router before this one die.
		if err == nil {
			_, err = windows.WaitForSingleObject(h, windows.INFINITE)
		}
		held <- err
		if err == nil {
			select {}
		}
	}()
	return <-held
}

// Listen takes AliveMutex and makes the router's events; Accept makes the instances.
func Listen() (*Listener, error) {
	if err := holdAlive(); err != nil {
		return nil, fmt.Errorf("taking %s: %w", AliveMutex, err)
	}
	ready, err := event(ReadyEvent, 1)
	if err != nil {
		return nil, err
	}
	accepted, err := event(AcceptedEvent, 0)
	if err != nil {
		return nil, err
	}
	// A router before this one may have left them set.
	_ = windows.ResetEvent(ready)
	_ = windows.ResetEvent(accepted)
	return &Listener{ready: ready, accepted: accepted}, nil
}

// Accept makes an instance of Pipe, tells clients it waits and returns it once a client connected.
func (l *Listener) Accept() (io.ReadWriteCloser, error) {
	name, err := windows.UTF16PtrFromString(Pipe)
	if err != nil {
		return nil, err
	}
	h, err := windows.CreateNamedPipe(name, windows.PIPE_ACCESS_DUPLEX|windows.FILE_FLAG_OVERLAPPED,
		windows.PIPE_TYPE_BYTE|windows.PIPE_READMODE_BYTE|windows.PIPE_WAIT|windows.PIPE_REJECT_REMOTE_CLIENTS,
		windows.PIPE_UNLIMITED_INSTANCES,
		1<<16, 1<<16, 0, nil)
	if err != nil {
		return nil, fmt.Errorf("making an instance of the pipe: %w", err)
	}
	if err := l.connect(h); err != nil {
		_ = windows.CloseHandle(h)
		return nil, err
	}
	return winio.NewOpenFile(h)
}

// connect waits for a client on the instance h, with ReadyEvent set meanwhile.
func (l *Listener) connect(h windows.Handle) error {
	done, err := windows.CreateEvent(nil, 1, 0, nil)
	if err != nil {
		return err
	}
	defer windows.CloseHandle(done)
	o := windows.Overlapped{HEvent: done}
	if err := windows.SetEvent(l.ready); err != nil {
		return err
	}
	err = windows.ConnectNamedPipe(h, &o)
	if errors.Is(err, windows.ERROR_IO_PENDING) {
		if _, err = windows.WaitForSingleObject(done, windows.INFINITE); err == nil {
			var n uint32
			err = windows.GetOverlappedResult(h, &o, &n, false)
		}
	}
	_ = windows.ResetEvent(l.ready)
	if err != nil && !errors.Is(err, windows.ERROR_PIPE_CONNECTED) {
		return fmt.Errorf("waiting for a client: %w", err)
	}
	return windows.SetEvent(l.accepted)
}

// Serve hands every client to r until an instance cannot be made.
func (l *Listener) Serve(r *Router) error {
	for {
		conn, err := l.Accept()
		if err != nil {
			return err
		}
		go r.Handle(conn)
	}
}
