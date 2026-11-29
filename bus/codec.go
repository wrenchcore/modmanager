package bus

import (
	"bytes"
	"fmt"
	"reflect"
	"strings"

	"github.com/vmihailenco/msgpack/v5"
)

// The bodies of the frames; a field left out is its zero value.
type (
	hello struct {
		Services []string `msgpack:"services"`
		Topics   []string `msgpack:"topics"`
	}
	welcome struct {
		Name string `msgpack:"name"`
	}
	request struct {
		M string             `msgpack:"m"`
		A msgpack.RawMessage `msgpack:"a,omitempty"`
	}
	answer struct {
		R msgpack.RawMessage `msgpack:"r,omitempty"`
		E string             `msgpack:"e,omitempty"`
		// C is codeNoService when the router found no connection serving the call's service.
		C string `msgpack:"c,omitempty"`
	}
)

var rawType = reflect.TypeFor[msgpack.RawMessage]()

const codeNoService = "no_service"

func encode(v any) ([]byte, error) { return msgpack.Marshal(wire(reflect.ValueOf(v))) }

// decode reads data into v, a pointer, matching struct fields by their msgpack tags, or their json tags where they
// have none: the frame bodies above carry msgpack tags, values of services and events json tags.
func decode(data []byte, v any) error {
	if len(data) == 0 {
		return nil
	}
	dec := msgpack.NewDecoder(bytes.NewReader(data))
	dec.SetCustomStructTag("json")
	return dec.Decode(v)
}

// mustEncode encodes the frame bodies above, which always encode.
func mustEncode(v any) []byte {
	data, err := msgpack.Marshal(v)
	if err != nil {
		panic(fmt.Sprintf("bus: %v", err))
	}
	return data
}

// wire turns v into what goes on the bus: struct fields named by their json tags, omitempty fields left out when
// empty, nil slices and maps as empty ones, nil pointers as nil. A collection is never absent on the other side.
func wire(v reflect.Value) any {
	if !v.IsValid() {
		return nil
	}
	if v.Type() == rawType {
		return v.Interface()
	}
	switch v.Kind() {
	case reflect.Pointer, reflect.Interface:
		if v.IsNil() {
			return nil
		}
		return wire(v.Elem())
	case reflect.Slice:
		if v.Type().Elem().Kind() == reflect.Uint8 {
			return v.Bytes()
		}
		fallthrough
	case reflect.Array:
		out := make([]any, v.Len())
		for i := range out {
			out[i] = wire(v.Index(i))
		}
		return out
	case reflect.Map:
		out := make(map[string]any, v.Len())
		for it := v.MapRange(); it.Next(); {
			out[fmt.Sprint(it.Key().Interface())] = wire(it.Value())
		}
		return out
	case reflect.Struct:
		out := map[string]any{}
		t := v.Type()
		for i := range t.NumField() {
			f := t.Field(i)
			if !f.IsExported() {
				continue
			}
			name, omitEmpty := f.Name, false
			if tag, ok := f.Tag.Lookup("json"); ok {
				parts := strings.Split(tag, ",")
				if parts[0] == "-" {
					continue
				}
				if parts[0] != "" {
					name = parts[0]
				}
				omitEmpty = len(parts) > 1 && parts[1] == "omitempty"
			}
			field := v.Field(i)
			if omitEmpty && field.IsZero() {
				continue
			}
			out[name] = wire(field)
		}
		return out
	}
	return v.Interface()
}
