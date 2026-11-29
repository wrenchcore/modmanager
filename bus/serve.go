package bus

import (
	"context"
	"errors"
	"fmt"
	"reflect"
)

// method is one method of a service: a call answers once, a stream sends values until it returns.
type method struct {
	fn     reflect.Value
	in     reflect.Type
	stream bool
	// The type a stream sends.
	out reflect.Type
}

type service struct {
	methods map[string]method
}

var (
	contextType = reflect.TypeFor[context.Context]()
	errorType   = reflect.TypeFor[error]()
)

// Serve answers what others call on the service name: impl implements S, an interface whose methods are each either
// a call, M(ctx, in) (out, error), or a stream, M(ctx, in, send func(out) error) error, which sends values until it
// returns or the caller stops listening, which cancels ctx. Calls run concurrently. A service served again replaces
// the one before.
func Serve[S any](c *Conn, name string, impl S) error {
	iface := reflect.TypeFor[S]()
	if iface.Kind() != reflect.Interface {
		return fmt.Errorf("bus: Serve takes the service's interface as its type, not %s", iface)
	}
	value := reflect.ValueOf(impl)
	if !value.IsValid() {
		return fmt.Errorf("bus: no implementation of %s", name)
	}
	s := &service{methods: map[string]method{}}
	for i := range iface.NumMethod() {
		m := iface.Method(i)
		shape, err := shapeOf(m.Type)
		if err != nil {
			return fmt.Errorf("bus: %s.%s: %w", iface.Name(), m.Name, err)
		}
		shape.fn = value.MethodByName(m.Name)
		s.methods[m.Name] = shape
	}
	c.mu.Lock()
	c.services[name] = s
	conn := c.conn
	c.mu.Unlock()
	if conn != nil {
		return c.send(conn, Frame{Kind: KindHello, Body: mustEncode(hello{Services: []string{name}, Topics: []string{}})})
	}
	return nil
}

func shapeOf(t reflect.Type) (method, error) {
	const want = "want M(ctx, in) (out, error) or M(ctx, in, send func(out) error) error"
	if t.NumIn() < 2 || t.In(0) != contextType {
		return method{}, fmt.Errorf("%s; it does not take a context first", want)
	}
	switch {
	case t.NumIn() == 2 && t.NumOut() == 2 && t.Out(1) == errorType:
		return method{in: t.In(1)}, nil
	case t.NumIn() == 3 && t.NumOut() == 1 && t.Out(0) == errorType:
		send := t.In(2)
		if send.Kind() != reflect.Func || send.NumIn() != 1 || send.NumOut() != 1 || send.Out(0) != errorType {
			return method{}, fmt.Errorf("%s; its third argument is not send", want)
		}
		return method{in: t.In(1), stream: true, out: send.In(0)}, nil
	}
	return method{}, fmt.Errorf("%s", want)
}

// serve starts the call f; reading the connection never waits for a method.
func (c *Conn) serve(ctx context.Context, f Frame) {
	c.mu.Lock()
	conn := c.conn
	s := c.services[f.To]
	c.mu.Unlock()
	reply := func(kind Kind, a answer) {
		_ = c.send(conn, Frame{Kind: kind, To: f.From, ID: f.ID, Body: mustEncode(a)})
	}
	var req request
	if err := decode(f.Body, &req); err != nil {
		reply(KindReply, answer{E: err.Error()})
		return
	}
	m, ok := method{}, false
	if s != nil {
		m, ok = s.methods[req.M]
	}
	if !ok {
		reply(KindReply, answer{E: fmt.Sprintf("%s has no method %s", f.To, req.M)})
		return
	}
	in := reflect.New(m.in)
	if err := decode(req.A, in.Interface()); err != nil {
		reply(KindReply, answer{E: fmt.Sprintf("%s: %v", req.M, err)})
		return
	}
	callCtx, cancel := context.WithCancel(ctx)
	key := callKey{f.From, f.ID}
	c.mu.Lock()
	c.serving[key] = cancel
	c.mu.Unlock()
	go func() {
		defer func() {
			c.mu.Lock()
			delete(c.serving, key)
			c.mu.Unlock()
			cancel()
		}()
		args := []reflect.Value{reflect.ValueOf(callCtx), in.Elem()}
		if !m.stream {
			out := m.fn.Call(args)
			if err, _ := out[1].Interface().(error); err != nil {
				reply(KindReply, answer{E: err.Error()})
				return
			}
			r, err := encode(out[0].Interface())
			if err != nil {
				reply(KindReply, answer{E: err.Error()})
				return
			}
			reply(KindReply, answer{R: r})
			return
		}
		send := reflect.MakeFunc(reflect.FuncOf([]reflect.Type{m.out}, []reflect.Type{errorType}, false),
			func(values []reflect.Value) []reflect.Value {
				err := callCtx.Err()
				if err == nil {
					var r []byte
					if r, err = encode(values[0].Interface()); err == nil {
						err = c.send(conn, Frame{Kind: KindPush, To: f.From, ID: f.ID, Body: mustEncode(answer{R: r})})
					}
				}
				return []reflect.Value{reflect.ValueOf(&err).Elem()}
			})
		out := m.fn.Call(append(args, send))
		err, _ := out[0].Interface().(error)
		// A stream the caller stopped listening to ended for it already.
		if callCtx.Err() != nil && errors.Is(err, context.Canceled) {
			return
		}
		if err != nil {
			reply(KindEnd, answer{E: err.Error()})
			return
		}
		reply(KindEnd, answer{})
	}()
}
