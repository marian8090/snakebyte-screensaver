# Snake Byte Screen Saver

The Apple II game Snake Byte plays itself as a screensaver for the Omarchy shell.

![Snake Byte Screen Saver](preview.png)

- Four video modes: green, green CRT, color, color CRT
- Pixel-perfect scaling, or larger, exactly 5:4 and smoothed
- Optional sound, off by default
- Its own idle timer, plus an optional timer that switches the screen off (without locking)
- Bar icon (click to start, right-click for settings) and a settings window

There is also a [macOS version](mac/README.md). The rest of this page is about Omarchy.

## Install

1. Add the plugin:

       omarchy plugin add https://github.com/marian8090/snakebyte-screensaver --enable

2. **Turn off Omarchy's own screensaver**, which otherwise starts first (150 seconds by default; this one waits 10 minutes). In `~/.config/omarchy/shell.json`, set `screensaver` to `0` inside `"idle"` and leave the other values as they are.

3. Choose the settings, then click **Save**:

       omarchy-shell snakebyte settings

The settings window tells you if another screensaver would start first.

## Use

    omarchy-shell snakebyte start | stop | settings | status

While it runs, **V** changes the video mode (and remembers it) and **N** goes to the next level. Any other key, a click, scrolling or pointer movement ends it. It does not start by itself while "stay awake" is on, an app (such as a video player) is holding the screen on, the screen is locked, the Omarchy screensaver toggle is off, or another screensaver is showing.

## Remove

    omarchy plugin remove io.github.marian8090.snakebyte
    rm -r ~/.config/snakebyte-saver

If you turned off Omarchy's own screensaver, set `idle.screensaver` back to a number of seconds (Omarchy's default is 150).

## Dependencies, files and network

- Omarchy 4.6 or later on x86-64, with SDL2 (`sdl2-compat`), `wayland`, `libxkbcommon`, `bash` and `jq`.
- Writes `~/.config/snakebyte-saver/config` when you click **Save** or press V. Reads `~/.config/omarchy/shell.json` and, if present, the settings of the Apple ][ Clock Screen Saver, and the high score of the desktop version of the game. It changes none of them.
- Does not use the network.

## The included program

`snakebyte-saver` is a compiled program that draws the game. Its source is `linux/saver.c` and `c/snakebyte.c` in [marian8090/snakebyte](https://github.com/marian8090/snakebyte), commit `d4a83ae`. To build it yourself, run `make saver` there.

## Credits

Snake Byte was written by Chuck Sommerville and published by Sirius Software in 1982. This is a port of the 2018 ProDOS version by Brutal Deluxe Software (Antoine Vignau and Olivier Zardini).
