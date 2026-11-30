// Tests of mod.json's rules. The shared cases come from testdata/manifests.json, which manifest/native/tests reads too,
// so the Go package and the plugin agree message for message; the rest are written on the spot:
//
//	shared cases   every manifest gives exactly its case's error as the first line, none when it is valid; every
//	               sdk and SDK version pair gives its compatibility error
//	dependencies   left out, they read as an empty list, never nil
//	every problem  a manifest breaking several rules names each field on a line of its own
//	write          an empty dependency list is written as [] and reads back

package manifest

import (
	"encoding/json"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"testing"
)

// cases is testdata/manifests.json, which the plugin's tests read too. A case without an error is valid; one with an
// error gives exactly it, as the first line of the Go error and as the plugin's only message.
type cases struct {
	Manifests []struct {
		About string `json:"about"`
		Text  string `json:"text"`
		Error string `json:"error"`
	} `json:"manifests"`
	Compatibility []struct {
		SDK   string `json:"sdk"`
		On    string `json:"on"`
		Error string `json:"error"`
	} `json:"compatibility"`
}

// firstLine is the first problem of err, "" for none.
func firstLine(err error) string {
	if err == nil {
		return ""
	}
	return strings.SplitN(err.Error(), "\n", 2)[0]
}

func readCases(t *testing.T) cases {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("testdata", "manifests.json"))
	if err != nil {
		t.Fatal(err)
	}
	var c cases
	if err := json.Unmarshal(data, &c); err != nil {
		t.Fatal(err)
	}
	return c
}

func TestParseFollowsTheSharedCases(t *testing.T) {
	for _, c := range readCases(t).Manifests {
		_, err := Parse([]byte(c.Text))
		if got := firstLine(err); got != c.Error {
			t.Errorf("%s: got %q, want %q", c.About, got, c.Error)
		}
	}
}

func TestCompatibleFollowsTheSharedCases(t *testing.T) {
	for _, c := range readCases(t).Compatibility {
		err := Manifest{SDK: c.SDK}.Compatible(c.On)
		if got := firstLine(err); got != c.Error {
			t.Errorf("sdk %s on %s: got %q, want %q", c.SDK, c.On, got, c.Error)
		}
	}
}

func TestLeftOutDependenciesReadAsEmpty(t *testing.T) {
	m, err := Parse([]byte(`{"id": "A", "name": "A", "version": "1.0.0", "sdk": "0.1"}`))
	if err != nil {
		t.Fatal(err)
	}
	if m.Dependencies == nil || len(m.Dependencies) != 0 {
		t.Fatalf("dependencies %#v, want an empty slice", m.Dependencies)
	}
}

func TestParseReportsEveryProblem(t *testing.T) {
	_, err := Parse([]byte(`{"id": "a b", "name": "", "version": "1", "sdk": "0.1"}`))
	for _, field := range []string{"id: ", "name: ", "version: "} {
		if err == nil || !regexp.MustCompile(`(?m)^`+field).MatchString(err.Error()) {
			t.Errorf("error %v does not name %s", err, field)
		}
	}
}

func TestWriteKeepsEmptyDependenciesAnArray(t *testing.T) {
	dir := t.TempDir()
	if err := (Manifest{ID: "A", Name: "A", Version: "1.0.0", SDK: "0.1"}).Write(dir); err != nil {
		t.Fatal(err)
	}
	data, err := os.ReadFile(filepath.Join(dir, File))
	if err != nil {
		t.Fatal(err)
	}
	if !regexp.MustCompile(`"dependencies": \[\]`).Match(data) {
		t.Fatalf("mod.json is %s", data)
	}
	m, err := Read(dir)
	if err != nil || m.ID != "A" {
		t.Fatalf("read back %+v, %v", m, err)
	}
}
