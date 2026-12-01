// Package service is the Go client of the mod manager's service on the bus, which the plugin serves
// (serve_modmanager in native/plugin.c): for the SDK's host, which runs the mods' code, and for a mod list in a menu.
//
// The service is named "modmanager"; arguments and results are msgpack with the json tags as field names:
//
//	List        {}                                the mods, sorted by path
//	SetEnabled  {"path": string, "enabled": bool}  the mods, once the mod manager scanned the mods folder again
//
// Each mod is a Mod. The plugin leaves manifest out for a mod without a readable mod.json; the client gives such a
// mod empty dependencies, and an answer with no mods an empty list, never nil. The plugin publishes the same list on
// the topic "modmanager" whenever a scan, every second, finds it changed (OnChanged).
//
// Turning a package off puts a ! in front of its file's name; turning a folder of archives off writes the file
// disabled into it. Turning a mod on undoes either. The choice lasts across launches; a mod's code follows it at
// once, its game files at the next launch.
package service

import (
	"context"
	"log"

	"github.com/wrenchcore/modmanager/manifest"
	"github.com/wrenchcore/sdk/runtime/bus/client"
)

// Name is the mod manager's service name on the bus, and Topic the topic it publishes the mods on.
const (
	Name  = "modmanager"
	Topic = "modmanager"
)

// Mod is one mod of the mods folder: a package, <name>.wcmod, or a folder of .fat archives.
type Mod struct {
	// Path is the mod's path from the mods folder, with \, which SetEnabled takes.
	Path string `json:"path"`
	// Manifest is the mod's mod.json, its zero value for a mod without one or with one that cannot be read.
	Manifest manifest.Manifest `json:"manifest"`
	// Enabled is the mod's switch.
	Enabled bool `json:"enabled"`
	// Refused is why the mod manager does not load the mod although it is on, empty while it loads.
	Refused string `json:"refused"`
	// Archive is set when the mod brings game files, Loaded when they are in this launch's game; a switch changes
	// them only from the next launch.
	Archive bool `json:"archive"`
	Loaded  bool `json:"loaded"`
	// Code is set when the package holds mod.wasm, which the SDK's host runs while the mod loads.
	Code bool `json:"code"`
	// Order is the mod's place in the load order, from 1; 0 for a mod that does not load.
	Order int `json:"order"`
	// Stamp is the package's last write time as Windows keeps it, 0 for a folder; it changes when a package is
	// replaced under the same path.
	Stamp uint64 `json:"stamp"`
}

// Client calls the mod manager over a connection to the bus.
type Client struct {
	conn *client.Conn
}

// NewClient returns a client that calls over c.
func NewClient(c *client.Conn) *Client { return &Client{conn: c} }

// List returns every mod of the mods folder, sorted by path; empty, not nil, when there is none.
func (c *Client) List(ctx context.Context) ([]Mod, error) {
	mods, err := client.Call[[]Mod](ctx, c.conn, Name, "List", struct{}{})
	return normalized(mods), err
}

// SetEnabled turns the mod at path on or off and returns the mods once the mod manager scanned them again.
func (c *Client) SetEnabled(ctx context.Context, path string, on bool) ([]Mod, error) {
	mods, err := client.Call[[]Mod](ctx, c.conn, Name, "SetEnabled", struct {
		Path    string `json:"path"`
		Enabled bool   `json:"enabled"`
	}{path, on})
	return normalized(mods), err
}

// OnChanged runs fn with the mods each time the mod manager publishes them; subscribe before conn starts. A
// connection made later misses what was published before it: call List once it is up.
func OnChanged(conn *client.Conn, fn func([]Mod)) {
	conn.Subscribe(Topic, func(decode func(any) error) {
		var mods []Mod
		if err := decode(&mods); err != nil {
			log.Printf("modmanager: the mods it published: %v", err)
			return
		}
		fn(normalized(mods))
	})
}

// normalized gives a mod without mod.json, which the plugin sends without a manifest, empty dependencies.
func normalized(mods []Mod) []Mod {
	if mods == nil {
		return []Mod{}
	}
	for i := range mods {
		if mods[i].Manifest.Dependencies == nil {
			mods[i].Manifest.Dependencies = []string{}
		}
	}
	return mods
}
