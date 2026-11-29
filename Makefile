# What the mod manager puts into the game's bin folder:
#   WDModManager.asi                  the mod manager, loaded by Ultimate ASI Loader (dinput8.dll)
#
#   make            build it into build/
#   make bus        build/bus.a, the bus's C side with MPack, for other plugins
#   make deps       fetch the third-party code the build needs into VENDOR
#   make test       format, vet and tests of the Go and C parts
#   make dev        install into the game in GAME_DIR
#   make dist       the release for every game: build/dist/WDModManager-setup.exe (NSIS) and WDModManager.zip
#   make clean      remove the builds
#
# Every C include is a path from this folder (-I.).
ZIG ?= zig
CC_NATIVE ?= cc
GO ?= go
# Not named vendor: the go command would read a vendor folder here as the module's vendored packages.
VENDOR ?= third_party
# cJSON 1.7.18 (https://github.com/DaveGamble/cJSON, MIT), checked out; the plugin reads mod.json with it.
CJSON ?= $(VENDOR)/cjson
# MPack 1.1.1 (https://github.com/ludocode/mpack, MIT), its amalgamation unpacked: the C side of the bus encodes with it.
MPACK ?= $(VENDOR)/mpack
MPACK_URL := https://github.com/ludocode/mpack/releases/download/v1.1.1/mpack-amalgamation-1.1.1.tar.gz
MPACK_SRC := $(MPACK)/src/mpack
# Ultimate ASI Loader 10.0.5 (MIT), pinned so a release always ships the same loader.
UAL_URL ?= https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/download/v10.0.5/Ultimate-ASI-Loader-NoPDB_x64.zip
UAL_LICENSE_URL ?= https://raw.githubusercontent.com/ThirteenAG/Ultimate-ASI-Loader/v10.0.5/license

BUILD := build
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2
VERSION := $(shell cat VERSION)
BUS_C := bus/native/bus.c bus/native/bus_pipe.c
SOURCES := native/fat.c native/launch.c native/plugin.c manifest/native/manifest.c $(BUS_C)
HEADERS := $(wildcard native/*.h manifest/native/*.h bus/native/*.h)
ASI := $(BUILD)/WDModManager.asi

.PHONY: all deps test dev dist clean bus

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

$(BUILD)/mpack.o: $(MPACK_SRC)/mpack.c $(MPACK_SRC)/mpack.h
	@mkdir -p $(BUILD)
	$(ZIG) cc -target x86_64-windows-gnu -O2 -w -c $(MPACK_SRC)/mpack.c -o $@

$(ASI): $(SOURCES) $(HEADERS) $(BUILD)/cjson.o $(BUILD)/mpack.o VERSION
	$(ZIG) cc -target x86_64-windows-gnu $(CFLAGS) -shared -I. -I$(CJSON) -I$(MPACK_SRC) \
		-DWDMODMANAGER_VERSION='"$(VERSION)"' -o $@ $(SOURCES) $(BUILD)/cjson.o $(BUILD)/mpack.o -luser32

# The C side of the bus with MPack, for other plugins in the game, such as Wrenchcore SDK's overlay, which build with
# -I<this folder> -I$(MPACK_SRC).
BUS_LIB := $(BUILD)/bus.a
bus: $(BUS_LIB)
$(BUS_LIB): $(BUS_C) bus/native/bus.h $(BUILD)/mpack.o
	@mkdir -p $(BUILD)/bus
	for src in $(BUS_C); do \
		$(ZIG) cc -target x86_64-windows-gnu $(CFLAGS) -I. -I$(MPACK_SRC) -c $$src -o $(BUILD)/bus/$$(basename $$src .c).o || exit 1; \
	done
	$(ZIG) ar rcs $@ $(BUILD)/bus/*.o $(BUILD)/mpack.o


$(BUILD)/fat_test: native/tests/fat_test.c native/fat.c native/fat.h
	@mkdir -p $(BUILD)
	$(CC_NATIVE) $(CFLAGS) -I. -fsanitize=address,undefined -o $@ native/tests/fat_test.c native/fat.c

$(BUILD)/native/cjson.o: $(CJSON)/cJSON.c $(CJSON)/cJSON.h
	@mkdir -p $(BUILD)/native
	$(CC_NATIVE) -O2 -w -fsanitize=address,undefined -c $(CJSON)/cJSON.c -o $@

$(BUILD)/native/mpack.o: $(MPACK_SRC)/mpack.c $(MPACK_SRC)/mpack.h
	@mkdir -p $(BUILD)/native
	$(CC_NATIVE) -O2 -w -fsanitize=address,undefined -c $(MPACK_SRC)/mpack.c -o $@

$(BUILD)/manifest_test: manifest/native/tests/manifest_test.c manifest/native/manifest.c manifest/native/manifest.h \
		$(BUILD)/native/cjson.o
	$(CC_NATIVE) $(CFLAGS) -I$(CJSON) -I. -fsanitize=address,undefined -o $@ manifest/native/tests/manifest_test.c \
		manifest/native/manifest.c $(BUILD)/native/cjson.o

$(BUILD)/bus_test: bus/native/tests/bus_test.c bus/native/bus.c bus/native/bus.h $(BUILD)/native/mpack.o
	$(CC_NATIVE) $(CFLAGS) -I$(MPACK_SRC) -I. -fsanitize=address,undefined -o $@ bus/native/tests/bus_test.c \
		bus/native/bus.c $(BUILD)/native/mpack.o

# The plugin itself runs only in the game; building it checks that its Windows code still compiles.
test: $(ASI) $(BUILD)/fat_test $(BUILD)/manifest_test $(BUILD)/bus_test
	test -z "$$(gofmt -l .)"
	$(GO) vet ./...
	GOOS=windows GOARCH=amd64 $(GO) vet ./...
	$(GO) test -race ./...
	$(BUILD)/fat_test
	$(BUILD)/manifest_test manifest/testdata/manifests.json
	$(BUILD)/bus_test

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
