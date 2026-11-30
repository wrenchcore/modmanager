// Package manifest reads, checks and writes mod.json, the file that makes a folder of mods a mod made with Wrenchcore
// SDK: what its program is called, what SDK it needs and which mods load before it. The plugin applies the same rules
// with the same messages in manifest/native/manifest.c; both pass testdata/manifests.json.
//
// mod.json is one JSON object, optionally after a UTF-8 byte order mark that Windows editors write:
//
//	id            string    1 to 64 of A-Z a-z 0-9 _ -, compared without case; the program is <id>.exe
//	name          string    what players read, not empty
//	version       string    MAJOR.MINOR.PATCH
//	sdk           string    MAJOR.MINOR of the SDK the mod was built for
//	dependencies  [string]  optional: ids of the mods that load first; read as [] when left out
//
// A number is 0 or 1 to 9 digits without a leading zero, so the plugin reads it into an int too. Any other field, or
// a field of another type, is refused; a repeated field keeps its last value, as encoding/json does. Parse reports
// every problem, one per line, the first being the message the plugin gives.
//
// Compatible holds the SDK rule: a mod runs on an SDK with the same major and an equal or later minor. Write puts
// dependencies down as an array even when there are none.
package manifest

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
)

// File is the manifest's name in a mod's folder.
const File = "mod.json"

// Manifest is the content of mod.json.
type Manifest struct {
	// ID names the mod's program, <ID>.exe, and its archive: 1 to 64 letters, digits, _ or -. Ids compare without case.
	ID string `json:"id"`
	// Name is what players read.
	Name string `json:"name"`
	// Version is MAJOR.MINOR.PATCH.
	Version string `json:"version"`
	// SDK is the MAJOR.MINOR of the Wrenchcore SDK the mod was built for.
	SDK string `json:"sdk"`
	// Dependencies are the ids of the mods that must load before this one; never nil once read.
	Dependencies []string `json:"dependencies"`
}

// A number has at most 9 digits, so the mod manager reads it into an int as well.
const number = `(0|[1-9][0-9]{0,8})`

var (
	idPattern      = regexp.MustCompile(`^[A-Za-z0-9_-]{1,64}$`)
	versionPattern = regexp.MustCompile(`^` + number + `\.` + number + `\.` + number + `$`)
	sdkPattern     = regexp.MustCompile(`^` + number + `\.` + number + `$`)
)

// Windows editors may save mod.json with a UTF-8 byte order mark.
var bom = []byte("\xef\xbb\xbf")

var fields = []string{"id", "name", "version", "sdk", "dependencies"}

// Read reads and checks dir/mod.json.
func Read(dir string) (Manifest, error) {
	data, err := os.ReadFile(filepath.Join(dir, File))
	if err != nil {
		return Manifest{}, err
	}
	return Parse(data)
}

// Parse reads the text of mod.json and checks it as Validate does. Only the fields of Manifest are allowed;
// dependencies may be left out.
func Parse(data []byte) (Manifest, error) {
	var raw map[string]any
	// The plugin's JSON reader says no more than this, and both give one message for one manifest.
	if err := json.Unmarshal(bytes.TrimPrefix(data, bom), &raw); err != nil || raw == nil {
		return Manifest{}, errors.New("not a JSON object")
	}
	keys := make([]string, 0, len(raw))
	for key := range raw {
		keys = append(keys, key)
	}
	slices.Sort(keys)
	m := Manifest{Dependencies: []string{}}
	var problems []error
	for _, key := range keys {
		value := raw[key]
		var err error
		switch key {
		case "id":
			err = text(value, &m.ID)
		case "name":
			err = text(value, &m.Name)
		case "version":
			err = text(value, &m.Version)
		case "sdk":
			err = text(value, &m.SDK)
		case "dependencies":
			err = texts(value, &m.Dependencies)
		default:
			err = errors.New("unknown field; mod.json holds " + strings.Join(fields, ", "))
		}
		if err != nil {
			problems = append(problems, fmt.Errorf("%s: %w", key, err))
		}
	}
	if len(problems) > 0 {
		return Manifest{}, errors.Join(problems...)
	}
	return m, m.Validate()
}

func text(value any, out *string) error {
	s, ok := value.(string)
	if !ok {
		return errors.New("must be a string")
	}
	*out = s
	return nil
}

func texts(value any, out *[]string) error {
	list, ok := value.([]any)
	if !ok {
		return errors.New("must be an array of mod ids")
	}
	for _, item := range list {
		s, ok := item.(string)
		if !ok {
			return errors.New("must be an array of mod ids")
		}
		*out = append(*out, s)
	}
	return nil
}

// Validate returns every rule the manifest breaks, nil when it keeps them all.
func (m Manifest) Validate() error {
	var problems []error
	if !idPattern.MatchString(m.ID) {
		problems = append(problems, errors.New("id: must be 1 to 64 letters, digits, _ or -"))
	}
	if m.Name == "" {
		problems = append(problems, errors.New("name: must not be empty"))
	}
	if !versionPattern.MatchString(m.Version) {
		problems = append(problems, errors.New("version: must be MAJOR.MINOR.PATCH, such as 1.0.0"))
	}
	if !sdkPattern.MatchString(m.SDK) {
		problems = append(problems, errors.New("sdk: must be the MAJOR.MINOR of the SDK, such as 0.1"))
	}
	seen := map[string]bool{}
	for _, dependency := range m.Dependencies {
		key := strings.ToLower(dependency)
		switch {
		case !idPattern.MatchString(dependency):
			problems = append(problems, fmt.Errorf("dependencies: %q is not a mod id", dependency))
		case strings.EqualFold(dependency, m.ID):
			problems = append(problems, errors.New("dependencies: a mod cannot need itself"))
		case seen[key]:
			problems = append(problems, fmt.Errorf("dependencies: %s is listed twice", dependency))
		}
		seen[key] = true
	}
	return errors.Join(problems...)
}

// Compatible returns why Wrenchcore SDK sdkVersion (MAJOR.MINOR.PATCH) cannot run the mod, nil when it can: the majors are
// equal and the mod's minor is not above the SDK's.
func (m Manifest) Compatible(sdkVersion string) error {
	parts := versionPattern.FindStringSubmatch(sdkVersion)
	if parts == nil {
		return fmt.Errorf("Wrenchcore SDK version %q is not MAJOR.MINOR.PATCH", sdkVersion)
	}
	wanted := sdkPattern.FindStringSubmatch(m.SDK)
	if wanted == nil {
		return fmt.Errorf("sdk: %q is not MAJOR.MINOR", m.SDK)
	}
	major, minor := atoi(parts[1]), atoi(parts[2])
	if atoi(wanted[1]) != major || atoi(wanted[2]) > minor {
		return fmt.Errorf("sdk: made for Wrenchcore SDK %s, which Wrenchcore SDK %s does not run; it runs mods made for %d.0 to %d.%d",
			m.SDK, sdkVersion, major, major, minor)
	}
	return nil
}

// The patterns allow only up to 9 digits.
func atoi(s string) int {
	n, _ := strconv.Atoi(s)
	return n
}

// Write writes the manifest to dir/mod.json, its dependencies as an array even when there are none.
func (m Manifest) Write(dir string) error {
	if m.Dependencies == nil {
		m.Dependencies = []string{}
	}
	data, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(filepath.Join(dir, File), append(data, '\n'), 0o644)
}
