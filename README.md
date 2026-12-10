# Dive & Shoot (Max Payne Shootdodge)

Max Payne-style shootdodge dive and combat roll while shooting on land. Trigger with Aim + Jump (RMB+Space / LT+A / L2+Cross on DualSense) or 1 (the digit-row 1, rebindable) to lunge forward, sideways, or backward while continuously firing at your reticle. v0.1.1 makes the controller trigger reliable on PlayStation and Xbox pads. Includes optional Bullet Time slow-mo (50%/35%/Off), Shootdodge Dive vs Combat Roll styles, configurable dive power, and brief 0.35s dodge i-frames.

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
