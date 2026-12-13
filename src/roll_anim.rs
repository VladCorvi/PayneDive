//! Frame-synchronized 360-degree tucked Combat Roll animation via `crSkeleton_UpdateObjects`.
//!
//! GTA VI 1.0.2.1 has no `CTaskCombatRoll` class (`ctaskcombatroll` is absent from the binary and
//! `ctaskdodge` tunables have no runtime readers). Putting the player into Euphoria `FallOver`
//! ragdoll with high angular velocity makes the character flail and stumble off-balance.
//!
//! Instead, Combat Roll uses balanced upright locomotion (`Ped_RequestJumpEx` with ragdoll
//! disabled + crouch tuck) paired with this lock-free `crSkeleton_UpdateObjects` (`RVA 0x04DA_5740`)
//! detour that smoothly rotates the entire skeleton 360 degrees around the exact directional roll
//! axis at full game frame rate (30-60+ FPS), with a smooth vertical ground-tuck dip (`0 -> 1 -> 0`)
//! and exact rigid-body bone preservation (zero stretching, zero flicker, zero stumble).

use core::f32::consts::{PI, TAU};
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};

use viper::facial::{quat_mul, quat_normalize, quat_rotate_vec3, TransformV};
use viper::{native_mesh, Ped, Vec3};
use viper_rt::layout::game::native_mesh as nm;

/// `AnimJob_SkeletonUpdate` call site to `crSkeleton_UpdateObjects` in `game_scarlett_master.exe` 1.0.2.1:
/// `0x048A_B436: call 0x04DA_5740` (`E8 05 A3 4F 00`).
/// Hooking this call site (instead of `crSkeleton_UpdateObjects`'s prologue) lets `dive-and-shoot`
/// coexist seamlessly with other skeleton-hooking mods such as `hostage-shield` with zero conflict.
const ANIM_JOB_SKEL_CALL_RVA: u32 = 0x048A_B436;
const SKEL_UPDATE_RVA: u32 = 0x04DA_5740;

const MAX_ACTIVE_BONES: usize = 4096;
/// Pelvis-centered pivot height in RAGE9 object space (m).
const ROLL_PIVOT_Z: f32 = 0.04;
/// Peak downward tuck toward the ground mid-roll (m), easing `0 -> -0.34 -> 0`.
const ROLL_TUCK_DROP_Z: f32 = 0.34;

static ORIG_SKEL_UPDATE: AtomicUsize = AtomicUsize::new(0);
static INSTALL_ATTEMPTED: AtomicBool = AtomicBool::new(false);
static INSTALLED: AtomicBool = AtomicBool::new(false);

static ACTIVE: AtomicBool = AtomicBool::new(false);
static TARGET_SKEL: AtomicUsize = AtomicUsize::new(0);
static ANCHOR_PROGRESS_BITS: AtomicU32 = AtomicU32::new(0);
static ANCHOR_REAL_MS: AtomicU64 = AtomicU64::new(0);
static RATE_PER_MS_BITS: AtomicU32 = AtomicU32::new(0);
static AXIS_LOCAL_BITS: [AtomicU32; 3] = [
    AtomicU32::new(0),
    AtomicU32::new(0),
    AtomicU32::new(0),
];

/// Telemetry counters for diagnostics & headless live verification.
static APPLIED_FRAMES: AtomicU64 = AtomicU64::new(0);
static PEAK_ANGLE_BITS: AtomicU32 = AtomicU32::new(0);

// ---------------------------------------------------------------------------
// Pure `no_std` trig, quaternion & rigid-body roll transform math
// ---------------------------------------------------------------------------

#[inline]
fn sin_cos_f32(mut x: f32) -> (f32, f32) {
    if !x.is_finite() {
        return (0.0, 1.0);
    }
    // Reduce into [-PI, PI].
    let k = (x / TAU) as i32 as f32;
    x -= k * TAU;
    if x > PI {
        x -= TAU;
    } else if x < -PI {
        x += TAU;
    }
    let cos_sign = if x > PI * 0.5 {
        x = PI - x;
        -1.0
    } else if x < -PI * 0.5 {
        x = -PI - x;
        -1.0
    } else {
        1.0
    };
    let x2 = x * x;
    let s = x
        * (1.0
            + x2 * (-1.0 / 6.0
                + x2 * (1.0 / 120.0 + x2 * (-1.0 / 5040.0 + x2 * (1.0 / 362_880.0)))));
    let c = cos_sign
        * (1.0 + x2 * (-0.5 + x2 * (1.0 / 24.0 + x2 * (-1.0 / 720.0 + x2 * (1.0 / 40_320.0)))));
    (s, c)
}

#[inline]
fn sqrt_f32(x: f32) -> f32 {
    if x <= 0.0 || !x.is_finite() {
        return 0.0;
    }
    let mut g = f32::from_bits((x.to_bits() >> 1) + 0x1fc0_0000);
    g = 0.5 * (g + x / g);
    g = 0.5 * (g + x / g);
    g = 0.5 * (g + x / g);
    g = 0.5 * (g + x / g);
    g
}

/// Unit quaternion rotating by `angle_rad` around unit `axis` (`[x, y, z]`).
pub fn quat_from_axis_angle(axis: [f32; 3], angle_rad: f32) -> [f32; 4] {
    let len = sqrt_f32(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if !len.is_finite() || len <= 1e-6 || !angle_rad.is_finite() {
        return [0.0, 0.0, 0.0, 1.0];
    }
    let (s, c) = sin_cos_f32(angle_rad * 0.5);
    let inv = s / len;
    quat_normalize([axis[0] * inv, axis[1] * inv, axis[2] * inv, c])
}

/// Computes the horizontal unit roll axis in the player's entity-local (object) space
/// (`+X = right`, `+Y = forward`, `+Z = up`) such that a positive rotation pitches the ped's
/// upper body (`+Z`) into `world_roll_dir`.
///
/// Right-hand rule: `axis × (0, 0, 1) = (axis.y, -axis.x, 0) = (dx, dy, 0)` => `axis = (-dy, dx, 0)`.
/// - Forward `(0, 1, 0)` -> `axis = (-1, 0, 0)` (forward somersault / shoulder roll)
/// - Right `(1, 0, 0)` -> `axis = (0, 1, 0)` (right barrel / shoulder roll)
/// - Left `(-1, 0, 0)` -> `axis = (0, -1, 0)` (left barrel / shoulder roll)
/// - Back `(0, -1, 0)` -> `axis = (1, 0, 0)` (backward tuck roll)
pub fn compute_local_roll_axis(world_roll_dir: Vec3, player_basis: [Vec3; 3]) -> [f32; 3] {
    let [right, fwd, _] = player_basis;
    let dx = world_roll_dir.x * right.x + world_roll_dir.y * right.y;
    let dy = world_roll_dir.x * fwd.x + world_roll_dir.y * fwd.y;
    let len = sqrt_f32(dx * dx + dy * dy);
    if !len.is_finite() || len <= 1e-5 {
        return [-1.0, 0.0, 0.0]; // default forward roll
    }
    [-dy / len, dx / len, 0.0]
}

/// Evaluated visual roll parameters at normalized progress `t in 0.0..=1.0`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RollSample {
    /// Total rigid-body rotation angle in radians (`0.0 ..= TAU`).
    pub angle_rad: f32,
    /// Downward Z offset toward the ground (metres, `<= 0.0`).
    pub drop_z: f32,
}

/// Evaluates the smooth ease-in-out 360-degree roll angle and ground-tuck vertical offset for
/// normalized progress `t in 0.0..=1.0`. At both `t = 0` and `t = 1`, `angle_rad` is an exact
/// multiple of `2π` and `drop_z == 0.0` for seamless entry and exit.
pub fn sample_roll_curve(t: f32) -> RollSample {
    let t = if t.is_finite() { t.clamp(0.0, 1.0) } else { 1.0 };
    let eased = t * t * (3.0 - 2.0 * t);
    let angle_rad = TAU * eased;
    let (sin_pi_t, _) = sin_cos_f32(PI * t);
    let drop_z = -ROLL_TUCK_DROP_Z * sin_pi_t.max(0.0);
    RollSample { angle_rad, drop_z }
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

/// Applies the rigid-body 360-degree tucked roll transform to every active bone's `m_Object`
/// transform in `crSkeleton::m_Buffer`. Strictly preserves all inter-bone distances (zero stretch).
pub unsafe fn apply_roll_to_buffer(
    buf: usize,
    active: usize,
    axis_local: [f32; 3],
    sample: RollSample,
) -> bool {
    if buf == 0 || active == 0 || active > MAX_ACTIVE_BONES {
        return false;
    }
    if sample.angle_rad.abs() <= 1e-4 && sample.drop_z.abs() <= 1e-4 {
        return false;
    }

    let q_roll = quat_from_axis_angle(axis_local, sample.angle_rad);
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
        let rot_rel = quat_rotate_vec3(q_roll, rel);
        xform.trans[0] = pivot[0] + rot_rel[0];
        xform.trans[1] = pivot[1] + rot_rel[1];
        xform.trans[2] = pivot[2] + sample.drop_z + rot_rel[2];
        xform.rot = quat_normalize(quat_mul(q_roll, xform.rot));
        unsafe { wr(addr, xform) };
    }
    true
}

// ---------------------------------------------------------------------------
// Detour on `crSkeleton_UpdateObjects` (runs on AnimJob threads at full FPS)
// ---------------------------------------------------------------------------

#[cfg(all(target_os = "windows", target_arch = "x86_64"))]
extern "C" fn skel_update_hook(skel: usize, a2: usize, a3: usize, a4: usize) -> u64 {
    let orig_addr = ORIG_SKEL_UPDATE.load(Ordering::Acquire);
    // SAFETY: `ORIG_SKEL_UPDATE` points to `game_base + SKEL_UPDATE_RVA`, published before patching.
    let orig: extern "C" fn(usize, usize, usize, usize) -> u64 =
        unsafe { core::mem::transmute(orig_addr) };
    let ret = orig(skel, a2, a3, a4);

    if !ACTIVE.load(Ordering::Acquire) {
        return ret;
    }
    if skel == 0 || skel != TARGET_SKEL.load(Ordering::Relaxed) {
        return ret;
    }

    let anchor_t = f32::from_bits(ANCHOR_PROGRESS_BITS.load(Ordering::Relaxed));
    let anchor_ms = ANCHOR_REAL_MS.load(Ordering::Relaxed);
    let rate = f32::from_bits(RATE_PER_MS_BITS.load(Ordering::Relaxed));
    let now_ms = viper_rt::sys::now_ms();
    // Cap sub-tick extrapolation to 40 ms so frame hitches never skip the 360-degree roll.
    let dt = now_ms.saturating_sub(anchor_ms).min(40) as f32;
    let t = (anchor_t + dt * rate).clamp(0.0, 1.0);
    if t >= 1.0 {
        return ret;
    }

    let sample = sample_roll_curve(t);
    let axis = [
        f32::from_bits(AXIS_LOCAL_BITS[0].load(Ordering::Relaxed)),
        f32::from_bits(AXIS_LOCAL_BITS[1].load(Ordering::Relaxed)),
        f32::from_bits(AXIS_LOCAL_BITS[2].load(Ordering::Relaxed)),
    ];

    // SAFETY: `skel` is the live player `crSkeleton*` whose `m_Object` array `orig` just populated.
    unsafe {
        let buf = rd::<usize>(skel + nm::SKEL_BUFFER);
        let active_raw = rd::<i32>(skel + nm::SKEL_ACTIVE_BONES);
        if !plausible(buf) || active_raw <= 0 {
            return ret;
        }
        if apply_roll_to_buffer(buf, active_raw as usize, axis, sample) {
            APPLIED_FRAMES.fetch_add(1, Ordering::Relaxed);
            let prev = f32::from_bits(PEAK_ANGLE_BITS.load(Ordering::Relaxed));
            if sample.angle_rad > prev {
                PEAK_ANGLE_BITS.store(sample.angle_rad.to_bits(), Ordering::Relaxed);
            }
        }
    }

    ret
}

/// Installs the `crSkeleton_UpdateObjects` detour once (idempotent). Returns `true` if installed.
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
        let site = viper_rt::hooks::CallSite {
            call_rva: ANIM_JOB_SKEL_CALL_RVA,
            original_rva: SKEL_UPDATE_RVA,
            replacement: skel_update_hook as extern "C" fn(usize, usize, usize, usize) -> u64
                as *const core::ffi::c_void,
        };
        // SAFETY: verified `E8 05 A3 4F 00` call site in `AnimJob_SkeletonUpdate` (`0x048A_B436`).
        match unsafe { viper_rt::hooks::redirect_with_tail_jumps(base, size, &[site], &[]) } {
            Ok(viper_rt::hooks::HookStatus::Installed) => {
                INSTALLED.store(true, Ordering::Release);
                viper::log!(
                    "dive-and-shoot roll_anim: installed AnimJob_SkeletonUpdate call hook (0x048AB436 -> 0x04DA5740)"
                );
                true
            }
            Ok(viper_rt::hooks::HookStatus::AlreadyPatched) => {
                viper::log!(
                    "dive-and-shoot roll_anim: call site already patched; continuing with upright balanced roll"
                );
                false
            }
            Err(e) => {
                viper::log!("dive-and-shoot roll_anim: call hook skipped ({e})");
                false
            }
        }
    }

    #[cfg(not(all(target_os = "windows", target_arch = "x86_64")))]
    {
        false
    }
}

/// Starts a fresh 360-degree tucked Combat Roll animation on `me` along `world_roll_dir` over
/// `duration_real_ms` real milliseconds. Returns `true` if the frame-synced detour is active.
pub fn start(me: &Ped<'_>, world_roll_dir: Vec3, duration_real_ms: u64) -> bool {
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
    let now = {
        #[cfg(not(test))]
        {
            viper_rt::sys::now_ms()
        }
        #[cfg(test)]
        {
            0
        }
    };
    let rate = 1.0f32 / (duration_real_ms.max(150) as f32);
    ANCHOR_PROGRESS_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    ANCHOR_REAL_MS.store(now, Ordering::Relaxed);
    RATE_PER_MS_BITS.store(rate.to_bits(), Ordering::Relaxed);
    APPLIED_FRAMES.store(0, Ordering::Relaxed);
    PEAK_ANGLE_BITS.store(0.0f32.to_bits(), Ordering::Relaxed);
    TARGET_SKEL.store(skel, Ordering::Relaxed);
    ACTIVE.store(true, Ordering::Release);
    true
}

/// Syncs game-time progress `t` (`0.0..=1.0`) and sub-tick rate (`time_scale / total_game_ms`),
/// and refreshes the target skeleton pointer if the ped's skeleton changed mid-roll.
pub fn sync_progress(me: &Ped<'_>, progress: f32, time_scale: f32, total_game_ms: u64) {
    if !ACTIVE.load(Ordering::Relaxed) {
        return;
    }
    let skel = native_mesh::ped_skeleton(me);
    if plausible(skel) {
        TARGET_SKEL.store(skel, Ordering::Relaxed);
    }
    let now = {
        #[cfg(not(test))]
        {
            viper_rt::sys::now_ms()
        }
        #[cfg(test)]
        {
            0
        }
    };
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
    ANCHOR_REAL_MS.store(now, Ordering::Relaxed);
    RATE_PER_MS_BITS.store(rate.to_bits(), Ordering::Relaxed);
}

/// Immediately disarms the Combat Roll visual detour and returns `(applied_frames, peak_deg)`.
pub fn clear_with_stats() -> (u64, f32) {
    ACTIVE.store(false, Ordering::Release);
    TARGET_SKEL.store(0, Ordering::Relaxed);
    let frames = APPLIED_FRAMES.load(Ordering::Relaxed);
    let peak_deg = f32::from_bits(PEAK_ANGLE_BITS.load(Ordering::Relaxed)) * (180.0 / PI);
    (frames, peak_deg)
}

/// Immediately disarms the Combat Roll visual detour.
pub fn clear() {
    let _ = clear_with_stats();
}
