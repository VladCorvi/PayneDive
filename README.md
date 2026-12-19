# PayneDive (Shootdodge & Vehicle Focus)

Max Payne 3-style Shootdodge dive, Bullet Time slow-motion, and infininte **Vehicle Focus** for GTA VI. Trigger with **Aim + Sprint** (`RMB + Shift` / `LT + A` / `L2 + Cross`) or `1` (rebindable) to dive in any direction while firing toward your crosshair on foot, or activate animation-free slow-motion Focus inside any vehicle.

Built as an independent fork of `viper-dive-and-shoot` (`payne_dive.dll` / `payne_dive.toml`) for the [VIper](https://github.com/viper-community/viper) framework so it never clashes with upstream updates.

## Key Changes from `viper-dive-and-shoot`

- **Aim + Sprint trigger**: Replaces Aim + Jump with Aim + Sprint across keyboard/mouse, Xbox, and DualSense (with chord edge-detection and fallback when `INPUT_SPRINT` is suppressed).
- **Hold-Aim Bullet Time (99s timer)**: Defaults to `0.125x` slow-motion and stays active while Aim is held (up to 99s configurable); Jump and other keys do not cancel slow-motion.
- **Vehicle Focus**: Aim + Sprint (or `1`) in any vehicle triggers pure slow-motion without animations or physics overrides.
- **Smooth pure-velocity flight & `3.0x` default distance**: Removes mid-air `set_position` stutter, increases default jump distance to `3.0x` (`1.0x–5.0x`), removes animation-less prone crawling, and fixes false ground/water rejections on stairs, interiors, and docks.
- **Settings**: Configurable in-game (`F5–F12`, see VIper Key Bindings) and via `[mod]` in `payne_dive.toml` (`dive_distance`, `slow_mo`, `max_slow_mo_ms`).
- Press **1** to un-bullet time.

## Building

Run `build_mod.bat` (Windows) or build manually:

Or just get .dll and .toml tiles to C:\Users\user\AppData\Local\VIper\mods

```sh
rustup target add x86_64-pc-windows-msvc
cargo build --release
