// PayneDive v2.0.0-asi — Native VISE ABI 1.10 C++20 Plugin for GTA VI (1.0.2.1)
//
// Full-parity native port of PayneDive (Max Payne 3 Shootdodge Dive, Tucked Combat Roll,
// Prone Ground Shooting & Low Crawl, 360-deg Upper-Body Aim Tracking, Vehicle Focus,
// Ragdoll Bowling 63 m/s + Chained Launches, Passive HP Regen 15 HP/s, and live
// payne_dive.toml hot-reload) powered by the verified 4-site crSkeleton_UpdateObjects,
// SecMotion cloth-sync, and CHairManager hair-sync engine (roll_anim.hpp).
//
// Install: drop `payne_dive.asi` into `<runner_dir>/plugins/` (remove old `scripts/payne_dive.luau`).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include "roll_anim.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace {

constexpr const char* kModName = "PayneDive";
constexpr const char* kModVersion = "2.0.5-asi";

// Control hashes (32-bit lowercase JOAAT)
const uint32_t kCtrlAim = vise::game::joaat32("INPUT_AIM");
const uint32_t kCtrlAttack = vise::game::joaat32("INPUT_ATTACK");
const uint32_t kCtrlAttack2 = vise::game::joaat32("INPUT_ATTACK2");
const uint32_t kCtrlSprint = vise::game::joaat32("INPUT_SPRINT");
const uint32_t kCtrlJump = vise::game::joaat32("INPUT_JUMP");
const uint32_t kCtrlMoveLr = 0x4D8FB4C1u;
const uint32_t kCtrlMoveUd = 0xFDA83190u;
const uint32_t kWeaponUnarmed = vise::game::joaat32("WEAPON_UNARMED");

// Shootdodge pose angles & drops (matching PayneDive v0.8.6)
constexpr float kShootdodgeAirAngleRad = 1.40f;
constexpr float kShootdodgeAirDropZ = -0.34f;
constexpr float kShootdodgeProneAngleRad = payne::anim::kHalfPi;
constexpr float kShootdodgeProneDropZ = -0.87f;
constexpr uint64_t kShootdodgeLaunchBlendMs = 220;
constexpr uint64_t kShootdodgeLandBlendMs = 220;
constexpr uint64_t kShootdodgeStandupBlendMs = 280;

enum class DiveStyle : uint8_t {
    Shootdodge = 0,
    CombatRoll = 1,
};

enum class DivePhase : uint8_t {
    Idle = 0,
    Air = 1,
    Prone = 2,
    Standup = 3,
    Roll = 4,
};

struct Config {
    bool enabled = true;
    DiveStyle style = DiveStyle::Shootdodge;
    float dive_distance = 3.0f;       // 1.0..5.0
    float slow_mo = 0.125f;           // 0.05..1.0
    uint64_t max_slow_mo_ms = 99000;  // 99s cap
    float dive_peak_height = 0.64f;
    bool shoot_in_dive = true;
    float dive_fire_interval = 0.11f;
    int32_t dive_bullet_damage = 42;
    float prone_crawl_speed = 1.15f;
    uint64_t prone_max_ms = 12000;
    uint64_t dive_cooldown_ms = 350;

    // Ragdoll Bowling
    bool bowling_enabled = true;
    float bowling_speed_mps = 63.0f;
    float bowling_min_lift_z = 8.0f;
    float bowling_slow_mo = 0.45f;
    uint64_t bowling_refire_ms = 180;
    uint64_t bowling_settle_ms = 900;
    bool bowling_full_invuln = false;

    // Passive HP Regen
    bool hp_regen_enabled = true;
    float hp_regen_rate = 15.0f;
    float bowling_top_force = 45.0f;
    float bowling_foot_sweep = 18.0f;
    float bowling_npc_force = 24.0f;
    float bowling_veh_top_force = 15.0f;
    float bowling_veh_bot_counter = 7.0f;
    float bowling_obj_force = 18.0f;
};

struct ModState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    bool hooks_attempted = false;
    bool hooks_ready = false;

    Config cfg{};

    // Input edge tracking
    bool prev_key_1 = false;
    bool prev_key_f6 = false;
    bool prev_key_f7 = false;
    bool prev_jump = false;
    bool prev_sprint = false;
    uint64_t last_aim_ms = 0;

    // Time scale & protection state
    float current_time_scale = 1.0f;
    bool slow_mo_applied = false;
    bool veh_focus_active = false;
    uint64_t veh_focus_start_ms = 0;
    bool protection_active = false;
    uint64_t protection_until_ms = 0;
    int32_t protected_hp_floor = 0;

    // Dive / Roll state
    DivePhase phase = DivePhase::Idle;
    uint64_t dive_start_ms = 0;
    uint64_t phase_start_ms = 0;
    uint64_t dive_last_end_ms = 0;
    float dir_x = 0.0f;
    float dir_y = 1.0f;
    float total_dist = 4.3f;
    float peak_height_m = 0.64f;
    float air_dur_ms = 740.0f;
    float game_elapsed_ms = 0.0f;
    float air_dur_s = 0.74f;
    float start_clearance_m = 0.96f;
    float ground_z = 0.0f;
    float yaw_rad = 0.0f;
    bool wall_blocked = false;
    bool ceiling_hit = false;
    bool slow_mo_cancelled = false;
    bool require_aim = false;
    int dive_shots = 0;
    uint64_t last_shot_ms = 0;
    float crawl_dist_m = 0.0f;
    bool shoot_new_ok = true;
    bool shoot_basic_ok = true;

    // Ragdoll Bowling state
    struct HitRecord {
        uint64_t lo = 0;
        uint64_t hi = 0;
        uint64_t time_ms = 0;
    };
    bool bowling_active = false;
    uint64_t bowling_start_ms = 0;
    uint64_t bowling_last_shot_ms = 0;
    uint64_t bowling_release_ms = 0;
    uint64_t bowling_boost_until_ms = 0;
    vise::Vec3 bowling_launch_vel{};
    int bowling_shots = 0;
    int bowling_veh_hits = 0;
    int bowling_npc_hits = 0;
    int bowling_obj_hits = 0;
    HitRecord hit_ring[32]{};
    size_t hit_ring_next = 0;

    // HP Regen accumulator
    float hp_regen_accum = 0.0f;
    bool hp_regen_logged = false;

    // Live TOML hot-reload
    uint64_t last_toml_poll_ms = 0;
    FILETIME last_toml_mtime{};
    bool has_toml_mtime = false;
};

ModState g;

// ============================================================================
// Logging Helper
// ============================================================================
void log_fmt(vise_log_level_t level, const char* fmt, ...) {
    if (!g.host) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return;
    char full[576];
    std::snprintf(full, sizeof(full), "[%s %s] %s", kModName, kModVersion, buf);
    g.host.log(level, full);
}

// ============================================================================
// Native Wrappers (verified GTA VI 1.0.2.1 signatures)
// ============================================================================
vise::NativeHandle get_player_ped() {
    vise::NativeCall c;
    if (g.host.invoke_native(vise::natives::PLAYER::PLAYER_PED_ID, c) == VISE_OK) {
        return c.return_handle();
    }
    return {};
}

bool get_entity_coords(vise::NativeHandle ent, vise::Vec3& out) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_bool(true);
    if (g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_COORDS, c) == VISE_OK) {
        out = c.return_vec3();
        return true;
    }
    return false;
}

float get_entity_heading_rad(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    if (g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_HEADING, c) == VISE_OK) {
        return c.return_f32();
    }
    return 0.0f;
}

bool get_entity_forward_vector(vise::NativeHandle ent, vise::Vec3& out) {
    vise::NativeCall c;
    c.push_handle(ent);
    if (g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_FORWARD_VECTOR, c) == VISE_OK) {
        out = c.return_vec3();
        return true;
    }
    return false;
}

void keep_aim_control_active() {
    vise::NativeCall c;
    c.push_i32(0);
    c.push_u32(kCtrlAim);
    c.push_f32(1.0f);
    g.host.invoke_native(vise::natives::PAD::SET_CONTROL_VALUE_NEXT_FRAME, c);
}

bool ped_has_firearm(vise::NativeHandle ped) {
    vise::NativeCall cw;
    cw.push_handle(ped);
    if (g.host.invoke_native(vise::natives::WEAPON::GET_SELECTED_PED_WEAPON, cw) != VISE_OK) return false;
    uint32_t wep = cw.return_u32();
    return (wep != 0 && wep != kWeaponUnarmed);
}

float smooth_heading_toward(float cur_rad, float target_rad, float max_step_rad) {
    float diff = payne::anim::wrap_pi(target_rad - cur_rad);
    float step = std::clamp(diff, -max_step_rad, max_step_rad);
    return payne::anim::wrap_pi(cur_rad + step);
}

void set_entity_heading_rad(vise::NativeHandle ent, float rad) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_f32(rad);
    g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_HEADING, c);
}

bool get_entity_velocity(vise::NativeHandle ent, vise::Vec3& out) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_i32(-1);
    if (g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_VELOCITY, c) == VISE_OK) {
        out = c.return_vec3();
        return true;
    }
    return false;
}

void set_entity_velocity(vise::NativeHandle ent, vise::Vec3 v) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_vec3(v);
    g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_VELOCITY, c);
}

bool is_entity_dead(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_bool(false);
    return g.host.invoke_native(vise::natives::ENTITY::IS_ENTITY_DEAD, c) == VISE_OK && c.return_bool();
}

bool is_entity_in_air(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    return g.host.invoke_native(vise::natives::ENTITY::IS_ENTITY_IN_AIR, c) == VISE_OK && c.return_bool();
}

bool is_entity_in_water(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    return g.host.invoke_native(vise::natives::ENTITY::IS_ENTITY_IN_WATER, c) == VISE_OK && c.return_bool();
}

bool is_ped_in_any_vehicle(vise::NativeHandle ped) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_bool(false);
    return g.host.invoke_native(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, c) == VISE_OK && c.return_bool();
}

int32_t get_entity_health(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    return g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_HEALTH, c) == VISE_OK ? c.return_i32() : 0;
}

int32_t get_entity_max_health(vise::NativeHandle ent) {
    vise::NativeCall c;
    c.push_handle(ent);
    return g.host.invoke_native(vise::natives::ENTITY::GET_ENTITY_MAX_HEALTH, c) == VISE_OK ? c.return_i32() : 100;
}

bool set_entity_health(vise::NativeHandle ent, int32_t hp) {
    vise::NativeCall c;
    c.push_handle(ent);
    c.push_i32(hp);
    c.push_i32(0);
    return g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_HEALTH, c) == VISE_OK;
}

void set_time_scale(float scale) {
    float clamped = std::clamp(scale, 0.05f, 1.0f);
    if (std::fabs(g.current_time_scale - clamped) < 0.002f && (clamped < 0.999f) == g.slow_mo_applied) {
        return;
    }
    vise::NativeCall c;
    c.push_f32(clamped);
    if (g.host.invoke_native(vise::natives::MISC::SET_TIME_SCALE, c) == VISE_OK) {
        g.current_time_scale = clamped;
        g.slow_mo_applied = (clamped < 0.999f);
    }
}

void clear_time_scale() {
    if (g.slow_mo_applied || g.current_time_scale < 0.999f) {
        vise::NativeCall c;
        c.push_f32(1.0f);
        g.host.invoke_native(vise::natives::MISC::SET_TIME_SCALE, c);
        g.current_time_scale = 1.0f;
        g.slow_mo_applied = false;
    }
}

void set_protection(vise::NativeHandle ped, bool enable, bool /*full_invuln*/) {
    vise::game::Player plr = vise::game::Player::local(g.host);
    if (enable) {
        if (!g.protection_active) {
            int32_t hp = get_entity_health(ped);
            if (hp > 0) g.protected_hp_floor = hp;
        }
        // Full 1.0.2.1 coverage: both ENTITY::SET_ENTITY_INVINCIBLE and PLAYER::SET_PLAYER_INVINCIBLE
        // prevent all fall and high-speed collision damage during Shootdodge Dive & Ragdoll Bowling.
        plr.set_invincible(true);

        vise::NativeCall dmg;
        dmg.push_handle(ped);
        dmg.push_bool(false);
        g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_CAN_BE_DAMAGED, dmg);

        g.protection_active = true;
    } else if (g.protection_active) {
        plr.set_invincible(false);

        vise::NativeCall dmg;
        dmg.push_handle(ped);
        dmg.push_bool(true);
        g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_CAN_BE_DAMAGED, dmg);

        g.protection_active = false;
        g.protected_hp_floor = 0;
    }
}

bool get_cam_pos_and_dir(vise::Vec3& out_pos, vise::Vec3& out_dir) {
    vise::NativeCall cp;
    bool ok_p = (g.host.invoke_native(vise::natives::CAMERA::GET_FINAL_RENDERED_CAM_COORD, cp) == VISE_OK);
    if (!ok_p) {
        cp.reset();
        ok_p = (g.host.invoke_native(vise::natives::CAMERA::GET_GAMEPLAY_CAM_COORD, cp) == VISE_OK);
    }
    if (!ok_p) return false;
    out_pos = cp.return_vec3();

    vise::NativeCall cr;
    cr.push_i32(2);
    bool ok_r = (g.host.invoke_native(vise::natives::CAMERA::GET_FINAL_RENDERED_CAM_ROT, cr) == VISE_OK);
    if (!ok_r) {
        cr.reset();
        cr.push_i32(2);
        ok_r = (g.host.invoke_native(vise::natives::CAMERA::GET_GAMEPLAY_CAM_ROT, cr) == VISE_OK);
    }
    if (!ok_r) return false;
    vise::Vec3 rot = cr.return_vec3(); // GTA VI 1.0.2.1 returns RADIANS!
    float cp_f = std::cos(rot.x);
    out_dir = {
        -std::sin(rot.z) * cp_f,
         std::cos(rot.z) * cp_f,
         std::sin(rot.x),
    };
    return true;
}

bool raycast_los(vise::NativeHandle ignore_ped, vise::Vec3 a, vise::Vec3 b, int32_t flags,
                 vise::Vec3& out_pos, vise::Vec3& out_norm) {
    vise::NativeCall start;
    start.push_vec3(a);
    start.push_vec3(b);
    start.push_i32(flags);
    start.push_handle(ignore_ped);
    start.push_i32(4);
    if (g.host.invoke_native(vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE, start) != VISE_OK) {
        return false;
    }
    int32_t handle = start.return_i32();
    if (handle == 0) return false;

    alignas(16) int32_t hit = 0;
    alignas(16) float pos4[4]{};
    alignas(16) float norm4[4]{};
    alignas(16) uint64_t ent2[2]{};

    vise::NativeCall res;
    res.push_i32(handle);
    res.push_u64(reinterpret_cast<uint64_t>(&hit));
    res.push_u64(reinterpret_cast<uint64_t>(pos4));
    res.push_u64(reinterpret_cast<uint64_t>(norm4));
    res.push_u64(reinterpret_cast<uint64_t>(ent2));
    res.push_i32(0);
    if (g.host.invoke_native(vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT, res) == VISE_OK && hit != 0) {
        out_pos = {pos4[0], pos4[1], pos4[2]};
        out_norm = {norm4[0], norm4[1], norm4[2]};
        return true;
    }
    return false;
}

bool raycast_los_entity(vise::NativeHandle ignore_ped, vise::Vec3 a, vise::Vec3 b, int32_t flags,
                        vise::Vec3& out_pos, vise::Vec3& out_norm, vise::NativeHandle& out_ent) {
    vise::NativeCall start;
    start.push_vec3(a);
    start.push_vec3(b);
    start.push_i32(flags);
    start.push_handle(ignore_ped);
    start.push_i32(4);
    if (g.host.invoke_native(vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE, start) != VISE_OK) {
        return false;
    }
    int32_t handle = start.return_i32();
    if (handle == 0) return false;

    alignas(16) int32_t hit = 0;
    alignas(16) float pos4[4]{};
    alignas(16) float norm4[4]{};
    alignas(16) uint64_t ent2[2]{};

    vise::NativeCall res;
    res.push_i32(handle);
    res.push_u64(reinterpret_cast<uint64_t>(&hit));
    res.push_u64(reinterpret_cast<uint64_t>(pos4));
    res.push_u64(reinterpret_cast<uint64_t>(norm4));
    res.push_u64(reinterpret_cast<uint64_t>(ent2));
    res.push_i32(0);
    if (g.host.invoke_native(vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT, res) == VISE_OK && hit != 0) {
        out_pos = {pos4[0], pos4[1], pos4[2]};
        out_norm = {norm4[0], norm4[1], norm4[2]};
        out_ent.lo = ent2[0];
        out_ent.hi = ent2[1];
        return true;
    }
    return false;
}

bool apply_force_to_entity(vise::NativeHandle target, vise::Vec3 force, vise::Vec3 offset) {
    vise::NativeCall c;
    c.push_handle(target);
    c.push_i32(1);
    c.push_vec3(force);
    c.push_vec3(offset);
    c.push_i32(0);
    c.push_bool(false);
    c.push_bool(true);
    c.push_bool(true);
    c.push_bool(false);
    c.push_bool(true);
    return g.host.invoke_native(vise::natives::ENTITY::APPLY_FORCE_TO_ENTITY, c) == VISE_OK;
}

bool apply_force_to_entity_com(vise::NativeHandle target, vise::Vec3 force) {
    vise::NativeCall c;
    c.push_handle(target);
    c.push_i32(1);
    c.push_vec3(force);
    c.push_bool(false);
    c.push_bool(true);
    c.push_bool(true);
    c.push_bool(false);
    return g.host.invoke_native(vise::natives::ENTITY::APPLY_FORCE_TO_ENTITY_CENTER_OF_MASS, c) == VISE_OK;
}

bool set_entity_angular_velocity(vise::NativeHandle target, vise::Vec3 ang_vel) {
    vise::NativeCall c;
    c.push_handle(target);
    c.push_vec3(ang_vel);
    return g.host.invoke_native(vise::natives::ENTITY::SET_ENTITY_ANGULAR_VELOCITY, c) == VISE_OK;
}

void clear_ped_tasks(vise::NativeHandle ped) {
    vise::NativeCall c;
    c.push_handle(ped);
    g.host.invoke_native(vise::natives::TASK::CLEAR_PED_TASKS, c);
}

bool bowling_recently_hit(vise::NativeHandle h, uint64_t now_ms, uint64_t cooldown_ms) {
    for (const auto& r : g.hit_ring) {
        if (r.lo == h.lo && r.hi == h.hi && r.time_ms != 0 && (now_ms - r.time_ms) < cooldown_ms) {
            return true;
        }
    }
    return false;
}

void bowling_record_hit(vise::NativeHandle h, uint64_t now_ms) {
    g.hit_ring[g.hit_ring_next] = {h.lo, h.hi, now_ms};
    g.hit_ring_next = (g.hit_ring_next + 1) % 32;
}

bool probe_ground(vise::NativeHandle ped, vise::Vec3 pos, float& out_z, vise::Vec3& out_norm) {
    vise::game::World world(g.host);
    if (auto hit = world.get_ground_z_and_normal({pos.x, pos.y, pos.z + 0.65f})) {
        out_z = hit->z;
        out_norm = hit->normal;
        return true;
    }
    vise::Vec3 hp{}, hn{};
    if (raycast_los(ped, {pos.x, pos.y, pos.z + 0.45f}, {pos.x, pos.y, pos.z - 6.0f}, 1 | 16, hp, hn)) {
        out_z = hp.z;
        out_norm = hn;
        return true;
    }
    out_z = pos.z - 0.95f;
    out_norm = {0.0f, 0.0f, 1.0f};
    return false;
}

bool ctrl_pressed(uint32_t hash) {
    vise::NativeCall c;
    c.push_i32(0);
    c.push_u32(hash);
    return g.host.invoke_native(vise::natives::PAD::IS_CONTROL_PRESSED, c) == VISE_OK && c.return_bool();
}

float ctrl_normal(uint32_t hash) {
    vise::NativeCall c;
    c.push_i32(0);
    c.push_u32(hash);
    return g.host.invoke_native(vise::natives::PAD::GET_CONTROL_NORMAL, c) == VISE_OK ? c.return_f32() : 0.0f;
}

bool vk_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool read_aim_down() {
    return vk_down(VK_RBUTTON) || ctrl_pressed(kCtrlAim) || ctrl_pressed(kCtrlAttack2);
}

bool read_fire_down() {
    return vk_down(VK_LBUTTON) || ctrl_pressed(kCtrlAttack);
}

bool read_sprint_down() {
    return vk_down(VK_LSHIFT) || ctrl_pressed(kCtrlSprint);
}

bool read_jump_down() {
    return vk_down(VK_SPACE) || ctrl_pressed(kCtrlJump);
}

void read_move_input(float& out_right, float& out_fwd) {
    float rx = 0.0f, ry = 0.0f;
    if (vk_down('D')) rx += 1.0f;
    if (vk_down('A')) rx -= 1.0f;
    if (vk_down('W')) ry += 1.0f;
    if (vk_down('S')) ry -= 1.0f;
    float pad_x = ctrl_normal(kCtrlMoveLr);
    float pad_y = -ctrl_normal(kCtrlMoveUd);
    if (std::fabs(pad_x) > std::fabs(rx)) rx = pad_x;
    if (std::fabs(pad_y) > std::fabs(ry)) ry = pad_y;
    out_right = std::clamp(rx, -1.0f, 1.0f);
    out_fwd = std::clamp(ry, -1.0f, 1.0f);
}

// ============================================================================
// Live payne_dive.toml Hot-Reload (compatible with PayneDive_Hancock_update)
// ============================================================================
std::string trim_str(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n' || sv[a] == '"')) ++a;
    size_t b = sv.size();
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n' || sv[b - 1] == '"')) --b;
    return std::string(sv.substr(a, b - a));
}

void poll_toml(uint64_t now_ms) {
    if (now_ms - g.last_toml_poll_ms < 1500) return;
    g.last_toml_poll_ms = now_ms;

    const char* candidates[3] = {"plugins/payne_dive.toml", "payne_dive.toml", "mods/payne_dive.toml"};
    const char* found = nullptr;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    for (const char* path : candidates) {
        if (GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) {
            found = path;
            break;
        }
    }
    if (!found) return;
    if (g.has_toml_mtime &&
        fad.ftLastWriteTime.dwLowDateTime == g.last_toml_mtime.dwLowDateTime &&
        fad.ftLastWriteTime.dwHighDateTime == g.last_toml_mtime.dwHighDateTime) {
        return;
    }
    g.last_toml_mtime = fad.ftLastWriteTime;
    g.has_toml_mtime = true;

    std::ifstream f(found);
    if (!f.is_open()) return;
    std::string line;
    while (std::getline(f, line)) {
        auto hash_pos = line.find('#');
        if (hash_pos != std::string::npos) line.erase(hash_pos);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_str(std::string_view(line).substr(0, eq));
        std::string val = trim_str(std::string_view(line).substr(eq + 1));
        if (key.empty() || val.empty()) continue;

        auto parse_f = [&](float lo, float hi, float& dst) {
            char* end = nullptr;
            float v = std::strtof(val.c_str(), &end);
            if (end != val.c_str()) dst = std::clamp(v, lo, hi);
        };
        if (key == "dive_distance") parse_f(1.0f, 5.0f, g.cfg.dive_distance);
        else if (key == "slow_mo") {
            if (val == "off" || val == "OFF") g.cfg.slow_mo = 1.0f;
            else parse_f(0.05f, 1.0f, g.cfg.slow_mo);
        }
        else if (key == "max_slow_mo_ms") {
            g.cfg.max_slow_mo_ms = std::clamp<uint64_t>(std::strtoull(val.c_str(), nullptr, 10), 1000, 300000);
        }
        else if (key == "bowling_speed_mps") parse_f(5.0f, 150.0f, g.cfg.bowling_speed_mps);
        else if (key == "bowling_min_lift_z") parse_f(0.0f, 40.0f, g.cfg.bowling_min_lift_z);
        else if (key == "bowling_slow_mo") parse_f(0.05f, 1.0f, g.cfg.bowling_slow_mo);
        else if (key == "bowling_refire_ms") {
            g.cfg.bowling_refire_ms = std::clamp<uint64_t>(std::strtoull(val.c_str(), nullptr, 10), 50, 2000);
        }
        else if (key == "bowling_settle_ms") {
            g.cfg.bowling_settle_ms = std::clamp<uint64_t>(std::strtoull(val.c_str(), nullptr, 10), 200, 5000);
        }
        else if (key == "bowling_full_invuln") {
            g.cfg.bowling_full_invuln = (val == "true" || val == "1");
        }
    }
    log_fmt(VISE_LOG_INFO, "Loaded %s (dist=%.1f slowmo=%.3f bowl=%.1fm/s)",
            found, g.cfg.dive_distance, g.cfg.slow_mo, g.cfg.bowling_speed_mps);
}

// ============================================================================
// Shooting During Shootdodge / Prone (3D Crosshair Convergence)
// ============================================================================
void fire_dive_bullet(vise::NativeHandle ped, uint64_t now_ms) {
    if (!g.cfg.shoot_in_dive) return;
    if (now_ms - g.last_shot_ms < static_cast<uint64_t>(g.cfg.dive_fire_interval * 1000.0f)) return;

    vise::NativeCall cw;
    cw.push_handle(ped);
    if (g.host.invoke_native(vise::natives::WEAPON::GET_SELECTED_PED_WEAPON, cw) != VISE_OK) return;
    uint32_t wep = cw.return_u32();
    if (wep == 0 || wep == kWeaponUnarmed) return;

    vise::Vec3 ppos{}, cpos{}, cdir{};
    if (!get_entity_coords(ped, ppos) || !get_cam_pos_and_dir(cpos, cdir)) return;

    vise::Vec3 target{cpos.x + cdir.x * 160.0f, cpos.y + cdir.y * 160.0f, cpos.z + cdir.z * 160.0f};
    vise::Vec3 hit_p{}, hit_n{};
    if (raycast_los(ped, {cpos.x + cdir.x * 1.2f, cpos.y + cdir.y * 1.2f, cpos.z + cdir.z * 1.2f},
                    target, 1 | 2 | 4 | 8 | 16, hit_p, hit_n)) {
        target = hit_p;
    }

    vise::Vec3 from{ppos.x + cdir.x * 0.65f, ppos.y + cdir.y * 0.65f, ppos.z + 0.10f};
    bool fired = false;

    if (g.shoot_new_ok) {
        vise::NativeCall s;
        s.push_vec3(from);
        s.push_vec3(target);
        s.push_i32(g.cfg.dive_bullet_damage);
        s.push_bool(true);
        s.push_u32(wep);
        s.push_handle(ped);
        s.push_bool(true);
        s.push_f32(-1.0f);
        s.push_handle(ped);
        s.push_bool(false);
        s.push_i32(0);
        s.push_i32(0);
        s.push_i32(0);
        if (g.host.invoke_native(vise::natives::MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS_IGNORE_ENTITY_NEW, s) == VISE_OK) {
            fired = true;
        } else {
            g.shoot_new_ok = false;
        }
    }
    if (!fired && g.shoot_basic_ok) {
        vise::NativeCall s;
        s.push_vec3(from);
        s.push_vec3(target);
        s.push_i32(g.cfg.dive_bullet_damage);
        s.push_bool(true);
        s.push_u32(wep);
        s.push_handle(ped);
        s.push_bool(true);
        s.push_f32(-1.0f);
        s.push_bool(false);
        if (g.host.invoke_native(vise::natives::MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS, s) == VISE_OK) {
            fired = true;
        } else {
            g.shoot_basic_ok = false;
        }
    }
    if (fired) {
        g.last_shot_ms = now_ms;
        g.dive_shots++;
    }
}

// ============================================================================
// Shootdodge Dive & Combat Roll Lifecycle
// ============================================================================
void finish_dive(vise::NativeHandle ped, uint64_t now_ms, const char* reason) {
    if (g.phase == DivePhase::Idle) return;
    payne::anim::clear();
    clear_time_scale();

    vise::NativeCall cr;
    cr.push_handle(ped);
    cr.push_bool(true);
    g.host.invoke_native(vise::natives::PED::SET_PED_CAN_RAGDOLL, cr);

    g.protection_until_ms = now_ms + 1200;
    g.phase = DivePhase::Idle;
    g.dive_last_end_ms = now_ms;
    log_fmt(VISE_LOG_INFO, "Dive ended (%s, shots=%d, anim_frames=%llu)",
            reason, g.dive_shots,
            static_cast<unsigned long long>(payne::anim::state().applied_frames.load()));
}

// Analytical 3D ballistic Shootdodge velocity curves (exact port of lib.rs lines 1456-1557).
float shootdodge_travel_speed_mps(float travel_dist_m, float air_dur_ms, float elapsed_ms) {
    if (!std::isfinite(travel_dist_m) || travel_dist_m <= 0.0f || !std::isfinite(elapsed_ms)) return 0.0f;
    float dur_ms = std::max(200.0f, air_dur_ms);
    float dur_s = dur_ms * 0.001f;
    float t_ms = std::max(0.0f, elapsed_ms);
    if (t_ms <= dur_ms) {
        float u = std::clamp(t_ms / dur_ms, 0.0f, 1.0f);
        float deriv = 1.35f - 1.05f * u * u;
        return std::max(0.0f, travel_dist_m * deriv / dur_s);
    }
    float end_speed = std::max(0.0f, travel_dist_m * 0.30f / dur_s);
    float extra_s = std::clamp((t_ms - dur_ms) * 0.001f, 0.0f, 4.0f);
    return end_speed / (1.0f + 2.5f * extra_s);
}

float shootdodge_vz_mps(float peak_height_m, float air_dur_ms, float elapsed_ms) {
    if (!std::isfinite(peak_height_m) || peak_height_m <= 0.0f || !std::isfinite(elapsed_ms)) return 0.0f;
    float dur_s = std::max(200.0f, air_dur_ms) * 0.001f;
    float vz0 = 4.0f * peak_height_m / dur_s;
    float g_eff = 8.0f * peak_height_m / (dur_s * dur_s);
    float t_s = std::max(0.0f, elapsed_ms) * 0.001f;
    float vz = std::max(-12.0f, vz0 - g_eff * t_s);
    return std::isfinite(vz) ? vz : 0.0f;
}

void start_dive_or_roll(vise::NativeHandle ped, uint64_t now_ms, bool require_aim) {
    if (g.phase != DivePhase::Idle) return;
    if (now_ms - g.dive_last_end_ms < g.cfg.dive_cooldown_ms) return;
    if (is_ped_in_any_vehicle(ped) || is_entity_in_water(ped) || is_entity_in_air(ped)) return;

    vise::Vec3 ppos{}, cpos{}, cdir{};
    if (!get_entity_coords(ped, ppos) || !get_cam_pos_and_dir(cpos, cdir)) return;

    float hlen = std::sqrt(cdir.x * cdir.x + cdir.y * cdir.y);
    if (hlen < 1e-4f) return;
    float fwd_x = cdir.x / hlen;
    float fwd_y = cdir.y / hlen;
    float right_x = fwd_y;
    float right_y = -fwd_x;

    float mx = 0.0f, my = 0.0f;
    read_move_input(mx, my);
    float mlen = std::sqrt(mx * mx + my * my);
    float loc_r = 0.0f, loc_f = 1.0f;
    float dx = fwd_x, dy = fwd_y;
    if (mlen >= 0.20f) {
        loc_r = mx / mlen;
        loc_f = my / mlen;
        dx = fwd_x * loc_f + right_x * loc_r;
        dy = fwd_y * loc_f + right_y * loc_r;
        float dlen = std::sqrt(dx * dx + dy * dy);
        if (dlen > 1e-4f) { dx /= dlen; dy /= dlen; }
    }

    float gz = ppos.z - 0.96f;
    vise::Vec3 gnorm{0.0f, 0.0f, 1.0f};
    if (probe_ground(ped, ppos, gz, gnorm)) {
        g.start_clearance_m = std::clamp(ppos.z - gz, 0.75f, 1.08f);
    } else {
        g.start_clearance_m = 0.96f;
    }

    float yaw = std::atan2(-fwd_x, fwd_y);
    set_entity_heading_rad(ped, yaw);

    // Local rotation axis in ped frame (+X right, +Y forward, +Z up)
    payne::anim::Vec3 axis_local = payne::anim::local_axis_for_cardinal(loc_r, loc_f);
    payne::anim::Vec3 aim_local{0.0f, 1.0f, cdir.z};

    g.dive_start_ms = now_ms;
    g.phase_start_ms = now_ms;
    g.game_elapsed_ms = 0.0f;
    g.dir_x = dx;
    g.dir_y = dy;
    g.ground_z = gz;
    g.yaw_rad = yaw;
    g.wall_blocked = false;
    g.ceiling_hit = false;
    g.slow_mo_cancelled = false;
    g.require_aim = require_aim;
    g.dive_shots = 0;
    g.last_shot_ms = 0;
    g.crawl_dist_m = 0.0f;
    g.protection_until_ms = now_ms + g.cfg.max_slow_mo_ms + 2000;

    set_protection(ped, true, false);
    vise::NativeCall cr;
    cr.push_handle(ped);
    cr.push_bool(false);
    g.host.invoke_native(vise::natives::PED::SET_PED_CAN_RAGDOLL, cr);

    if (g.cfg.style == DiveStyle::CombatRoll) {
        g.phase = DivePhase::Roll;
        g.total_dist = 3.2f * std::sqrt(std::clamp(g.cfg.dive_distance, 1.0f, 5.0f));
        g.air_dur_s = 0.68f;
        set_entity_velocity(ped, {dx * 4.8f, dy * 4.8f, 0.0f});
        bool anim_ok = payne::anim::start_combat_roll(axis_local, 680);
        log_fmt(VISE_LOG_INFO, "Combat Roll START (anim=%s, dist=%.1fm)", anim_ok ? "ok" : "fallback", g.total_dist);
    } else {
        g.phase = DivePhase::Air;
        float dist_scale = 0.75f + (std::clamp(g.cfg.dive_distance, 1.0f, 5.0f) - 1.0f) * 0.3625f;
        float dur_mult = std::clamp(1.0f + 0.35f * (dist_scale - 1.0f), 0.80f, 2.20f);
        float peak_mult = std::clamp(1.0f + 0.18f * (dist_scale - 1.0f), 0.85f, 1.60f);
        g.total_dist = 4.30f * dist_scale;
        g.peak_height_m = 0.42f * peak_mult;
        g.air_dur_ms = 740.0f * dur_mult;

        if (g.cfg.slow_mo < 0.999f) {
            set_time_scale(g.cfg.slow_mo);
        }

        // Pure-velocity 3D ballistic launch (ZERO SET_ENTITY_COORDS teleports -> no T-pose, no floor clipping!)
        float init_h = shootdodge_travel_speed_mps(g.total_dist, g.air_dur_ms, 0.0f);
        float init_vz = shootdodge_vz_mps(g.peak_height_m, g.air_dur_ms, 0.0f);
        set_entity_velocity(ped, {dx * init_h, dy * init_h, init_vz});

        bool anim_ok = payne::anim::start_shootdodge(
            axis_local, kShootdodgeAirAngleRad, kShootdodgeAirDropZ, kShootdodgeLaunchBlendMs, aim_local);
        auto dbg = payne::anim::get_cache_debug_info();
        log_fmt(VISE_LOG_INFO,
                "Shootdodge Dive START (anim=%s cache=%s active=%u pel=%u s1=%u s3=%u s4=%u dist=%.1fm slowmo=%.3fx)",
                anim_ok ? "ok" : "fallback", dbg.cache_ok ? "ok" : "no",
                dbg.active, dbg.pel, dbg.s1, dbg.s3, dbg.s4, g.total_dist, g.cfg.slow_mo);
    }
}

void tick_dive(vise::NativeHandle ped, uint64_t now_ms, float dt_s, bool dead, bool in_veh,
               bool aim_recent, bool jump_edge) {
    if (g.phase == DivePhase::Idle) return;
    if (dead || in_veh || (now_ms - g.dive_start_ms) >= g.cfg.max_slow_mo_ms) {
        finish_dive(ped, now_ms, dead ? "dead" : (in_veh ? "vehicle" : "timeout"));
        return;
    }

    vise::Vec3 cur_pos{}, cur_vel{}, cpos{}, cdir{};
    bool has_pos = get_entity_coords(ped, cur_pos);
    get_entity_velocity(ped, cur_vel);
    bool has_cam = get_cam_pos_and_dir(cpos, cdir);

    // Belt-and-suspenders HP floor guard during active dive (zero fall damage)
    if (g.protection_active && g.protected_hp_floor > 0) {
        int32_t hp = get_entity_health(ped);
        if (hp > 0 && hp < g.protected_hp_floor) {
            set_entity_health(ped, g.protected_hp_floor);
        }
    }

    // Smoothly turn ped heading toward live camera aim during Air/Prone/Standup so GTA VI's own
    // aiming arms & torso ALWAYS track toward the crosshair (never twisting back at the player's face!).
    float ped_yaw = get_entity_heading_rad(ped);
    if (has_cam && g.phase != DivePhase::Roll) {
        float chlen = std::sqrt(cdir.x * cdir.x + cdir.y * cdir.y);
        if (chlen > 1e-4f) {
            float cam_yaw = std::atan2(-cdir.x / chlen, cdir.y / chlen);
            float next_yaw = smooth_heading_toward(ped_yaw, cam_yaw, 8.5f * std::clamp(dt_s, 0.001f, 0.10f));
            set_entity_heading_rad(ped, next_yaw);
            ped_yaw = next_yaw;
        }
    }

    // Read true live ped basis (preferring ENTITY::GET_ENTITY_FORWARD_VECTOR)
    float ped_fx = -std::sin(ped_yaw);
    float ped_fy = std::cos(ped_yaw);
    vise::Vec3 ent_fwd{};
    if (get_entity_forward_vector(ped, ent_fwd)) {
        float flen = std::sqrt(ent_fwd.x * ent_fwd.x + ent_fwd.y * ent_fwd.y);
        if (flen > 1e-4f) {
            ped_fx = ent_fwd.x / flen;
            ped_fy = ent_fwd.y / flen;
        }
    }
    float ped_rx = ped_fy;
    float ped_ry = -ped_fx;

    // Express world camera aim AND fixed world dive direction in ped's live local frame:
    // Legs/body stay anchored to the world dive line while torso, arms & weapon track crosshair 360 deg!
    payne::anim::Vec3 aim_local{0.0f, 1.0f, 0.0f};
    if (has_cam) {
        aim_local = {
            cdir.x * ped_rx + cdir.y * ped_ry,
            cdir.x * ped_fx + cdir.y * ped_fy,
            cdir.z,
        };
    }
    float d_right = g.dir_x * ped_rx + g.dir_y * ped_ry;
    float d_fwd = g.dir_x * ped_fx + g.dir_y * ped_fy;
    payne::anim::Vec3 axis_local = payne::anim::local_axis_for_cardinal(d_right, d_fwd);

    // Combat Roll tick (pure velocity, zero teleports)
    if (g.phase == DivePhase::Roll) {
        float elapsed = static_cast<float>(now_ms - g.phase_start_ms) * 0.001f;
        float u = std::clamp(elapsed / std::max(0.25f, g.air_dur_s), 0.0f, 1.0f);
        if (has_pos && !g.wall_blocked) {
            vise::Vec3 hp{}, hn{};
            if (raycast_los(ped, {cur_pos.x, cur_pos.y, cur_pos.z + 0.25f},
                            {cur_pos.x + g.dir_x * 0.85f, cur_pos.y + g.dir_y * 0.85f, cur_pos.z + 0.25f},
                            1 | 2 | 16, hp, hn)) {
                g.wall_blocked = true;
            }
        }
        float inst_spd = g.wall_blocked ? 0.0f : (g.total_dist / std::max(0.25f, g.air_dur_s)) * (1.25f - 0.55f * u);
        set_entity_velocity(ped, {g.dir_x * inst_spd, g.dir_y * inst_spd, std::min(cur_vel.z, 0.0f)});
        if (u >= 1.0f) {
            set_entity_velocity(ped, {0.0f, 0.0f, std::min(cur_vel.z, 0.0f)});
            finish_dive(ped, now_ms, "roll_done");
        }
        return;
    }

    // Jump re-press mid-dive cancels Bullet Time without aborting the dive
    if (jump_edge && g.phase == DivePhase::Air && !g.slow_mo_cancelled && g.slow_mo_applied) {
        clear_time_scale();
        g.slow_mo_cancelled = true;
    }

    if (g.phase == DivePhase::Air) {
        // Advance game-scaled flight clock (exact match to lib.rs)
        float scale = std::clamp(g.current_time_scale, 0.05f, 1.0f);
        g.game_elapsed_ms += std::clamp(dt_s, 0.001f, 0.10f) * 1000.0f * scale;

        float raw_inst_h = shootdodge_travel_speed_mps(g.total_dist, g.air_dur_ms, g.game_elapsed_ms);
        float raw_inst_vz = shootdodge_vz_mps(g.peak_height_m, g.air_dur_ms, g.game_elapsed_ms);

        bool landed_now = false;
        if (has_pos) {
            // Wall / vehicle forward guard
            if (!g.wall_blocked && raw_inst_h > 0.25f) {
                float probe_dist = std::clamp(raw_inst_h * 0.045f, 0.45f, 0.90f) + 0.55f;
                vise::Vec3 hp{}, hn{};
                if (raycast_los(ped, {cur_pos.x, cur_pos.y, cur_pos.z + 0.10f},
                                {cur_pos.x + g.dir_x * probe_dist, cur_pos.y + g.dir_y * probe_dist, cur_pos.z + 0.10f},
                                1 | 2 | 16, hp, hn)) {
                    float dwall = std::sqrt((hp.x - cur_pos.x) * (hp.x - cur_pos.x) +
                                            (hp.y - cur_pos.y) * (hp.y - cur_pos.y));
                    if (dwall <= 0.69f) g.wall_blocked = true;
                }
            }

            // Ceiling headroom guard while ascending
            if (!g.ceiling_hit && raw_inst_vz > 0.15f) {
                vise::Vec3 hp{}, hn{};
                if (raycast_los(ped, {cur_pos.x, cur_pos.y, cur_pos.z + 0.10f},
                                {cur_pos.x, cur_pos.y, cur_pos.z + 0.90f},
                                1 | 2 | 16, hp, hn)) {
                    if ((hp.z - cur_pos.z) <= 0.65f) g.ceiling_hit = true;
                }
            }

            // Ground-contact landing check
            float gz = g.ground_z;
            vise::Vec3 gn{0.0f, 0.0f, 1.0f};
            if (probe_ground(ped, cur_pos, gz, gn)) {
                g.ground_z = gz;
                float floor_z = gz + g.start_clearance_m;
                float height_above = cur_pos.z - floor_z;
                bool descending = (raw_inst_vz <= 0.15f || cur_vel.z <= 0.15f);
                if (g.game_elapsed_ms >= 120.0f && descending && height_above <= 0.08f) {
                    landed_now = true;
                }
            }
        }

        // Extended safety cap for high ledges (2000ms game-time)
        if (g.game_elapsed_ms >= 2000.0f) {
            landed_now = true;
        }

        if (ped_has_firearm(ped)) keep_aim_control_active();
        payne::anim::update_shootdodge_live(axis_local, aim_local, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        if (read_fire_down()) fire_dive_bullet(ped, now_ms);

        if (landed_now) {
            set_entity_velocity(ped, {0.0f, 0.0f, 0.0f});
            g.phase = DivePhase::Prone;
            g.phase_start_ms = now_ms;
            payne::anim::transition_shootdodge(kShootdodgeProneAngleRad, kShootdodgeProneDropZ, kShootdodgeLandBlendMs);
            log_fmt(VISE_LOG_INFO, "Shootdodge landed -> Prone Ground Shooting (air_game_ms=%.0f)", g.game_elapsed_ms);
        } else {
            float inst_h = g.wall_blocked ? 0.0f : raw_inst_h;
            float inst_vz = (g.ceiling_hit && raw_inst_vz > 0.0f) ? 0.0f : raw_inst_vz;
            set_entity_velocity(ped, {g.dir_x * inst_h, g.dir_y * inst_h, inst_vz});
        }
    } else if (g.phase == DivePhase::Prone) {
        // Pure-velocity planted Prone Ground Shooting (ZERO SET_ENTITY_COORDS teleports!)
        set_entity_velocity(ped, {0.0f, 0.0f, std::min(cur_vel.z, 0.0f)});

        float slope_pitch = 0.0f, slope_roll = 0.0f, drop_adj_z = 0.0f;
        if (has_pos) {
            float gz = g.ground_z;
            vise::Vec3 gn{0.0f, 0.0f, 1.0f};
            if (probe_ground(ped, cur_pos, gz, gn)) {
                g.ground_z = gz;
                float clearance = cur_pos.z - gz;
                // Adjust drop_z dynamically so pelvis sits flush at ~0.14m above pavement
                drop_adj_z = std::clamp((0.14f - clearance) - kShootdodgeProneDropZ, -0.55f, 0.35f);
                float ped_fx = -std::sin(ped_yaw), ped_fy = std::cos(ped_yaw);
                float ped_rx = ped_fy, ped_ry = -ped_fx;
                float n_fwd = gn.x * ped_fx + gn.y * ped_fy;
                float n_right = gn.x * ped_rx + gn.y * ped_ry;
                slope_pitch = std::atan2(n_fwd, std::max(0.25f, gn.z));
                slope_roll = std::atan2(n_right, std::max(0.25f, gn.z));
            }
        }

        if (aim_recent && ped_has_firearm(ped)) keep_aim_control_active();
        payne::anim::update_shootdodge_live(axis_local, aim_local, 1.0f, drop_adj_z, slope_pitch, slope_roll, 0.0f, 0.0f);
        if (read_fire_down()) fire_dive_bullet(ped, now_ms);

        float mx = 0.0f, my = 0.0f;
        read_move_input(mx, my);
        float mlen = std::sqrt(mx * mx + my * my);
        uint64_t prone_ms = now_ms - g.phase_start_ms;
        bool want_exit = jump_edge ||
                         (mlen >= 0.30f && prone_ms >= 320) ||
                         (!aim_recent && prone_ms >= 320) ||
                         prone_ms >= g.cfg.prone_max_ms;
        if (want_exit) {
            clear_time_scale();
            g.phase = DivePhase::Standup;
            g.phase_start_ms = now_ms;
            payne::anim::transition_shootdodge(0.0f, 0.0f, kShootdodgeStandupBlendMs);
        }
    } else if (g.phase == DivePhase::Standup) {
        set_entity_velocity(ped, {0.0f, 0.0f, std::min(cur_vel.z, 0.0f)});
        payne::anim::update_shootdodge_live(axis_local, aim_local, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        if ((now_ms - g.phase_start_ms) >= kShootdodgeStandupBlendMs) {
            finish_dive(ped, now_ms, "standup");
        }
    }
}

// ============================================================================
// Ragdoll Bowling (63 m/s + Chained Mid-Flight Launches + Wall-Safe Proofs)
// ============================================================================
void tick_bowling_ramming(vise::NativeHandle ped, uint64_t now_ms) {
    vise::Vec3 pos{}, vel{};
    if (!get_entity_coords(ped, pos) || !get_entity_velocity(ped, vel)) return;
    float speed = std::sqrt(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z);
    if (speed < 4.5f) return;

    vise::Vec3 vdir{vel.x / speed, vel.y / speed, vel.z / speed};
    float hlen = std::sqrt(vdir.x * vdir.x + vdir.y * vdir.y);
    vise::Vec3 right = (hlen > 1e-4f) ? vise::Vec3{vdir.y / hlen, -vdir.x / hlen, 0.0f} : vise::Vec3{1.0f, 0.0f, 0.0f};

    auto same_handle = [](vise::NativeHandle a, vise::NativeHandle b) {
        return a.lo == b.lo && a.hi == b.hi;
    };

    // 1. Vehicles (flags = 2): dual off-center force-couple roll torque (top +1.30m push, bottom -0.55m counter)
    //    so cars & trucks shove, tip, and flip/rotate dramatically on impact (exact match to lib.rs!).
    const float veh_z_tiers[2] = {0.25f, 0.95f};
    const float veh_offsets[3] = {0.0f, 0.60f, -0.60f};
    for (float vz : veh_z_tiers) {
        vise::Vec3 orig{pos.x, pos.y, pos.z + vz};
        for (float side : veh_offsets) {
            vise::Vec3 rraw{vdir.x + right.x * side, vdir.y + right.y * side, vdir.z};
            float rl = std::sqrt(rraw.x * rraw.x + rraw.y * rraw.y + rraw.z * rraw.z);
            if (rl < 1e-4f) continue;
            vise::Vec3 rdir{rraw.x / rl, rraw.y / rl, rraw.z / rl};
            vise::Vec3 hp{}, hn{};
            vise::NativeHandle ent{};
            if (!raycast_los_entity(ped, orig, {orig.x + rdir.x * 3.0f, orig.y + rdir.y * 3.0f, orig.z + rdir.z * 3.0f},
                                    2, hp, hn, ent)) {
                continue;
            }
            if (!ent.valid() || same_handle(ent, ped) || bowling_recently_hit(ent, now_ms, 1000)) continue;

            vise::Vec3 top_f{vdir.x * g.cfg.bowling_veh_top_force, vdir.y * g.cfg.bowling_veh_top_force, 1.4f};
            vise::Vec3 bot_f{-vdir.x * g.cfg.bowling_veh_bot_counter, -vdir.y * g.cfg.bowling_veh_bot_counter, 0.0f};
            apply_force_to_entity(ent, top_f, {0.0f, 0.0f, 1.30f});
            apply_force_to_entity(ent, bot_f, {0.0f, 0.0f, -0.55f});
            bowling_record_hit(ent, now_ms);
            g.bowling_veh_hits++;
        }
    }

    // 2. NPCs (flags = 8): kinetic knockback impulse
    const float npc_offsets[3] = {0.0f, 0.50f, -0.50f};
    vise::Vec3 npc_orig{pos.x, pos.y, pos.z + 0.35f};
    for (float side : npc_offsets) {
        vise::Vec3 rraw{vdir.x + right.x * side, vdir.y + right.y * side, vdir.z};
        float rl = std::sqrt(rraw.x * rraw.x + rraw.y * rraw.y + rraw.z * rraw.z);
        if (rl < 1e-4f) continue;
        vise::Vec3 rdir{rraw.x / rl, rraw.y / rl, rraw.z / rl};
        vise::Vec3 hp{}, hn{};
        vise::NativeHandle ent{};
        if (!raycast_los_entity(ped, npc_orig, {npc_orig.x + rdir.x * 2.5f, npc_orig.y + rdir.y * 2.5f, npc_orig.z + rdir.z * 2.5f},
                                8, hp, hn, ent)) {
            continue;
        }
        if (!ent.valid() || same_handle(ent, ped) || bowling_recently_hit(ent, now_ms, 800)) continue;

        vise::Vec3 knock{vdir.x * g.cfg.bowling_npc_force, vdir.y * g.cfg.bowling_npc_force, std::max(vdir.z * 5.0f, 2.5f)};
        apply_force_to_entity(ent, knock, {0.0f, 0.0f, 0.25f});
        bowling_record_hit(ent, now_ms);
        g.bowling_npc_hits++;
    }

    // 3. Dynamic objects (flags = 16): realistic prop scatter
    const float obj_offsets[3] = {0.0f, 0.55f, -0.55f};
    vise::Vec3 obj_orig{pos.x, pos.y, pos.z + 0.25f};
    for (float side : obj_offsets) {
        vise::Vec3 rraw{vdir.x + right.x * side, vdir.y + right.y * side, vdir.z};
        float rl = std::sqrt(rraw.x * rraw.x + rraw.y * rraw.y + rraw.z * rraw.z);
        if (rl < 1e-4f) continue;
        vise::Vec3 rdir{rraw.x / rl, rraw.y / rl, rraw.z / rl};
        vise::Vec3 hp{}, hn{};
        vise::NativeHandle ent{};
        if (!raycast_los_entity(ped, obj_orig, {obj_orig.x + rdir.x * 2.8f, obj_orig.y + rdir.y * 2.8f, obj_orig.z + rdir.z * 2.8f},
                                16, hp, hn, ent)) {
            continue;
        }
        if (!ent.valid() || same_handle(ent, ped) || bowling_recently_hit(ent, now_ms, 800)) continue;

        vise::Vec3 oforce{vdir.x * g.cfg.bowling_obj_force, vdir.y * g.cfg.bowling_obj_force, 2.0f};
        apply_force_to_entity(ent, oforce, {0.0f, 0.0f, 0.35f});
        bowling_record_hit(ent, now_ms);
        g.bowling_obj_hits++;
    }
}

void launch_bowling(vise::NativeHandle ped, uint64_t now_ms, const char* tag) {
    if (!g.cfg.bowling_enabled) return;
    if (g.bowling_active && (now_ms - g.bowling_last_shot_ms) < g.cfg.bowling_refire_ms) return;
    if (is_ped_in_any_vehicle(ped) || is_entity_in_water(ped)) return;

    if (g.phase != DivePhase::Idle) {
        finish_dive(ped, now_ms, "to_bowling");
    }

    vise::Vec3 ppos{}, cpos{}, cdir{};
    if (!get_entity_coords(ped, ppos) || !get_cam_pos_and_dir(cpos, cdir)) return;

    // 3D crosshair convergence raycast
    vise::Vec3 target{cpos.x + cdir.x * 140.0f, cpos.y + cdir.y * 140.0f, cpos.z + cdir.z * 140.0f};
    vise::Vec3 hp{}, hn{};
    float conv_dist = 140.0f;
    if (raycast_los(ped, {cpos.x + cdir.x * 1.2f, cpos.y + cdir.y * 1.2f, cpos.z + cdir.z * 1.2f},
                    target, 1 | 2 | 4 | 8 | 16, hp, hn)) {
        target = hp;
        conv_dist = std::sqrt((hp.x - ppos.x) * (hp.x - ppos.x) +
                              (hp.y - ppos.y) * (hp.y - ppos.y) +
                              (hp.z - ppos.z) * (hp.z - ppos.z));
    }

    float dx = target.x - ppos.x;
    float dy = target.y - ppos.y;
    float dz = target.z - (ppos.z + 0.35f);
    float dlen = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dlen < 1e-3f) { dx = cdir.x; dy = cdir.y; dz = cdir.z; dlen = 1.0f; }
    dx /= dlen; dy /= dlen; dz /= dlen;

    set_protection(ped, true, g.cfg.bowling_full_invuln);
    g.protection_until_ms = now_ms + 3000;

    bool already_bowling = g.bowling_active;

    // Unlock native Euphoria ragdoll cleanly (ZERO rag.request_script -> ZERO T-pose!)
    vise::NativeCall cr;
    cr.push_handle(ped);
    cr.push_bool(true);
    g.host.invoke_native(vise::natives::PED::SET_PED_CAN_RAGDOLL, cr);

    vise::NativeCall cbf;
    cbf.push_handle(ped);
    cbf.push_i32(0x7FFFFFFF);
    g.host.invoke_native(vise::natives::PED::CLEAR_RAGDOLL_BLOCKING_FLAGS, cbf);

    vise::NativeCall rpi;
    rpi.push_handle(ped);
    rpi.push_bool(true);
    g.host.invoke_native(vise::natives::PED::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT, rpi);

    bool aiming_down = (dz < -0.05f);
    if (!already_bowling) {
        // Shot #1: break aim/locomotion tasks and apply rotational force-couple (matching lib.rs)
        // so standing/aiming/sprinting peds trip cleanly into real Euphoria ragdoll.
        clear_ped_tasks(ped);
        apply_force_to_entity_com(ped, {dx * (g.cfg.bowling_top_force * 0.85f),
                                        dy * (g.cfg.bowling_top_force * 0.85f),
                                        dz * (g.cfg.bowling_top_force * 0.85f)});
        float top_z = aiming_down ? (dz * g.cfg.bowling_top_force)
                                  : std::max(5.0f, dz * g.cfg.bowling_top_force + 5.5f);
        apply_force_to_entity(ped, {dx * g.cfg.bowling_top_force, dy * g.cfg.bowling_top_force, top_z}, {0.0f, 0.0f, 0.65f});
        apply_force_to_entity(ped, {-dx * g.cfg.bowling_foot_sweep, -dy * g.cfg.bowling_foot_sweep, aiming_down ? 0.0f : 1.5f},
                              {0.0f, 0.0f, -0.65f});
    } else {
        // Chained shots (#2+): zero angular spin and apply pure COM impulse straight toward crosshair
        set_entity_angular_velocity(ped, {0.0f, 0.0f, 0.0f});
        apply_force_to_entity_com(ped, {dx * (g.cfg.bowling_top_force * 1.15f),
                                        dy * (g.cfg.bowling_top_force * 1.15f),
                                        dz * (g.cfg.bowling_top_force * 1.15f)});
    }

    float vz = dz * g.cfg.bowling_speed_mps;
    if (!aiming_down && vz < g.cfg.bowling_min_lift_z) vz = g.cfg.bowling_min_lift_z;
    vise::Vec3 launch_vel{dx * g.cfg.bowling_speed_mps, dy * g.cfg.bowling_speed_mps, vz};
    set_entity_velocity(ped, launch_vel);

    if (g.cfg.bowling_slow_mo < 0.999f) {
        set_time_scale(g.cfg.bowling_slow_mo);
    }

    if (!already_bowling) {
        g.bowling_active = true;
        g.bowling_start_ms = now_ms;
        g.bowling_shots = 0;
        g.bowling_veh_hits = 0;
        g.bowling_npc_hits = 0;
        g.bowling_obj_hits = 0;
    }
    g.bowling_last_shot_ms = now_ms;
    g.bowling_boost_until_ms = now_ms + 90;
    g.bowling_launch_vel = launch_vel;
    g.bowling_release_ms = 0;
    g.bowling_shots++;
    log_fmt(VISE_LOG_INFO, "Bowling #%d LAUNCH [%s] spd=%.1f conv=%.1fm",
            g.bowling_shots, tag, g.cfg.bowling_speed_mps, conv_dist);
}

void tick_bowling(vise::NativeHandle ped, uint64_t now_ms, bool sprint_down, bool dead, bool in_veh) {
    if (!g.bowling_active) return;
    g.protection_until_ms = now_ms + 1200;

    if (dead || in_veh) {
        clear_time_scale();
        g.bowling_active = false;
        log_fmt(VISE_LOG_INFO, "Bowling ended (%s, shots=%d, veh=%d, npc=%d, obj=%d)",
                dead ? "dead" : "vehicle", g.bowling_shots, g.bowling_veh_hits, g.bowling_npc_hits, g.bowling_obj_hits);
        return;
    }

    // Brief 90ms velocity lock so Euphoria ragdoll limbs commit to the exact crosshair vector
    if (now_ms <= g.bowling_boost_until_ms) {
        set_entity_velocity(ped, g.bowling_launch_vel);
    }

    // Active kinetic ramming sweep (shoves & flips cars, launches NPCs & props!)
    tick_bowling_ramming(ped, now_ms);

    if (!sprint_down) {
        if (g.slow_mo_applied) clear_time_scale();
        if (g.bowling_release_ms == 0) g.bowling_release_ms = now_ms;
    } else {
        g.bowling_release_ms = 0;
    }

    vise::NativeCall ir;
    ir.push_handle(ped);
    bool is_rag = (g.host.invoke_native(vise::natives::PED::IS_PED_RAGDOLL, ir) == VISE_OK && ir.return_bool());
    bool in_air = is_entity_in_air(ped);
    bool timed_out = (g.bowling_release_ms > 0 && (now_ms - g.bowling_release_ms) >= g.cfg.bowling_settle_ms && !in_air);
    if ((!is_rag && (now_ms - g.bowling_last_shot_ms) > 450) || timed_out) {
        clear_time_scale();
        g.bowling_active = false;
        log_fmt(VISE_LOG_INFO, "Bowling ended (%s, shots=%d, veh=%d, npc=%d, obj=%d)",
                timed_out ? "settled" : "stood_up", g.bowling_shots, g.bowling_veh_hits, g.bowling_npc_hits, g.bowling_obj_hits);
    }
}

// ============================================================================
// Vehicle Focus & Passive HP Regen
// ============================================================================
void tick_vehicle_focus(uint64_t now_ms, bool in_veh, bool aim_down, bool sprint_down, bool key1_edge) {
    if (!in_veh) {
        if (g.veh_focus_active) {
            g.veh_focus_active = false;
            clear_time_scale();
            log_fmt(VISE_LOG_INFO, "Vehicle Focus OFF (left vehicle)");
        }
        return;
    }
    if (key1_edge) {
        g.veh_focus_active = !g.veh_focus_active;
        if (g.veh_focus_active) {
            g.veh_focus_start_ms = now_ms;
            set_time_scale(g.cfg.slow_mo);
            log_fmt(VISE_LOG_INFO, "Vehicle Focus ON (%.1f%%)", g.cfg.slow_mo * 100.0f);
        } else {
            clear_time_scale();
            log_fmt(VISE_LOG_INFO, "Vehicle Focus OFF");
        }
        return;
    }
    if (aim_down && sprint_down) {
        if (!g.veh_focus_active) {
            g.veh_focus_active = true;
            g.veh_focus_start_ms = now_ms;
            set_time_scale(g.cfg.slow_mo);
            log_fmt(VISE_LOG_INFO, "Vehicle Focus ON (Aim+Sprint %.1f%%)", g.cfg.slow_mo * 100.0f);
        }
    } else if (g.veh_focus_active && (now_ms - g.veh_focus_start_ms) >= g.cfg.max_slow_mo_ms) {
        g.veh_focus_active = false;
        clear_time_scale();
    }
}

void tick_hp_regen(vise::NativeHandle ped, float dt_s, bool dead) {
    if (!g.cfg.hp_regen_enabled || dead) {
        g.hp_regen_accum = 0.0f;
        return;
    }
    int32_t hp = get_entity_health(ped);
    int32_t max_hp = get_entity_max_health(ped);
    if (max_hp <= 0) max_hp = 100;
    if (hp <= 0 || hp >= max_hp) {
        g.hp_regen_accum = 0.0f;
        return;
    }
    g.hp_regen_accum += g.cfg.hp_regen_rate * dt_s;
    int32_t add = static_cast<int32_t>(g.hp_regen_accum);
    if (add >= 1) {
        g.hp_regen_accum -= static_cast<float>(add);
        int32_t next_hp = std::min(max_hp, hp + add);
        if (set_entity_health(ped, next_hp) && !g.hp_regen_logged) {
            g.hp_regen_logged = true;
            log_fmt(VISE_LOG_INFO, "HP Regen verified: %d -> %d / %d", hp, next_hp, max_hp);
        }
    }
}

// ============================================================================
// Script Tick Callback
// ============================================================================
void VISE_CALL on_tick(void*, double dt_seconds) {
    if (!g.host) return;
    uint64_t now_ms = payne::anim::now_real_ms();
    float dt_s = std::clamp(static_cast<float>(dt_seconds), 0.001f, 0.1f);

    // Lazy-install the 4-site crSkeleton + SecMotion + CHairManager hooks once target image is matched
    if (!g.hooks_attempted) {
        vise_target_image_info_v1 img{};
        img.size = sizeof(img);
        if (g.host.target_image(&img) == VISE_OK && img.base_address != 0 && img.image_size != 0) {
            g.hooks_attempted = true;
            auto rep = payne::anim::install(static_cast<uintptr_t>(img.base_address),
                                            static_cast<size_t>(img.image_size));
            g.hooks_ready = (rep.skel_sites_ok > 0);
            log_fmt(VISE_LOG_INFO,
                    "1.0.2.1 hooks installed: skel=%d/4 secmo=%d hair=%d hair_bounds=%d (base=0x%llX)",
                    rep.skel_sites_ok, rep.secmo_ok ? 1 : 0, rep.hair_flags_ok ? 1 : 0,
                    rep.hair_bounds_ok ? 1 : 0, static_cast<unsigned long long>(img.base_address));
        }
    }

    poll_toml(now_ms);

    // Pause while VISE overlay menu is open
    int32_t menu_open = 0;
    if (g.host.is_menu_open(&menu_open) == VISE_OK && menu_open != 0) {
        return;
    }

    vise::NativeHandle ped = get_player_ped();
    if (!ped.valid()) return;

    bool dead = is_entity_dead(ped);
    bool in_veh = is_ped_in_any_vehicle(ped);

    // Hotkeys
    bool k1 = vk_down('1');
    bool kf6 = vk_down(VK_F6);
    bool kf7 = vk_down(VK_F7);
    bool k1_edge = k1 && !g.prev_key_1;
    bool kf6_edge = kf6 && !g.prev_key_f6;
    bool kf7_edge = kf7 && !g.prev_key_f7;
    g.prev_key_1 = k1;
    g.prev_key_f6 = kf6;
    g.prev_key_f7 = kf7;

    if (kf6_edge) {
        g.cfg.hp_regen_enabled = !g.cfg.hp_regen_enabled;
        log_fmt(VISE_LOG_INFO, "HP Regen %s", g.cfg.hp_regen_enabled ? "ON (15 HP/s)" : "OFF");
    }
    if (kf7_edge) {
        g.cfg.style = (g.cfg.style == DiveStyle::Shootdodge) ? DiveStyle::CombatRoll : DiveStyle::Shootdodge;
        log_fmt(VISE_LOG_INFO, "Dive Style -> %s",
                g.cfg.style == DiveStyle::Shootdodge ? "Shootdodge Dive" : "Combat Roll");
    }

    bool aim_down = read_aim_down();
    if (aim_down) g.last_aim_ms = now_ms;
    bool aim_recent = aim_down || (now_ms - g.last_aim_ms) < 260;

    bool sprint_down = read_sprint_down();
    bool jump_down = read_jump_down();
    bool sprint_edge = sprint_down && !g.prev_sprint;
    bool jump_edge = jump_down && !g.prev_jump;
    g.prev_sprint = sprint_down;
    g.prev_jump = jump_down;

    // 1. Vehicle Focus
    tick_vehicle_focus(now_ms, in_veh, aim_down, sprint_down, k1_edge);

    // 2. Ragdoll Bowling trigger (Sprint + Jump on foot or mid-dive/air)
    if (!in_veh && !dead && g.cfg.bowling_enabled && sprint_down && jump_edge) {
        const char* tag = (g.phase != DivePhase::Idle) ? "dive" : (g.bowling_active ? "chain" : "ground");
        launch_bowling(ped, now_ms, tag);
    }

    // 3. Shootdodge Dive / Combat Roll trigger (Aim + Sprint on foot, or hotkey '1')
    if (!in_veh && !dead && g.phase == DivePhase::Idle && !g.bowling_active) {
        if (k1_edge) {
            start_dive_or_roll(ped, now_ms, false);
        } else if (aim_recent && sprint_edge) {
            start_dive_or_roll(ped, now_ms, true);
        }
    }

    // 4. Tick active states
    tick_dive(ped, now_ms, dt_s, dead, in_veh, aim_recent, jump_edge);
    tick_bowling(ped, now_ms, sprint_down, dead, in_veh);
    tick_hp_regen(ped, dt_s, dead);

    // 5. Clear temporary fall/collision proofs after grace window
    if (g.protection_active && g.protected_hp_floor > 0 && !dead) {
        int32_t hp = get_entity_health(ped);
        if (hp > 0 && hp < g.protected_hp_floor) {
            set_entity_health(ped, g.protected_hp_floor);
        }
    }
    if (g.protection_active && g.phase == DivePhase::Idle && !g.bowling_active && now_ms >= g.protection_until_ms) {
        set_protection(ped, false, false);
    }
}

} // namespace

// ============================================================================
// VISE ABI 1.10 Plugin Entry & Shutdown
// ============================================================================
VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK) {
        return status;
    }
    if (g.host) {
        return VISE_ERR_ALREADY_REGISTERED;
    }
    if (!host->unregister_tick || !api.has_capability("script_tick")) {
        return VISE_ERR_NOT_SUPPORTED;
    }
    if (const auto status = vise::fill_info(info, kModName, kModVersion, "PayneDive");
        status != VISE_OK) {
        return status;
    }
    if (const auto status = api.register_tick(on_tick, nullptr, &g.tick_handle);
        status != VISE_OK) {
        return status;
    }

    g.host = api;
    log_fmt(VISE_LOG_INFO, "Loaded! Dive=Aim+Sprint/1 | Style(F7)=Shootdodge | Bowling=Sprint+Jump(63m/s) | HP Regen(F6)=15/s");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g.host.get() != host) return;
    if (auto ped = get_player_ped(); ped.valid()) {
        set_protection(ped, false, false);
    }
    clear_time_scale();
    payne::anim::uninstall();
    g.host.unregister_tick(g.tick_handle);
    log_fmt(VISE_LOG_INFO, "Shutdown cleanly (all 1.0.2.1 hooks restored)");
    g.host = vise::Host(nullptr);
}
