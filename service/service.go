// Package service is the Go client of the mod manager's service on the bus, which the plugin serves
// (serve_modmanager in native/plugin.c), for a mod that manages the others, such as a mod list in a menu. It also
// tells a program the mod manager started where the game is (GameDir).
//
// The service is named "modmanager"; arguments and results are msgpack with the json tags as field names:
//
//	List        {}                                  the mods, sorted by folder name
//	SetEnabled  {"folder": string, "enabled": bool}  the mods, once the mod's program started or stopped
//
// Each mod is a Mod. The plugin leaves manifest out for a folder without a readable mod.json; the client gives such a
// mod empty dependencies, and an answer with no mods an empty list, never nil. Turning a mod off writes the file
// disabled into its folder; turning it on removes that file and a ! in front of the folder's name. The choice lasts
// across launches, and the mod's game files follow it at the next launch.
package service

import (
	"context"
	"fmt"
	"os"

	"github.com/wrenchcore/modmanager/manifest"
	"github.com/wrenchcore/sdk/runtime/bus/client"
)

// GameDirVariable names the environment variable that holds the game's folder; the mod manager sets it for the
// programs it starts (native/launch.h).
const GameDirVariable = "WDMODMANAGER_GAME_DIR"

// Name is the mod manager's service name on the bus.
const Name = "modmanager"

// GameDir is the folder of the installed game, for a program the mod manager started.
func GameDir() (string, error) {
	game := os.Getenv(GameDirVariable)
	if game == "" {
		return "", fmt.Errorf("modmanager: %s is not set; programs the mod manager starts have it", GameDirVariable)
	}
	return game, nil
}

// Mod is one folder of the mods folder, as the mod manager sees it.
type Mod struct {
	// Folder is the folder's name, which SetEnabled takes.
	Folder string `json:"folder"`
	// Manifest is the mod's mod.json, its zero value for a folder without one or with one that cannot be read.
	Manifest manifest.Manifest `json:"manifest"`
	// Enabled is the mod's switch.
	Enabled bool `json:"enabled"`
	// Refused is why the mod manager does not load the mod although it is on, empty while it loads.
	Refused string `json:"refused"`
	// Archive is set when the mod brings game files, Loaded when they are in this launch's game; a switch changes
	// them only from the next launch.
	Archive bool `json:"archive"`
	Loaded  bool `json:"loaded"`
	// Running is set while the mod's program runs.
	Running bool `json:"running"`
}

// Client calls the mod manager over a connection to the bus.
type Client struct {
	conn *client.Conn
}

// NewClient returns a client that calls over c.
func NewClient(c *client.Conn) *Client { return &Client{conn: c} }

// List returns every folder of the mods folder, sorted by name; empty, not nil, when there is none.
func (c *Client) List(ctx context.Context) ([]Mod, error) {
	mods, err := client.Call[[]Mod](ctx, c.conn, Name, "List", struct{}{})
	return normalized(mods), err
}

// SetEnabled turns the mod in folder on or off and returns the mods once the mod manager started or stopped its
// program.
func (c *Client) SetEnabled(ctx context.Context, folder string, on bool) ([]Mod, error) {
	mods, err := client.Call[[]Mod](ctx, c.conn, Name, "SetEnabled", struct {
		Folder  string `json:"folder"`
		Enabled bool   `json:"enabled"`
	}{folder, on})
	return normalized(mods), err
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
