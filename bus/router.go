package bus

import (
	"fmt"
	"io"
	"log"
	"sync"
)

// Router passes frames between connections; Wrenchcore SDK's wrenchcore-bus.exe runs one, tests run their own. It is safe for concurrent use.
type Router struct {
	mu       sync.Mutex
	next     int
	conns    map[string]*peer
	services map[string]*peer
	topics   map[string]map[*peer]bool
	// calls holds every call a service has not answered for good yet, so a connection that ends can be answered for.
	calls map[callKey]*peer
}

type peer struct {
	name     string
	mu       sync.Mutex
	w        io.Writer
	services []string
	topics   []string
}

// callKey names a call by its caller and the caller's id.
type callKey struct {
	caller string
	id     uint64
}

func (p *peer) send(f Frame) {
	p.mu.Lock()
	defer p.mu.Unlock()
	_ = writeFrame(p.w, f)
}

// NewRouter returns a router with no connections.
func NewRouter() *Router {
	return &Router{conns: map[string]*peer{}, services: map[string]*peer{}, topics: map[string]map[*peer]bool{},
		calls: map[callKey]*peer{}}
}

// Handle runs one connection until it ends: its hello first, then every frame it sends.
func (r *Router) Handle(conn io.ReadWriteCloser) {
	defer conn.Close()
	log.Print("a connection opened; reading its hello")
	first, err := readFrame(conn)
	if err != nil {
		log.Printf("a connection ended before its hello: %v", err)
		return
	}
	if first.Kind != KindHello {
		log.Printf("a connection sent kind %d before its hello", first.Kind)
		return
	}
	var h hello
	if err := decode(first.Body, &h); err != nil {
		log.Printf("a connection's hello cannot be read: %v", err)
		return
	}
	p := r.join(conn)
	// A connection that has its answer has its services and topics too, so what is published after reaches it; what
	// others send it once registered waits on its write lock until the answer went first.
	p.mu.Lock()
	r.add(p, h)
	err = writeFrame(p.w, Frame{Kind: KindHello, Body: mustEncode(welcome{Name: p.name})})
	p.mu.Unlock()
	if err != nil {
		log.Printf("%s: its answer could not be sent: %v", p.name, err)
	}
	defer log.Printf("%s left", p.name)
	defer r.leave(p)
	for {
		f, err := readFrame(conn)
		if err != nil {
			return
		}
		f.From = p.name
		if f.Kind == KindHello {
			if decode(f.Body, &h) == nil {
				r.add(p, h)
			}
			continue
		}
		r.route(p, f)
	}
}

// Presence is the body of the events on TopicJoined and TopicLeft.
type Presence struct {
	// Name is the connection's.
	Name string `json:"name"`
	// Services are those it serves from now on, or served until it left.
	Services []string `json:"services"`
}

// The router publishes a connection's arrival, each later service it takes and its leaving, so a service can drop
// what it kept for a caller that left and a caller can send a service that came back what it lost.
const (
	TopicJoined = "bus.joined"
	TopicLeft   = "bus.left"
)

func (r *Router) join(w io.Writer) *peer {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.next++
	p := &peer{name: fmt.Sprintf("c%d", r.next), w: w}
	r.conns[p.name] = p
	return p
}

// add gives p the services and topics of a hello and tells the others.
func (r *Router) add(p *peer, h hello) {
	log.Printf("%s serves %v, subscribed to %v", p.name, h.Services, h.Topics)
	r.mu.Lock()
	p.services = append(p.services, h.Services...)
	p.topics = append(p.topics, h.Topics...)
	for _, s := range h.Services {
		if old := r.services[s]; old != nil {
			log.Printf("%s takes the service %s from %s", p.name, s, old.name)
		}
		r.services[s] = p
	}
	for _, t := range h.Topics {
		if r.topics[t] == nil {
			r.topics[t] = map[*peer]bool{}
		}
		r.topics[t][p] = true
	}
	tell := r.publishLocked(p, TopicJoined, Presence{Name: p.name, Services: h.Services})
	r.mu.Unlock()
	tell()
}

// publishLocked returns what sends v to the subscribers of topic other than from; under mu, sent after it.
func (r *Router) publishLocked(from *peer, topic string, v Presence) func() {
	if v.Services == nil {
		v.Services = []string{}
	}
	// A map, since mustEncode keeps msgpack's own field names and Presence names its fields by json tags.
	f := Frame{Kind: KindEvent, To: topic, Body: mustEncode(map[string]any{"name": v.Name, "services": v.Services})}
	var to []*peer
	for p := range r.topics[topic] {
		if p != from {
			to = append(to, p)
		}
	}
	return func() {
		for _, p := range to {
			p.send(f)
		}
	}
}

// leave forgets p: its calls to others are cancelled, the calls it served are answered with an error.
func (r *Router) leave(p *peer) {
	r.mu.Lock()
	delete(r.conns, p.name)
	for _, s := range p.services {
		if r.services[s] == p {
			delete(r.services, s)
		}
	}
	for _, t := range p.topics {
		delete(r.topics[t], p)
	}
	var notify []func()
	for key, callee := range r.calls {
		switch {
		case key.caller == p.name:
			delete(r.calls, key)
			notify = append(notify, func() { callee.send(Frame{Kind: KindCancel, From: key.caller, ID: key.id}) })
		case callee == p:
			delete(r.calls, key)
			if caller := r.conns[key.caller]; caller != nil {
				body := mustEncode(answer{E: "the service's connection ended"})
				notify = append(notify, func() { caller.send(Frame{Kind: KindReply, To: key.caller, ID: key.id, Body: body}) })
			}
		}
	}
	notify = append(notify, r.publishLocked(p, TopicLeft, Presence{Name: p.name, Services: p.services}))
	r.mu.Unlock()
	for _, fn := range notify {
		fn()
	}
}

func (r *Router) route(from *peer, f Frame) {
	r.mu.Lock()
	switch f.Kind {
	case KindCall:
		callee := r.services[f.To]
		if callee == nil {
			r.mu.Unlock()
			log.Printf("%s called %s, which no connection serves", from.name, f.To)
			from.send(Frame{Kind: KindReply, To: from.name, ID: f.ID,
				Body: mustEncode(answer{E: "no service " + f.To, C: codeNoService})})
			return
		}
		r.calls[callKey{from.name, f.ID}] = callee
		r.mu.Unlock()
		callee.send(f)
	case KindCancel:
		key := callKey{from.name, f.ID}
		callee := r.calls[key]
		delete(r.calls, key)
		r.mu.Unlock()
		if callee != nil {
			callee.send(f)
		}
	case KindReply, KindPush, KindEnd:
		// Only the connection that took the call answers it.
		key := callKey{f.To, f.ID}
		if r.calls[key] != from {
			r.mu.Unlock()
			return
		}
		caller := r.conns[f.To]
		if f.Kind != KindPush {
			delete(r.calls, key)
		}
		r.mu.Unlock()
		if caller != nil {
			caller.send(f)
		}
	case KindEvent:
		var to []*peer
		for p := range r.topics[f.To] {
			if p != from {
				to = append(to, p)
			}
		}
		r.mu.Unlock()
		for _, p := range to {
			p.send(f)
		}
	default:
		r.mu.Unlock()
	}
}
