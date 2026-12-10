# Changelog

## v0.1.3

- **Fix: no more crash when the menu opens.** The previous release was built on a VIper menu change (text that shrinks to fit) that made the game crash with a "device removed" error whenever this mod's menu opened. The menu is back to the VIper 0.2.24 one; your keys and settings are kept (VIper 8711262f).

## v0.1.2

- Built on VIper framework 9d713180: menu text that is too long now shrinks, then ends in "…".
- New default key for the dive: **1** (the digit-row 1, was Alt+V). Keyboard and Mouse Settings
  uses Alt to switch shoulders, so Alt+V also did that. If your key is still Alt+V (which earlier
  versions wrote into the settings file), it moves to 1 once, in the same game; a key you set
  yourself stays. The menu's "Test Dive Now" row shows the key you actually have.

## v0.1.1

- Repository created from the VIper monorepo (`mods/examples/dive-and-shoot`). Same behaviour as the
  store's v0.1.1.
