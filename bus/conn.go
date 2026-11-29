package bus

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"sync"
	"time"
)

// retryInterval is how long a connection that could not reach the router waits before it tries again: the router
// starts with the game, possibly after the program.
const retryInterval = 500 * time.Millisecond

// streamBuffer is how many values of a stream wait for its reader before the connection waits for it.
const streamBuffer = 256

// ErrLost is returned by a call whose connection to the router ended before its answer.
var ErrLost = errors.New("bus: the connection to the router ended")

// ErrNoService is returned, wrapped, by a call to a service no connection serves, such as a part that is not
// installed or not started yet.
var ErrNoService = errors.New("bus: no connection serves the service")

// Conn is one connection to the router, made again whenever it ends. Its methods may be called from any goroutine,
// before Start too: a call waits for the connection, services and subscriptions are told the router on each.
type Conn struct {
	dial func(ctx context.Context) (io.ReadWriteCloser, error)

	mu        sync.Mutex
	services  map[string]*service
	topics    map[string][]chan []byte
	connected []func()
	conn      io.ReadWriteCloser
	// up is closed while a connection is up, and replaced by an open one when it ends.
	up      chan struct{}
	name    string
	nextID  uint64
	waiting map[uint64]*outgoing
	// serving holds the calls this connection runs for others, by caller and id.
	serving map[callKey]context.CancelFunc
	writeMu sync.Mutex
}

// New returns a connection to the router on Pipe; nothing happens before Start.
func New() *Conn { return NewOver(dialRouter) }

// NewOver returns a connection to the router that dial reaches, such as a test's Router.Handle over net.Pipe.
func NewOver(dial func(ctx context.Context) (io.ReadWriteCloser, error)) *Conn {
	return &Conn{dial: dial, services: map[string]*service{}, topics: map[string][]chan []byte{},
		up: make(chan struct{}), waiting: map[uint64]*outgoing{}, serving: map[callKey]context.CancelFunc{}}
}

// outgoing is a call this connection made and still reads the answers of.
type outgoing struct {
	id      uint64
	service string
	conn    io.Writer
	// answers is closed when the connection ends before the last answer.
	answers chan Frame
	// done is closed once the caller stopped reading, so an answer still arriving never blocks the reading goroutine.
	done chan struct{}
}

// Subscribe runs fn for every event published to topic, one after another on a goroutine of the topic's own; decode
// reads the event into a pointer.
func (c *Conn) Subscribe(topic string, fn func(decode func(v any) error)) {
	events := make(chan []byte, streamBuffer)
	go func() {
		for body := range events {
			fn(func(v any) error { return decode(body, v) })
		}
	}()
	c.mu.Lock()
	known := c.topics[topic] != nil
	c.topics[topic] = append(c.topics[topic], events)
	conn := c.conn
	c.mu.Unlock()
	if !known && conn != nil {
		_ = c.send(conn, Frame{Kind: KindHello, Body: mustEncode(hello{Services: []string{}, Topics: []string{topic}})})
	}
}

// OnConnect runs fn on a goroutine of its own each time the connection is up, the first time included: what a
// service keeps for this connection, it lost with the connection before.
func (c *Conn) OnConnect(fn func()) {
	c.mu.Lock()
	c.connected = append(c.connected, fn)
	up := c.conn != nil
	c.mu.Unlock()
	if up {
		go fn()
	}
}

// Name is the connection's name on the bus, the From of what it sends; empty while it is not connected.
func (c *Conn) Name() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.name
}

// Start connects in the background, and again whenever the connection ends, until ctx ends.
func (c *Conn) Start(ctx context.Context) {
	log.Print("bus: connecting to the router")
	go func() {
		for failed := false; ctx.Err() == nil; {
			conn, err := c.dial(ctx)
			if err == nil {
				err = c.run(ctx, conn)
			}
			if err != nil && !failed && ctx.Err() == nil {
				log.Printf("bus: %v; trying again", err)
			}
			failed = err != nil
			select {
			case <-ctx.Done():
			case <-time.After(retryInterval):
			}
		}
	}()
}

// run says hello on conn and serves it until it ends.
func (c *Conn) run(ctx context.Context, conn io.ReadWriteCloser) error {
	stop := context.AfterFunc(ctx, func() { _ = conn.Close() })
	defer stop()
	defer conn.Close()
	// The hello names what is registered when it goes out, and what is registered later goes as a hello of its own,
	// so mu is held from the one until the connection is up.
	c.mu.Lock()
	h := hello{Services: []string{}, Topics: []string{}}
	for name := range c.services {
		h.Services = append(h.Services, name)
	}
	for topic := range c.topics {
		h.Topics = append(h.Topics, topic)
	}
	err := writeFrame(conn, Frame{Kind: KindHello, Body: mustEncode(h)})
	var first Frame
	if err == nil {
		log.Print("bus: hello sent; waiting for the router's answer")
		first, err = readFrame(conn)
	}
	var w welcome
	if err == nil && (first.Kind != KindHello || decode(first.Body, &w) != nil || w.Name == "") {
		err = errors.New("the router did not answer the hello")
	}
	if err != nil {
		c.mu.Unlock()
		return err
	}
	c.conn, c.name = conn, w.Name
	close(c.up)
	for _, fn := range c.connected {
		go fn()
	}
	c.mu.Unlock()
	log.Printf("bus: connected as %s", w.Name)
	defer c.lost()
	for {
		f, err := readFrame(conn)
		if err != nil {
			return nil
		}
		c.receive(ctx, f)
	}
}

// lost ends what the connection carried: calls waiting fail with ErrLost, calls being served are cancelled.
func (c *Conn) lost() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.conn, c.name = nil, ""
	c.up = make(chan struct{})
	for id, call := range c.waiting {
		close(call.answers)
		delete(c.waiting, id)
	}
	for key, cancel := range c.serving {
		cancel()
		delete(c.serving, key)
	}
}

func (c *Conn) receive(ctx context.Context, f Frame) {
	switch f.Kind {
	case KindReply, KindPush, KindEnd:
		c.mu.Lock()
		call := c.waiting[f.ID]
		if call != nil && f.Kind != KindPush {
			delete(c.waiting, f.ID)
		}
		c.mu.Unlock()
		if call != nil {
			select {
			case call.answers <- f:
			case <-call.done:
			}
		}
	case KindCall:
		c.serve(ctx, f)
	case KindCancel:
		c.mu.Lock()
		cancel := c.serving[callKey{f.From, f.ID}]
		c.mu.Unlock()
		if cancel != nil {
			cancel()
		}
	case KindEvent:
		c.mu.Lock()
		subscribers := c.topics[f.To]
		c.mu.Unlock()
		for _, events := range subscribers {
			events <- f.Body
		}
	}
}

// send writes f on the current connection.
func (c *Conn) send(conn io.Writer, f Frame) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	return writeFrame(conn, f)
}

// connection waits for the connection to be up.
func (c *Conn) connection(ctx context.Context) (io.Writer, error) {
	for {
		c.mu.Lock()
		conn, up := c.conn, c.up
		c.mu.Unlock()
		if conn != nil {
			return conn, nil
		}
		select {
		case <-up:
		case <-ctx.Done():
			return nil, fmt.Errorf("bus: not connected to the router: %w", ctx.Err())
		}
	}
}

// open sends a call and returns where its answers arrive.
func (c *Conn) open(ctx context.Context, service, method string, in any) (*outgoing, error) {
	arg, err := encode(in)
	if err != nil {
		return nil, err
	}
	conn, err := c.connection(ctx)
	if err != nil {
		return nil, err
	}
	call := &outgoing{service: service, conn: conn, answers: make(chan Frame, streamBuffer), done: make(chan struct{})}
	c.mu.Lock()
	c.nextID++
	call.id = c.nextID
	c.waiting[call.id] = call
	c.mu.Unlock()
	if err := c.send(conn, Frame{Kind: KindCall, To: service, ID: call.id, Body: mustEncode(request{M: method, A: arg})}); err != nil {
		c.forget(call)
		return nil, err
	}
	return call, nil
}

// forget stops reading the answers of call; the caller's goroutine calls it at most once per call.
func (c *Conn) forget(call *outgoing) {
	c.mu.Lock()
	if c.waiting[call.id] == call {
		delete(c.waiting, call.id)
	}
	c.mu.Unlock()
	close(call.done)
}

// abandon forgets call and tells its service that the caller stopped waiting.
func (c *Conn) abandon(call *outgoing) {
	c.forget(call)
	_ = c.send(call.conn, Frame{Kind: KindCancel, To: call.service, ID: call.id})
}

func answerError(service, method string, body []byte) (answer, error) {
	var a answer
	if err := decode(body, &a); err != nil {
		return a, fmt.Errorf("bus: %s.%s: %w", service, method, err)
	}
	if a.C == codeNoService {
		return a, fmt.Errorf("%s.%s: %w", service, method, ErrNoService)
	}
	if a.E != "" {
		return a, fmt.Errorf("%s.%s: %s", service, method, a.E)
	}
	return a, nil
}

// Call asks service for method with in and returns its result; ctx ending cancels the call at the service too.
func Call[T any](ctx context.Context, c *Conn, service, method string, in any) (T, error) {
	var out T
	call, err := c.open(ctx, service, method, in)
	if err != nil {
		return out, err
	}
	select {
	case f, ok := <-call.answers:
		if !ok {
			return out, ErrLost
		}
		a, err := answerError(service, method, f.Body)
		if err != nil {
			return out, err
		}
		return out, decode(a.R, &out)
	case <-ctx.Done():
		c.abandon(call)
		return out, ctx.Err()
	}
}

// Stream asks service for method with in and runs each for every value it sends until it ends, each returns an error
// or ctx ends; the service is told to stop in the last two cases.
func Stream[T any](ctx context.Context, c *Conn, service, method string, in any, each func(T) error) error {
	call, err := c.open(ctx, service, method, in)
	if err != nil {
		return err
	}
	for {
		select {
		case f, ok := <-call.answers:
			if !ok {
				return ErrLost
			}
			a, err := answerError(service, method, f.Body)
			if f.Kind != KindPush {
				return err
			}
			var v T
			if err == nil {
				err = decode(a.R, &v)
			}
			if err == nil {
				err = each(v)
			}
			if err != nil {
				c.abandon(call)
				return err
			}
		case <-ctx.Done():
			c.abandon(call)
			return ctx.Err()
		}
	}
}

// Publish sends v to every connection subscribed to topic; nothing waits for it, and it is dropped when the
// connection is not up.
func (c *Conn) Publish(topic string, v any) error {
	body, err := encode(v)
	if err != nil {
		return err
	}
	c.mu.Lock()
	conn := c.conn
	c.mu.Unlock()
	if conn == nil {
		return nil
	}
	return c.send(conn, Frame{Kind: KindEvent, To: topic, Body: body})
}
