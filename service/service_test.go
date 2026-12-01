// Tests of the client against a stand-in for the plugin served on a real router, every connection dialled over an
// in-memory pipe. The stand-in answers with the mods as native/plugin.c writes them: a package with mod.json and a
// folder of archives, sent without a manifest.
//
//	list         List decodes every field, and gives the archives folder an empty manifest with empty dependencies
//	set enabled  SetEnabled returns the switched list; a path the plugin does not have fails
//	on changed   the list the plugin publishes on the topic reaches OnChanged, decoded as List decodes it

package service

import (
	"context"
	"errors"
	"io"
	"net"
	"testing"

	"github.com/vmihailenco/msgpack/v5"

	"github.com/wrenchcore/sdk/runtime/bus/client"
	"github.com/wrenchcore/sdk/runtime/bus/router"
)

// plugin is what native/plugin.c serves, with the mods as it writes them: a mod without mod.json has no manifest.
type plugin interface {
	List(ctx context.Context, in struct{}) ([]map[string]any, error)
	SetEnabled(ctx context.Context, in struct {
		Path    string `json:"path"`
		Enabled bool   `json:"enabled"`
	}) ([]map[string]any, error)
}

type fakePlugin struct{ mods []map[string]any }

func (p *fakePlugin) List(context.Context, struct{}) ([]map[string]any, error) { return p.mods, nil }

func (p *fakePlugin) SetEnabled(_ context.Context, in struct {
	Path    string `json:"path"`
	Enabled bool   `json:"enabled"`
}) ([]map[string]any, error) {
	for _, m := range p.mods {
		if m["path"] == in.Path {
			m["enabled"] = in.Enabled
			return p.mods, nil
		}
	}
	return nil, errors.New("no mod at " + in.Path)
}

func mods() []map[string]any {
	return []map[string]any{
		{"path": `tools\TrafficTweaks.wcmod`, "enabled": true, "refused": "", "archive": true, "loaded": true,
			"code": true, "order": 2, "stamp": uint64(134096832000000000),
			"manifest": map[string]any{"id": "TrafficTweaks", "name": "Traffic Tweaks", "version": "1.2.0", "sdk": "0.1",
				"dependencies": []string{}}},
		{"path": "old", "enabled": true, "refused": "", "archive": true, "loaded": true, "code": false, "order": 1},
	}
}

// start serves the stand-in on a new router and returns a dialler of that router and the stand-in's connection.
func start(t *testing.T) (func(context.Context) (io.ReadWriteCloser, error), *client.Conn) {
	t.Helper()
	r := router.New()
	dial := func(context.Context) (io.ReadWriteCloser, error) {
		near, far := net.Pipe()
		go r.Handle(far)
		return near, nil
	}
	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	served := client.NewOver(dial)
	if err := client.Serve[plugin](served, Name, &fakePlugin{mods: mods()}); err != nil {
		t.Fatal(err)
	}
	served.Start(ctx)
	// The service is up once its own call answers.
	if _, err := client.Call[[]Mod](ctx, served, Name, "List", struct{}{}); err != nil {
		t.Fatal(err)
	}
	return dial, served
}

func connect(t *testing.T) *Client {
	t.Helper()
	dial, _ := start(t)
	caller := client.NewOver(dial)
	caller.Start(t.Context())
	return NewClient(caller)
}

func TestListReadsTheModsThePluginSees(t *testing.T) {
	c := connect(t)
	mods, err := c.List(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	if len(mods) != 2 || mods[0].Manifest.Name != "Traffic Tweaks" || !mods[0].Code || mods[0].Order != 2 || mods[0].Stamp != 134096832000000000 ||
		!mods[0].Loaded || mods[0].Path != `tools\TrafficTweaks.wcmod` {
		t.Fatalf("mods %+v", mods)
	}
	if mods[1].Manifest.ID != "" || mods[1].Manifest.Dependencies == nil {
		t.Fatalf("an archives folder has no manifest and empty dependencies, got %+v", mods[1])
	}
}

func TestSetEnabledSwitchesAndReportsWhatFails(t *testing.T) {
	c := connect(t)
	mods, err := c.SetEnabled(context.Background(), `tools\TrafficTweaks.wcmod`, false)
	if err != nil || len(mods) != 2 || mods[0].Enabled {
		t.Fatalf("got %+v, %v", mods, err)
	}
	if _, err := c.SetEnabled(context.Background(), "missing", false); err == nil {
		t.Fatal("switched a mod that is not there")
	}
}

func TestOnChangedGetsWhatThePluginPublishes(t *testing.T) {
	dial, served := start(t)
	listener := client.NewOver(dial)
	got := make(chan []Mod, 1)
	OnChanged(listener, func(m []Mod) { got <- m })
	listener.Start(t.Context())
	// The subscription is in place once a call over the connection answered.
	if _, err := NewClient(listener).List(t.Context()); err != nil {
		t.Fatal(err)
	}
	body, err := msgpack.Marshal(mods())
	if err != nil {
		t.Fatal(err)
	}
	if err := served.Publish(Topic, msgpack.RawMessage(body)); err != nil {
		t.Fatal(err)
	}
	m := <-got
	if len(m) != 2 || m[0].Manifest.ID != "TrafficTweaks" || m[1].Manifest.Dependencies == nil {
		t.Fatalf("published %+v", m)
	}
}
