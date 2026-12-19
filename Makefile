CC ?= gcc
PKG_CONFIG ?= pkg-config
PKGS = gtk+-3.0 x11 xrandr xext alsa \
       libavformat libavcodec libavutil libswscale libavdevice libswresample

WARNINGS = -Wall -Wextra
# `make WERROR=1` turns warnings into errors (used by CI)
ifeq ($(WERROR),1)
WARNINGS += -Werror
endif

CFLAGS ?= -O2
CFLAGS += $(WARNINGS) -pthread $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += -pthread $(shell $(PKG_CONFIG) --libs $(PKGS))

SRCDIR = src
OBJDIR = obj
INCDIR = include

SOURCES = $(wildcard $(SRCDIR)/*.c)
OBJECTS = $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(SOURCES))
HEADERS = $(wildcard $(INCDIR)/*.h)
TARGET = ceras

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(OBJDIR):
	mkdir -p $@

$(OBJDIR)/%.o: $(SRCDIR)/%.c $(HEADERS) | $(OBJDIR)
	$(CC) -c -o $@ $< -I$(INCDIR) $(CFLAGS)

# Offline encoder smoke test (no X server or sound card needed).
# HOME points inside obj/ so test recordings never land in ~/Videos.
TEST_BIN = $(OBJDIR)/encoder_smoke
$(TEST_BIN): tests/encoder_smoke.c $(OBJDIR)/encoder.o $(HEADERS) | $(OBJDIR)
	$(CC) -o $@ tests/encoder_smoke.c $(OBJDIR)/encoder.o -I$(INCDIR) $(CFLAGS) $(LDFLAGS) $(LDLIBS)

check: $(TEST_BIN)
	HOME=$(CURDIR)/$(OBJDIR)/testhome ./$(TEST_BIN)

clean:
	rm -rf $(OBJDIR) $(TARGET)

.PHONY: all check clean
