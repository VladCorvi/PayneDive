//! Dive & Shoot (`viper_dive_and_shoot`) for GTA VI (VIper).
//!
//! Max Payne 3-style Shootdodge dive & combat roll while shooting guns on land:
//! - **Triggers**:
//!   - Dedicated hotkey `dive_shoot` (default `1`, the digit-row 1, auto-seeded into
//!     `mods/viper_dive_and_shoot.toml` under `[keys]` for VIper Launcher -> Key Bindings).
//!   - Optional **Aim + Jump (`RMB + Space` / `LT + A` / `L2 + Cross`)** auto-trigger (enabled by default)
//!     so both keyboard/mouse and controller players can dive effortlessly mid-firefight.
//! - **Directional Dive Physics**:
//!   - Triggers only on foot (not in a vehicle, not swimming, not falling from high altitude,
//!     not dead/downed).
//!   - Computes horizontal dive direction from live movement input relative to camera yaw
//!     (forward, left, right, or backward Max Payne back-dive). The dive is the game's own jump
//!     (`Ped_RequestJumpEx`, which also works while aiming), carried along that direction by
//!     velocity while airborne (`Normal` / `Long` / `Short` power presets). Nothing sets the
//!     position or writes a pose, so the game animates the whole move.
//! - **Shoot While Diving & Rolling**:
//!   - Keeps your equipped firearm active throughout the airborne dive and landing combat roll,
//!     allowing continuous aimed shooting toward the gameplay camera reticle (respecting weapon
//!     cadence and ammo) via GTA VI's verified `SHOOT_SINGLE_BULLET_BETWEEN_COORDS_IGNORE_ENTITY`
//!     native whenever native shooting is suppressed mid-dive.
//! - **Optional Bullet Time & Dodge I-Frames**:
//!   - Configurable Dive Slow-Mo (`50%` / `35%` / `Off`, default `50%`) that smoothly ramps back
//!     and ALWAYS restores `1.0` time scale on recovery, death, vehicle entry, water entry,
//!     disable, or mod unload (`on_unload`).
//!   - Brief `0.35s` grazing protection / anti-ragdoll (`Dodge I-Frames`, default On) so oncoming
//!     cars or bullets don't immediately cancel the dive mid-air, restoring pre-dive ped state
//!     afterward.

#![cfg_attr(not(test), no_std)]
#![cfg_attr(test, allow(dead_code))]

extern crate alloc;

use alloc::format;
use alloc::rc::Rc;
use alloc::string::String;
use alloc::vec::Vec;
use core::cell::RefCell;

use viper::audio;
use viper::camera;
use viper::controls::{self, Control};
use viper::facial::SkeletonBufferView;
use viper::glb::bones as skel_bones;
use viper::menu::{Event, Menu, MenuHandler, Page, Row};
use viper::native_mesh;
use viper::query::Hits;
use viper::{
    Chord, DamageType, DeathState, Flow, Game, Key, Mod, Ped, Result, TaskId, Vec3, Weapon,
};
use viper_rt::command::{self as raw, Args, Handle};
use viper_rt::config::Config;
use viper_rt::link::game_addr;
use viper_rt::math;
#[cfg(not(test))]
use viper_rt::sys;

mod hotkeys;
mod probe;

#[cfg(not(test))]
viper::register!(register);

const MOD_VERSION: &str = "0.1.9";

/// Default hotkey seeded into `mods/viper_dive_and_shoot.toml` under `[keys]`.
/// Default dive hotkey: a plain key (see `hotkeys`). Was Alt+V before 0.1.2.
const DEFAULT_KEY_DIVE_SHOOT: &str = "1";

// Verified GTA VI 1.0.2.1 native hashes (resolved dynamically at runtime via `index_running_game`).
const HASH_SHOOT_IGNORE_ENTITY: u64 = 0xF485_D074_1C58_8BD1;
const HASH_SHOOT_BASIC: u64 = 0x389F_90D3_7989_AB34;

// Verified GTA VI 1.0.2.1 frontend audio hashes for subtle dive cue.
const MENU_SOUNDS: u32 = 0xC39B_8368;
const SOUND_DIVE_WHOOSH: u32 = 0x2290_93E8;

const CTRL_ATTACK2: Control = Control::named("INPUT_ATTACK2");
const CTRL_ACCURATE_AIM: Control = Control::named("INPUT_ACCURATE_AIM");
const CTRL_DIVE: Control = Control::named("INPUT_DIVE");
/// Cross / A also reads as the menu accept action and L2 / LT as the menu left trigger (measured:
/// both hold alongside JUMP / AIM on a pad that reaches the game through the runtime, as a native
/// DualSense does). They are extra sources for when the game holds JUMP or AIM back in some state.
const CTRL_FRONTEND_ACCEPT: Control = Control::named("INPUT_FRONTEND_ACCEPT");
const CTRL_FRONTEND_LT: Control = Control::named("INPUT_FRONTEND_LT");

/// Aim stays "seen" this long (ms) after the last aim signal, so Aim + Jump/Cross still counts when
/// the game drops aim on the jump press before the mod's next tick (ticks run ~10-30 times a second).
const AIM_GRACE_MS: u64 = 300;
/// Analog trigger travel (0-255) that counts as aiming on a raw controller read.
const RAW_TRIGGER_AIM: u8 = 40;

// Timing constants (real-time milliseconds).
const LAUNCH_DURATION_MS: u64 = 80;
const SHOOTDODGE_AIRBORNE_END_MS: u64 = 680;
const SHOOTDODGE_TOTAL_MS: u64 = 1_100;
const ROLL_AIRBORNE_END_MS: u64 = 360;
const ROLL_TOTAL_MS: u64 = 720;
const SLOWMO_RAMP_OUT_MS: u64 = 220;
const IFRAME_DURATION_MS: u64 = 350;
const COOLDOWN_DURATION_MS: u64 = 450;

/// Tick cadence (ms) for fast input detection, skeleton posing, and dive shooting.
const TICK_INTERVAL_MS: u64 = 16;
/// Grace window (ms) after game-native shot detection to avoid double-firing.
const NATIVE_SHOT_GRACE_MS: u32 = 85;

// Eligibility thresholds.
const MAX_FALL_SPEED_DOWN: f32 = -4.5;
const MAX_GROUND_CLEARANCE_M: f32 = 2.2;
const WATER_SURFACE_MARGIN_M: f32 = 0.35;

// Store keys (`g.store()`).
const KEY_ENABLED: &str = "dive_shoot.enabled";
const KEY_AIM_JUMP: &str = "dive_shoot.aim_jump";
const KEY_STYLE: &str = "dive_shoot.style";
const KEY_SLOW_MO: &str = "dive_shoot.slow_mo";
const KEY_POWER: &str = "dive_shoot.power";
const KEY_IFRAMES: &str = "dive_shoot.iframes";

// Menu page & row constants.
const PAGE_MAIN: u32 = 0;

const ROW_ENABLED: usize = 0;
const ROW_AIM_JUMP: usize = 1;
const ROW_STYLE: usize = 2;
const ROW_SLOW_MO: usize = 3;
const ROW_POWER: usize = 4;
const ROW_IFRAMES: usize = 5;
const ROW_TEST_DIVE: usize = 6;

// ---------------------------------------------------------------------------
// Pure testable domain types, math, state machine & TOML seeding
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DiveStyle {
    ShootdodgeDive,
    CombatRoll,
}

impl DiveStyle {
    fn from_u64(v: u64) -> Self {
        match v {
            1 => Self::CombatRoll,
            _ => Self::ShootdodgeDive,
        }
    }

    fn to_u64(self) -> u64 {
        match self {
            Self::ShootdodgeDive => 0,
            Self::CombatRoll => 1,
        }
    }

    fn cycle(self) -> Self {
        match self {
            Self::ShootdodgeDive => Self::CombatRoll,
            Self::CombatRoll => Self::ShootdodgeDive,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Self::ShootdodgeDive => "Shootdodge Dive",
            Self::CombatRoll => "Combat Roll",
        }
    }

    fn airborne_end_ms(self) -> u64 {
        match self {
            Self::ShootdodgeDive => SHOOTDODGE_AIRBORNE_END_MS,
            Self::CombatRoll => ROLL_AIRBORNE_END_MS,
        }
    }

    fn total_duration_ms(self) -> u64 {
        match self {
            Self::ShootdodgeDive => SHOOTDODGE_TOTAL_MS,
            Self::CombatRoll => ROLL_TOTAL_MS,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SlowMoPreset {
    Half,
    Heavy,
    Off,
}

impl SlowMoPreset {
    fn from_u64(v: u64) -> Self {
        match v {
            1 => Self::Heavy,
            2 => Self::Off,
            _ => Self::Half,
        }
    }

    fn to_u64(self) -> u64 {
        match self {
            Self::Half => 0,
            Self::Heavy => 1,
            Self::Off => 2,
        }
    }

    fn cycle(self) -> Self {
        match self {
            Self::Half => Self::Heavy,
            Self::Heavy => Self::Off,
            Self::Off => Self::Half,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Self::Half => "50%",
            Self::Heavy => "35%",
            Self::Off => "Off",
        }
    }

    fn scale(self) -> Option<f32> {
        match self {
            Self::Half => Some(0.50),
            Self::Heavy => Some(0.35),
            Self::Off => None,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DivePower {
    Normal,
    Long,
    Short,
}

impl DivePower {
    fn from_u64(v: u64) -> Self {
        match v {
            1 => Self::Long,
            2 => Self::Short,
            _ => Self::Normal,
        }
    }

    fn to_u64(self) -> u64 {
        match self {
            Self::Normal => 0,
            Self::Long => 1,
            Self::Short => 2,
        }
    }

    fn cycle(self) -> Self {
        match self {
            Self::Normal => Self::Long,
            Self::Long => Self::Short,
            Self::Short => Self::Normal,
        }
    }

    fn label(self) -> &'static str {
        match self {
            Self::Normal => "Normal",
            Self::Long => "Long",
            Self::Short => "Short",
        }
    }

    /// Returns `(horizontal_speed_mps, upward_speed_mps)` for the given `DiveStyle`.
    fn launch_speeds(self, style: DiveStyle) -> (f32, f32) {
        let (base_h, base_z) = match style {
            DiveStyle::ShootdodgeDive => (6.0, 3.4),
            DiveStyle::CombatRoll => (5.0, 1.4),
        };
        let mult = match self {
            Self::Normal => 1.0,
            Self::Long => 1.32,
            Self::Short => 0.72,
        };
        (base_h * mult, base_z * (0.85 + 0.15 * mult))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct DiveConfig {
    enabled: bool,
    trigger_aim_jump: bool,
    style: DiveStyle,
    slow_mo: SlowMoPreset,
    power: DivePower,
    dodge_iframes: bool,
}

impl Default for DiveConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            trigger_aim_jump: true,
            style: DiveStyle::ShootdodgeDive,
            slow_mo: SlowMoPreset::Half,
            power: DivePower::Normal,
            dodge_iframes: true,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DiveDirKind {
    Forward,
    Left,
    Right,
    Backward,
}

impl DiveDirKind {
    fn label(self) -> &'static str {
        match self {
            Self::Forward => "Forward",
            Self::Left => "Left",
            Self::Right => "Right",
            Self::Backward => "Backward",
        }
    }
}

/// Computes the unit horizontal world-space dive direction and cardinal classification from
/// gameplay camera yaw (radians, 0 = north, counter-clockwise) and stick/WASD movement axes
/// (`move_lr`: -1 left .. +1 right; `move_ud`: -1 forward/up .. +1 backward/down).
///
/// If movement input is inside the deadzone (`< 0.15`), defaults to diving forward along `cam_yaw`.
fn compute_dive_direction(cam_yaw: f32, move_lr: f32, move_ud: f32) -> (Vec3, DiveDirKind) {
    let [right, fwd, _] = math::basis(cam_yaw);
    let mut right_in = if move_lr.is_finite() {
        move_lr.clamp(-1.0, 1.0)
    } else {
        0.0
    };
    let mut fwd_in = if move_ud.is_finite() {
        (-move_ud).clamp(-1.0, 1.0)
    } else {
        0.0
    };

    let mag_sq = right_in * right_in + fwd_in * fwd_in;
    if mag_sq < 0.15 * 0.15 {
        right_in = 0.0;
        fwd_in = 1.0;
    }

    let raw = fwd * fwd_in + right * right_in;
    let len = raw.length();
    let dir = if len.is_finite() && len > 1e-5 {
        Vec3::new(raw.x / len, raw.y / len, 0.0)
    } else {
        Vec3::new(fwd.x, fwd.y, 0.0)
    };

    let kind = if right_in.abs() > fwd_in.abs() {
        if right_in >= 0.0 {
            DiveDirKind::Right
        } else {
            DiveDirKind::Left
        }
    } else if fwd_in >= 0.0 {
        DiveDirKind::Forward
    } else {
        DiveDirKind::Backward
    };

    (dir, kind)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DivePhase {
    Idle,
    Launching,
    Airborne,
    LandingRoll,
    Cooldown,
}

impl DivePhase {
    fn is_active(self) -> bool {
        matches!(self, Self::Launching | Self::Airborne | Self::LandingRoll)
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
struct TickActions {
    phase: DivePhase,
    phase_progress: f32,
    overall_progress: f32,
    apply_launch_impulse: bool,
    sustain_airborne_factor: f32,
    iframes_active: bool,
    desired_time_scale: Option<f32>,
    restore_all: bool,
    allow_shooting: bool,
}

impl TickActions {
    const fn idle() -> Self {
        Self {
            phase: DivePhase::Idle,
            phase_progress: 0.0,
            overall_progress: 0.0,
            apply_launch_impulse: false,
            sustain_airborne_factor: 0.0,
            iframes_active: false,
            desired_time_scale: None,
            restore_all: false,
            allow_shooting: false,
        }
    }
}

#[derive(Clone, Copy, Debug)]
struct DiveStateMachine {
    phase: DivePhase,
    started_ms: u64,
    cooldown_until_ms: u64,
    launch_applied: bool,
    dir: Vec3,
    dir_kind: DiveDirKind,
    style: DiveStyle,
    slow_mo: SlowMoPreset,
    power: DivePower,
    iframes_enabled: bool,
}

impl Default for DiveStateMachine {
    fn default() -> Self {
        Self {
            phase: DivePhase::Idle,
            started_ms: 0,
            cooldown_until_ms: 0,
            launch_applied: false,
            dir: Vec3::new(0.0, 1.0, 0.0),
            dir_kind: DiveDirKind::Forward,
            style: DiveStyle::ShootdodgeDive,
            slow_mo: SlowMoPreset::Half,
            power: DivePower::Normal,
            iframes_enabled: true,
        }
    }
}

impl DiveStateMachine {
    fn phase(&self) -> DivePhase {
        self.phase
    }

    fn is_active(&self) -> bool {
        self.phase.is_active()
    }

    fn cooldown_remaining_ms(&self, now_ms: u64) -> u64 {
        if self.phase == DivePhase::Cooldown {
            self.cooldown_until_ms.saturating_sub(now_ms)
        } else {
            0
        }
    }

    /// Returns `true` if a new dive can be started right now.
    fn can_start(&mut self, now_ms: u64) -> bool {
        if self.phase == DivePhase::Cooldown && now_ms >= self.cooldown_until_ms {
            self.phase = DivePhase::Idle;
        }
        self.phase == DivePhase::Idle
    }

    /// Starts a new dive from `Idle`. Returns `Err(remaining_cooldown_ms)` if busy or on cooldown.
    fn start(
        &mut self,
        now_ms: u64,
        dir: Vec3,
        dir_kind: DiveDirKind,
        cfg: DiveConfig,
    ) -> core::result::Result<TickActions, u64> {
        if !self.can_start(now_ms) {
            return Err(self.cooldown_remaining_ms(now_ms));
        }
        self.phase = DivePhase::Launching;
        self.started_ms = now_ms;
        self.launch_applied = false;
        self.dir = dir;
        self.dir_kind = dir_kind;
        self.style = cfg.style;
        self.slow_mo = cfg.slow_mo;
        self.power = cfg.power;
        self.iframes_enabled = cfg.dodge_iframes;
        Ok(self.tick(now_ms))
    }

    /// Advances the state machine to `now_ms` and returns the actions for this tick.
    fn tick(&mut self, now_ms: u64) -> TickActions {
        match self.phase {
            DivePhase::Idle => TickActions::idle(),
            DivePhase::Cooldown => {
                if now_ms >= self.cooldown_until_ms {
                    self.phase = DivePhase::Idle;
                    TickActions::idle()
                } else {
                    TickActions {
                        phase: DivePhase::Cooldown,
                        ..TickActions::idle()
                    }
                }
            }
            DivePhase::Launching | DivePhase::Airborne | DivePhase::LandingRoll => {
                let elapsed = now_ms.saturating_sub(self.started_ms);
                let air_end = self.style.airborne_end_ms();
                let total = self.style.total_duration_ms();

                if elapsed >= total {
                    self.phase = DivePhase::Cooldown;
                    self.cooldown_until_ms = now_ms.saturating_add(COOLDOWN_DURATION_MS);
                    return TickActions {
                        phase: DivePhase::Cooldown,
                        phase_progress: 1.0,
                        overall_progress: 1.0,
                        apply_launch_impulse: false,
                        sustain_airborne_factor: 0.0,
                        iframes_active: false,
                        desired_time_scale: None,
                        restore_all: true,
                        allow_shooting: false,
                    };
                }

                let overall_progress = (elapsed as f32 / total as f32).clamp(0.0, 1.0);
                let iframes_active = self.iframes_enabled && elapsed < IFRAME_DURATION_MS;

                let desired_time_scale = self.slow_mo.scale().map(|target| {
                    let ramp_start = total.saturating_sub(SLOWMO_RAMP_OUT_MS);
                    if elapsed >= ramp_start && SLOWMO_RAMP_OUT_MS > 0 {
                        let t = ((elapsed - ramp_start) as f32 / SLOWMO_RAMP_OUT_MS as f32)
                            .clamp(0.0, 1.0);
                        (target + (1.0 - target) * t).clamp(0.05, 1.0)
                    } else {
                        target
                    }
                });

                if elapsed < LAUNCH_DURATION_MS {
                    self.phase = DivePhase::Launching;
                    let apply_launch = !self.launch_applied;
                    self.launch_applied = true;
                    let phase_progress = (elapsed as f32 / LAUNCH_DURATION_MS as f32).clamp(0.0, 1.0);
                    TickActions {
                        phase: DivePhase::Launching,
                        phase_progress,
                        overall_progress,
                        apply_launch_impulse: apply_launch,
                        sustain_airborne_factor: 0.0,
                        iframes_active,
                        desired_time_scale,
                        restore_all: false,
                        allow_shooting: true,
                    }
                } else if elapsed < air_end {
                    self.phase = DivePhase::Airborne;
                    let span = (air_end - LAUNCH_DURATION_MS).max(1);
                    let phase_progress =
                        ((elapsed - LAUNCH_DURATION_MS) as f32 / span as f32).clamp(0.0, 1.0);
                    // Gentle horizontal momentum sustain during first 65% of airborne arc.
                    let sustain = if phase_progress < 0.65 {
                        1.0 - (phase_progress / 0.65)
                    } else {
                        0.0
                    };
                    TickActions {
                        phase: DivePhase::Airborne,
                        phase_progress,
                        overall_progress,
                        apply_launch_impulse: false,
                        sustain_airborne_factor: sustain,
                        iframes_active,
                        desired_time_scale,
                        restore_all: false,
                        allow_shooting: true,
                    }
                } else {
                    self.phase = DivePhase::LandingRoll;
                    let span = (total - air_end).max(1);
                    let phase_progress = ((elapsed - air_end) as f32 / span as f32).clamp(0.0, 1.0);
                    TickActions {
                        phase: DivePhase::LandingRoll,
                        phase_progress,
                        overall_progress,
                        apply_launch_impulse: false,
                        sustain_airborne_factor: 0.0,
                        iframes_active,
                        desired_time_scale,
                        restore_all: false,
                        allow_shooting: true,
                    }
                }
            }
        }
    }

    /// Immediately aborts an active dive (on death, vehicle entry, water, disable, or unload)
    /// and signals full restoration of time scale and dodge i-frames.
    fn abort(&mut self, now_ms: u64, enter_cooldown: bool) -> TickActions {
        let was_active = self.is_active();
        if enter_cooldown && was_active {
            self.phase = DivePhase::Cooldown;
            self.cooldown_until_ms = now_ms.saturating_add(COOLDOWN_DURATION_MS);
        } else {
            self.phase = DivePhase::Idle;
            self.cooldown_until_ms = 0;
        }
        TickActions {
            phase: self.phase,
            phase_progress: 0.0,
            overall_progress: 0.0,
            apply_launch_impulse: false,
            sustain_airborne_factor: 0.0,
            iframes_active: false,
            desired_time_scale: None,
            restore_all: was_active,
            allow_shooting: false,
        }
    }
}

/// Evaluates whether the player is eligible to start a dive on land.
fn is_dive_eligible(
    alive: bool,
    in_vehicle: bool,
    vel_z: f32,
    ground_clearance: Option<f32>,
    in_water: bool,
) -> bool {
    if !alive || in_vehicle || in_water {
        return false;
    }
    if !vel_z.is_finite() || vel_z < MAX_FALL_SPEED_DOWN {
        return false;
    }
    match ground_clearance {
        Some(dist) => dist.is_finite() && dist <= MAX_GROUND_CLEARANCE_M,
        None => false,
    }
}

// ---------------------------------------------------------------------------
// VIper Launcher Key Bindings TOML seeding (`mods/viper_dive_and_shoot.toml`)
// ---------------------------------------------------------------------------

/// Seeds missing `[keys]` entry (`dive_shoot = "1"`) into `mods/viper_dive_and_shoot.toml`
/// so VIper Launcher's Key Bindings tab displays and lets users rebind `dive_shoot` alongside
/// `menu`. Never overwrites existing user bindings or `[mod]` settings.
fn seed_missing_keybindings_toml(existing: &str) -> Option<String> {
    let (mut cfg, _) = Config::parse(existing);
    let mut changed = false;
    if cfg.get("keys.dive_shoot").is_none() {
        cfg.set("keys.dive_shoot", DEFAULT_KEY_DIVE_SHOOT);
        changed = true;
    }
    changed.then(|| cfg.to_toml())
}

#[cfg(not(test))]
fn parent_wide_dir(dir: &[u16]) -> Option<Vec<u16>> {
    let mut len = dir.len();
    while len > 0 && (dir[len - 1] == b'\\' as u16 || dir[len - 1] == b'/' as u16) {
        len -= 1;
    }
    if len == 0 {
        return None;
    }
    let cut = dir[..len]
        .iter()
        .rposition(|&c| c == b'\\' as u16 || c == b'/' as u16)?;
    Some(dir[..=cut].to_vec())
}

#[cfg(not(test))]
fn seed_keybindings_in_dir(base_dir: &[u16]) {
    if base_dir.is_empty() {
        return;
    }
    let mods_dir = sys::WidePath::join(&[base_dir], "mods");
    if sys::file_attributes(&mods_dir).is_none() {
        return;
    }
    let toml_path = sys::WidePath::join(&[base_dir], "mods\\viper_dive_and_shoot.toml");
    let existing = sys::read_file(&toml_path, 64 * 1024)
        .and_then(|bytes| String::from_utf8(bytes).ok())
        .unwrap_or_default();
    if let Some(updated) = seed_missing_keybindings_toml(&existing) {
        let _ = sys::write_file_atomic(&toml_path, updated.as_bytes());
    }
}

#[cfg(not(test))]
fn ensure_launcher_keybindings_seeded() {
    let dir = sys::exe_dir();
    if dir.is_empty() {
        return;
    }
    seed_keybindings_in_dir(&dir);
    if let Some(parent) = parent_wide_dir(&dir) {
        let parent_dll = sys::WidePath::join(&[&parent], "mods\\viper_dive_and_shoot.dll");
        if sys::file_attributes(&parent_dll).is_some() {
            seed_keybindings_in_dir(&parent);
        }
    }
}

// ---------------------------------------------------------------------------
// Verified GTA VI 1.0.2.1 bullet shooting native wrapper
// ---------------------------------------------------------------------------

struct Natives {
    resolved: bool,
    shoot_ignore: Option<usize>,
    shoot_basic: Option<usize>,
}

impl Natives {
    const fn new() -> Self {
        Self {
            resolved: false,
            shoot_ignore: None,
            shoot_basic: None,
        }
    }

    fn ensure(&mut self) {
        if self.resolved {
            return;
        }
        self.resolved = true;
        // SAFETY: runs inside VIper's game hook on a verified patched image.
        let idx = unsafe { raw::index_running_game() };
        let find = |h: u64| {
            idx.binary_search_by_key(&h, |e| e.0)
                .ok()
                .map(|i| game_addr(idx[i].1))
        };
        self.shoot_ignore = find(HASH_SHOOT_IGNORE_ENTITY);
        self.shoot_basic = find(HASH_SHOOT_BASIC);
        viper::log!(
            "dive-and-shoot v{MOD_VERSION}: resolved shoot_ignore={} shoot_basic={}",
            self.shoot_ignore.is_some(),
            self.shoot_basic.is_some()
        );
    }

    fn shoot_bullet(
        &mut self,
        from: Vec3,
        to: Vec3,
        damage: i32,
        weapon_hash: u32,
        owner: Handle,
    ) -> bool {
        self.ensure();
        if let Some(handler) = self.shoot_ignore {
            let mut a = Args::new();
            // MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS_IGNORE_ENTITY (16 slots, 0 ret)
            a.vec3(from)
                .vec3(to)
                .i32(damage)
                .bool(true)
                .u32(weapon_hash)
                .handle(owner)
                .bool(true)
                .f32(-1.0)
                .bool(false)
                .handle(owner)
                .handle(Handle::NONE);
            // SAFETY: handler resolved by hash; 16-slot layout matches verified GTA VI 1.0.2.1 natives.
            unsafe { raw::invoke(handler, &a, 0) };
            return true;
        }
        if let Some(handler) = self.shoot_basic {
            let mut a = Args::new();
            // MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS (12 slots, 0 ret)
            a.vec3(from)
                .vec3(to)
                .i32(damage)
                .bool(true)
                .u32(weapon_hash)
                .handle(owner)
                .bool(true)
                .f32(-1.0)
                .bool(false);
            // SAFETY: handler resolved by hash; 12-slot layout matches verified GTA VI 1.0.2.1 natives.
            unsafe { raw::invoke(handler, &a, 0) };
            return true;
        }
        false
    }
}

/// Estimates fire-rate interval (ms) and bullet damage from a weapon's display name / group.
fn weapon_cadence_and_damage(name_hint: &str) -> (u64, i32) {
    let lower = name_hint.to_ascii_lowercase();
    if lower.contains("shotgun") || lower.contains("pump") || lower.contains("sawed") {
        (520, 95)
    } else if lower.contains("sniper") || lower.contains("marksman") {
        (650, 140)
    } else if lower.contains("rpg") || lower.contains("launcher") || lower.contains("grenade") {
        (900, 180)
    } else if lower.contains("smg")
        || lower.contains("uzi")
        || lower.contains("mac")
        || lower.contains("mp5")
        || lower.contains("micro")
    {
        (95, 38)
    } else if lower.contains("rifle")
        || lower.contains("carbine")
        || lower.contains("ak")
        || lower.contains("mg")
        || lower.contains("lmg")
    {
        (115, 48)
    } else {
        // Pistols and general sidearms.
        (175, 45)
    }
}

// ---------------------------------------------------------------------------
// Muzzle position (read-only skeleton query)
// ---------------------------------------------------------------------------

/// Computes the world-space position of the ped's right hand (`SKEL_R_HAND`), if available.
fn right_hand_world_pos(ped: &Ped<'_>) -> Option<Vec3> {
    let skel = native_mesh::ped_skeleton(ped);
    if skel == 0 {
        return None;
    }
    let idx = native_mesh::skeleton_bone_index(skel, skel_bones::SKEL_R_HAND)?;
    if idx < 0 {
        return None;
    }
    // SAFETY: `skel` is a live `crSkeleton` returned by `ped_skeleton(ped)`.
    let view = unsafe { SkeletonBufferView::from_skeleton(skel)? };
    let obj = view.read_object(view.bone_to_slot(idx as usize)?)?;
    if !obj.trans[0].is_finite() || !obj.trans[1].is_finite() || !obj.trans[2].is_finite() {
        return None;
    }
    let ped_pos = ped.position().ok()?;
    let [right, fwd, up] = ped.basis().ok()?;
    Some(ped_pos + right * obj.trans[0] + fwd * obj.trans[1] + up * obj.trans[2])
}

// ---------------------------------------------------------------------------
// Runtime state, override restoration & combat shooting
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug)]
struct SavedOverrides {
    can_ragdoll: bool,
    bullet_mult: f32,
    vehicle_mult: f32,
    fall_mult: f32,
}

struct ModState {
    config: DiveConfig,
    sm: DiveStateMachine,
    natives: Natives,
    tick_task: Option<TaskId>,
    prev_jump_pressed: bool,
    /// Last time (ms) any aim signal was seen: pressing Jump/Cross can end the game's aim before
    /// the next tick reads it, so a short grace keeps the chord from being missed.
    last_aim_seen_ms: u64,
    slow_mo_applied: bool,
    saved_overrides: Option<SavedOverrides>,
    active_weapon: Option<Weapon>,
    last_native_fired_ms: u32,
    last_custom_shot_ms: u64,
    cached_weapon_cadence: (u32, u64, i32),
    /// The dive key as the player reads it (their binding, else the default).
    dive_key: String,
    /// Where the running dive started (for the end-of-dive log line).
    dive_start_pos: Option<Vec3>,
    /// Last "jump without aim" log line (rate limit).
    last_jump_no_aim_log_ms: u64,
    /// The running dive's jump.
    flight: Option<Flight>,
}

impl ModState {
    fn new() -> Self {
        Self {
            config: DiveConfig::default(),
            sm: DiveStateMachine::default(),
            natives: Natives::new(),
            tick_task: None,
            prev_jump_pressed: false,
            last_aim_seen_ms: 0,
            slow_mo_applied: false,
            saved_overrides: None,
            active_weapon: None,
            last_native_fired_ms: 0,
            last_custom_shot_ms: 0,
            cached_weapon_cadence: (0, 175, 45),
            dive_key: String::from(DEFAULT_KEY_DIVE_SHOOT),
            dive_start_pos: None,
            last_jump_no_aim_log_ms: 0,
            flight: None,
        }
    }

    fn load_store(&mut self, g: &Game<'_>) {
        let store = g.store();
        if let Some(v) = store.get_bool(KEY_ENABLED) {
            self.config.enabled = v;
        }
        if let Some(v) = store.get_bool(KEY_AIM_JUMP) {
            self.config.trigger_aim_jump = v;
        }
        if let Some(v) = store.get_i64(KEY_STYLE) {
            self.config.style = DiveStyle::from_u64(v.max(0) as u64);
        }
        if let Some(v) = store.get_i64(KEY_SLOW_MO) {
            self.config.slow_mo = SlowMoPreset::from_u64(v.max(0) as u64);
        }
        if let Some(v) = store.get_i64(KEY_POWER) {
            self.config.power = DivePower::from_u64(v.max(0) as u64);
        }
        if let Some(v) = store.get_bool(KEY_IFRAMES) {
            self.config.dodge_iframes = v;
        }
    }

    fn save_store(&self, g: &Game<'_>) {
        let store = g.store();
        let _ = store.set(KEY_ENABLED, self.config.enabled);
        let _ = store.set(KEY_AIM_JUMP, self.config.trigger_aim_jump);
        let _ = store.set(KEY_STYLE, self.config.style.to_u64());
        let _ = store.set(KEY_SLOW_MO, self.config.slow_mo.to_u64());
        let _ = store.set(KEY_POWER, self.config.power.to_u64());
        let _ = store.set(KEY_IFRAMES, self.config.dodge_iframes);
        let _ = store.save();
    }

    fn cadence_and_damage(&mut self, g: &Game<'_>, weapon: Weapon) -> (u64, i32) {
        let h = weapon.hash();
        if self.cached_weapon_cadence.0 == h {
            return (self.cached_weapon_cadence.1, self.cached_weapon_cadence.2);
        }
        let mut res = (175u64, 45i32);
        for info in g.weapons() {
            if info.weapon == weapon {
                res = weapon_cadence_and_damage(&info.name);
                break;
            }
        }
        self.cached_weapon_cadence = (h, res.0, res.1);
        res
    }
}

fn control_active(g: &Game<'_>, c: Control) -> bool {
    controls::pressed(g, c) || controls::just_pressed(g, c) || controls::value(g, c) > 0.15
}

fn is_fire_control_active(g: &Game<'_>) -> bool {
    control_active(g, controls::ATTACK)
        || control_active(g, CTRL_ATTACK2)
        || viper::pad::read_game_pad(viper_rt::sys::now_ms()).right_trigger >= RAW_TRIGGER_AIM
}

/// Whether the player counts as aiming: aiming now, or within [`AIM_GRACE_MS`] of the last aim
/// signal (`last_seen_ms == 0` means never).
fn aim_recent(aim_now: bool, last_seen_ms: u64, now_ms: u64) -> bool {
    aim_now || (last_seen_ms != 0 && now_ms.saturating_sub(last_seen_ms) <= AIM_GRACE_MS)
}

fn apply_iframes(me: &Ped<'_>, st: &mut ModState, active: bool) {
    if active {
        if st.saved_overrides.is_none() {
            st.saved_overrides = Some(SavedOverrides {
                can_ragdoll: me.can_ragdoll().unwrap_or(true),
                bullet_mult: me.damage_multiplier(DamageType::BULLET).unwrap_or(1.0),
                vehicle_mult: me.damage_multiplier(DamageType::VEHICLE).unwrap_or(1.0),
                fall_mult: me.damage_multiplier(DamageType::FALL).unwrap_or(1.0),
            });
            let _ = me.set_can_ragdoll(false);
            let _ = me.set_proof(DamageType::BULLET, true);
            let _ = me.set_proof(DamageType::VEHICLE, true);
            let _ = me.set_proof(DamageType::FALL, true);
        }
    } else if let Some(saved) = st.saved_overrides.take() {
        let _ = me.set_can_ragdoll(saved.can_ragdoll);
        let _ = me.set_damage_multiplier(DamageType::BULLET, saved.bullet_mult);
        let _ = me.set_damage_multiplier(DamageType::VEHICLE, saved.vehicle_mult);
        let _ = me.set_damage_multiplier(DamageType::FALL, saved.fall_mult);
    }
}

fn restore_all_overrides(g: &Game<'_>, st: &mut ModState) {
    if st.slow_mo_applied {
        let _ = g.set_slow_motion(None);
        st.slow_mo_applied = false;
    }
    if let Ok(me) = g.player() {
        apply_iframes(&me, st, false);
    } else {
        st.saved_overrides = None;
    }
    st.active_weapon = None;
}

fn check_live_eligibility(g: &Game<'_>, me: &Ped<'_>) -> bool {
    let alive = me.death_state().is_ok_and(|d| d == DeathState::Alive);
    let in_vehicle = me.vehicle().ok().flatten().is_some();
    let Ok(pos) = me.position() else {
        return false;
    };
    let vel_z = me.velocity().map(|v| v.z).unwrap_or(0.0);
    let in_water = g
        .water_height(pos)
        .ok()
        .flatten()
        .is_some_and(|wz| pos.z <= wz + WATER_SURFACE_MARGIN_M);

    let ground_clearance = g
        .raycast(
            pos + Vec3::new(0.0, 0.0, 0.25),
            pos - Vec3::new(0.0, 0.0, 12.0),
            Hits::MAP | Hits::OBJECTS | Hits::VEHICLES,
            Some(&me.entity()),
        )
        .ok()
        .flatten()
        .map(|hit| (pos.z - hit.position.z).max(0.0));

    is_dive_eligible(alive, in_vehicle, vel_z, ground_clearance, in_water)
}

/// Hotkey path: starts a dive, logs the attempt, and tells the player why when it can't.
fn trigger_dive(g: &Game<'_>, state: &Rc<RefCell<ModState>>, notify_on_reject: bool) -> Result<()> {
    match start_dive(g, state) {
        Ok(()) => viper::log!("dive-and-shoot v{MOD_VERSION}: hotkey {} -> dive", state.borrow().dive_key),
        Err(why) => {
            viper::log!(
                "dive-and-shoot v{MOD_VERSION}: hotkey {} -> no dive: {why}",
                state.borrow().dive_key
            );
            if notify_on_reject {
                let msg = match why {
                    WHY_DISABLED => "Dive & Shoot is disabled in the mod menu.",
                    WHY_INELIGIBLE => "Dive & Shoot only works on solid ground on foot.",
                    _ => "",
                };
                if !msg.is_empty() {
                    let _ = g.notify(msg);
                }
            }
        }
    }
    Ok(())
}

const WHY_DISABLED: &str = "mod disabled in its menu";
const WHY_INELIGIBLE: &str = "not on solid ground on foot (vehicle, water, falling or dead)";
const WHY_BUSY: &str = "a dive is running or cooling down";
const WHY_NO_PLAYER: &str = "no player ped";
const WHY_NO_JUMP: &str = "the game's jump request was not found in this game version";

/// Starts a dive; `Err` says why not.
fn start_dive(g: &Game<'_>, state: &Rc<RefCell<ModState>>) -> core::result::Result<(), &'static str> {
    let cfg = state.borrow().config;
    if !cfg.enabled {
        return Err(WHY_DISABLED);
    }

    let me = g.player().map_err(|_| WHY_NO_PLAYER)?;
    if !check_live_eligibility(g, &me) {
        return Err(WHY_INELIGIBLE);
    }

    let cam = g.gameplay_camera();
    let move_lr = controls::value(g, controls::MOVE_LR);
    let move_ud = controls::value(g, controls::MOVE_UD);
    let (dir, dir_kind) = compute_dive_direction(cam.rotation.yaw, move_lr, move_ud);
    let now_ms = g.now_ms();

    let weapon_in_hand = me.weapon_in_hand().ok().flatten();
    let last_fired = me.last_fired_ms().unwrap_or(0);

    if !state.borrow_mut().sm.can_start(now_ms) {
        return Err(WHY_BUSY);
    }
    // The dive is the game's own jump, carried along the dive direction.
    if !request_game_jump(&me) {
        return Err(WHY_NO_JUMP);
    }

    let actions = {
        let mut st = state.borrow_mut();
        match st.sm.start(now_ms, dir, dir_kind, cfg) {
            Ok(act) => {
                st.active_weapon = weapon_in_hand;
                st.last_native_fired_ms = last_fired;
                st.last_custom_shot_ms = 0;
                act
            }
            Err(_) => return Err(WHY_BUSY),
        }
    };

    // Subtle tactile audio cue.
    let _ = audio::play_frontend(g, MENU_SOUNDS, SOUND_DIVE_WHOOSH);

    let mut st = state.borrow_mut();
    st.dive_start_pos = me.position().ok();
    st.flight = Some(Flight { started_ms: now_ms, airborne: false, landed: false });
    apply_tick_actions(g, &me, &mut st, actions, now_ms);
    viper::log!(
        "dive-and-shoot v{MOD_VERSION}: started {} ({}) slow_mo={} power={}",
        cfg.style.label(),
        dir_kind.label(),
        cfg.slow_mo.label(),
        cfg.power.label()
    );
    Ok(())
}

fn try_dive_shoot(g: &Game<'_>, me: &Ped<'_>, st: &mut ModState, now_ms: u64) {
    // Refresh equipped firearm if player still has one; keep it drawn if needed.
    let current_wep = me.weapon_in_hand().ok().flatten();
    if let Some(w) = current_wep {
        st.active_weapon = Some(w);
    } else if let Some(saved) = st.active_weapon {
        if me.has_weapon(saved).unwrap_or(false) {
            let _ = me.select_weapon(saved);
        }
    }

    let Some(weapon) = st.active_weapon else {
        return;
    };

    // Only fire firearms (weapons that use an ammo type).
    if me.ammo_type(weapon).ok().flatten().is_none() {
        return;
    }

    // Track whether GTA VI's native shooting already fired a shot recently.
    let native_fired = me.last_fired_ms().unwrap_or(0);
    if native_fired != 0 && native_fired != st.last_native_fired_ms {
        st.last_native_fired_ms = native_fired;
        return;
    }

    if !is_fire_control_active(g) {
        return;
    }

    let (cadence_ms, damage) = st.cadence_and_damage(g, weapon);
    if now_ms.saturating_sub(st.last_custom_shot_ms) < cadence_ms {
        return;
    }

    // If native shooting just fired within the grace window, don't double-shoot.
    if native_fired != 0 && (now_ms as u32).wrapping_sub(native_fired) < NATIVE_SHOT_GRACE_MS {
        return;
    }

    // Respect ammo when infinite ammo is OFF.
    let inf_ammo = g.player().is_ok_and(|p| p.has_infinite_ammo());
    if !inf_ammo && me.has_weapon(weapon).unwrap_or(false) {
        match me.ammo(weapon) {
            Ok(0) => return,
            Ok(ammo) => {
                let _ = me.set_ammo(weapon, ammo.saturating_sub(1));
            }
            Err(_) => {}
        }
    }

    let cam = g.gameplay_camera();
    let cam_fwd = camera::direction(cam.rotation);
    let ray_start = cam.position + cam_fwd * 1.1;
    let ray_end = cam.position + cam_fwd * 180.0;

    let target = g
        .raycast(ray_start, ray_end, Hits::EVERYTHING, Some(&me.entity()))
        .ok()
        .flatten()
        .map(|h| h.position)
        .unwrap_or(cam.position + cam_fwd * 150.0);

    let muzzle = if let Some(hand_pos) = right_hand_world_pos(me) {
        hand_pos + cam_fwd * 0.35
    } else if let Ok(ped_pos) = me.position() {
        ped_pos + Vec3::new(0.0, 0.0, 0.75) + cam_fwd * 0.55
    } else {
        return;
    };

    let Ok(owner) = me.entity().handle() else {
        return;
    };

    if st
        .natives
        .shoot_bullet(muzzle, target, damage, weapon.hash(), owner)
    {
        st.last_custom_shot_ms = now_ms;
    }
}

fn apply_tick_actions(
    g: &Game<'_>,
    me: &Ped<'_>,
    st: &mut ModState,
    act: TickActions,
    now_ms: u64,
) {
    if act.restore_all {
        restore_all_overrides(g, st);
        return;
    }

    // Apply or clear dodge i-frames.
    apply_iframes(me, st, act.iframes_active);

    // Apply slow-mo if requested; restore if not.
    if let Some(scale) = act.desired_time_scale {
        if g.set_slow_motion(Some(scale)).is_ok() {
            st.slow_mo_applied = true;
        }
    } else if st.slow_mo_applied {
        let _ = g.set_slow_motion(None);
        st.slow_mo_applied = false;
    }

    // Carry the game's own jump along the dive direction (velocity only, never a position).
    if act.phase.is_active() {
        fly_step(me, st, now_ms);
    }

    // Shoot while diving & rolling.
    if act.allow_shooting {
        try_dive_shoot(g, me, st, now_ms);
    }
}

/// The game's jump request `Ped_RequestJumpEx(ped, &flags, target, target word)` (game
/// 0x142FE8830). With no target the game computes one from the ped, and the word 0x200 keeps the
/// standing-jump clip. Measured 2026-12-12 on the headless game: it starts the real jump task
/// (type 437, in the motion tree) even while the player aims a gun; the gun task yields during
/// the hop and comes back on landing. The game ignores velocity set on a ped on the ground, but
/// keeps velocity set during the jump: that is what moves the dive.
const REQUEST_JUMP_EX_RVA: u32 = 0x02FE_8830;
const REQUEST_JUMP_EX_SIG: [u8; 14] = [0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xF8, 0x01, 0x00, 0x00, 0x48, 0x89, 0xD3];

#[cfg(not(test))]
fn request_game_jump(me: &Ped<'_>) -> bool {
    let at = game_addr(REQUEST_JUMP_EX_RVA);
    let Some(r) = sys::query(at) else { return false };
    if !r.readable() || at + REQUEST_JUMP_EX_SIG.len() > r.base + r.size {
        return false;
    }
    // SAFETY: committed and readable (checked above).
    let code = unsafe { core::slice::from_raw_parts(at as *const u8, REQUEST_JUMP_EX_SIG.len()) };
    if code != REQUEST_JUMP_EX_SIG {
        return false;
    }
    let ped = me.entity().address();
    if ped == 0 {
        return false;
    }
    let flags = 0u32;
    // SAFETY: prologue verified; `ped` is the live player CPed and this runs on the game thread.
    unsafe {
        let f: extern "C" fn(usize, *const u32, usize, u32) -> usize = core::mem::transmute(at);
        f(ped, &flags, 0, 0x200);
    }
    true
}

#[cfg(test)]
fn request_game_jump(_me: &Ped<'_>) -> bool {
    false
}

/// A running dive's flight: the game's jump, pushed along the dive direction.
#[derive(Clone, Copy, Debug)]
struct Flight {
    started_ms: u64,
    /// The game took the launch velocity (the jump is under way).
    airborne: bool,
    /// The jump ended: the game zeroed the push (landed, or hit a wall).
    landed: bool,
}

/// The jump's wind-up takes ~0.5 s of game time, so ~1 s at 50% slow motion; give it this long
/// (real time) to leave the ground before giving up.
const JUMP_START_TIMEOUT_MS: u64 = 1_600;
/// A flight that hasn't landed by then (real time) is let go.
const FLIGHT_MAX_MS: u64 = 3_500;

fn fly_step(me: &Ped<'_>, st: &mut ModState, now_ms: u64) {
    let Some(mut f) = st.flight else { return };
    if f.landed {
        return;
    }
    let (h_speed, up_speed) = st.sm.power.launch_speeds(st.sm.style);
    let dir = Vec3::new(st.sm.dir.x, st.sm.dir.y, 0.0);
    if now_ms.saturating_sub(f.started_ms) > FLIGHT_MAX_MS {
        f.landed = true;
        st.flight = Some(f);
        return;
    }
    let v = me.velocity().unwrap_or(Vec3::ZERO);
    let along = v.x * dir.x + v.y * dir.y;
    if !f.airborne {
        if along > 0.5 * h_speed {
            f.airborne = true;
        } else if now_ms.saturating_sub(f.started_ms) > JUMP_START_TIMEOUT_MS {
            viper::log!("dive-and-shoot v{MOD_VERSION}: the game did not start a jump; no dive");
            f.landed = true;
            st.flight = Some(f);
            return;
        } else {
            // Launch: the game keeps it only once its jump has started (a tick or two).
            let _ = me.set_velocity(dir * h_speed + Vec3::new(0.0, 0.0, up_speed));
            st.flight = Some(f);
            return;
        }
    }
    if along < 0.35 * h_speed {
        // Landed (or stopped by a wall): the game owns the ped again.
        f.landed = true;
        st.flight = Some(f);
        return;
    }
    // Keep the horizontal speed; gravity keeps the vertical one.
    let _ = me.set_velocity(Vec3::new(dir.x * h_speed, dir.y * h_speed, v.z));
    st.flight = Some(f);
}

fn tick_mod(g: &Game<'_>, state: &Rc<RefCell<ModState>>) {
    let now_ms = g.now_ms();
    let Ok(me) = g.player() else {
        let mut st = state.borrow_mut();
        let act = st.sm.abort(now_ms, false);
        if act.restore_all {
            restore_all_overrides(g, &mut st);
        }
        return;
    };

    // Check active dive abort conditions (death, vehicle entry, water, disabled).
    let active = state.borrow().sm.is_active();
    if active {
        let enabled = state.borrow().config.enabled;
        let alive = me.death_state().is_ok_and(|d| d == DeathState::Alive);
        let in_vehicle = me.vehicle().ok().flatten().is_some();
        let in_water = me
            .position()
            .ok()
            .and_then(|pos| {
                g.water_height(pos)
                    .ok()
                    .flatten()
                    .map(|wz| pos.z <= wz + WATER_SURFACE_MARGIN_M)
            })
            .unwrap_or(false);

        if !enabled || !alive || in_vehicle || in_water {
            let mut st = state.borrow_mut();
            let act = st.sm.abort(now_ms, false);
            if act.restore_all {
                restore_all_overrides(g, &mut st);
            }
            return;
        }

        let mut st = state.borrow_mut();
        // The dive lasts as long as the game's jump: until it lands, the state machine stays in
        // its airborne phase (slow motion and shooting go on).
        if st.flight.is_some_and(|f| !f.landed) {
            let hold_at = st.sm.style.airborne_end_ms().saturating_sub(TICK_INTERVAL_MS * 2);
            if now_ms.saturating_sub(st.sm.started_ms) > hold_at {
                st.sm.started_ms = now_ms.saturating_sub(hold_at);
            }
        }
        let act = st.sm.tick(now_ms);
        apply_tick_actions(g, &me, &mut st, act, now_ms);
        if !st.sm.is_active() {
            if let (Some(from), Ok(to)) = (st.dive_start_pos.take(), me.position()) {
                let d = to - from;
                let flew = st.flight.take().is_some_and(|f| f.airborne);
                viper::log!(
                    "dive-and-shoot v{MOD_VERSION}: dive ended, moved {:.1} m (up {:.1} m){}",
                    Vec3::new(d.x, d.y, 0.0).distance(Vec3::ZERO),
                    d.z,
                    if flew { "" } else { ", the jump never started" }
                );
            }
        }
        return;
    }

    // Advance cooldown if needed.
    {
        let mut st = state.borrow_mut();
        if st.sm.phase() == DivePhase::Cooldown {
            let _ = st.sm.tick(now_ms);
        }
    }

    // Aim + Jump auto-trigger (edge-detected on Jump while aiming).
    //
    // Every controller (DualSense included) is read through several sources: the game's own
    // control actions (INPUT_JUMP / INPUT_DIVE, INPUT_AIM / INPUT_ACCURATE_AIM), the raw pad
    // (XInput plus the raw buttons other VIper mods publish on the bus), and the game's aim
    // state. A quick Cross/A tap that starts and ends between two ticks still shows up as
    // "just released", and aim is remembered for a short grace because pressing Jump while
    // aiming can end the game's aim before the next tick reads it.
    //
    // A native DualSense never shows up in XInput: the runtime hands it to the game as a pad, so
    // for it only the game's actions count. Cross / L2 drive the same actions as A / LT (JUMP and
    // FRONTEND_ACCEPT, AIM and FRONTEND_LT), and all of them are read here.
    let pad = viper::pad::read_game_pad(viper_rt::sys::now_ms());
    let src = InputSeen::read(g, &pad);
    let jump_down = src.jump_down();
    let aim_now = src.aim_now();
    let (rising, aiming, verdict) = {
        let mut st = state.borrow_mut();
        if aim_now {
            st.last_aim_seen_ms = now_ms;
        }
        let jump_rising = (jump_down || src.jump_tapped) && !st.prev_jump_pressed;
        st.prev_jump_pressed = jump_down;
        let aiming = aim_recent(aim_now, st.last_aim_seen_ms, now_ms);
        let verdict = if !jump_rising || !aiming {
            None
        } else if !st.config.enabled {
            Some(Err(WHY_DISABLED))
        } else if !st.config.trigger_aim_jump {
            Some(Err("\"Trigger on Aim + Jump\" is off in the mod menu"))
        } else if !st.sm.can_start(now_ms) {
            Some(Err(WHY_BUSY))
        } else {
            Some(Ok(()))
        };
        (jump_rising, aiming, verdict)
    };

    // One line per Jump/Cross press while aiming (or within the aim grace): what was seen, and
    // whether the dive started or why not.
    if rising && aiming {
        let result = match verdict {
            Some(Ok(())) => {
                controls::disable(g, controls::JUMP);
                start_dive(g, state)
            }
            Some(Err(why)) => Err(why),
            None => Ok(()),
        };
        match result {
            Ok(()) => viper::log!("dive-and-shoot v{MOD_VERSION}: aim+jump seen ({}) -> dive", src.describe()),
            Err(why) => viper::log!(
                "dive-and-shoot v{MOD_VERSION}: aim+jump seen ({}) -> no dive: {why}",
                src.describe()
            ),
        }
    } else if rising && st_logs_jump_without_aim(state, now_ms) {
        viper::log!(
            "dive-and-shoot v{MOD_VERSION}: jump seen without aim ({}) -> no dive (hold L2 / LT / right mouse first)",
            src.describe()
        );
    }
}

/// Logs a jump without aim at most once every 10 s (plain jumping is common).
fn st_logs_jump_without_aim(state: &Rc<RefCell<ModState>>, now_ms: u64) -> bool {
    let mut st = state.borrow_mut();
    if st.last_jump_no_aim_log_ms == 0 || now_ms.saturating_sub(st.last_jump_no_aim_log_ms) >= 10_000 {
        st.last_jump_no_aim_log_ms = now_ms;
        true
    } else {
        false
    }
}

/// Every Jump / Aim source read this tick, for the trigger and its log line.
struct InputSeen {
    jump: bool,
    dive: bool,
    accept: bool,
    pad_a: bool,
    jump_tapped: bool,
    is_aiming: bool,
    aim: bool,
    accurate_aim: bool,
    frontend_lt: bool,
    pad_lt: u8,
    pad_connected: bool,
}

impl InputSeen {
    fn read(g: &Game<'_>, pad: &viper::PadState) -> Self {
        let held = |c: Control| controls::pressed(g, c) || controls::just_pressed(g, c);
        Self {
            jump: held(controls::JUMP),
            dive: held(CTRL_DIVE),
            accept: held(CTRL_FRONTEND_ACCEPT),
            pad_a: pad.is_button_down(viper::PadButton::A),
            jump_tapped: controls::just_released(g, controls::JUMP)
                || controls::just_released(g, CTRL_DIVE),
            is_aiming: g.is_aiming(),
            aim: control_active(g, controls::AIM),
            accurate_aim: control_active(g, CTRL_ACCURATE_AIM),
            frontend_lt: control_active(g, CTRL_FRONTEND_LT),
            pad_lt: pad.left_trigger,
            pad_connected: pad.connected,
        }
    }

    fn aim_now(&self) -> bool {
        self.is_aiming || self.aim || self.accurate_aim || self.pad_lt >= RAW_TRIGGER_AIM
            // FRONTEND_LT also reads in menus, so it only counts at the moment Jump is down.
            || (self.frontend_lt && (self.jump || self.dive))
    }

    fn jump_down(&self) -> bool {
        // FRONTEND_ACCEPT is also Enter / the menu accept, so it only counts while aiming.
        self.jump || self.dive || self.pad_a || (self.accept && (self.aim || self.is_aiming))
    }

    fn describe(&self) -> String {
        format!(
            "jump={} dive={} accept={} tapped={} pad_a={} | aiming={} aim={} accurate_aim={} frontend_lt={} pad_lt={} xinput_pad={}",
            self.jump as u8,
            self.dive as u8,
            self.accept as u8,
            self.jump_tapped as u8,
            self.pad_a as u8,
            self.is_aiming as u8,
            self.aim as u8,
            self.accurate_aim as u8,
            self.frontend_lt as u8,
            self.pad_lt,
            self.pad_connected as u8
        )
    }
}

// ---------------------------------------------------------------------------
// Standardized Mod Menu (`Dive & Shoot v0.1.1`)
// ---------------------------------------------------------------------------

struct DiveShootMenu {
    state: Rc<RefCell<ModState>>,
}

impl DiveShootMenu {
    fn build_rows(&self) -> Vec<Row> {
        let st = self.state.borrow();
        let cfg = st.config;
        alloc::vec![
            Row::toggle("Enabled", cfg.enabled)
                .description("Master switch for Dive & Shoot"),
            Row::toggle("Trigger on Aim + Jump", cfg.trigger_aim_jump)
                .description("Dive on Jump while aiming: RMB+Space / LT+A / L2+Cross"),
            Row::action("Dive Style")
                .detail(cfg.style.label())
                .description("Shootdodge Dive (full leap) or Combat Roll (tight dodge)"),
            Row::action("Dive Slow-Mo")
                .detail(cfg.slow_mo.label())
                .description("Bullet-time slow motion during dive (always restores 1.0x)"),
            Row::action("Dive Power")
                .detail(cfg.power.label())
                .description("Horizontal lunge distance & launch impulse"),
            Row::toggle("Dodge I-Frames (0.35s)", cfg.dodge_iframes)
                .description("Brief anti-ragdoll & grazing protection during launch"),
            Row::action("Test Dive Now")
                .detail(st.dive_key.clone())
                .description("Trigger a dive immediately (or press your bound hotkey)"),
        ]
    }

    fn build_page(&self) -> Page {
        Page::new(PAGE_MAIN, format!("Dive & Shoot v{MOD_VERSION}"), self.build_rows())
    }

    fn refresh(&self, menu: &mut Menu) {
        if let Some(p) = menu.page_mut() {
            p.set_rows(self.build_rows());
        }
    }
}

impl MenuHandler for DiveShootMenu {
    fn open(&mut self, _g: &Game<'_>) -> Result<Page> {
        Ok(self.build_page())
    }

    fn event(&mut self, g: &Game<'_>, menu: &mut Menu, event: Event) -> Result<()> {
        match event {
            Event::Toggled {
                page: PAGE_MAIN,
                row: ROW_ENABLED,
                on,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.enabled = on;
                    if !on {
                        let act = st.sm.abort(g.now_ms(), false);
                        if act.restore_all {
                            restore_all_overrides(g, &mut st);
                        }
                    }
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Toggled {
                page: PAGE_MAIN,
                row: ROW_AIM_JUMP,
                on,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.trigger_aim_jump = on;
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Selected {
                page: PAGE_MAIN,
                row: ROW_STYLE,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.style = st.config.style.cycle();
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Selected {
                page: PAGE_MAIN,
                row: ROW_SLOW_MO,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.slow_mo = st.config.slow_mo.cycle();
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Selected {
                page: PAGE_MAIN,
                row: ROW_POWER,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.power = st.config.power.cycle();
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Toggled {
                page: PAGE_MAIN,
                row: ROW_IFRAMES,
                on,
            } => {
                {
                    let mut st = self.state.borrow_mut();
                    st.config.dodge_iframes = on;
                    st.save_store(g);
                }
                self.refresh(menu);
            }
            Event::Selected {
                page: PAGE_MAIN,
                row: ROW_TEST_DIVE,
            } => {
                menu.close();
                let _ = trigger_dive(g, &self.state, true);
            }
            _ => {}
        }
        Ok(())
    }
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

fn register(m: &mut Mod) {
    m.author("VIper Community");
    let state = Rc::new(RefCell::new(ModState::new()));
    let probe_on = m.setting_bool("probe_controls").unwrap_or(false);

    // Standardized mod menu (launcher auto-assigns a free F5-F12 key in Key Bindings).
    m.mod_menu(DiveShootMenu {
        state: Rc::clone(&state),
    });

    // Dedicated dive hotkey (default 1, auto-seeded into mods/viper_dive_and_shoot.toml). The
    // one-time move off the old Alt+V default runs first, so a moved key works from this start on.
    let keys = hotkeys::load_and_migrate();
    state.borrow_mut().dive_key =
        hotkeys::key_label(hotkeys::key_now(m, keys.as_ref(), "dive_shoot"), DEFAULT_KEY_DIVE_SHOOT);
    let s_action = Rc::clone(&state);
    hotkeys::action_now(m, keys.as_ref(), "dive_shoot", Chord::new(Key::D1), move |g| {
        trigger_dive(g, &s_action, true)
    });

    // Startup: seed TOML keybind, load persisted settings, start fast tick loop.
    let s_start = Rc::clone(&state);
    m.on_start(move |g| {
        #[cfg(not(test))]
        ensure_launcher_keybindings_seeded();

        {
            let mut st = s_start.borrow_mut();
            st.load_store(g);
            if let Some(old) = st.tick_task.take() {
                g.cancel(old);
            }
        }

        if probe_on {
            let mut p = probe::Probe::new();
            g.every(16, move |g| {
                p.tick(g);
                Ok(Flow::Continue)
            });
        }
        let s_tick = Rc::clone(&s_start);
        let task = g.every(TICK_INTERVAL_MS, move |g| {
            tick_mod(g, &s_tick);
            Ok(Flow::Continue)
        });
        s_start.borrow_mut().tick_task = Some(task);
        viper::log!("dive-and-shoot v{MOD_VERSION} ready (hotkey {} or Aim+Jump)", s_start.borrow().dive_key);
        Ok(())
    });

    // Clean unload / hot-reload: ALWAYS restore 1.0x time scale and ped overrides.
    let s_unload = Rc::clone(&state);
    m.on_unload(move |g| {
        let mut st = s_unload.borrow_mut();
        if let Some(task) = st.tick_task.take() {
            g.cancel(task);
        }
        let _ = st.sm.abort(g.now_ms(), false);
        restore_all_overrides(g, &mut st);
        viper::log!("dive-and-shoot v{MOD_VERSION} unloaded cleanly");
        Ok(())
    });
}

// ---------------------------------------------------------------------------
// Host unit tests (`cargo test --lib --target aarch64-apple-darwin`)
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use core::f32::consts::FRAC_PI_2;

    fn assert_vec_near(actual: Vec3, expected: Vec3, eps: f32) {
        assert!(
            (actual.x - expected.x).abs() <= eps
                && (actual.y - expected.y).abs() <= eps
                && (actual.z - expected.z).abs() <= eps,
            "expected ({:.3}, {:.3}, {:.3}), got ({:.3}, {:.3}, {:.3})",
            expected.x,
            expected.y,
            expected.z,
            actual.x,
            actual.y,
            actual.z
        );
    }

    #[test]
    fn dive_direction_cardinals_north_facing() {
        // cam_yaw = 0 -> forward is (0, 1, 0), right is (1, 0, 0).
        let (fwd, kind) = compute_dive_direction(0.0, 0.0, -1.0);
        assert_eq!(kind, DiveDirKind::Forward);
        assert_vec_near(fwd, Vec3::new(0.0, 1.0, 0.0), 1e-4);

        let (back, kind) = compute_dive_direction(0.0, 0.0, 1.0);
        assert_eq!(kind, DiveDirKind::Backward);
        assert_vec_near(back, Vec3::new(0.0, -1.0, 0.0), 1e-4);

        let (right, kind) = compute_dive_direction(0.0, 1.0, 0.0);
        assert_eq!(kind, DiveDirKind::Right);
        assert_vec_near(right, Vec3::new(1.0, 0.0, 0.0), 1e-4);

        let (left, kind) = compute_dive_direction(0.0, -1.0, 0.0);
        assert_eq!(kind, DiveDirKind::Left);
        assert_vec_near(left, Vec3::new(-1.0, 0.0, 0.0), 1e-4);

        // Deadzone defaults to forward.
        let (neutral, kind) = compute_dive_direction(0.0, 0.05, -0.05);
        assert_eq!(kind, DiveDirKind::Forward);
        assert_vec_near(neutral, Vec3::new(0.0, 1.0, 0.0), 1e-4);
    }

    #[test]
    fn dive_direction_rotated_camera_and_diagonal() {
        // cam_yaw = +PI/2 (west): forward = (-1, 0, 0), right = (0, 1, 0).
        let (fwd, kind) = compute_dive_direction(FRAC_PI_2, 0.0, -1.0);
        assert_eq!(kind, DiveDirKind::Forward);
        assert_vec_near(fwd, Vec3::new(-1.0, 0.0, 0.0), 1e-4);

        let (right, kind) = compute_dive_direction(FRAC_PI_2, 1.0, 0.0);
        assert_eq!(kind, DiveDirKind::Right);
        assert_vec_near(right, Vec3::new(0.0, 1.0, 0.0), 1e-4);

        // Diagonal input must be normalized to unit length in XY plane.
        let (diag, _) = compute_dive_direction(0.0, 1.0, -1.0);
        assert!((diag.length() - 1.0).abs() < 1e-4);
        assert_eq!(diag.z, 0.0);
    }

    #[test]
    fn state_machine_full_lifecycle_and_slowmo_restore() {
        let mut sm = DiveStateMachine::default();
        let cfg = DiveConfig::default();
        assert_eq!(sm.phase(), DivePhase::Idle);

        // Start dive at t = 1000ms -> Launching.
        let act0 = sm
            .start(1_000, Vec3::new(0.0, 1.0, 0.0), DiveDirKind::Forward, cfg)
            .expect("should start from Idle");
        assert_eq!(act0.phase, DivePhase::Launching);
        assert!(act0.apply_launch_impulse);
        assert!(act0.iframes_active);
        assert_eq!(act0.desired_time_scale, Some(0.50));
        assert!(act0.allow_shooting);
        assert!(!act0.restore_all);

        // Second tick during Launching must not re-apply launch impulse.
        let act1 = sm.tick(1_040);
        assert_eq!(act1.phase, DivePhase::Launching);
        assert!(!act1.apply_launch_impulse);

        // Airborne at t = 1200ms (elapsed 200ms < 350ms -> i-frames still active).
        let act2 = sm.tick(1_200);
        assert_eq!(act2.phase, DivePhase::Airborne);
        assert!(act2.iframes_active);
        assert!(act2.sustain_airborne_factor > 0.0);
        assert_eq!(act2.desired_time_scale, Some(0.50));
        assert!(act2.allow_shooting);

        // Airborne at t = 1400ms (elapsed 400ms >= 350ms -> i-frames expired).
        let act3 = sm.tick(1_400);
        assert_eq!(act3.phase, DivePhase::Airborne);
        assert!(!act3.iframes_active);

        // LandingRoll at t = 1950ms (elapsed 950ms -> slow-mo ramping back toward 1.0).
        let act4 = sm.tick(1_950);
        assert_eq!(act4.phase, DivePhase::LandingRoll);
        assert!(act4.allow_shooting);
        let scale = act4.desired_time_scale.expect("slow-mo ramping");
        assert!(scale > 0.50 && scale < 1.0);

        // Completion at t = 2100ms (elapsed 1100ms) -> Cooldown + restore_all!
        let act5 = sm.tick(2_100);
        assert_eq!(act5.phase, DivePhase::Cooldown);
        assert!(act5.restore_all);
        assert_eq!(act5.desired_time_scale, None);
        assert!(!act5.iframes_active);
        assert!(!act5.allow_shooting);

        // Cannot re-trigger during cooldown.
        let err = sm.start(2_200, Vec3::new(0.0, 1.0, 0.0), DiveDirKind::Forward, cfg);
        assert!(err.is_err());
        assert_eq!(err.unwrap_err(), 350);

        // After cooldown (2100 + 450 = 2550ms) -> returns to Idle and accepts new dive.
        let act6 = sm.tick(2_550);
        assert_eq!(act6.phase, DivePhase::Idle);
        assert!(sm
            .start(2_550, Vec3::new(1.0, 0.0, 0.0), DiveDirKind::Right, cfg)
            .is_ok());
    }

    #[test]
    fn abort_restores_slowmo_and_iframes_immediately() {
        let mut sm = DiveStateMachine::default();
        let cfg = DiveConfig {
            slow_mo: SlowMoPreset::Heavy,
            ..DiveConfig::default()
        };
        let start_act = sm
            .start(5_000, Vec3::new(0.0, 1.0, 0.0), DiveDirKind::Forward, cfg)
            .unwrap();
        assert_eq!(start_act.desired_time_scale, Some(0.35));
        assert!(start_act.iframes_active);

        let abort_act = sm.abort(5_150, false);
        assert_eq!(abort_act.phase, DivePhase::Idle);
        assert!(abort_act.restore_all);
        assert_eq!(abort_act.desired_time_scale, None);
        assert!(!abort_act.iframes_active);

        // Aborting when already idle is a no-op (`restore_all == false`).
        let second_abort = sm.abort(5_200, false);
        assert!(!second_abort.restore_all);
    }

    #[test]
    fn combat_roll_uses_shorter_arc_and_slowmo_off_stays_none() {
        let mut sm = DiveStateMachine::default();
        let cfg = DiveConfig {
            style: DiveStyle::CombatRoll,
            slow_mo: SlowMoPreset::Off,
            power: DivePower::Short,
            ..DiveConfig::default()
        };
        let a0 = sm
            .start(100, Vec3::new(1.0, 0.0, 0.0), DiveDirKind::Right, cfg)
            .unwrap();
        assert_eq!(a0.desired_time_scale, None);
        assert_eq!(sm.tick(400).phase, DivePhase::Airborne);
        assert_eq!(sm.tick(480).phase, DivePhase::LandingRoll);
        let done = sm.tick(820);
        assert_eq!(done.phase, DivePhase::Cooldown);
        assert!(done.restore_all);
    }

    #[test]
    fn eligibility_rejects_vehicle_water_high_fall_and_dead() {
        assert!(is_dive_eligible(true, false, 0.0, Some(0.9), false));
        assert!(!is_dive_eligible(false, false, 0.0, Some(0.9), false));
        assert!(!is_dive_eligible(true, true, 0.0, Some(0.9), false));
        assert!(!is_dive_eligible(true, false, 0.0, Some(0.9), true));
        assert!(!is_dive_eligible(true, false, -6.0, Some(0.9), false));
        assert!(!is_dive_eligible(true, false, 0.0, Some(4.0), false));
        assert!(!is_dive_eligible(true, false, 0.0, None, false));
    }

    #[test]
    fn toml_keybind_seeding_adds_default_without_overwriting_user_bind() {
        // Empty file -> seeds dive_shoot = "1".
        let seeded = seed_missing_keybindings_toml("").expect("should seed empty TOML");
        let (cfg, _) = Config::parse(&seeded);
        assert_eq!(cfg.get("keys.dive_shoot"), Some(DEFAULT_KEY_DIVE_SHOOT));

        // Already seeded -> no change.
        assert!(seed_missing_keybindings_toml(&seeded).is_none());

        // User customized bind & mod settings -> preserved untouched.
        let custom = "[keys]\nmenu = \"F6\"\ndive_shoot = \"X\"\n\n[mod]\nfoo = \"bar\"\n";
        assert!(seed_missing_keybindings_toml(custom).is_none());

        // Existing menu key only -> adds dive_shoot while keeping menu key.
        let menu_only = "[keys]\nmenu = \"F7\"\n";
        let updated = seed_missing_keybindings_toml(menu_only).expect("should add dive_shoot");
        let (cfg2, _) = Config::parse(&updated);
        assert_eq!(cfg2.get("keys.menu"), Some("F7"));
        assert_eq!(cfg2.get("keys.dive_shoot"), Some(DEFAULT_KEY_DIVE_SHOOT));
    }

    #[test]
    fn aim_grace_keeps_chord_when_jump_ends_aim() {
        assert!(aim_recent(true, 0, 1000));
        assert!(!aim_recent(false, 0, 1000));
        assert!(aim_recent(false, 1000, 1000 + AIM_GRACE_MS));
        assert!(!aim_recent(false, 1000, 1001 + AIM_GRACE_MS));
    }
}
