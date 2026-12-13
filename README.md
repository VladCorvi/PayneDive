# Dive & Shoot (Max Payne Shootdodge)

Max Payne-style shootdodge dive and combat roll while shooting on land. Trigger with Aim + Jump (RMB+Space / LT+A / L2+Cross on DualSense) or 1 (the digit-row 1, rebindable) to lunge forward, sideways, or backward while continuously firing at your reticle. v0.1.4: the dive and roll now really move you (following the ground, stopping at walls), and the log says why a press did or didn't dive. Includes optional Bullet Time slow-mo (50%/35%/Off), Shootdodge Dive vs Combat Roll styles, configurable dive power, and brief 0.35s dodge i-frames.

A [VIper](https://github.com/viper-community/viper) mod for GTA VI. Install it from the mod store
in the VIper launcher.

## Building

```sh
rustup target add x86_64-pc-windows-msvc
cargo build --release --locked
```

The DLL is `target/x86_64-pc-windows-msvc/release/viper_dive_and_shoot.dll`.

## Releasing

Bump `version` in `Cargo.toml`, add a `## v<version>` section to `CHANGELOG.md`, and merge the
change into `main` through a pull request. GitHub Actions builds and attests the DLL, and the
VIper marketplace publishes it after its checks. See
[docs/mod-repos.md](https://github.com/viper-community/viper/blob/main/docs/mod-repos.md).

Don't edit `.github/` or `CODEOWNERS`: they come from the VIper template.

## License

GPL-3.0-or-later. See `LICENSE`.

## Troubleshooting

The mod logs to `mods/viper-dive-and-shoot.log`. For a closer look at which game controls a button drives, put `probe_controls = true` under `[mod]` in the mod's toml: it logs every change of the held controls (off by default).

## Credits

- **jordan23** (`@jordan230747`, [Discord](https://discord.com/users/1187572662147485697)) — original Dive & Shoot request & playtesting
