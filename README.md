<img width="2688" height="1512" alt="Gemini_Generated_Image_ec38295be3ebf5b6" src="https://github.com/user-attachments/assets/767f8a12-7137-4162-a49c-902aa75b97fe" />
### ⚡ Features (v2.0.7-asi — GTA VIse)

* **Max Payne 3 Shootdodge & 360° Aim Tracking** — Pure-velocity 3D ballistic dive in **0.125× Bullet Time** with continuous 360° upper-body, torso, and weapon tracking toward your crosshair. Powered by native **GTA VIse (1.0.2.1)** skeleton, cloth, and hair hooks — zero teleporting, zero T-pose, zero fall damage.
* **Prone Ground Shooting & Tactical Combat Roll** — Land smoothly into slope-aligned prone 360° shooting, or press **F7** anytime to swap between **Shootdodge Dive** and **Combat Roll**.
* **Vehicle Focus** — Trigger Bullet Time slow-motion while shooting from any vehicle by holding **Aim + Sprint** or toggling with **1**.
* **Optional Ragdoll Bowling (OFF by default)** — Enable with **Numpad 9**, then launch at **63 m/s** with chained mid-air shots and speed-scaled kinetic ramming that shoves and flips cars, NPCs, and props.
* **Manual HP Regen & Live TOML Hot-Reload** — **15 HP/s** regen starts **OFF** (manual **F6** toggle only); tune dive distance, slow-mo, regen rate, and bowling forces live in `payne_dive.toml` with automatic 1.5 s hot-reload.

### 🎮 Controls

| Action | KB / Mouse | Gamepad |
| --- | --- | --- |
| Shootdodge Dive / Combat Roll | **RMB + Left Shift** (or **1**) | **LT/L2 + A/✕** |
| Shoot Mid-Dive / Prone | **LMB** | **RT / R2** |
| Cancel Bullet Time Mid-Air | **Space** | **X / □** |
| Stand Up from Prone | **WASD / Space** (or release **RMB**) | **Left Stick / X/□** (or release **LT/L2**) |
| Vehicle Focus (Hold / Toggle) | Hold **RMB + Left Shift** / **1** | Hold **LT/L2 + A/✕** |
| Switch Dive Style (Shootdodge / Roll) | **F7** | — |
| Toggle HP Regen *(OFF by default)* | **F6** | — |
| Toggle Bowling Mode *(OFF by default)* | **Numpad 9** | — |
| Launch / Chain Bowling *(when ON)* | **Left Shift + Space** | **A/✕ + X/□** |

### 🚀 Install

1. Copy `payne_dive.asi` and `payne_dive.toml` into `VDK/plugins/` *(remove any old `scripts/payne_dive.luau`)*.
2. Launch **GTA VIse (1.0.2.1)** with **VISE** *(v0.9.10+, zero external DLLs required)*.
3. Hold **RMB / LT** and tap **Shift / A** (or press **1**) to dive — edit `payne_dive.toml` anytime for live hot-reload.
