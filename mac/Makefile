# Snake Byte screen saver for macOS. Needs only Xcode or its command line tools.
#   make            build/Snake Byte.saver, for Apple silicon and Intel
#   make install    into ~/Library/Screen Savers, for the current user
#   make uninstall
SAVER = build/Snake Byte.saver
DEST = $(HOME)/Library/Screen Savers
ARCHS ?= -arch arm64 -arch x86_64
CFLAGS = -std=gnu11 -fobjc-arc -Os -Wall -Wextra -Wno-unused-parameter -Wno-unused-function
LIBS = -framework Cocoa -framework ScreenSaver -framework Metal -framework QuartzCore -framework AudioToolbox

all: build/SnakeByte Info.plist $(wildcard Resources/*)
	rm -rf "$(SAVER)"
	mkdir -p "$(SAVER)/Contents/MacOS" "$(SAVER)/Contents/Resources"
	cp Info.plist "$(SAVER)/Contents/"
	cp build/SnakeByte "$(SAVER)/Contents/MacOS/"
	cp Resources/* "$(SAVER)/Contents/Resources/"
	codesign --force --sign - "$(SAVER)"

build/SnakeByte: saver.m c/snakebyte.c c/data.h
	@mkdir -p build
	clang $(CFLAGS) $(ARCHS) -mmacosx-version-min=14.0 -bundle -Wl,-dead_strip -o $@ $< $(LIBS)

# macOS keeps the old version loaded in its screen saver process, so end that.
install: all
	mkdir -p "$(DEST)"
	rm -rf "$(DEST)/Snake Byte.saver"
	cp -R "$(SAVER)" "$(DEST)/"
	-killall legacyScreenSaver 2>/dev/null

uninstall:
	rm -rf "$(DEST)/Snake Byte.saver"

clean:
	rm -rf build

.PHONY: all install uninstall clean
