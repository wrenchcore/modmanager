package bus

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestFramesKeepTheirParts(t *testing.T) {
	var buf bytes.Buffer
	in := Frame{Kind: KindCall, To: "modmanager", From: "c3", ID: 1 << 40, Body: []byte{1, 2, 3}}
	if err := writeFrame(&buf, in); err != nil {
		t.Fatal(err)
	}
	out, err := readFrame(&buf)
	if err != nil || out.Kind != in.Kind || out.To != in.To || out.From != in.From || out.ID != in.ID ||
		!bytes.Equal(out.Body, in.Body) {
		t.Fatalf("got %+v, %v", out, err)
	}
	if _, err := readFrame(bytes.NewReader([]byte{3, 0, 0, 0, 2, 9, 0})); err == nil {
		t.Fatal("read a frame cut short")
	}
}

// network is a router with connections dialled over in-memory pipes.
type network struct {
	router *Router
}

func (n *network) conn(t *testing.T) *Conn {
	t.Helper()
	return NewOver(func(context.Context) (io.ReadWriteCloser, error) {
		client, server := net.Pipe()
		go n.router.Handle(server)
		return client, nil
	})
}

func start(t *testing.T, c *Conn) {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	c.Start(ctx)
}

type Pair struct {
	Folder string   `json:"folder"`
	Tags   []string `json:"tags"`
}

type Echo interface {
	Same(ctx context.Context, in Pair) (Pair, error)
	Fail(ctx context.Context, in Pair) (Pair, error)
	Count(ctx context.Context, n int, send func(int) error) error
	Wait(ctx context.Context, in struct{}, send func(int) error) error
}

type echo struct {
	waiting chan struct{}
	stopped chan struct{}
}

func (echo) Same(_ context.Context, in Pair) (Pair, error) { return in, nil }
func (echo) Fail(context.Context, Pair) (Pair, error)      { return Pair{}, errors.New("no such pair") }
func (echo) Count(_ context.Context, n int, send func(int) error) error {
	for i := range n {
		if err := send(i); err != nil {
			return err
		}
	}
	return nil
}
func (e echo) Wait(ctx context.Context, _ struct{}, _ func(int) error) error {
	close(e.waiting)
	<-ctx.Done()
	close(e.stopped)
	return ctx.Err()
}

func setup(t *testing.T) (*Conn, *Conn, echo) {
	t.Helper()
	n := &network{router: NewRouter()}
	server, client := n.conn(t), n.conn(t)
	e := echo{waiting: make(chan struct{}), stopped: make(chan struct{})}
	if err := Serve[Echo](server, "echo", e); err != nil {
		t.Fatal(err)
	}
	start(t, server)
	if _, err := server.connection(context.Background()); err != nil {
		t.Fatal(err)
	}
	start(t, client)
	return server, client, e
}

func TestCallsReachTheServiceAndComeBack(t *testing.T) {
	_, client, _ := setup(t)
	ctx := context.Background()
	got, err := Call[Pair](ctx, client, "echo", "Same", Pair{Folder: "TrafficTweaks"})
	if err != nil || got.Folder != "TrafficTweaks" || got.Tags == nil {
		t.Fatalf("got %+v, %v; want the pair back with empty tags", got, err)
	}
	if _, err := Call[Pair](ctx, client, "echo", "Fail", Pair{}); err == nil || !strings.Contains(err.Error(), "no such pair") {
		t.Fatalf("got %v", err)
	}
	if _, err := Call[Pair](ctx, client, "echo", "Missing", Pair{}); err == nil {
		t.Fatal("called a method the service has not")
	}
	if _, err := Call[Pair](ctx, client, "nobody", "Same", Pair{}); !errors.Is(err, ErrNoService) {
		t.Fatalf("got %v", err)
	}
}

func TestStreamsSendUntilTheyEndOrTheCallerStops(t *testing.T) {
	_, client, e := setup(t)
	var got []int
	if err := Stream(context.Background(), client, "echo", "Count", 3, func(v int) error {
		got = append(got, v)
		return nil
	}); err != nil || len(got) != 3 || got[2] != 2 {
		t.Fatalf("got %v, %v", got, err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	go func() {
		<-e.waiting
		cancel()
	}()
	if err := Stream(ctx, client, "echo", "Wait", struct{}{}, func(int) error { return nil }); !errors.Is(err, context.Canceled) {
		t.Fatalf("got %v", err)
	}
	select {
	case <-e.stopped:
	case <-time.After(time.Second):
		t.Fatal("the service did not hear the caller stop")
	}
}

func TestAStreamLeftUnreadDoesNotStallTheConnection(t *testing.T) {
	_, client, _ := setup(t)
	ctx := context.Background()
	stop := errors.New("stop")
	// The pause lets the values behind the first fill the stream's buffer, so the reading goroutine waits on it.
	slow := func(int) error {
		time.Sleep(200 * time.Millisecond)
		return stop
	}
	if err := Stream(ctx, client, "echo", "Count", 4*streamBuffer, slow); !errors.Is(err, stop) {
		t.Fatalf("got %v", err)
	}
	callCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	if _, err := Call[Pair](callCtx, client, "echo", "Same", Pair{}); err != nil {
		t.Fatalf("a call after an abandoned stream: %v", err)
	}
}

func TestEventsReachSubscribersButTheSender(t *testing.T) {
	n := &network{router: NewRouter()}
	a, b := n.conn(t), n.conn(t)
	var mu sync.Mutex
	heard := map[string][]string{}
	for name, c := range map[string]*Conn{"a": a, "b": b} {
		c.Subscribe("mods.changed", func(decode func(any) error) {
			var p Pair
			_ = decode(&p)
			mu.Lock()
			heard[name] = append(heard[name], p.Folder)
			mu.Unlock()
		})
		start(t, c)
		if _, err := c.connection(context.Background()); err != nil {
			t.Fatal(err)
		}
	}
	if err := a.Publish("mods.changed", Pair{Folder: "TrafficTweaks"}); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(time.Second)
	for {
		mu.Lock()
		done := len(heard["b"]) == 1
		mu.Unlock()
		if done || time.Now().After(deadline) {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	mu.Lock()
	defer mu.Unlock()
	if len(heard["b"]) != 1 || heard["b"][0] != "TrafficTweaks" || len(heard["a"]) != 0 {
		t.Fatalf("heard %v", heard)
	}
}

func TestTheRouterTellsWhoJoinsAndLeaves(t *testing.T) {
	n := &network{router: NewRouter()}
	watcher := n.conn(t)
	seen := make(chan string, 8)
	for _, topic := range []string{TopicJoined, TopicLeft} {
		watcher.Subscribe(topic, func(decode func(any) error) {
			var p Presence
			_ = decode(&p)
			seen <- topic + " " + strings.Join(p.Services, ",")
		})
	}
	start(t, watcher)
	if _, err := watcher.connection(context.Background()); err != nil {
		t.Fatal(err)
	}
	ctx, stop := context.WithCancel(context.Background())
	other := n.conn(t)
	other.Start(ctx)
	if _, err := other.connection(context.Background()); err != nil {
		t.Fatal(err)
	}
	// A service served once connected is told as a join of its own.
	if err := Serve[Echo](other, "echo", echo{}); err != nil {
		t.Fatal(err)
	}
	stop()
	// Each topic delivers on its own goroutine, so events of the two topics may come in either order.
	got := map[string]bool{}
	for range 3 {
		select {
		case s := <-seen:
			got[s] = true
		case <-time.After(time.Second):
			t.Fatalf("heard only %v", got)
		}
	}
	for _, w := range []string{TopicJoined + " ", TopicJoined + " echo", TopicLeft + " echo"} {
		if !got[w] {
			t.Fatalf("heard %v, not %q", got, w)
		}
	}
}

func TestACallToAServiceThatLeavesFails(t *testing.T) {
	n := &network{router: NewRouter()}
	server, client := n.conn(t), n.conn(t)
	e := echo{waiting: make(chan struct{}), stopped: make(chan struct{})}
	if err := Serve[Echo](server, "echo", e); err != nil {
		t.Fatal(err)
	}
	ctx, stop := context.WithCancel(context.Background())
	server.Start(ctx)
	if _, err := server.connection(context.Background()); err != nil {
		t.Fatal(err)
	}
	start(t, client)
	go func() {
		<-e.waiting
		stop()
	}()
	err := Stream(context.Background(), client, "echo", "Wait", struct{}{}, func(int) error { return nil })
	if err == nil || !strings.Contains(err.Error(), "connection ended") {
		t.Fatalf("got %v", err)
	}
}
