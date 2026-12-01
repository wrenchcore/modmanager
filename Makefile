# What the mod manager puts into the game's bin folder:
#   WDModManager.asi                  the mod manager, loaded by Ultimate ASI Loader (dinput8.dll)
#
#   make            build it into build/
#   make deps       fetch the third-party code the build needs into VENDOR
#   make test       format, vet and tests of the Go and C parts
#   make dev        install into the game in GAME_DIR
#   make dist       the release for every game: build/dist/WDModManager-setup.exe (NSIS) and WDModManager.zip
#   make clean      remove the builds
#
# C includes are paths from this folder, from the bus module and from the disrupt module (-I.).
ZIG ?= zig
CC_NATIVE ?= cc
GO ?= go
# Not named vendor: the go command would read a vendor folder here as the module's vendored packages.
VENDOR ?= third_party
# cJSON 1.7.18 (https://github.com/DaveGamble/cJSON, MIT), checked out; the plugin reads mod.json with it.
CJSON ?= $(VENDOR)/cjson
# MPack 1.1.1 (https://github.com/ludocode/mpack, MIT), its amalgamation unpacked: the bus's C client encodes with it.
MPACK ?= $(VENDOR)/mpack
MPACK_URL := https://github.com/ludocode/mpack/releases/download/v1.1.1/mpack-amalgamation-1.1.1.tar.gz
MPACK_SRC := $(MPACK)/src/mpack
# Ultimate ASI Loader 10.0.5 (MIT), pinned so a release always ships the same loader.
UAL_URL ?= https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/download/v10.0.5/Ultimate-ASI-Loader-NoPDB_x64.zip
UAL_LICENSE_URL ?= https://raw.githubusercontent.com/ThirteenAG/Ultimate-ASI-Loader/v10.0.5/license

# The bus's C client (native/bus.h) comes from the SDK's bus module at the commit go.mod requires. The .fat reader
# (native/fat.h) comes from the disrupt module at DISRUPT_VERSION, a commit of its main; it is pinned here because no
# Go code imports disrupt, so go.mod cannot hold it.
BUS_MODULE := github.com/wrenchcore/sdk/runtime/bus
DISRUPT_VERSION := v0.0.0-20261130174056-7efb92e5563e
DISRUPT_MODULE := github.com/wrenchcore/disrupt@$(DISRUPT_VERSION)
module_dir = $(shell $(GO) mod download $(1) && $(GO) list -m -f '{{.Dir}}' $(1))
BUS := $(call module_dir,$(BUS_MODULE))
DISRUPT := $(call module_dir,$(DISRUPT_MODULE))

BUILD := build
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2
VERSION := $(shell cat VERSION)
SOURCES := native/launch.c native/plugin.c manifest/native/manifest.c $(DISRUPT)/native/fat.c
HEADERS := $(wildcard native/*.h manifest/native/*.h) $(BUS)/native/bus.h $(DISRUPT)/native/fat.h
ASI := $(BUILD)/WDModManager.asi

.PHONY: all deps test dev dist clean

all: $(ASI)

deps: $(CJSON)/cJSON.h $(MPACK_SRC)/mpack.h

$(CJSON)/cJSON.h:
	rm -rf $(CJSON)
	git clone -q --branch v1.7.18 https://github.com/DaveGamble/cJSON.git $(CJSON)

$(MPACK_SRC)/mpack.h:
	rm -rf $(MPACK) && mkdir -p $(MPACK)
	curl -fsSL $(MPACK_URL) | tar xz -C $(MPACK) --strip-components 1

# Built apart, without -Werror: the libraries are not ours to keep warning-free.
$(BUILD)/cjson.o: $(CJSON)/cJSON.c $(CJSON)/cJSON.h
	@mkdir -p $(BUILD)
	$(ZIG) cc -target x86_64-windows-gnu -O2 -w -c $(CJSON)/cJSON.c -o $@

# The bus module's make lib, with its build and MPack redirected here: the module cache is read-only. The archive
# holds MPack too.
BUS_LIB := $(BUILD)/bus-client/bus.a
$(BUS_LIB): $(BUS)/native/bus.c $(BUS)/native/bus_pipe.c $(BUS)/native/bus.h $(MPACK_SRC)/mpack.h
	$(MAKE) -C $(BUS) lib BUILD=$(abspath $(BUILD)/bus-client) VENDOR=$(abspath $(VENDOR))

$(ASI): $(SOURCES) $(HEADERS) $(BUILD)/cjson.o $(BUS_LIB) VERSION
	$(ZIG) cc -target x86_64-windows-gnu $(CFLAGS) -shared -I. -I$(BUS) -I$(DISRUPT) -I$(CJSON) -I$(MPACK_SRC) \
		-DWDMODMANAGER_VERSION='"$(VERSION)"' -o $@ $(SOURCES) $(BUILD)/cjson.o $(BUS_LIB) -luser32 -lversion

$(BUILD)/native/cjson.o: $(CJSON)/cJSON.c $(CJSON)/cJSON.h
	@mkdir -p $(BUILD)/native
	$(CC_NATIVE) -O2 -w -fsanitize=address,undefined -c $(CJSON)/cJSON.c -o $@

$(BUILD)/manifest_test: manifest/native/tests/manifest_test.c manifest/native/manifest.c manifest/native/manifest.h \
		$(BUILD)/native/cjson.o
	$(CC_NATIVE) $(CFLAGS) -I$(CJSON) -I. -fsanitize=address,undefined -o $@ manifest/native/tests/manifest_test.c \
		manifest/native/manifest.c $(BUILD)/native/cjson.o

# The plugin itself runs only in the game; building it checks that its Windows code still compiles. The bus client and
# the .fat reader are tested in their own repositories.
test: $(ASI) $(BUILD)/manifest_test
	test -z "$$(gofmt -l .)"
	$(GO) vet ./...
	GOOS=windows GOARCH=amd64 $(GO) vet ./...
	$(GO) test -race ./...
	$(BUILD)/manifest_test manifest/testdata/manifests.json

# The plugin is read at launch: install with the game closed.
dev: all
	@test -n "$(GAME_DIR)" || (echo "Set GAME_DIR to the game's folder" && exit 1)
	@cmp -s $(ASI) "$(GAME_DIR)/bin/WDModManager.asi" || cp -v $(ASI) "$(GAME_DIR)/bin/"

$(BUILD)/ual/dinput8.dll:
	@mkdir -p $(BUILD)/ual
	curl -fsSL -o $(BUILD)/ual/loader.zip $(UAL_URL)
	curl -fsSL -o $(BUILD)/ual/LICENSE $(UAL_LICENSE_URL)
	unzip -o -q $(BUILD)/ual/loader.zip -d $(BUILD)/ual

# Two forms of one release for every game; the plugin finds the game by its executable. WDModManager-setup.exe, the
# one players are pointed to, finds the game's folder and registers an uninstaller; WDModManager.zip unpacks into the
# game's folder, everything going into bin.
# makensis 3.13 aborts with std::bad_alloc under the C locale, which shells without LANG have: it runs under UTF-8.
MAKENSIS ?= makensis
dist: all $(BUILD)/ual/dinput8.dll
	rm -rf $(BUILD)/dist
	mkdir -p $(BUILD)/dist/bin
	{ echo "Watch Dogs Mod Manager"; echo; cat LICENSE; \
	  echo; echo "cJSON, built into WDModManager.asi"; echo; cat $(CJSON)/LICENSE; \
	  echo; echo "MPack, built into WDModManager.asi"; echo; cat $(MPACK)/LICENSE; \
	  echo; echo "Ultimate ASI Loader, dinput8.dll"; echo; cat $(BUILD)/ual/LICENSE; } > $(BUILD)/LICENSES.txt
	cp $(ASI) $(BUILD)/ual/dinput8.dll $(BUILD)/dist/bin/
	cp $(BUILD)/LICENSES.txt $(BUILD)/dist/WDModManager-LICENSES.txt
	cd $(BUILD)/dist && zip -q -r WDModManager.zip bin WDModManager-LICENSES.txt
	LC_ALL=en_US.UTF-8 $(MAKENSIS) -V2 -DVERSION=$(VERSION) -DBUILD="$(abspath $(BUILD))" -DOUT="$(abspath $(BUILD)/dist/WDModManager-setup.exe)" \
		installer/installer.nsi

clean:
	rm -rf $(BUILD)
