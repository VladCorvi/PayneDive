<img width="2720" height="1530" alt="Change_promo_screenshot_style_9addabec" src="https://github.com/user-attachments/assets/e2670054-970d-4340-8df6-73a4145e76f3" />
# PayneDive v2.0.5-asi (VISE / GTA VI 1.0.2.1) — Source Code

Native C++20 VISE ABI 1.10 `.asi` port of PayneDive for GTA VI build `1.0.2.1`.

## Files
- `src/payne_dive.cpp` — VISE plugin entry (`vise_plugin_init` / `vise_plugin_shutdown`), input handling, analytical pure-velocity Shootdodge Dive & Prone Ground Shooting, Combat Roll (`F7`), Hancock-style Ragdoll Bowling with vehicle/NPC/prop kinetic ramming, Vehicle Focus, HP Regen (`F6`), and live `payne_dive.toml` hot-reload.
- `src/roll_anim.hpp` — Lock-free 4-site `crSkeleton_UpdateObjects` pose engine (`b2s` slot remapping, 3-tier 360° upper-body aim tracking, live slope grounding, tucked roll, `SecMotion` cloth & `CHairManager` hair sync hooks).
- `src/hook_patcher.hpp` — Win64 `E8 rel32` call-site redirector with ±1.8 GiB relay page and clean shutdown restoration.
- `plugins/payne_dive.toml` — Default runtime configuration (supports live hot-reload).
- `build.sh` — Cross-compilation script for `x86_64-w64-mingw32-g++`.

## Building
1. Download the official **VISE v0.9.10+ Developer SDK** and point `VISE_SDK_INC` to its `include/` folder (`vise.h`, `vise.hpp`, `vise_natives.hpp`, `vise_game.hpp`).
2. Run:
   ```bash
   VISE_SDK_INC=/path/to/vise-sdk/include ./build.sh
   ```
3. Copy `build/payne_dive.asi` and `plugins/payne_dive.toml` into your VISE `plugins/` folder.
