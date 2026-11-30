# make, make install; make check: the tests with sanitizers; make fuzz: the fuzzers (clang), FUZZ_SECONDS long each
CFLAGS ?= -O2 -g
CXXFLAGS ?= -O2 -g
PKG_CONFIG ?= pkg-config
CLANG ?= clang
BUILD ?= build
PROTOCOL ?= ../protocol
FUZZ_SECONDS ?= 60
WARN = -Wall -Wextra
LARGE = -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64
override CXXFLAGS += -std=gnu++17 $(LARGE) $(WARN) -Isrc -I$(PROTOCOL)
override CFLAGS += -std=gnu11 $(LARGE) $(WARN)
SAN = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
ARCHIVE = $(shell $(PKG_CONFIG) --cflags --libs libarchive)
SYSTEMD = $(shell $(PKG_CONFIG) --cflags --libs libsystemd)

PROTO = $(BUILD)/wm_cbor.o $(BUILD)/wm_frame.o $(BUILD)/wm_stream.o
COMMON = src/util.cpp src/jobs.cpp src/opkgdb.cpp src/ipk.cpp src/sha256.cpp
SERVER = $(COMMON) src/server.cpp src/store.cpp
MAIN = src/main.cpp src/streams.cpp
DEPS = $(wildcard src/*.h) $(wildcard tests/*.h) $(wildcard $(PROTOCOL)/*.h) Makefile

all: $(BUILD)/watch-packaged $(BUILD)/watch-package-job $(BUILD)/watch-wallpaper

$(BUILD)/%.o: $(PROTOCOL)/%.c $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/watch-packaged: $(MAIN) $(SERVER) $(PROTO) $(DEPS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(MAIN) $(SERVER) $(PROTO) $(SYSTEMD) $(ARCHIVE)

$(BUILD)/watch-package-job: src/job.cpp src/runner.cpp $(COMMON) $(DEPS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ src/job.cpp src/runner.cpp $(COMMON) $(ARCHIVE)

$(BUILD)/watch-wallpaper: src/wallpaper.cpp src/util.cpp $(DEPS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ src/wallpaper.cpp src/util.cpp

$(BUILD)/san/%.o: $(PROTOCOL)/%.c $(DEPS)
	@mkdir -p $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN) -c -o $@ $<

SANPROTO = $(BUILD)/san/wm_cbor.o $(BUILD)/san/wm_frame.o $(BUILD)/san/wm_stream.o

$(BUILD)/test-%: tests/test-%.cpp src/runner.cpp $(SERVER) $(SANPROTO) $(DEPS)
	$(CXX) $(CXXFLAGS) $(SAN) -o $@ $< src/runner.cpp $(SERVER) $(SANPROTO) $(ARCHIVE)

# The programs themselves, for tests/system.sh
$(BUILD)/san/watch-%: $(BUILD)/watch-% $(SANPROTO)
	$(CXX) $(CXXFLAGS) $(SAN) -o $@ $(if $(findstring packaged,$@),$(MAIN) $(SERVER) $(SANPROTO) $(SYSTEMD) $(ARCHIVE),$(if \
		$(findstring wallpaper,$@),src/wallpaper.cpp src/util.cpp,src/job.cpp src/runner.cpp $(COMMON) $(ARCHIVE)))

check: $(BUILD)/test-units $(BUILD)/test-server $(BUILD)/test-job
	$(BUILD)/test-units
	$(BUILD)/test-server
	$(BUILD)/test-job

# In throwaway containers with opkg, systemd, D-Bus, python3-dbus and python3-cbor2
check-system:
	tests/system.sh $(IMAGE)

$(BUILD)/fuzz-%: tests/fuzz-%.cpp $(SERVER) $(DEPS)
	@mkdir -p $(BUILD)/fuzz
	for f in wm_cbor wm_frame; do $(CLANG) -O1 -g -fsanitize=fuzzer-no-link,address,undefined -c -o $(BUILD)/fuzz/$$f.o $(PROTOCOL)/$$f.c || exit; done
	$(CLANG)++ $(CXXFLAGS) -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -o $@ $< $(SERVER) $(BUILD)/fuzz/wm_cbor.o $(BUILD)/fuzz/wm_frame.o $(ARCHIVE)

fuzz: $(BUILD)/fuzz-server $(BUILD)/fuzz-package
	for f in server package; do mkdir -p $(BUILD)/corpus-$$f; $(BUILD)/fuzz-$$f -max_total_time=$(FUZZ_SECONDS) -max_len=16384 -print_final_stats=1 $(BUILD)/corpus-$$f || exit; done

install: all
	install -d $(DESTDIR)/usr/libexec $(DESTDIR)/usr/lib/systemd/system
	install -m 0755 $(BUILD)/watch-packaged $(BUILD)/watch-package-job $(BUILD)/watch-wallpaper $(DESTDIR)/usr/libexec
	install -m 0644 data/watch-packaged.service data/watch-package-job.service data/watch-wallpaper.service $(DESTDIR)/usr/lib/systemd/system

clean:
	rm -rf $(BUILD)

.PHONY: all check check-system fuzz install clean
.SECONDARY:
