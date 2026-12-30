# Snake Byte for macOS

The same screensaver as a native macOS `.saver`: the same game code, with Metal for the
picture and Core Audio for the sound. For macOS 14 or later, Apple silicon and Intel.

## Install

Needs Xcode or its command line tools (`xcode-select --install`). In this folder:

    make install

Then choose **Snake Byte** in System Settings. On macOS 27, click Wallpaper > Screen Saver...
and set "Use Screen Saver" to Custom: with Automatic, the list of screen savers is hidden.
If the display is set to sleep first, the screen saver never starts; see the Lock Screen settings.
The **Options** button has the settings:

- Video mode: green, green CRT, color, color CRT
- Pixel-perfect scaling, or larger, exactly 5:4 and smoothed
- Sound, off by default
- Play on the main display only, and black out the others

`make` alone builds `build/Snake Byte.saver`. `make uninstall` removes the installed copy.

## Differences from the Omarchy version

- macOS decides when the screensaver starts and when the display switches off, so there are
  no timers here.
- By default every display shows the game.
- V and N work only if macOS passes keys on to the screensaver; otherwise they end it, like
  any other key. The video mode is also in the Options.

## Notes

- The bundle is signed ad hoc, for use on the Mac that built it. To give it to others, sign it
  with a Developer ID and have it notarized.
- It reads, and never changes, the high score of the
  [Mac game](https://github.com/marian8090/snakebyte). It does not use the network.
- `c/` holds unmodified copies from that repository, commit `d4a83ae`. Change them there.
