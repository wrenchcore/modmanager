// Tests of the client against a stand-in for the plugin served on a real router, every connection dialled over an
// in-memory pipe. The stand-in answers with the mods as native/plugin.c writes them: a mod with mod.json and an
// archive mod whose folder has none, sent without a manifest.
//
//	game dir     GameDir fails without WDMODMANAGER_GAME_DIR and returns it when set
//	list         List decodes every field, and gives the archive mod an empty manifest with empty dependencies
//	set enabled  SetEnabled returns the switched list; a folder the plugin does not have fails

package service

import (
	"context"
	"errors"
	"io"
	"net"
	"path/filepath"
	"testing"

	"github.com/wrenchcore/sdk/runtime/bus/client"
	"github.com/wrenchcore/sdk/runtime/bus/router"
)

func TestGameDirComesFromTheModManager(t *testing.T) {
	t.Setenv(GameDirVariable, "")
	if _, err := GameDir(); err == nil {
		t.Fatal("no error without the game's folder")
	}
	game := filepath.Join(t.TempDir(), "game")
	t.Setenv(GameDirVariable, game)
	if dir, err := GameDir(); err != nil || dir != game {
		t.Fatalf("got %q, %v", dir, err)
	}
}

// plugin is what native/plugin.c serves, with the mods as it writes them: a folder without mod.json has no manifest.
type plugin interface {
	List(ctx context.Context, in struct{}) ([]map[string]any, error)
	SetEnabled(ctx context.Context, in struct {
		Folder  string `json:"folder"`
		Enabled bool   `json:"enabled"`
	}) ([]map[string]any, error)
}

type fakePlugin struct{ mods []map[string]any }

func (p *fakePlugin) List(context.Context, struct{}) ([]map[string]any, error) { return p.mods, nil }

func (p *fakePlugin) SetEnabled(_ context.Context, in struct {
	Folder  string `json:"folder"`
	Enabled bool   `json:"enabled"`
}) ([]map[string]any, error) {
	for _, m := range p.mods {
		if m["folder"] == in.Folder {
			m["enabled"] = in.Enabled
			return p.mods, nil
		}
	}
	return nil, errors.New("no mod in " + in.Folder)
}

func connect(t *testing.T) *Client {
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
	p := &fakePlugin{mods: []map[string]any{
		{"folder": "TrafficTweaks", "enabled": true, "refused": "", "archive": true, "loaded": true, "running": true,
			"manifest": map[string]any{"id": "TrafficTweaks", "name": "Traffic Tweaks", "version": "1.2.0", "sdk": "0.1",
				"dependencies": []string{}}},
		{"folder": "old", "enabled": true, "refused": "", "archive": true, "loaded": true, "running": false},
	}}
	if err := client.Serve[plugin](served, Name, p); err != nil {
		t.Fatal(err)
	}
	served.Start(ctx)
	// The service is up once its own call answers.
	if _, err := client.Call[[]Mod](ctx, served, Name, "List", struct{}{}); err != nil {
		t.Fatal(err)
	}
	caller := client.NewOver(dial)
	caller.Start(ctx)
	return NewClient(caller)
}

func TestListReadsTheModsThePluginSees(t *testing.T) {
	c := connect(t)
	mods, err := c.List(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	if len(mods) != 2 || mods[0].Manifest.Name != "Traffic Tweaks" || !mods[0].Running || !mods[0].Loaded {
		t.Fatalf("mods %+v", mods)
	}
	if mods[1].Manifest.ID != "" || mods[1].Manifest.Dependencies == nil {
		t.Fatalf("an archive mod has no manifest and empty dependencies, got %+v", mods[1])
	}
}

func TestSetEnabledSwitchesAndReportsWhatFails(t *testing.T) {
	c := connect(t)
	mods, err := c.SetEnabled(context.Background(), "TrafficTweaks", false)
	if err != nil || len(mods) != 2 || mods[0].Enabled {
		t.Fatalf("got %+v, %v", mods, err)
	}
	if _, err := c.SetEnabled(context.Background(), "missing", false); err == nil {
		t.Fatal("switched a mod that is not there")
	}
}
