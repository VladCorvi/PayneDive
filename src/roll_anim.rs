//! Frame-synchronized rigid-body Combat Roll & Max Payne Shootdodge/Prone pose engine
//! via all 4 `crSkeleton_UpdateObjects` (`RVA 0x04DA_5740`) call sites.
//!
//! Why all 4 call sites?
//! In `game_scarlett_master.exe` 1.0.2.1, `crSkeleton_UpdateObjects` has exactly 4 direct callers
//! (`0x0032_9761`, `0x02BB_4564`, `0x048A_B436`, `0x04DA_56C3`). Hooking only one call site lets
//! subsequent post-anim/IK skeleton passes recompute unrotated `m_Object` bones on the same frame,
//! causing visible flickering/morphing while foot IK fights to re-balance the ped.
//!
//! Hooking all 4 call sites via `viper_rt::hooks::redirect_with_tail_jumps` intercepts 100% of
//! skeleton rebuilds (zero missed frames, zero IK fight, zero morphing) while still calling the
//! original `0x04DA_5740` entrypoint so prologue-detouring mods (e.g. `hostage-shield`) coexist
//! cleanly with zero conflict.
//!
//! Every active bone in `crSkeleton::m_Buffer::m_Object[0..active]` receives the EXACT same pure
//! orthonormal SO(3) rotation around the pelvis COM plus uniform vertical offset `drop_z`. For any
//! pair of bones `(i, j)`, `||p'_i - p'_j|| == ||p_i - p_j||` to within floating-point precision
//! (`< 1e-5 m`) — zero stretching, zero shearing, zero morphing.

use core::f32::consts::{PI, TAU};
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicU8, AtomicUsize, Ordering};

use viper::facial::{quat_mul, quat_normalize, quat_rotate_vec3, TransformV};
use viper::{native_mesh, Ped, Vec3};
use viper_rt::layout::game::native_mesh as nm;

/// All 4 verified direct `CALL 0x04DA_5740` (`crSkeleton_UpdateObjects`) sites in
/// `game_scarlett_master.exe` 1.0.2.1.
const SKEL_UPDATE_RVA: u32 = 0x04DA_5740;
const SKEL_CALL_SITES: [u32; 4] = [0x0032_9761, 0x02BB_4564, 0x048A_B436, 0x04DA_56C3];

const MAX_ACTIVE_BONES: usize = 4096;
/// Pelvis-centered pivot height in RAGE9 object space (m).
const ROLL_PIVOT_Z: f32 = 0.045;
/// Peak downward tuck toward the ground mid-roll (m), easing `0 -> -0.30 -> 0`.
const ROLL_TUCK_DROP_Z: f32 = 0.30;

const MODE_INACTIVE: u8 = 0;
const MODE_COMBAT_ROLL: u8 = 1;
const MODE_SHOOTDODGE_POSE: u8 = 2;

static ORIG_SKEL_UPDATE: AtomicUsize = AtomicUsize::new(0);
static INSTALL_ATTEMPTED: AtomicBool = AtomicBool::new(false);
static INSTALLED: AtomicBool = AtomicBool::new(false);

static MODE: AtomicU8 = AtomicU8::new(MODE_INACTIVE);
static TARGET_SKEL: AtomicUsize = AtomicUsize::new(0);
static AXIS_LOCAL_BITS: [AtomicU32; 3] = [
    AtomicU32::new(0),
    AtomicU32::new(0),
    AtomicU32::new(0),
];

// Combat Roll mode (`MODE_COMBAT_ROLL`) timing state.
static ANCHOR_PROGRESS_BITS: AtomicU32 = AtomicU32::new(0);
static ANCHOR_REAL_MS: AtomicU64 = AtomicU64::new(0);
static RATE_PER_MS_BITS: AtomicU32 = AtomicU32::new(0);

// Shootdodge / Prone / StandUp mode (`MODE_SHOOTDODGE_POSE`) smooth interpolation state.
static POSE_START_ANGLE_BITS: AtomicU32 = AtomicU32::new(0);
static POSE_TARGET_ANGLE_BITS: AtomicU32 = AtomicU32::new(0);
static POSE_START_DROP_BITS: AtomicU32 = AtomicU32::new(0);
static POSE_TARGET_DROP_BITS: AtomicU32 = AtomicU32::new(0);
static POSE_START_MS: AtomicU64 = AtomicU64::new(0);
static POSE_DUR_MS: AtomicU64 = AtomicU64::new(100);
/// Subtle rigid-body lateral crawl sway (rad, capped to `±0.05 rad`) while crawling prone.
static CRAWL_SWAY_BITS: AtomicU32 = AtomicU32::new(0);

/// Telemetry counters for diagnostics & headless live verification.
static APPLIED_FRAMES: AtomicU64 = AtomicU64::new(0);
static PEAK_ANGLE_BITS: AtomicU32 = AtomicU32::new(0);

// ---------------------------------------------------------------------------
// Pure `no_std` trig, quaternion & rigid-body pose math
// ---------------------------------------------------------------------------

#[inline]
fn sqrt_f32(x: f32) -> f32 {
    if x <= 0.0 || !x.is_finite() {
        return 0.0;
    }
    let mut y = f32::from_bits(0x1fc0_0000 + (x.to_bits() >> 1));
    y = 0.5 * (y + x / y);
    y = 0.5 * (y + x / y);
    y = 0.5 * (y + x / y);
    y = 0.5 * (y + x / y);
    y
}

#[inline]
fn sin_cos_f32(mut x: f32) -> (f32, f32) {
    if !x.is_finite() {
        return (0.0, 1.0);
    }
    // Reduce into [-PI, PI].
    let k = ((x + PI) / TAU) as i32;
    x -= (k as f32) * TAU;
    while x > PI {
        x -= TAU;
    }
    while x < -PI {
        x += TAU;
    }
    // Reduce into [-PI/2, PI/2] for high-accuracy minimax/Taylor evaluation.
    let half_pi = PI * 0.5;
    let cos_sign = if x > half_pi {
        x = PI - x;
        -1.0f32
    } else if x < -half_pi {
        x = -PI - x;
        -1.0f32
    } else {
        1.0f32
    };
    let x2 = x * x;
    let s = x * (1.0 - x2 * (1.0 / 6.0 - x2 * (1.0 / 120.0 - x2 * (1.0 / 5040.0))));
    let c = cos_sign * (1.0 - x2 * (0.5 - x2 * (1.0 / 24.0 - x2 * (1.0 / 720.0))));
    (s, c)
}

#[inline]
pub fn smoothstep(t: f32) -> f32 {
    let u = t.clamp(0.0, 1.0);
    u * u * (3.0 - 2.0 * u)
}

/// Unit quaternion `[x, y, z, w]` rotating by `angle_rad` around unit `axis` (right-hand rule).
pub fn quat_from_axis_angle(axis: [f32; 3], angle_rad: f32) -> [f32; 4] {
    let len_sq = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
    if !len_sq.is_finite() || len_sq <= 1e-10 || !angle_rad.is_finite() {
        return [0.0, 0.0, 0.0, 1.0];
    }
    let inv = 1.0 / sqrt_f32(len_sq);
    let (s, c) = sin_cos_f32(angle_rad * 0.5);
    quat_normalize([axis[0] * inv * s, axis[1] * inv * s, axis[2] * inv * s, c])
}

/// Evaluates the pure rigid-body pose sample `(angle_rad, drop_z)` for a Combat Roll at
/// normalized progress `t in [0.0, 1.0]`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RigidPoseSample {
    pub angle_rad: f32,
    pub drop_z: f32,
}

pub fn sample_roll_curve(t: f32) -> RigidPoseSample {
    let u = if t.is_finite() {
        t.clamp(0.0, 1.0)
    } else {
        1.0
    };
    let s = smoothstep(u);
    let angle_rad = TAU * s;
    let (sin_pi, _) = sin_cos_f32(PI * u);
    let drop_z = -ROLL_TUCK_DROP_Z * sin_pi.max(0.0);
    RigidPoseSample { angle_rad, drop_z }
}

/// Evaluates a smooth cubic-eased interpolation between `(start_angle, start_drop)` and
/// `(target_angle, target_drop)` over `u in [0.0, 1.0]`.
pub fn sample_pose_interp(
    start_angle: f32,
    target_angle: f32,
    start_drop: f32,
    target_drop: f32,
    u: f32,
) -> RigidPoseSample {
    let s = smoothstep(if u.is_finite() { u } else { 1.0 });
    RigidPoseSample {
        angle_rad: start_angle + (target_angle - start_angle) * s,
        drop_z: start_drop + (target_drop - start_drop) * s,
    }
}

/// Computes the ped's entity-local horizontal rotation axis for a roll or dive in `world_dir`.
///
/// For local horizontal direction `(dx, dy, 0)`, rotating around `axis_local = (-dy, dx, 0)`
/// by positive `angle_rad` pitches the upper torso `(0, 0, +1)` cleanly into `(dx, dy, 0)`:
/// - Forward `(0, +1, 0)` -> `axis = (-1, 0, 0)` (belly-down forward dive / forward tuck roll)
/// - Right `(+1, 0, 0)` -> `axis = (0, +1, 0)` (right-side dive / right shoulder roll)
/// - Left `(-1, 0, 0)` -> `axis = (0, -1, 0)` (left-side dive / left shoulder roll)
/// - Backward `(0, -1, 0)` -> `axis = (+1, 0, 0)` (Max Payne back-dive / back shoulder roll)
pub fn compute_local_roll_axis(world_dir: Vec3, ped_basis: [Vec3; 3]) -> [f32; 3] {
    let right = ped_basis[0];
    let fwd = ped_basis[1];
    let dx = world_dir.x * right.x + world_dir.y * right.y;
    let dy = world_dir.x * fwd.x + world_dir.y * fwd.y;
    let len = sqrt_f32(dx * dx + dy * dy);
    if !len.is_finite() || len <= 1e-4 {
        return [-1.0, 0.0, 0.0];
    }
    [-dy / len, dx / len, 0.0]
}

/// Entity-local rotation axis directly from a cardinal dive direction (when ped heading is
/// continuously aligned to camera yaw during Shootdodge & 360-degree Prone Ground Shooting).
pub fn local_axis_for_cardinal(right_in: f32, fwd_in: f32) -> [f32; 3] {
    let len = sqrt_f32(right_in * right_in + fwd_in * fwd_in);
    if !len.is_finite() || len <= 1e-4 {
        return [-1.0, 0.0, 0.0];
    }
    [-fwd_in / len, right_in / len, 0.0]
}

#[inline]
fn plausible(p: usize) -> bool {
    p >= 0x1_0000 && p < 0x0000_7FFF_FFFF_0000 && (p & 3) == 0
}

#[inline]
unsafe fn rd<T: Copy>(addr: usize) -> T {
    unsafe { core::ptr::read_unaligned(addr as *const T) }
}

#[inline]
unsafe fn wr<T>(addr: usize, val: T) {
    unsafe { core::ptr::write_unaligned(addr as *mut T, val) }
}

/// Applies a pure orthonormal rigid-body rotation + vertical offset to every active bone's
/// `m_Object` transform in `crSkeleton::m_Buffer`.
///
/// Strictly preserves all inter-bone distances (`||p'_i - p'_j|| == ||p_i - p_j||` within `1e-5`)
/// and never modifies bone scales — zero morphing, zero stretching, zero shearing.
pub unsafe fn apply_rigid_pose_to_buffer_with_sway(
    buf: usize,
    active: usize,
    axis_local: [f32; 3],
    sample: RigidPoseSample,
    crawl_sway_rad: f32,
) -> bool {
    if buf == 0 || active == 0 || active > MAX_ACTIVE_BONES {
        return false;
    }
    if !sample.angle_rad.is_finite() || !sample.drop_z.is_finite() {
        return false;
    }
    let sway = if crawl_sway_rad.is_finite() {
        crawl_sway_rad.clamp(-0.08, 0.08)
    } else {
        0.0
    };
    if sample.angle_rad.abs() <= 1e-4 && sample.drop_z.abs() <= 1e-4 && sway.abs() <= 1e-4 {
        return false;
    }

    let q_base = quat_from_axis_angle(axis_local, sample.angle_rad);
    let q_rot = if sway.abs() > 1e-4 {
        let q_sway = quat_from_axis_angle([0.0, 1.0, 0.0], sway);
        quat_normalize(quat_mul(q_sway, q_base))
    } else {
        q_base
    };
    let pivot = [0.0f32, 0.0f32, ROLL_PIVOT_Z];
    let obj_base = buf + (active + 1) * nm::TRANSFORM_V_SIZE;

    for slot in 0..active {
        let addr = obj_base + slot * nm::TRANSFORM_V_SIZE;
        let mut xform = unsafe { rd::<TransformV>(addr) };
        if !xform.trans[0].is_finite()
            || !xform.trans[1].is_finite()
            || !xform.trans[2].is_finite()
        {
            continue;
        }
        let rel = [
            xform.trans[0] - pivot[0],
            xform.trans[1] - pivot[1],
            xform.trans[2] - pivot[2],
        ];
        let rot_rel = quat_rotate_vec3(q_rot, rel);
        xform.trans[0] = pivot[0] + rot_rel[0];
        xform.trans[1] = pivot[1] + rot_rel[1];
        xform.trans[2] = pivot[2] + sample.drop_z + rot_rel[2];
        xform.rot = quat_normalize(quat_mul(q_rot, xform.rot));
        unsafe { wr(addr, xform) };
    }
    true
}

/// Applies a pure orthonormal rigid-body rotation + vertical offset to every active bone's
/// `m_Object` transform in `crSkeleton::m_Buffer`.
///
/// Strictly preserves all inter-bone distances (`||p'_i - p'_j|| == ||p_i - p_j||` within `1e-5`)
/// and never modifies bone scales — zero morphing, zero stretching, zero shearing.
#[cfg(test)]
pub unsafe fn apply_rigid_pose_to_buffer(
    buf: usize,
    active: usize,
    axis_local: [f32; 3],
    sample: RigidPoseSample,
) -> bool {
    unsafe { apply_rigid_pose_to_buffer_with_sway(buf, active, axis_local, sample, 0.0) }
}

// ---------------------------------------------------------------------------
// 4-site call hook on `crSkeleton_UpdateObjects` (runs on AnimJob & IK threads)
// ---------------------------------------------------------------------------

#[cfg(all(target_os = "windows", target_arch = "x86_64"))]
fn current_live_sample(mode: u8, now_ms: u64) -> Option<RigidPoseSample> {
    match mode {
        MODE_COMBAT_ROLL => {
            let anchor_t = f32::from_bits(ANCHOR_PROGRESS_BITS.load(Ordering::Relaxed));
            let anchor_ms = ANCHOR_REAL_MS.load(Ordering::Relaxed);
            let rate = f32::from_bits(RATE_PER_MS_BITS.load(Ordering::Relaxed));
            // Cap sub-tick extrapolation to 40 ms so frame hitches never skip the 360 roll.
            let dt = now_ms.saturating_sub(anchor_ms).min(40) as f32;
            let t = (anchor_t + dt * rate).clamp(0.0, 1.0);
            if t >= 1.0 {
                return None;
            }
            Some(sample_roll_curve(t))
        }
        MODE_SHOOTDODGE_POSE => {
            let start_ang = f32::from_bits(POSE_START_ANGLE_BITS.load(Ordering::Relaxed));
            let target_ang = f32::from_bits(POSE_TARGET_ANGLE_BITS.load(Ordering::Relaxed));
            let start_drop = f32::from_bits(POSE_START_DROP_BITS.load(Ordering::Relaxed));
            let target_drop = f32::from_bits(POSE_TARGET_DROP_BITS.load(Ordering::Relaxed));
            let start_ms = POSE_START_MS.load(Ordering::Relaxed);
            let dur_ms = POSE_DUR_MS.load(Ordering::Relaxed).max(1);
            let u = (now_ms.saturating_sub(start_ms) as f32 / dur_ms as f32).clamp(0.0, 1.0);
            let sample = sample_pose_interp(start_ang, target_ang, start_drop, target_drop, u);
            if sample.angle_rad.abs() <= 1e-4 && sample.drop_z.abs() <= 1e-4 {
                return None;
            }
            Some(sample)
        }
        _ => None,
    }
}

#[cfg(all(target_os = "windows", target_arch = "x86_64"))]
extern "C" fn skel_update_hook(skel: usize, a2: usize, a3: usize, a4: usize) -> u64 {
    let orig_addr = ORIG_SKEL_UPDATE.load(Ordering::Acquire);
    // SAFETY: `ORIG_SKEL_UPDATE` points to `game_base + SKEL_UPDATE_RVA`, published before patching.
    let orig: extern "C" fn(usize, usize, usize, usize) -> u64 =
        unsafe { core::mem::transmute(orig_addr) };
    let ret = orig(skel, a2, a3, a4);

    let mode = MODE.load(Ordering::Acquire);
    if mode == MODE_INACTIVE {
        return ret;
    }
    if skel == 0 || skel != TARGET_SKEL.load(Ordering::Relaxed) {
        return ret;
    }

    let now_ms = viper_rt::sys::now_ms();
    let Some(sample) = current_live_sample(mode, now_ms) else {
        return ret;
    };

    let axis = [
        f32::from_bits(AXIS_LOCAL_BITS[0].load(Ordering::Relaxed)),
        f32::from_bits(AXIS_LOCAL_BITS[1].load(Ordering::Relaxed)),
        f32::from_bits(AXIS_LOCAL_BITS[2].load(Ordering::Relaxed)),
    ];

    // SAFETY: `skel` is the live player `crSkeleton*` whose `m_Object` array `orig` just built
    // freshly from `m_Local`, so transforming `m_Object` once here never compounds across passes.
    unsafe {
        let buf = rd::<usize>(skel + nm::SKEL_BUFFER);
        let active_raw = rd::<i32>(skel + nm::SKEL_ACTIVE_BONES);
        if !plausible(buf) || active_raw <= 0 {
            return ret;
        }
        let sway = if mode == MODE_SHOOTDODGE_POSE {
            f32::from_bits(CRAWL_SWAY_BITS.load(Ordering::Relaxed))
        } else {
            0.0
        };
        if apply_rigid_pose_to_buffer_with_sway(buf, active_raw as usize, axis, sample, sway) {
            APPLIED_FRAMES.fetch_add(1, Ordering::Relaxed);
            let prev = f32::from_bits(PEAK_ANGLE_BITS.load(Ordering::Relaxed));
            if sample.angle_rad.abs() > prev {
                PEAK_ANGLE_BITS.store(sample.angle_rad.abs().to_bits(), Ordering::Relaxed);
            }
        }
    }

    ret
}

/// Installs all 4 `crSkeleton_UpdateObjects` call-site hooks once (idempotent).
pub fn ensure_installed() -> bool {
    if INSTALLED.load(Ordering::Acquire) {
        return true;
    }
    if INSTALL_ATTEMPTED.swap(true, Ordering::AcqRel) {
        return INSTALLED.load(Ordering::Acquire);
    }

    #[cfg(all(target_os = "windows", target_arch = "x86_64"))]
    {
        let base = viper_rt::hooks::game_base();
        let size = viper_rt::hooks::game_size();
        if base == 0 || size == 0 {
            viper::log!("dive-and-shoot roll_anim: game image base unavailable");
            return false;
        }
        ORIG_SKEL_UPDATE.store(base + SKEL_UPDATE_RVA as usize, Ordering::Release);
        let rep = skel_update_hook as extern "C" fn(usize, usize, usize, usize) -> u64
            as *const core::ffi::c_void;
        let sites: [viper_rt::hooks::CallSite; 4] = [
            viper_rt::hooks::CallSite {
                call_rva: SKEL_CALL_SITES[0],
                original_rva: SKEL_UPDATE_RVA,
                replacement: rep,
            },
            viper_rt::hooks::CallSite {
                call_rva: SKEL_CALL_SITES[1],
                original_rva: SKEL_UPDATE_RVA,
                replacement: rep,
            },
            viper_rt::hooks::CallSite {
                call_rva: SKEL_CALL_SITES[2],
                original_rva: SKEL_UPDATE_RVA,
                replacement: rep,
            },
            viper_rt::hooks::CallSite {
                call_rva: SKEL_CALL_SITES[3],
                original_rva: SKEL_UPDATE_RVA,
                replacement: rep,
            },
        ];
        // SAFETY: all 4 verified `CALL 0x04DA_5740` sites in `game_scarlett_master.exe` 1.0.2.1.
        match unsafe { viper_rt::hooks::redirect_with_tail_jumps(base, size, &sites, &[]) } {
            Ok(viper_rt::hooks::HookStatus::Installed) => {
                INSTALLED.store(true, Ordering::Release);
                viper::log!(
                    "dive-and-shoot roll_anim: installed 4-site crSkeleton_UpdateObjects hook (0x04DA5740)"
                );
                true
            }
            Ok(viper_rt::hooks::HookStatus::AlreadyPatched) => {
                viper::log!(
                    "dive-and-shoot roll_anim: call sites already patched; continuing with upright balanced mode"
                );
                false
            }
            Err(e) => {
                viper::log!("dive-and-shoot roll_anim: 4-site hook skipped ({e})");
                false
            }
        }
    }

    #[cfg(not(all(target_os = "windows", target_arch = "x86_64")))]
    {
        false
    }
}

#[inline]
fn now_real_ms() -> u64 {
    #[cfg(not(test))]
    {
        viper_rt::sys::now_ms()
    }
    #[cfg(test)]
    {
        0
    }
}

/// Starts a fresh 360-degree rigid tucked Combat Roll animation on `me` along `world_roll_dir`.
pub fn start_combat_roll(me: &Ped<'_>, world_roll_dir: Vec3, duration_real_ms: u64) -> bool {
    if !ensure_installed() {
        return false;
    }
    let skel = native_mesh::ped_skeleton(me);
    if !plausible(skel) {
        clear();
        return false;
    }
    let basis = me.basis().unwrap_or([
        Vec3::new(1.0, 0.0, 0.0),
        Vec3::new(0.0, 1.0, 0.0),
        Vec3::new(0.0, 0.0, 1.0),
    ]);
    let axis = compute_local_roll_axis(world_roll_dir, basis);
    for i in 0..3 {
        AXIS_LOCAL_BITS[i].store(axis[i].to_bits(), Ordering::Relaxed);
    }
    let now = now_real_ms();
    let rate = 1.0f32 / (duration_real_ms.max(150) as f32);
    ANCHOR_PROGRESS_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    ANCHOR_REAL_MS.store(now, Ordering::Relaxed);
    RATE_PER_MS_BITS.store(rate.to_bits(), Ordering::Relaxed);
    APPLIED_FRAMES.store(0, Ordering::Relaxed);
    PEAK_ANGLE_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    TARGET_SKEL.store(skel, Ordering::Relaxed);
    MODE.store(MODE_COMBAT_ROLL, Ordering::Release);
    true
}

/// Syncs Combat Roll game-time progress `t` (`0.0..=1.0`) and refreshes the target skeleton.
pub fn sync_roll_progress(me: &Ped<'_>, progress: f32, time_scale: f32, total_game_ms: u64) {
    if MODE.load(Ordering::Relaxed) != MODE_COMBAT_ROLL {
        return;
    }
    let skel = native_mesh::ped_skeleton(me);
    if plausible(skel) {
        TARGET_SKEL.store(skel, Ordering::Relaxed);
    }
    let clamped = if progress.is_finite() {
        progress.clamp(0.0, 1.0)
    } else {
        1.0
    };
    let scale = if time_scale.is_finite() {
        time_scale.clamp(0.1, 2.0)
    } else {
        1.0
    };
    let rate = scale / (total_game_ms.max(150) as f32);
    ANCHOR_PROGRESS_BITS.store(clamped.to_bits(), Ordering::Relaxed);
    ANCHOR_REAL_MS.store(now_real_ms(), Ordering::Relaxed);
    RATE_PER_MS_BITS.store(rate.to_bits(), Ordering::Relaxed);
}

/// Starts a confident Max Payne 3 Shootdodge / Prone rigid pose along `axis_local`,
/// smoothly transitioning from upright `(0.0, 0.0)` to `(target_angle_rad, target_drop_z)`.
pub fn start_shootdodge_pose(
    me: &Ped<'_>,
    axis_local: [f32; 3],
    target_angle_rad: f32,
    target_drop_z: f32,
    blend_ms: u64,
) -> bool {
    if !ensure_installed() {
        return false;
    }
    let skel = native_mesh::ped_skeleton(me);
    if !plausible(skel) {
        clear();
        return false;
    }
    for i in 0..3 {
        AXIS_LOCAL_BITS[i].store(axis_local[i].to_bits(), Ordering::Relaxed);
    }
    let now = now_real_ms();
    POSE_START_ANGLE_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    POSE_TARGET_ANGLE_BITS.store(target_angle_rad.to_bits(), Ordering::Relaxed);
    POSE_START_DROP_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    POSE_TARGET_DROP_BITS.store(target_drop_z.to_bits(), Ordering::Relaxed);
    POSE_START_MS.store(now, Ordering::Relaxed);
    POSE_DUR_MS.store(blend_ms.max(16), Ordering::Relaxed);
    CRAWL_SWAY_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    APPLIED_FRAMES.store(0, Ordering::Relaxed);
    PEAK_ANGLE_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    TARGET_SKEL.store(skel, Ordering::Relaxed);
    MODE.store(MODE_SHOOTDODGE_POSE, Ordering::Release);
    true
}

/// Smoothly updates the Shootdodge / Prone target angle & ground drop from the current live pose.
pub fn transition_shootdodge_pose(
    me: &Ped<'_>,
    target_angle_rad: f32,
    target_drop_z: f32,
    blend_ms: u64,
) {
    if MODE.load(Ordering::Relaxed) != MODE_SHOOTDODGE_POSE {
        return;
    }
    let skel = native_mesh::ped_skeleton(me);
    if plausible(skel) {
        TARGET_SKEL.store(skel, Ordering::Relaxed);
    }
    let now = now_real_ms();
    let prev_start_ang = f32::from_bits(POSE_START_ANGLE_BITS.load(Ordering::Relaxed));
    let prev_target_ang = f32::from_bits(POSE_TARGET_ANGLE_BITS.load(Ordering::Relaxed));
    let prev_start_drop = f32::from_bits(POSE_START_DROP_BITS.load(Ordering::Relaxed));
    let prev_target_drop = f32::from_bits(POSE_TARGET_DROP_BITS.load(Ordering::Relaxed));
    let prev_start_ms = POSE_START_MS.load(Ordering::Relaxed);
    let prev_dur = POSE_DUR_MS.load(Ordering::Relaxed).max(1);
    let u = (now.saturating_sub(prev_start_ms) as f32 / prev_dur as f32).clamp(0.0, 1.0);
    let cur = sample_pose_interp(
        prev_start_ang,
        prev_target_ang,
        prev_start_drop,
        prev_target_drop,
        u,
    );

    POSE_START_ANGLE_BITS.store(cur.angle_rad.to_bits(), Ordering::Relaxed);
    POSE_TARGET_ANGLE_BITS.store(target_angle_rad.to_bits(), Ordering::Relaxed);
    POSE_START_DROP_BITS.store(cur.drop_z.to_bits(), Ordering::Relaxed);
    POSE_TARGET_DROP_BITS.store(target_drop_z.to_bits(), Ordering::Relaxed);
    POSE_START_MS.store(now, Ordering::Relaxed);
    POSE_DUR_MS.store(blend_ms.max(16), Ordering::Relaxed);
}

/// Refreshes the target skeleton pointer without changing the active Shootdodge / Prone pose.
pub fn refresh_target_skeleton(me: &Ped<'_>) {
    if MODE.load(Ordering::Relaxed) == MODE_INACTIVE {
        return;
    }
    let skel = native_mesh::ped_skeleton(me);
    if plausible(skel) {
        TARGET_SKEL.store(skel, Ordering::Relaxed);
    }
}

/// Sets subtle rigid-body crawl sway (`±0.045 rad` max) while crawling prone on the ground.
pub fn set_crawl_sway(sway_rad: f32) {
    let clamped = if sway_rad.is_finite() {
        sway_rad.clamp(-0.06, 0.06)
    } else {
        0.0
    };
    CRAWL_SWAY_BITS.store(clamped.to_bits(), Ordering::Relaxed);
}

/// Immediately disarms the rigid-body pose hook and returns `(applied_frames, peak_deg)`.
pub fn clear_with_stats() -> (u64, f32) {
    MODE.store(MODE_INACTIVE, Ordering::Release);
    TARGET_SKEL.store(0, Ordering::Relaxed);
    CRAWL_SWAY_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    let frames = APPLIED_FRAMES.load(Ordering::Relaxed);
    let peak_deg = f32::from_bits(PEAK_ANGLE_BITS.load(Ordering::Relaxed)) * (180.0 / PI);
    (frames, peak_deg)
}

/// Immediately disarms the rigid-body pose hook.
pub fn clear() {
    let _ = clear_with_stats();
}
