#pragma once

// Frame-synchronized rigid-body Shootdodge Dive, Prone Crawl, and Tucked Combat Roll
// skeleton engine for GTA VI 1.0.2.1 (ported faithfully from PayneDive roll_anim.rs).
//
// Hooks:
//  1. All 4 direct call sites of `crSkeleton_UpdateObjects` (RVA 0x04DA5740) -> zero
//     conflict with VISE's own prologue hook on 0x04DA5740, zero IK fight, zero flicker.
//  2. `SecMotion_UpdateEntity -> ForeachGarmentGroup` (0x0518B72E -> 0x0005AEF0) ->
//     player-scoped cloth sync (zero "vertical tent" artifact).
//  3. `CHairManager_SubmitBatch -> CHairManager_UpdateInstanceFlags` (0x02BD48B3 -> 0x02BD3820)
//     and `CHairInstance_GetBounds` (0x02BD43E1 -> 0x04EDDD90) -> player-scoped strand hair
//     gluing & AABB repack (zero "floating wig" on Lucia/Jason).

#include "hook_patcher.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace payne::anim {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kHalfPi = 1.57079632679489661923f;
inline constexpr float kTwoPi = 6.28318530717958647692f;

// Verified GTA VI 1.0.2.1 RVAs & offsets
inline constexpr uint32_t kRvaLocalPlayerPed = 0x0AB56E38u;
inline constexpr uint32_t kRvaCPedGetSkeleton = 0x04E258A0u;
inline constexpr uint32_t kRvaSkelConvertBoneIdToIdx = 0x000746E0u;

inline constexpr uint32_t kRvaSkelUpdate = 0x04DA5740u;
inline constexpr uint32_t kSkelCallSites[4] = {
    0x00329761u, 0x02BB4564u, 0x048AB436u, 0x04DA56C3u
};

inline constexpr uint32_t kRvaSecmoForeachCall = 0x0518B72Eu;
inline constexpr uint32_t kRvaSecmoForeachTarget = 0x0005AEF0u;
inline constexpr uint32_t kRvaSecmoSetBlendWeight = 0x04EA4F30u;

inline constexpr uint32_t kRvaHairUpdateFlagsCall = 0x02BD48B3u;
inline constexpr uint32_t kRvaHairUpdateFlagsTarget = 0x02BD3820u;
inline constexpr uint32_t kRvaHairGetBoundsCall = 0x02BD43E1u;
inline constexpr uint32_t kRvaHairGetBoundsTarget = 0x04EDDD90u;

inline constexpr size_t kSkelBufferOff = 0x00;
inline constexpr size_t kSkelDataArrayOff = 0x18;
inline constexpr size_t kSkelDataParentsOff = 0x40;
inline constexpr size_t kSkelSubParentsOff = 0x198;
inline constexpr size_t kSkelPrimaryBonesOff = 0x1D0;
inline constexpr size_t kSkelTotalBonesOff = 0x1D4;
inline constexpr size_t kSkelActiveBonesOff = 0x1D8;
inline constexpr size_t kTransformVSize = 0x30;

inline constexpr size_t kSecmoItemDataOff = 0x40;
inline constexpr size_t kSecmoGarmentListOff = 0x98;
inline constexpr size_t kSecmoGarmentStride = 0x1D0;
inline constexpr size_t kSecmoGarmentHandleOff = 0x1C;
inline constexpr size_t kSecmoGarmentSlotOff = 0x20;
inline constexpr size_t kSecmoGarmentBboxMinOff = 0x30;
inline constexpr size_t kSecmoGarmentBboxMaxOff = 0x40;
inline constexpr size_t kSecmoCompBboxMinOff = 0x190;
inline constexpr size_t kSecmoCompBboxMaxOff = 0x1A0;
inline constexpr size_t kSecmoMaxHandles = 32;
inline constexpr size_t kSecmoMaxGarmentsPerItem = 256;

inline constexpr size_t kHairBatchSkelOff = 0x220;
inline constexpr size_t kHairFlagsSimWeightOff = 6;
inline constexpr size_t kHairInstBoundsCacheOff = 0x158;
inline constexpr size_t kHairInstBoundsFrameOff = 0x1F8;
inline constexpr size_t kHairCacheFrameOff = 0x0C;
inline constexpr uint32_t kHairBoundsPostClearResetGrooms = 32;

inline constexpr size_t kMaxActiveBones = 4096;
inline constexpr uint16_t kInvalidSlot = 0xFFFFu;

// Verified lowercase JOAAT32 GTA VI bone hashes
inline constexpr uint32_t kBonePelvis = 0x8133DE19u;
inline constexpr uint32_t kBoneSpine0 = 0x41E5D6A1u;
inline constexpr uint32_t kBoneSpine1 = 0xE07293B0u;
inline constexpr uint32_t kBoneSpine2 = 0xF242374Fu;
inline constexpr uint32_t kBoneSpine3 = 0x2B3FA955u;
inline constexpr uint32_t kBoneSpine4 = 0xFA0CC6E4u;
inline constexpr uint32_t kBoneSpine5 = 0xA54D1D66u;
inline constexpr uint32_t kBoneLThigh = 0x3314F242u;
inline constexpr uint32_t kBoneLCalf = 0xAF6F89C0u;
inline constexpr uint32_t kBoneLFoot = 0x3EC3BB37u;
inline constexpr uint32_t kBoneRThigh = 0x364E7F26u;
inline constexpr uint32_t kBoneRCalf = 0xD1BD2D01u;
inline constexpr uint32_t kBoneRFoot = 0xAFCE3373u;
inline constexpr uint32_t kBonePhRHand = 0x81D2D8BEu;
inline constexpr uint32_t kBonePhLHand = 0x3331F5D7u;
inline constexpr uint32_t kBoneIkRHand = 0x04666F78u;
inline constexpr uint32_t kBoneIkLHand = 0xB14F571Au;
inline constexpr uint32_t kBoneIkHead = 0x97978081u;

// Pose constants (matching roll_anim.rs)
inline constexpr float kRollPivotZ = 0.045f;
inline constexpr float kRollTuckDropZ = 0.34f;
inline constexpr float kPoseFullAngleRad = 1.35f;
inline constexpr float kAimSmoothRate = 28.0f;
inline constexpr float kBodyRollSmoothRate = 16.0f;
inline constexpr float kCrawlSwaySmoothRate = 14.0f;
inline constexpr float kGroundDropSmoothRate = 14.0f;
inline constexpr float kSlopeSmoothRate = 11.0f;
inline constexpr float kGroundWSmoothRate = 12.0f;
inline constexpr float kCrawlStrideSmoothRate = 14.0f;

inline constexpr float kRollSpine1CurlRad = 0.16f;
inline constexpr float kRollSpine3CurlRad = 0.18f;
inline constexpr float kRollSpine4CurlRad = 0.19f;
inline constexpr float kRollThighTuckRad = 1.00f;
inline constexpr float kRollKneeTuckRad = 1.60f;

inline constexpr float kShootdodgeKneeFlexRad = 0.31f;
inline constexpr float kProneRestKneeFlexRad = 0.05f;
inline constexpr float kProneCrawlKneeFlexRad = 0.07f;
inline constexpr float kProneCrawlHipSplayRad = 0.20f;

inline constexpr float kProneMaxSlopePitchRad = 0.55f;
inline constexpr float kProneMaxSlopeRollRad = 0.42f;
inline constexpr float kProneDropAdjMin = -0.55f;
inline constexpr float kProneDropAdjMax = 0.35f;

inline constexpr float kTier1Weight = 0.25f;
inline constexpr float kTier2Weight = 0.30f;
inline constexpr float kTier3Weight = 0.45f;
inline constexpr float kAimMaxDeltaRad = 3.10f;

inline constexpr uint8_t kModeInactive = 0;
inline constexpr uint8_t kModeCombatRoll = 1;
inline constexpr uint8_t kModeShootdodge = 2;

// Tier mask values
inline constexpr uint8_t kTierLower = 0;
inline constexpr uint8_t kTierSpine1 = 1;
inline constexpr uint8_t kTierSpine3 = 2;
inline constexpr uint8_t kTierSpine4 = 3;
inline constexpr uint8_t kTierLThigh = 4;
inline constexpr uint8_t kTierLCalf = 5;
inline constexpr uint8_t kTierRThigh = 6;
inline constexpr uint8_t kTierRCalf = 7;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

struct alignas(16) TransformV {
    float rot[4];   // [x, y, z, w]
    float trans[4]; // [x, y, z, w]
    float scale[4]; // [x, y, z, w]
};
static_assert(sizeof(TransformV) == kTransformVSize, "TransformV must be 0x30 bytes");

struct RigidXform {
    Quat q;
    Vec3 t;

    Vec3 apply_point(Vec3 p) const;
    RigidXform compose_pivot_rot(Quat q_post, Vec3 pivot_cur) const;
};

inline bool plausible(uintptr_t p) {
    return p >= 0x10000ULL && p < 0x00007FFFFFFF0000ULL && (p & 3ULL) == 0;
}

template <typename T>
inline T rd(uintptr_t addr) {
    T val{};
    std::memcpy(&val, reinterpret_cast<const void*>(addr), sizeof(T));
    return val;
}

template <typename T>
inline void wr(uintptr_t addr, const T& val) {
    std::memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
}

inline uint32_t f32_to_bits(float v) {
    uint32_t b = 0;
    std::memcpy(&b, &v, 4);
    return b;
}

inline float bits_to_f32(uint32_t b) {
    float v = 0.0f;
    std::memcpy(&v, &b, 4);
    return v;
}

inline uint64_t now_real_ms() {
    return static_cast<uint64_t>(GetTickCount64());
}

inline float smootherstep(float t) {
    float x = std::clamp(t, 0.0f, 1.0f);
    return x * x * x * (x * (x * 6.0f - 15.0f) + 10.0f);
}

inline float exp_smooth_alpha(float rate_per_s, float dt_s) {
    if (dt_s <= 0.0f || rate_per_s <= 0.0f) return 0.0f;
    return 1.0f - std::exp(-rate_per_s * dt_s);
}

inline float vec3_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

inline Vec3 vec3_cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline Vec3 vec3_normalize(Vec3 v, Vec3 fallback) {
    float len2 = vec3_dot(v, v);
    if (len2 < 1e-10f) return fallback;
    float inv = 1.0f / std::sqrt(len2);
    return {v.x * inv, v.y * inv, v.z * inv};
}

inline Quat quat_normalize(Quat q) {
    float len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (len2 < 1e-12f) return {0.0f, 0.0f, 0.0f, 1.0f};
    float inv = 1.0f / std::sqrt(len2);
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

inline Quat quat_mul(Quat a, Quat b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline Vec3 quat_rotate(Quat q, Vec3 v) {
    Vec3 qv{q.x, q.y, q.z};
    Vec3 t = vec3_cross(qv, v);
    t.x *= 2.0f; t.y *= 2.0f; t.z *= 2.0f;
    Vec3 ct = vec3_cross(qv, t);
    return {
        v.x + q.w * t.x + ct.x,
        v.y + q.w * t.y + ct.y,
        v.z + q.w * t.z + ct.z,
    };
}

inline Quat quat_from_axis_angle(Vec3 axis, float angle_rad) {
    Vec3 n = vec3_normalize(axis, {1.0f, 0.0f, 0.0f});
    float half = angle_rad * 0.5f;
    float s = std::sin(half);
    float c = std::cos(half);
    return quat_normalize({n.x * s, n.y * s, n.z * s, c});
}

inline Vec3 RigidXform::apply_point(Vec3 p) const {
    Vec3 r = quat_rotate(q, p);
    return {r.x + t.x, r.y + t.y, r.z + t.z};
}

inline RigidXform RigidXform::compose_pivot_rot(Quat q_post, Vec3 pivot_cur) const {
    Quat q_new = quat_normalize(quat_mul(q_post, q));
    Vec3 rot_p = quat_rotate(q_post, pivot_cur);
    Vec3 rot_t = quat_rotate(q_post, t);
    return {
        q_new,
        {
            rot_t.x + (pivot_cur.x - rot_p.x),
            rot_t.y + (pivot_cur.y - rot_p.y),
            rot_t.z + (pivot_cur.z - rot_p.z),
        }
    };
}

inline float wrap_pi(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

inline Vec3 smooth_vec3_dir(Vec3 cur, Vec3 target, float alpha) {
    Vec3 c = vec3_normalize(cur, {0.0f, 1.0f, 0.0f});
    Vec3 t = vec3_normalize(target, {0.0f, 1.0f, 0.0f});
    float a = std::clamp(alpha, 0.0f, 1.0f);
    Vec3 m{c.x + (t.x - c.x) * a, c.y + (t.y - c.y) * a, c.z + (t.z - c.z) * a};
    return vec3_normalize(m, t);
}

inline float smooth_angle_exp(float cur, float target, float alpha) {
    float a = std::clamp(alpha, 0.0f, 1.0f);
    return wrap_pi(cur + wrap_pi(target - cur) * a);
}

inline void shortest_arc_axis_angle(Vec3 from, Vec3 to, Vec3& out_axis, float& out_angle) {
    Vec3 f = vec3_normalize(from, {0.0f, 1.0f, 0.0f});
    Vec3 t = vec3_normalize(to, {0.0f, 1.0f, 0.0f});
    float d = std::clamp(vec3_dot(f, t), -1.0f, 1.0f);
    if (d > 0.99999f) {
        out_axis = {0.0f, 0.0f, 1.0f};
        out_angle = 0.0f;
        return;
    }
    if (d < -0.99999f) {
        Vec3 perp = std::fabs(f.z) < 0.9f ? Vec3{0.0f, 0.0f, 1.0f} : Vec3{1.0f, 0.0f, 0.0f};
        out_axis = vec3_normalize(vec3_cross(f, perp), {0.0f, 0.0f, 1.0f});
        out_angle = kPi;
        return;
    }
    out_axis = vec3_normalize(vec3_cross(f, t), {0.0f, 0.0f, 1.0f});
    out_angle = std::acos(d);
}

inline float compute_target_body_roll_rad(Vec3 axis_local, Vec3 aim_local) {
    // Exact 1-to-1 port of roll_anim.rs (lines 573-596):
    // Guarantees target_roll == 0 at launch when aiming forward (+Y) for ALL 4 dive directions,
    // and smoothly rolls belly-down <-> side-lying <-> supine when aiming 360 deg.
    Vec3 spine_horiz = vec3_normalize({axis_local.y, -axis_local.x, 0.0f}, {0.0f, 1.0f, 0.0f});
    Vec3 spine_left{-spine_horiz.y, spine_horiz.x, 0.0f};
    Vec3 aim_horiz = vec3_normalize({aim_local.x, aim_local.y, 0.0f}, {0.0f, 1.0f, 0.0f});

    float u = vec3_dot(aim_horiz, spine_horiz);
    float v = vec3_dot(aim_horiz, spine_left);

    Quat q_flat = quat_from_axis_angle(axis_local, kHalfPi);
    Vec3 chest_0 = quat_rotate(q_flat, {0.0f, 1.0f, 0.0f});
    float c0_e1 = vec3_dot(chest_0, spine_left);
    float c0_e2 = chest_0.z;

    float d_e1 = v;
    float d_e2 = -u;

    return wrap_pi(std::atan2(d_e2, d_e1) - std::atan2(c0_e2, c0_e1));
}

// ============================================================================
// Global Engine State (lock-free atomics for AnimJob / Render / Script threads)
// ============================================================================
struct EngineState {
    payne::hooks::CallSitePatcher patcher;
    std::atomic<bool> installed{false};
    std::atomic<bool> secmo_installed{false};
    std::atomic<bool> hair_installed{false};
    std::atomic<bool> hair_bounds_installed{false};

    std::atomic<uintptr_t> game_base{0};
    std::atomic<uintptr_t> orig_skel_update{0};
    std::atomic<uintptr_t> orig_secmo_foreach{0};
    std::atomic<uintptr_t> orig_secmo_set_weight{0};
    std::atomic<uintptr_t> orig_hair_update_flags{0};
    std::atomic<uintptr_t> orig_hair_get_bounds{0};

    std::atomic<uint8_t> mode{kModeInactive};
    std::atomic<uintptr_t> target_ped{0};
    std::atomic<uintptr_t> target_skel{0};
    std::atomic<uintptr_t> last_player_skel{0};
    std::atomic<uint32_t> hair_bounds_reset_budget{0};

    // Pose interpolation state
    std::atomic<uint64_t> pose_start_ms{0};
    std::atomic<uint64_t> pose_dur_ms{220};
    std::atomic<uint32_t> start_angle_bits{0};
    std::atomic<uint32_t> end_angle_bits{0};
    std::atomic<uint32_t> start_drop_bits{0};
    std::atomic<uint32_t> end_drop_bits{0};

    // Combat roll timing
    std::atomic<uint64_t> roll_start_ms{0};
    std::atomic<uint64_t> roll_dur_ms{720};

    // Local axis + aim + grounding targets (written by script tick, smoothed in skel hook)
    std::atomic<uint32_t> axis_bits[3]{};
    std::atomic<uint32_t> aim_target_bits[3]{};
    std::atomic<uint32_t> aim_cur_bits[3]{};
    std::atomic<uint32_t> body_roll_cur_bits{0};
    std::atomic<uint32_t> crawl_sway_target_bits{0};
    std::atomic<uint32_t> crawl_sway_cur_bits{0};
    std::atomic<uint32_t> crawl_stride_target_bits{0};
    std::atomic<uint32_t> crawl_stride_cur_bits{0};
    std::atomic<uint32_t> ground_drop_target_bits{0};
    std::atomic<uint32_t> ground_drop_cur_bits{0};
    std::atomic<uint32_t> slope_pitch_target_bits{0};
    std::atomic<uint32_t> slope_pitch_cur_bits{0};
    std::atomic<uint32_t> slope_roll_target_bits{0};
    std::atomic<uint32_t> slope_roll_cur_bits{0};
    std::atomic<uint32_t> ground_w_target_bits{0};
    std::atomic<uint32_t> ground_w_cur_bits{0};
    std::atomic<uint64_t> last_smooth_ms{0};

    // Bone tier cache (rebuilt on script thread when skeleton changes)
    std::atomic<uintptr_t> cache_skel{0};
    std::atomic<uint32_t> cache_active{0};
    std::atomic<uint16_t> pelvis_slot{kInvalidSlot};
    std::atomic<uint16_t> spine1_slot{kInvalidSlot};
    std::atomic<uint16_t> spine3_slot{kInvalidSlot};
    std::atomic<uint16_t> spine4_slot{kInvalidSlot};
    std::atomic<uint16_t> l_thigh_slot{kInvalidSlot};
    std::atomic<uint16_t> l_calf_slot{kInvalidSlot};
    std::atomic<uint16_t> l_foot_slot{kInvalidSlot};
    std::atomic<uint16_t> r_thigh_slot{kInvalidSlot};
    std::atomic<uint16_t> r_calf_slot{kInvalidSlot};
    std::atomic<uint16_t> r_foot_slot{kInvalidSlot};
    uint8_t tier_mask[kMaxActiveBones]{};

    // Diagnostic counters
    std::atomic<uint64_t> applied_frames{0};
    std::atomic<uint64_t> secmo_zeroed{0};
    std::atomic<uint64_t> hair_zeroed{0};
    std::atomic<uint64_t> hair_bounds_refreshed{0};
};

inline EngineState& state() {
    static EngineState s;
    return s;
}

inline uintptr_t get_local_player_ped_ptr() {
    uintptr_t base = state().game_base.load(std::memory_order_acquire);
    if (!base) return 0;
    uintptr_t ped = rd<uintptr_t>(base + kRvaLocalPlayerPed);
    return plausible(ped) ? ped : 0;
}

inline uintptr_t get_ped_skeleton(uintptr_t ped_ptr) {
    uintptr_t base = state().game_base.load(std::memory_order_acquire);
    if (!base || !plausible(ped_ptr)) return 0;
    using GetSkelFn = uintptr_t (*)(uintptr_t);
    auto fn = reinterpret_cast<GetSkelFn>(base + kRvaCPedGetSkeleton);
    uintptr_t skel = fn(ped_ptr);
    return plausible(skel) ? skel : 0;
}

inline int32_t skeleton_bone_index(uintptr_t skel, uint32_t bone_id) {
    uintptr_t base = state().game_base.load(std::memory_order_acquire);
    if (!base || !plausible(skel)) return -1;
    using ConvFn = uint8_t (*)(uintptr_t, uint32_t, int32_t*);
    auto fn = reinterpret_cast<ConvFn>(base + kRvaSkelConvertBoneIdToIdx);
    int32_t out = -1;
    uint8_t ok = fn(skel, bone_id, &out);
    return (ok != 0 && out >= 0) ? out : -1;
}

inline void refresh_bone_cache(uintptr_t skel) {
    auto& st = state();
    if (!plausible(skel)) return;
    int32_t active_raw = rd<int32_t>(skel + kSkelActiveBonesOff);
    if (active_raw <= 0 || static_cast<size_t>(active_raw) > kMaxActiveBones) return;
    size_t active = static_cast<size_t>(active_raw);
    if (st.cache_skel.load(std::memory_order_acquire) == skel &&
        st.cache_active.load(std::memory_order_relaxed) == static_cast<uint32_t>(active)) {
        return;
    }

    uintptr_t buf = rd<uintptr_t>(skel + kSkelBufferOff);
    int32_t primary_raw = rd<int32_t>(skel + kSkelPrimaryBonesOff);
    int32_t total_raw = rd<int32_t>(skel + kSkelTotalBonesOff);
    uintptr_t primary_data = rd<uintptr_t>(skel + kSkelDataArrayOff);
    if (!plausible(buf) || !plausible(primary_data) || primary_raw <= 0 || total_raw <= 0) return;
    size_t primary_bones = static_cast<size_t>(primary_raw);
    size_t total_bones = std::min(static_cast<size_t>(total_raw), kMaxActiveBones);
    uintptr_t primary_parents = rd<uintptr_t>(primary_data + kSkelDataParentsOff);
    if (!plausible(primary_parents)) return;
    uintptr_t sub_parents = rd<uintptr_t>(skel + kSkelSubParentsOff);

    int32_t s1_idx = skeleton_bone_index(skel, kBoneSpine1);
    if (s1_idx < 0) s1_idx = skeleton_bone_index(skel, kBoneSpine0);
    int32_t s3_idx = skeleton_bone_index(skel, kBoneSpine3);
    if (s3_idx < 0) s3_idx = skeleton_bone_index(skel, kBoneSpine2);
    int32_t s4_idx = skeleton_bone_index(skel, kBoneSpine4);
    if (s4_idx < 0) s4_idx = skeleton_bone_index(skel, kBoneSpine5);

    int32_t pel_idx = skeleton_bone_index(skel, kBonePelvis);
    int32_t lt_idx = skeleton_bone_index(skel, kBoneLThigh);
    int32_t lc_idx = skeleton_bone_index(skel, kBoneLCalf);
    int32_t lf_idx = skeleton_bone_index(skel, kBoneLFoot);
    int32_t rt_idx = skeleton_bone_index(skel, kBoneRThigh);
    int32_t rc_idx = skeleton_bone_index(skel, kBoneRCalf);
    int32_t rf_idx = skeleton_bone_index(skel, kBoneRFoot);

    int32_t ph_r_idx = skeleton_bone_index(skel, kBonePhRHand);
    int32_t ph_l_idx = skeleton_bone_index(skel, kBonePhLHand);
    int32_t ik_r_idx = skeleton_bone_index(skel, kBoneIkRHand);
    int32_t ik_l_idx = skeleton_bone_index(skel, kBoneIkLHand);
    int32_t ik_h_idx = skeleton_bone_index(skel, kBoneIkHead);

    // CRITICAL: RAGE9 crSkeleton maps bone_idx (0..total_bones) -> m_Object slot (0..active)
    // via the int16_t b2s table at `buf + (2 * active + 1) * kTransformVSize`!
    uintptr_t b2s_base = buf + (2 * active + 1) * kTransformVSize;
    auto map_slot = [&](int32_t bone_idx) -> uint16_t {
        if (bone_idx < 0 || static_cast<size_t>(bone_idx) >= total_bones) return kInvalidSlot;
        int16_t s = rd<int16_t>(b2s_base + static_cast<size_t>(bone_idx) * 2);
        return (s >= 0 && static_cast<size_t>(s) < active) ? static_cast<uint16_t>(s) : kInvalidSlot;
    };

    uint16_t s1 = map_slot(s1_idx);
    uint16_t s3 = map_slot(s3_idx);
    uint16_t s4 = map_slot(s4_idx);
    if (s1 == kInvalidSlot || s3 == kInvalidSlot || s4 == kInvalidSlot) return;

    auto get_parent = [&](size_t b) -> int32_t {
        if (b < primary_bones) {
            return static_cast<int32_t>(rd<int16_t>(primary_parents + b * 2));
        }
        if (plausible(sub_parents)) {
            return static_cast<int32_t>(rd<int16_t>(sub_parents + (b - primary_bones) * 2));
        }
        return -1;
    };

    // Temporarily invalidate cache while populating tier_mask[slot]
    st.cache_skel.store(0, std::memory_order_release);
    std::memset(st.tier_mask, kTierLower, active);

    for (size_t b = 0; b < total_bones; ++b) {
        uint16_t slot = map_slot(static_cast<int32_t>(b));
        if (slot == kInvalidSlot) continue;

        int32_t cur = static_cast<int32_t>(b);
        uint8_t tier = kTierLower;
        for (int depth = 0; depth < 64; ++depth) {
            if (cur < 0 || static_cast<size_t>(cur) >= total_bones) break;
            if (cur == s4_idx || cur == ph_r_idx || cur == ph_l_idx ||
                cur == ik_r_idx || cur == ik_l_idx || cur == ik_h_idx) {
                tier = kTierSpine4; break;
            }
            if (cur == s3_idx) { tier = kTierSpine3; break; }
            if (cur == s1_idx) { tier = kTierSpine1; break; }
            if (lc_idx >= 0 && cur == lc_idx) { tier = kTierLCalf; break; }
            if (lt_idx >= 0 && cur == lt_idx) { tier = kTierLThigh; break; }
            if (rc_idx >= 0 && cur == rc_idx) { tier = kTierRCalf; break; }
            if (rt_idx >= 0 && cur == rt_idx) { tier = kTierRThigh; break; }
            int32_t p = get_parent(static_cast<size_t>(cur));
            if (p == cur) break;
            cur = p;
        }
        st.tier_mask[slot] = tier;
    }

    st.pelvis_slot.store(map_slot(pel_idx), std::memory_order_relaxed);
    st.spine1_slot.store(s1, std::memory_order_relaxed);
    st.spine3_slot.store(s3, std::memory_order_relaxed);
    st.spine4_slot.store(s4, std::memory_order_relaxed);
    st.l_thigh_slot.store(map_slot(lt_idx), std::memory_order_relaxed);
    st.l_calf_slot.store(map_slot(lc_idx), std::memory_order_relaxed);
    st.l_foot_slot.store(map_slot(lf_idx), std::memory_order_relaxed);
    st.r_thigh_slot.store(map_slot(rt_idx), std::memory_order_relaxed);
    st.r_calf_slot.store(map_slot(rc_idx), std::memory_order_relaxed);
    st.r_foot_slot.store(map_slot(rf_idx), std::memory_order_relaxed);

    st.cache_active.store(static_cast<uint32_t>(active), std::memory_order_relaxed);
    st.cache_skel.store(skel, std::memory_order_release);
}

// ============================================================================
// SecMotion Cloth Sync Hook
// ============================================================================
inline void secmo_disable_garment_cb(uintptr_t capture, uintptr_t item) {
    if (!plausible(capture) || !plausible(item)) return;
    uintptr_t sw_addr = state().orig_secmo_set_weight.load(std::memory_order_acquire);
    if (!sw_addr) return;
    using SetWeightFn = void (*)(uint32_t, uint32_t, float);
    auto set_weight = reinterpret_cast<SetWeightFn>(sw_addr);

    uintptr_t item_data = rd<uintptr_t>(item + kSecmoItemDataOff);
    if (!plausible(item_data)) return;
    uintptr_t list = item_data + kSecmoGarmentListOff;
    int32_t count_raw = rd<int32_t>(list + 4);
    if (count_raw <= 0) return;
    size_t count = std::min(static_cast<size_t>(count_raw), kSecmoMaxGarmentsPerItem);
    uintptr_t base = rd<uintptr_t>(list + 8);
    if (!plausible(base)) return;

    uintptr_t secmo_comp = rd<uintptr_t>(capture);
    uintptr_t num_handles_ptr = rd<uintptr_t>(capture + 0x18);
    uintptr_t handles_arr_ptr = rd<uintptr_t>(capture + 0x20);
    uintptr_t active_flags_ptr = rd<uintptr_t>(capture + 0x28);

    for (size_t i = 0; i < count; ++i) {
        uintptr_t g = base + i * kSecmoGarmentStride;
        if (plausible(secmo_comp)) {
            float cmin[4], cmax[4], gmin[4], gmax[4];
            std::memcpy(cmin, reinterpret_cast<const void*>(secmo_comp + kSecmoCompBboxMinOff), 16);
            std::memcpy(cmax, reinterpret_cast<const void*>(secmo_comp + kSecmoCompBboxMaxOff), 16);
            std::memcpy(gmin, reinterpret_cast<const void*>(g + kSecmoGarmentBboxMinOff), 16);
            std::memcpy(gmax, reinterpret_cast<const void*>(g + kSecmoGarmentBboxMaxOff), 16);
            for (int k = 0; k < 3; ++k) {
                if (gmin[k] < cmin[k]) cmin[k] = gmin[k];
                if (gmax[k] > cmax[k]) cmax[k] = gmax[k];
            }
            std::memcpy(reinterpret_cast<void*>(secmo_comp + kSecmoCompBboxMinOff), cmin, 16);
            std::memcpy(reinterpret_cast<void*>(secmo_comp + kSecmoCompBboxMaxOff), cmax, 16);
        }

        uint32_t handle = rd<uint32_t>(g + kSecmoGarmentHandleOff);
        uint8_t slot = rd<uint8_t>(g + kSecmoGarmentSlotOff);
        set_weight(handle, static_cast<uint32_t>(slot), 0.0f);
        state().secmo_zeroed.fetch_add(1, std::memory_order_relaxed);

        if (plausible(num_handles_ptr) && plausible(handles_arr_ptr) && plausible(active_flags_ptr)) {
            uint32_t cur_n = rd<uint32_t>(num_handles_ptr);
            auto* handles = reinterpret_cast<uint32_t*>(handles_arr_ptr);
            auto* flags = reinterpret_cast<uint8_t*>(active_flags_ptr);
            bool found = false;
            size_t lim = std::min(static_cast<size_t>(cur_n), kSecmoMaxHandles);
            for (size_t j = 0; j < lim; ++j) {
                if (handles[j] == handle) {
                    flags[j] = 0;
                    found = true;
                    break;
                }
            }
            if (!found && cur_n < kSecmoMaxHandles) {
                handles[cur_n] = handle;
                flags[cur_n] = 0;
                wr<uint32_t>(num_handles_ptr, cur_n + 1);
            }
        }
    }
}

inline void secmo_foreach_hook(uintptr_t comp_ext, uint8_t mask, uintptr_t fn_wrapper) {
    auto& st = state();
    using OrigFn = void (*)(uintptr_t, uint8_t, uintptr_t);
    auto orig = reinterpret_cast<OrigFn>(st.orig_secmo_foreach.load(std::memory_order_acquire));

    uintptr_t target_ped = st.target_ped.load(std::memory_order_relaxed);
    if (target_ped != 0 && plausible(comp_ext)) {
        uintptr_t ent = rd<uintptr_t>(comp_ext);
        if (ent == target_ped && st.mode.load(std::memory_order_acquire) != kModeInactive &&
            plausible(fn_wrapper)) {
            uintptr_t orig_cb = rd<uintptr_t>(fn_wrapper + 8);
            wr<uintptr_t>(fn_wrapper + 8, reinterpret_cast<uintptr_t>(&secmo_disable_garment_cb));
            orig(comp_ext, mask, fn_wrapper);
            wr<uintptr_t>(fn_wrapper + 8, orig_cb);
            return;
        }
    }
    orig(comp_ext, mask, fn_wrapper);
}

// ============================================================================
// CHairManager Strand-Hair Physics & AABB Sync Hooks
// ============================================================================
inline uint64_t hair_update_flags_hook(uintptr_t inst, uintptr_t flags_in, uintptr_t batch) {
    auto& st = state();
    using OrigFn = uint64_t (*)(uintptr_t, uintptr_t, uintptr_t);
    auto orig = reinterpret_cast<OrigFn>(st.orig_hair_update_flags.load(std::memory_order_acquire));

    if (plausible(batch)) {
        uintptr_t batch_skel = rd<uintptr_t>(batch + kHairBatchSkelOff);
        if (batch_skel != 0 &&
            st.mode.load(std::memory_order_acquire) != kModeInactive &&
            batch_skel == st.target_skel.load(std::memory_order_relaxed) &&
            plausible(flags_in)) {
            uint8_t orig_w = rd<uint8_t>(flags_in + kHairFlagsSimWeightOff);
            wr<uint8_t>(flags_in + kHairFlagsSimWeightOff, 0u);
            uint64_t ret = orig(inst, flags_in, batch);
            wr<uint8_t>(flags_in + kHairFlagsSimWeightOff, orig_w);
            st.hair_zeroed.fetch_add(1, std::memory_order_relaxed);
            return ret;
        }
    }
    return orig(inst, flags_in, batch);
}

inline void hair_get_bounds_hook(uintptr_t inst, uintptr_t out_aabb, uintptr_t skel,
                                 uint32_t tier, uint8_t expand) {
    auto& st = state();
    using OrigFn = void (*)(uintptr_t, uintptr_t, uintptr_t, uint32_t, uint8_t);
    auto orig = reinterpret_cast<OrigFn>(st.orig_hair_get_bounds.load(std::memory_order_acquire));

    if (plausible(inst) && skel != 0) {
        uint8_t mode = st.mode.load(std::memory_order_acquire);
        uintptr_t target_skel = st.target_skel.load(std::memory_order_relaxed);
        uintptr_t last_skel = st.last_player_skel.load(std::memory_order_relaxed);
        uint32_t budget = st.hair_bounds_reset_budget.load(std::memory_order_relaxed);

        bool refresh = false;
        bool consume = false;
        if (mode != kModeInactive && skel == target_skel) {
            refresh = true;
        } else if (mode == kModeInactive && budget > 0 && skel == last_skel) {
            refresh = true;
            consume = true;
        }

        if (refresh) {
            if (consume) {
                st.hair_bounds_reset_budget.compare_exchange_strong(
                    budget, budget > 0 ? budget - 1 : 0, std::memory_order_relaxed);
            }
            uint32_t inst_frame = rd<uint32_t>(inst + kHairInstBoundsFrameOff);
            wr<uint32_t>(inst + kHairInstBoundsFrameOff, inst_frame - 0x100u);
            uintptr_t cache = rd<uintptr_t>(inst + kHairInstBoundsCacheOff);
            if (plausible(cache)) {
                uint32_t cache_frame = rd<uint32_t>(cache + kHairCacheFrameOff);
                wr<uint32_t>(cache + kHairCacheFrameOff, cache_frame - 0x100u);
            }
            orig(inst, out_aabb, skel, 0u, expand);
            st.hair_bounds_refreshed.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    orig(inst, out_aabb, skel, tier, expand);
}

// ============================================================================
// 4-Site `crSkeleton_UpdateObjects` Hook (Core Pose Engine)
// ============================================================================
inline void apply_transform_to_slot(uintptr_t obj_base, size_t slot, const RigidXform& xf) {
    uintptr_t addr = obj_base + slot * kTransformVSize;
    TransformV tv = rd<TransformV>(addr);
    Quat q_orig{tv.rot[0], tv.rot[1], tv.rot[2], tv.rot[3]};
    Quat q_new = quat_normalize(quat_mul(xf.q, q_orig));
    Vec3 p_orig{tv.trans[0], tv.trans[1], tv.trans[2]};
    Vec3 p_new = xf.apply_point(p_orig);
    tv.rot[0] = q_new.x; tv.rot[1] = q_new.y; tv.rot[2] = q_new.z; tv.rot[3] = q_new.w;
    tv.trans[0] = p_new.x; tv.trans[1] = p_new.y; tv.trans[2] = p_new.z;
    wr<TransformV>(addr, tv);
}

inline Vec3 read_slot_pos(uintptr_t obj_base, size_t slot) {
    TransformV tv = rd<TransformV>(obj_base + slot * kTransformVSize);
    return {tv.trans[0], tv.trans[1], tv.trans[2]};
}

inline uint64_t skel_update_hook(uintptr_t skel, uintptr_t a2, uintptr_t a3, uintptr_t a4) {
    auto& st = state();
    using OrigFn = uint64_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    auto orig = reinterpret_cast<OrigFn>(st.orig_skel_update.load(std::memory_order_acquire));
    uint64_t ret = orig(skel, a2, a3, a4);

    uint8_t mode = st.mode.load(std::memory_order_acquire);
    if (mode == kModeInactive) return ret;
    if (skel == 0 || skel != st.target_skel.load(std::memory_order_relaxed)) return ret;

    uint64_t now = now_real_ms();

    // Sample live angle & drop_z
    float angle_rad = 0.0f;
    float drop_z = 0.0f;
    float roll_tuck = 0.0f;

    if (mode == kModeCombatRoll) {
        uint64_t start = st.roll_start_ms.load(std::memory_order_relaxed);
        uint64_t dur = std::max<uint64_t>(100, st.roll_dur_ms.load(std::memory_order_relaxed));
        float t = std::clamp(static_cast<float>(now >= start ? now - start : 0) / static_cast<float>(dur), 0.0f, 1.0f);
        float s = smootherstep(t);
        angle_rad = kTwoPi * s;
        float sin_pi = std::sin(kPi * s);
        roll_tuck = sin_pi * sin_pi;
        drop_z = -kRollTuckDropZ * roll_tuck;
    } else {
        uint64_t start = st.pose_start_ms.load(std::memory_order_relaxed);
        uint64_t dur = std::max<uint64_t>(1, st.pose_dur_ms.load(std::memory_order_relaxed));
        float t = std::clamp(static_cast<float>(now >= start ? now - start : 0) / static_cast<float>(dur), 0.0f, 1.0f);
        float s = smootherstep(t);
        float a0 = bits_to_f32(st.start_angle_bits.load(std::memory_order_relaxed));
        float a1 = bits_to_f32(st.end_angle_bits.load(std::memory_order_relaxed));
        float d0 = bits_to_f32(st.start_drop_bits.load(std::memory_order_relaxed));
        float d1 = bits_to_f32(st.end_drop_bits.load(std::memory_order_relaxed));
        angle_rad = a0 + (a1 - a0) * s;
        drop_z = d0 + (d1 - d0) * s;
    }

    uintptr_t buf = rd<uintptr_t>(skel + kSkelBufferOff);
    int32_t active_raw = rd<int32_t>(skel + kSkelActiveBonesOff);
    if (!plausible(buf) || active_raw <= 0 || static_cast<size_t>(active_raw) > kMaxActiveBones) {
        return ret;
    }
    size_t active = static_cast<size_t>(active_raw);
    uintptr_t obj_base = buf + (active + 1) * kTransformVSize;

    Vec3 axis{
        bits_to_f32(st.axis_bits[0].load(std::memory_order_relaxed)),
        bits_to_f32(st.axis_bits[1].load(std::memory_order_relaxed)),
        bits_to_f32(st.axis_bits[2].load(std::memory_order_relaxed)),
    };
    axis = vec3_normalize(axis, {-1.0f, 0.0f, 0.0f});

    // Advance render-FPS exponential smoothing
    uint64_t prev_ms = st.last_smooth_ms.exchange(now, std::memory_order_relaxed);
    float dt_s = (prev_ms > 0 && now > prev_ms)
        ? std::clamp(static_cast<float>(now - prev_ms) * 0.001f, 0.0005f, 0.05f)
        : 0.008f;

    Vec3 aim_tgt{
        bits_to_f32(st.aim_target_bits[0].load(std::memory_order_relaxed)),
        bits_to_f32(st.aim_target_bits[1].load(std::memory_order_relaxed)),
        bits_to_f32(st.aim_target_bits[2].load(std::memory_order_relaxed)),
    };
    Vec3 aim_cur{
        bits_to_f32(st.aim_cur_bits[0].load(std::memory_order_relaxed)),
        bits_to_f32(st.aim_cur_bits[1].load(std::memory_order_relaxed)),
        bits_to_f32(st.aim_cur_bits[2].load(std::memory_order_relaxed)),
    };
    aim_cur = smooth_vec3_dir(aim_cur, aim_tgt, exp_smooth_alpha(kAimSmoothRate, dt_s));
    st.aim_cur_bits[0].store(f32_to_bits(aim_cur.x), std::memory_order_relaxed);
    st.aim_cur_bits[1].store(f32_to_bits(aim_cur.y), std::memory_order_relaxed);
    st.aim_cur_bits[2].store(f32_to_bits(aim_cur.z), std::memory_order_relaxed);

    float body_roll_tgt = compute_target_body_roll_rad(axis, aim_cur);
    float body_roll = smooth_angle_exp(
        bits_to_f32(st.body_roll_cur_bits.load(std::memory_order_relaxed)),
        body_roll_tgt, exp_smooth_alpha(kBodyRollSmoothRate, dt_s));
    st.body_roll_cur_bits.store(f32_to_bits(body_roll), std::memory_order_relaxed);

    auto smooth_scalar = [&](std::atomic<uint32_t>& tgt_b, std::atomic<uint32_t>& cur_b, float rate) -> float {
        float tgt = bits_to_f32(tgt_b.load(std::memory_order_relaxed));
        float cur = bits_to_f32(cur_b.load(std::memory_order_relaxed));
        float next = cur + (tgt - cur) * exp_smooth_alpha(rate, dt_s);
        cur_b.store(f32_to_bits(next), std::memory_order_relaxed);
        return next;
    };

    float sway = smooth_scalar(st.crawl_sway_target_bits, st.crawl_sway_cur_bits, kCrawlSwaySmoothRate);
    float stride = smooth_scalar(st.crawl_stride_target_bits, st.crawl_stride_cur_bits, kCrawlStrideSmoothRate);
    float ground_drop = smooth_scalar(st.ground_drop_target_bits, st.ground_drop_cur_bits, kGroundDropSmoothRate);
    float slope_pitch = smooth_scalar(st.slope_pitch_target_bits, st.slope_pitch_cur_bits, kSlopeSmoothRate);
    float slope_roll = smooth_scalar(st.slope_roll_target_bits, st.slope_roll_cur_bits, kSlopeSmoothRate);
    float ground_w = std::clamp(smooth_scalar(st.ground_w_target_bits, st.ground_w_cur_bits, kGroundWSmoothRate), 0.0f, 1.0f);

    // Base rigid body transform around pelvis pivot (0, 0, kRollPivotZ)
    float eff_angle = angle_rad - (mode == kModeShootdodge ? slope_pitch * ground_w : 0.0f);
    float eff_drop = drop_z + (mode == kModeShootdodge ? ground_drop * ground_w : 0.0f);

    Quat q_base = quat_from_axis_angle(axis, eff_angle);
    if (mode == kModeShootdodge) {
        float pose_w = std::clamp(std::fabs(angle_rad) / kPoseFullAngleRad, 0.0f, 1.0f);
        // Spine axis after tilting
        Vec3 spine_dir = vec3_normalize(quat_rotate(q_base, {0.0f, 0.0f, 1.0f}), {0.0f, 1.0f, 0.0f});
        float total_roll = body_roll * pose_w + slope_roll * ground_w;
        if (std::fabs(total_roll) > 1e-4f) {
            q_base = quat_normalize(quat_mul(quat_from_axis_angle(spine_dir, total_roll), q_base));
        }
        if (std::fabs(sway) > 1e-4f) {
            q_base = quat_normalize(quat_mul(quat_from_axis_angle(spine_dir, std::clamp(sway, -0.08f, 0.08f)), q_base));
        }
    }

    size_t pel = st.pelvis_slot.load(std::memory_order_relaxed);
    Vec3 pivot{0.0f, 0.0f, kRollPivotZ};
    if (pel < active) {
        Vec3 pp = read_slot_pos(obj_base, pel);
        if (std::isfinite(pp.x) && std::isfinite(pp.y) && std::isfinite(pp.z)) {
            pivot = pp;
        }
    }
    float pose_w_piv = smootherstep(std::clamp(std::fabs(angle_rad) / kPoseFullAngleRad, 0.0f, 1.0f));
    float gw_eff = (mode == kModeShootdodge) ? (ground_w * pose_w_piv) : 0.0f;
    float target_pel_z = pivot.z + (kRollPivotZ - pivot.z) * gw_eff + eff_drop;
    Vec3 rot_piv = quat_rotate(q_base, pivot);
    RigidXform xf_base{
        q_base,
        {pivot.x - rot_piv.x, pivot.y - rot_piv.y, target_pel_z - rot_piv.z}
    };

    bool cache_ok = (st.cache_skel.load(std::memory_order_acquire) == skel &&
                     st.cache_active.load(std::memory_order_relaxed) == static_cast<uint32_t>(active));
    size_t s1 = st.spine1_slot.load(std::memory_order_relaxed);
    size_t s3 = st.spine3_slot.load(std::memory_order_relaxed);
    size_t s4 = st.spine4_slot.load(std::memory_order_relaxed);
    size_t lt = st.l_thigh_slot.load(std::memory_order_relaxed);
    size_t lc = st.l_calf_slot.load(std::memory_order_relaxed);
    size_t rt = st.r_thigh_slot.load(std::memory_order_relaxed);
    size_t rc = st.r_calf_slot.load(std::memory_order_relaxed);

    RigidXform xf_s1 = xf_base;
    RigidXform xf_s3 = xf_base;
    RigidXform xf_s4 = xf_base;
    RigidXform xf_lt = xf_base;
    RigidXform xf_lc = xf_base;
    RigidXform xf_rt = xf_base;
    RigidXform xf_rc = xf_base;

    if (cache_ok && s1 < active && s3 < active && s4 < active) {
        Vec3 p_s1 = xf_base.apply_point(read_slot_pos(obj_base, s1));
        Vec3 p_s3_orig = read_slot_pos(obj_base, s3);
        Vec3 p_s4_orig = read_slot_pos(obj_base, s4);

        if (mode == kModeShootdodge) {
            // 3-tier hierarchical 360-degree upper-body aim tracking
            float pose_w = std::clamp(std::fabs(angle_rad) / kPoseFullAngleRad, 0.0f, 1.0f);
            Vec3 chest_fwd = vec3_normalize(quat_rotate(xf_base.q, {0.0f, 1.0f, 0.0f}), {0.0f, 1.0f, 0.0f});
            Vec3 aim_axis{};
            float aim_ang = 0.0f;
            shortest_arc_axis_angle(chest_fwd, aim_cur, aim_axis, aim_ang);
            float clamped_ang = std::min(aim_ang, kAimMaxDeltaRad) * pose_w;

            if (clamped_ang > 1e-4f) {
                Quat q1 = quat_from_axis_angle(aim_axis, clamped_ang * kTier1Weight);
                xf_s1 = xf_base.compose_pivot_rot(q1, p_s1);

                Vec3 p_s3 = xf_s1.apply_point(p_s3_orig);
                Quat q2 = quat_from_axis_angle(aim_axis, clamped_ang * kTier2Weight);
                xf_s3 = xf_s1.compose_pivot_rot(q2, p_s3);

                Vec3 p_s4 = xf_s3.apply_point(p_s4_orig);
                Quat q3 = quat_from_axis_angle(aim_axis, clamped_ang * kTier3Weight);
                xf_s4 = xf_s3.compose_pivot_rot(q3, p_s4);
            }

            // Athletic airborne knee bend + ground-hugging prone crawl hip splay
            if (lt < active && lc < active && rt < active && rc < active) {
                Vec3 leg_axis = vec3_normalize(quat_rotate(xf_base.q, {1.0f, 0.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
                float supine_fade = std::clamp(std::cos(body_roll), 0.0f, 1.0f);
                float knee_ang = ((1.0f - ground_w) * kShootdodgeKneeFlexRad +
                                  ground_w * (kProneRestKneeFlexRad + std::fabs(stride) * kProneCrawlKneeFlexRad)) *
                                 pose_w * supine_fade;
                float hip_splay = ground_w * stride * kProneCrawlHipSplayRad * pose_w;

                Vec3 p_lt = xf_base.apply_point(read_slot_pos(obj_base, lt));
                Vec3 p_rt = xf_base.apply_point(read_slot_pos(obj_base, rt));
                if (std::fabs(hip_splay) > 1e-4f) {
                    xf_lt = xf_base.compose_pivot_rot(quat_from_axis_angle({0.0f, 0.0f, 1.0f}, hip_splay), p_lt);
                    xf_rt = xf_base.compose_pivot_rot(quat_from_axis_angle({0.0f, 0.0f, 1.0f}, -hip_splay), p_rt);
                }
                if (knee_ang > 1e-4f) {
                    Vec3 p_lc = xf_lt.apply_point(read_slot_pos(obj_base, lc));
                    Vec3 p_rc = xf_rt.apply_point(read_slot_pos(obj_base, rc));
                    xf_lc = xf_lt.compose_pivot_rot(quat_from_axis_angle(leg_axis, -knee_ang), p_lc);
                    xf_rc = xf_rt.compose_pivot_rot(quat_from_axis_angle(leg_axis, -knee_ang * 0.85f), p_rc);
                } else {
                    xf_lc = xf_lt;
                    xf_rc = xf_rt;
                }
            }
        } else if (mode == kModeCombatRoll && roll_tuck > 1e-4f) {
            // Tucked Combat Roll spine curl + tight knee tuck
            Vec3 curl_axis = vec3_normalize(quat_rotate(xf_base.q, {1.0f, 0.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
            xf_s1 = xf_base.compose_pivot_rot(quat_from_axis_angle(curl_axis, -kRollSpine1CurlRad * roll_tuck), p_s1);
            Vec3 p_s3 = xf_s1.apply_point(p_s3_orig);
            xf_s3 = xf_s1.compose_pivot_rot(quat_from_axis_angle(curl_axis, -kRollSpine3CurlRad * roll_tuck), p_s3);
            Vec3 p_s4 = xf_s3.apply_point(p_s4_orig);
            xf_s4 = xf_s3.compose_pivot_rot(quat_from_axis_angle(curl_axis, -kRollSpine4CurlRad * roll_tuck), p_s4);

            if (lt < active && lc < active && rt < active && rc < active) {
                Vec3 p_lt = xf_base.apply_point(read_slot_pos(obj_base, lt));
                Vec3 p_rt = xf_base.apply_point(read_slot_pos(obj_base, rt));
                xf_lt = xf_base.compose_pivot_rot(quat_from_axis_angle(curl_axis, kRollThighTuckRad * roll_tuck), p_lt);
                xf_rt = xf_base.compose_pivot_rot(quat_from_axis_angle(curl_axis, kRollThighTuckRad * roll_tuck), p_rt);
                Vec3 p_lc = xf_lt.apply_point(read_slot_pos(obj_base, lc));
                Vec3 p_rc = xf_rt.apply_point(read_slot_pos(obj_base, rc));
                xf_lc = xf_lt.compose_pivot_rot(quat_from_axis_angle(curl_axis, -kRollKneeTuckRad * roll_tuck), p_lc);
                xf_rc = xf_rt.compose_pivot_rot(quat_from_axis_angle(curl_axis, -kRollKneeTuckRad * roll_tuck), p_rc);
            }
        }
    }

    // Apply transforms to every active bone in m_Object[0..active]
    for (size_t i = 0; i < active; ++i) {
        const RigidXform* xf = &xf_base;
        if (cache_ok) {
            switch (st.tier_mask[i]) {
                case kTierSpine1: xf = &xf_s1; break;
                case kTierSpine3: xf = &xf_s3; break;
                case kTierSpine4: xf = &xf_s4; break;
                case kTierLThigh: xf = &xf_lt; break;
                case kTierLCalf:  xf = &xf_lc; break;
                case kTierRThigh: xf = &xf_rt; break;
                case kTierRCalf:  xf = &xf_rc; break;
                default:          xf = &xf_base; break;
            }
        }
        apply_transform_to_slot(obj_base, i, *xf);
    }

    st.applied_frames.fetch_add(1, std::memory_order_relaxed);
    return ret;
}

// ============================================================================
// Public Lifecycle & Control API (called from Script Tick / Init / Shutdown)
// ============================================================================
struct InstallReport {
    int skel_sites_ok = 0;
    bool secmo_ok = false;
    bool hair_flags_ok = false;
    bool hair_bounds_ok = false;
};

inline InstallReport install(uintptr_t game_base, size_t game_size) {
    InstallReport rep{};
    auto& st = state();
    if (st.installed.load(std::memory_order_acquire)) {
        rep.skel_sites_ok = 4;
        rep.secmo_ok = st.secmo_installed.load();
        rep.hair_flags_ok = st.hair_installed.load();
        rep.hair_bounds_ok = st.hair_bounds_installed.load();
        return rep;
    }

    st.game_base.store(game_base, std::memory_order_release);
    if (!st.patcher.init(game_base, game_size)) {
        return rep;
    }

    st.orig_skel_update.store(game_base + kRvaSkelUpdate, std::memory_order_release);
    for (uint32_t site : kSkelCallSites) {
        if (st.patcher.redirect_call(site, kRvaSkelUpdate, reinterpret_cast<void*>(&skel_update_hook))) {
            rep.skel_sites_ok++;
        }
    }

    if (rep.skel_sites_ok > 0) {
        st.installed.store(true, std::memory_order_release);

        st.orig_secmo_foreach.store(game_base + kRvaSecmoForeachTarget, std::memory_order_release);
        st.orig_secmo_set_weight.store(game_base + kRvaSecmoSetBlendWeight, std::memory_order_release);
        rep.secmo_ok = st.patcher.redirect_call(
            kRvaSecmoForeachCall, kRvaSecmoForeachTarget, reinterpret_cast<void*>(&secmo_foreach_hook));
        st.secmo_installed.store(rep.secmo_ok, std::memory_order_release);

        st.orig_hair_update_flags.store(game_base + kRvaHairUpdateFlagsTarget, std::memory_order_release);
        rep.hair_flags_ok = st.patcher.redirect_call(
            kRvaHairUpdateFlagsCall, kRvaHairUpdateFlagsTarget, reinterpret_cast<void*>(&hair_update_flags_hook));
        st.hair_installed.store(rep.hair_flags_ok, std::memory_order_release);

        st.orig_hair_get_bounds.store(game_base + kRvaHairGetBoundsTarget, std::memory_order_release);
        rep.hair_bounds_ok = st.patcher.redirect_call(
            kRvaHairGetBoundsCall, kRvaHairGetBoundsTarget, reinterpret_cast<void*>(&hair_get_bounds_hook));
        st.hair_bounds_installed.store(rep.hair_bounds_ok, std::memory_order_release);
    }

    return rep;
}

inline void clear() {
    auto& st = state();
    uint8_t prev = st.mode.exchange(kModeInactive, std::memory_order_acq_rel);
    st.target_skel.store(0, std::memory_order_relaxed);
    st.target_ped.store(0, std::memory_order_relaxed);
    if (prev != kModeInactive) {
        st.hair_bounds_reset_budget.store(kHairBoundsPostClearResetGrooms, std::memory_order_relaxed);
    }
}

inline void uninstall() {
    clear();
    auto& st = state();
    st.patcher.uninstall_all();
    st.installed.store(false, std::memory_order_release);
}

inline bool bind_player_skeleton(uintptr_t& out_ped, uintptr_t& out_skel) {
    out_ped = get_local_player_ped_ptr();
    if (!out_ped) return false;
    out_skel = get_ped_skeleton(out_ped);
    if (!out_skel) return false;
    refresh_bone_cache(out_skel);
    return true;
}

inline Vec3 local_axis_for_cardinal(float right_in, float fwd_in) {
    // Ped local space: +X = right, +Y = forward, +Z = up.
    // Right-hand rotation around axis tilts +Z toward (axis x +Z) = (axis.y, -axis.x, 0).
    // So to tilt +Z toward (right_in, fwd_in, 0), axis = (-fwd_in, right_in, 0).
    return vec3_normalize({-fwd_in, right_in, 0.0f}, {-1.0f, 0.0f, 0.0f});
}

inline bool start_shootdodge(Vec3 axis_local, float target_angle_rad, float target_drop_z,
                             uint64_t blend_ms, Vec3 aim_local) {
    auto& st = state();
    if (!st.installed.load(std::memory_order_acquire)) return false;
    uintptr_t ped = 0, skel = 0;
    if (!bind_player_skeleton(ped, skel)) return false;

    uint64_t now = now_real_ms();
    Vec3 ax = vec3_normalize(axis_local, {-1.0f, 0.0f, 0.0f});
    Vec3 aim = vec3_normalize(aim_local, {0.0f, 1.0f, 0.0f});

    st.axis_bits[0].store(f32_to_bits(ax.x), std::memory_order_relaxed);
    st.axis_bits[1].store(f32_to_bits(ax.y), std::memory_order_relaxed);
    st.axis_bits[2].store(f32_to_bits(ax.z), std::memory_order_relaxed);

    st.aim_target_bits[0].store(f32_to_bits(aim.x), std::memory_order_relaxed);
    st.aim_target_bits[1].store(f32_to_bits(aim.y), std::memory_order_relaxed);
    st.aim_target_bits[2].store(f32_to_bits(aim.z), std::memory_order_relaxed);
    st.aim_cur_bits[0].store(f32_to_bits(aim.x), std::memory_order_relaxed);
    st.aim_cur_bits[1].store(f32_to_bits(aim.y), std::memory_order_relaxed);
    st.aim_cur_bits[2].store(f32_to_bits(aim.z), std::memory_order_relaxed);

    st.body_roll_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.crawl_sway_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.crawl_sway_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.crawl_stride_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.crawl_stride_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.ground_drop_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.ground_drop_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.slope_pitch_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.slope_pitch_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.slope_roll_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.slope_roll_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.ground_w_target_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.ground_w_cur_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);

    st.start_angle_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.end_angle_bits.store(f32_to_bits(target_angle_rad), std::memory_order_relaxed);
    st.start_drop_bits.store(f32_to_bits(0.0f), std::memory_order_relaxed);
    st.end_drop_bits.store(f32_to_bits(target_drop_z), std::memory_order_relaxed);
    st.pose_start_ms.store(now, std::memory_order_relaxed);
    st.pose_dur_ms.store(std::max<uint64_t>(1, blend_ms), std::memory_order_relaxed);
    st.last_smooth_ms.store(now, std::memory_order_relaxed);

    st.target_ped.store(ped, std::memory_order_relaxed);
    st.target_skel.store(skel, std::memory_order_relaxed);
    st.last_player_skel.store(skel, std::memory_order_relaxed);
    st.mode.store(kModeShootdodge, std::memory_order_release);
    return true;
}

inline void transition_shootdodge(float next_angle_rad, float next_drop_z, uint64_t blend_ms) {
    auto& st = state();
    if (st.mode.load(std::memory_order_acquire) != kModeShootdodge) return;

    uint64_t now = now_real_ms();
    uint64_t start = st.pose_start_ms.load(std::memory_order_relaxed);
    uint64_t dur = std::max<uint64_t>(1, st.pose_dur_ms.load(std::memory_order_relaxed));
    float t = std::clamp(static_cast<float>(now >= start ? now - start : 0) / static_cast<float>(dur), 0.0f, 1.0f);
    float s = smootherstep(t);
    float a0 = bits_to_f32(st.start_angle_bits.load(std::memory_order_relaxed));
    float a1 = bits_to_f32(st.end_angle_bits.load(std::memory_order_relaxed));
    float d0 = bits_to_f32(st.start_drop_bits.load(std::memory_order_relaxed));
    float d1 = bits_to_f32(st.end_drop_bits.load(std::memory_order_relaxed));
    float cur_a = a0 + (a1 - a0) * s;
    float cur_d = d0 + (d1 - d0) * s;

    st.start_angle_bits.store(f32_to_bits(cur_a), std::memory_order_relaxed);
    st.end_angle_bits.store(f32_to_bits(next_angle_rad), std::memory_order_relaxed);
    st.start_drop_bits.store(f32_to_bits(cur_d), std::memory_order_relaxed);
    st.end_drop_bits.store(f32_to_bits(next_drop_z), std::memory_order_relaxed);
    st.pose_start_ms.store(now, std::memory_order_relaxed);
    st.pose_dur_ms.store(std::max<uint64_t>(1, blend_ms), std::memory_order_relaxed);
}

inline void update_shootdodge_live(Vec3 axis_local, Vec3 aim_local, float ground_w, float drop_adj_z,
                                   float slope_pitch, float slope_roll,
                                   float crawl_sway, float crawl_stride) {
    auto& st = state();
    uintptr_t ped = 0, skel = 0;
    if (bind_player_skeleton(ped, skel)) {
        st.target_ped.store(ped, std::memory_order_relaxed);
        st.target_skel.store(skel, std::memory_order_relaxed);
        st.last_player_skel.store(skel, std::memory_order_relaxed);
    }
    Vec3 ax = vec3_normalize(axis_local, {-1.0f, 0.0f, 0.0f});
    st.axis_bits[0].store(f32_to_bits(ax.x), std::memory_order_relaxed);
    st.axis_bits[1].store(f32_to_bits(ax.y), std::memory_order_relaxed);
    st.axis_bits[2].store(f32_to_bits(ax.z), std::memory_order_relaxed);
    Vec3 aim = vec3_normalize(aim_local, {0.0f, 1.0f, 0.0f});
    st.aim_target_bits[0].store(f32_to_bits(aim.x), std::memory_order_relaxed);
    st.aim_target_bits[1].store(f32_to_bits(aim.y), std::memory_order_relaxed);
    st.aim_target_bits[2].store(f32_to_bits(aim.z), std::memory_order_relaxed);
    st.ground_w_target_bits.store(f32_to_bits(std::clamp(ground_w, 0.0f, 1.0f)), std::memory_order_relaxed);
    st.ground_drop_target_bits.store(f32_to_bits(std::clamp(drop_adj_z, kProneDropAdjMin, kProneDropAdjMax)), std::memory_order_relaxed);
    st.slope_pitch_target_bits.store(f32_to_bits(std::clamp(slope_pitch, -kProneMaxSlopePitchRad, kProneMaxSlopePitchRad)), std::memory_order_relaxed);
    st.slope_roll_target_bits.store(f32_to_bits(std::clamp(slope_roll, -kProneMaxSlopeRollRad, kProneMaxSlopeRollRad)), std::memory_order_relaxed);
    st.crawl_sway_target_bits.store(f32_to_bits(crawl_sway), std::memory_order_relaxed);
    st.crawl_stride_target_bits.store(f32_to_bits(crawl_stride), std::memory_order_relaxed);
}

inline bool start_combat_roll(Vec3 axis_local, uint64_t duration_real_ms) {
    auto& st = state();
    if (!st.installed.load(std::memory_order_acquire)) return false;
    uintptr_t ped = 0, skel = 0;
    if (!bind_player_skeleton(ped, skel)) return false;

    uint64_t now = now_real_ms();
    Vec3 ax = vec3_normalize(axis_local, {-1.0f, 0.0f, 0.0f});
    st.axis_bits[0].store(f32_to_bits(ax.x), std::memory_order_relaxed);
    st.axis_bits[1].store(f32_to_bits(ax.y), std::memory_order_relaxed);
    st.axis_bits[2].store(f32_to_bits(ax.z), std::memory_order_relaxed);
    st.roll_start_ms.store(now, std::memory_order_relaxed);
    st.roll_dur_ms.store(std::max<uint64_t>(180, duration_real_ms), std::memory_order_relaxed);
    st.last_smooth_ms.store(now, std::memory_order_relaxed);

    st.target_ped.store(ped, std::memory_order_relaxed);
    st.target_skel.store(skel, std::memory_order_relaxed);
    st.last_player_skel.store(skel, std::memory_order_relaxed);
    st.mode.store(kModeCombatRoll, std::memory_order_release);
    return true;
}

struct CacheDebugInfo {
    bool cache_ok = false;
    uint32_t active = 0;
    uint16_t pel = kInvalidSlot;
    uint16_t s1 = kInvalidSlot;
    uint16_t s3 = kInvalidSlot;
    uint16_t s4 = kInvalidSlot;
};

inline CacheDebugInfo get_cache_debug_info() {
    auto& st = state();
    CacheDebugInfo info{};
    uintptr_t tskel = st.target_skel.load(std::memory_order_relaxed);
    info.cache_ok = (tskel != 0 && st.cache_skel.load(std::memory_order_acquire) == tskel);
    info.active = st.cache_active.load(std::memory_order_relaxed);
    info.pel = st.pelvis_slot.load(std::memory_order_relaxed);
    info.s1 = st.spine1_slot.load(std::memory_order_relaxed);
    info.s3 = st.spine3_slot.load(std::memory_order_relaxed);
    info.s4 = st.spine4_slot.load(std::memory_order_relaxed);
    return info;
}

} // namespace payne::anim
