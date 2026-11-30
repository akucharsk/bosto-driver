CC         ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS     ?= -O2 -g
CFLAGS     += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Wshadow -Wformat=2
LDLIBS     += -lm

PREFIX      ?= /usr/local
BINDIR      ?= $(PREFIX)/bin
UDEVDIR     ?= /etc/udev/rules.d
USERUNITDIR ?= $(PREFIX)/lib/systemd/user

# Object files, dependency files and the test binary go here.
BUILD := build

# GTK 4 is only needed for bosto-display, the display picker.
ifeq ($(origin GTK_LIBS),undefined)
GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk4 2>/dev/null)
GTK_LIBS   := $(shell $(PKG_CONFIG) --libs gtk4 2>/dev/null)
endif

obj = $(patsubst %,$(BUILD)/%.o,$(1))

CORE   := protocol tracker config display control log
DRIVER := $(CORE) tablet vdev main
PICKER := picker display control

PROGRAMS := bosto-driver
ifneq ($(strip $(GTK_LIBS)),)
PROGRAMS += bosto-display
endif

all: $(PROGRAMS)
ifeq ($(strip $(GTK_LIBS)),)
	@echo "note: GTK 4 development files not found, so only bosto-driver was built."
	@echo "      For the display picker (bosto-display) install libgtk-4-dev (Debian/Ubuntu)"
	@echo "      or gtk4-devel (Fedora), then run make again."
endif

bosto-driver: $(call obj,$(DRIVER))
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

bosto-display: $(call obj,$(PICKER))
	$(CC) $(LDFLAGS) -o $@ $^ $(GTK_LIBS)

$(BUILD)/picker.o: src/picker.c | $(BUILD)
	@test -n "$(strip $(GTK_LIBS))" || { echo "bosto-display needs GTK 4: install libgtk-4-dev (Debian/Ubuntu) or gtk4-devel (Fedora)" >&2; exit 1; }
	$(CC) $(CFLAGS) $(GTK_CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/test_replay.o: tests/test_replay.c | $(BUILD)
	$(CC) $(CFLAGS) -Isrc -MMD -MP -c -o $@ $<

$(BUILD)/test_replay: $(call obj,test_replay $(CORE))
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD):
	mkdir -p $@

test: $(BUILD)/test_replay
	$(BUILD)/test_replay tests/data

install: $(PROGRAMS)
	install -Dm755 bosto-driver $(DESTDIR)$(BINDIR)/bosto-driver
	install -Dm644 udev/70-bosto-tablet.rules $(DESTDIR)$(UDEVDIR)/70-bosto-tablet.rules
	install -d $(DESTDIR)$(USERUNITDIR)
	sed 's|@BINDIR@|$(BINDIR)|' systemd/bosto-driver.service.in \
		> $(DESTDIR)$(USERUNITDIR)/bosto-driver.service
	if [ -f bosto-display ]; then \
		install -Dm755 bosto-display $(DESTDIR)$(BINDIR)/bosto-display && \
		sed 's|@BINDIR@|$(BINDIR)|' systemd/bosto-display.service.in \
			> $(DESTDIR)$(USERUNITDIR)/bosto-display.service; \
	fi
	@echo
	@echo "Now run:  sudo udevadm control --reload && sudo udevadm trigger"
	@echo "then, as your user:"
	@echo "  systemctl --user daemon-reload"
	@echo "  systemctl --user enable --now bosto-driver bosto-display"
	@echo "  $(BINDIR)/bosto-display --install-shortcut"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/bosto-driver $(DESTDIR)$(BINDIR)/bosto-display \
		$(DESTDIR)$(UDEVDIR)/70-bosto-tablet.rules \
		$(DESTDIR)$(USERUNITDIR)/bosto-driver.service \
		$(DESTDIR)$(USERUNITDIR)/bosto-display.service

clean:
	rm -rf $(BUILD) bosto-driver bosto-display

-include $(wildcard $(BUILD)/*.d)

.PHONY: all test install uninstall clean
