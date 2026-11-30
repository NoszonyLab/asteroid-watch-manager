# make, make install; make check: the tests with sanitizers
CFLAGS ?= -O2 -g
BUILD ?= build
PROTOCOL ?= ../protocol
override CFLAGS += -std=gnu11 -Wall -Wextra -Wshadow -I$(PROTOCOL)
SAN = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
SRC = src/bridge.c $(PROTOCOL)/wm_stream.c
DEPS = $(SRC) $(PROTOCOL)/wm_stream.h Makefile

all: $(BUILD)/watch-bridge

$(BUILD)/watch-bridge: $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC)

# With its sockets in the directory it is started in
$(BUILD)/test-bridge: $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(SAN) -DSETTINGS_SOCKET='"settings"' -DFILES_SOCKET='"files"' -DIDLE_MS=3000 -o $@ $(SRC)

check: $(BUILD)/test-bridge
	python3 tests/bridge.py $(BUILD)/test-bridge

# In a throwaway container with systemd, sshd and the services, see tests/system.sh
check-system:
	tests/system.sh $(BTSYNCD_BUILD)

install: all
	install -d $(DESTDIR)/usr/libexec $(DESTDIR)/usr/lib/systemd/system $(DESTDIR)/usr/lib/systemd/user/sockets.target.wants \
		$(DESTDIR)/usr/lib/systemd/system/sockets.target.wants $(DESTDIR)/usr/lib/tmpfiles.d $(DESTDIR)/etc/ssh/sshd_config.d
	install -m 0755 $(BUILD)/watch-bridge data/watch-bridge-setup $(DESTDIR)/usr/libexec
	install -m 0644 data/watch-packaged.socket $(DESTDIR)/usr/lib/systemd/system
	ln -sf ../watch-packaged.socket $(DESTDIR)/usr/lib/systemd/system/sockets.target.wants/
	install -m 0644 data/watch-settings.socket data/watch-settings@.service $(DESTDIR)/usr/lib/systemd/user
	ln -sf ../watch-settings.socket $(DESTDIR)/usr/lib/systemd/user/sockets.target.wants/
	install -m 0644 data/watch-bridge.conf $(DESTDIR)/usr/lib/tmpfiles.d
	install -m 0644 data/sshd.conf $(DESTDIR)/etc/ssh/sshd_config.d/50-watch-bridge.conf

clean:
	rm -rf $(BUILD)

.PHONY: all check check-system install clean
