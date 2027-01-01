#pragma once

#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mm::player {

struct PlayerResult {
    bool ok = false;
    std::string message;
};

struct PlayerStatus {
    bool valid = false;
    std::string character;
    int health = 0;
    int max_health = 0;
    bool focus_enabled = false;
    float focus = 0.0f;
    float armour = 0.0f;
    float max_armour = 0.0f;
    int muscle = -1;
    int weight = -1;
    int str_level = -1;             // 0..3/4
    int crd_level = -1;             // 0..3
    int foc_level = -1;             // 0..3
    int wanted_level = 0;           // 0..6
    int saved_outfits = 0;
    bool always_max_health = false;
    bool infinite_focus_stamina = false;
    bool no_reload = false;
    bool no_ragdoll = false;
    bool no_bike_ejection = false;
    bool never_wanted = false;
    bool police_ignore = false;
    bool everyone_ignore = false;
    int run_speed_idx = 0;          // 0..5 (1.0x..5.0x)
    int super_jump_idx = 0;         // 0..5 (Off, 5m..50m)
    uint32_t current_weapon = 0;
    bool current_weapon_inf_ammo = false;
    int inf_ammo_weapon_count = 0;
    int criminal_profile = -1;      // 0..4 (Professional..Irredeemable), -1 unknown
    float criminal_score = 0.0f;
    int relationship = -1;          // 0..100, -1 unknown
    bool has_fitness_undo = false;
};

struct FitnessSpec {
    const char* label = "Peak Shredded (Max)";
    int strength_level = 3;
    int cardio_level = 3;
    int focus_level = 3;
    int weight_tier = 0;
    int muscle_rank = 100;
    int weight_rank = 40;
    int body_type = 12;
};

struct FitnessSnapshot {
    bool valid = false;
    int32_t body = 0;
    int32_t weight = 0;
    int32_t str_level = 0;
    int32_t str_points = 0;
    int32_t str_sessions = 0;
    int32_t crd_level = 0;
    int32_t crd_points = 0;
    int32_t crd_sessions = 0;
    int32_t foc_level = 0;
    int32_t foc_points = 0;
    int32_t muscle_rank = -1;
    int32_t weight_rank = -1;
    int32_t max_health_rank = -1;
    int32_t max_stamina_rank = -1;
};

constexpr int kFitnessPresetCount   = 5;
constexpr int kDefaultFitnessPreset = 3; // Peak Shredded (Max)
constexpr int kFatnessTierCount     = 4; // Lean, Average, Overweight, Max Fat
constexpr int kMaxCapPresetCount    = 6; // 100, 150, 200, 300, 500, 1000
constexpr int kRunSpeedPresetCount  = 6; // 1.0x, 1.5x, 2.0x, 3.0x, 4.0x, 5.0x
constexpr int kSuperJumpPresetCount = 6; // Off, 5m, 10m, 20m, 35m, 50m
constexpr int kCriminalProfileCount = 5; // Professional, Hardened, Violent, Psycho, Irredeemable

bool bind(uintptr_t image_base, std::string* err = nullptr);
bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report = nullptr);

// Persistent toggles + per-character Undo snapshots across restarts
void init_persistence(const std::filesystem::path& state_ini_path);
int  get_fitness_preset();
void set_fitness_preset(int preset_idx);
int  get_fatness_tier();
void set_fatness_tier(int tier_idx);

const char* fitness_preset_label(int preset_idx);
const char* fatness_tier_label(int tier_idx);
int         fatness_weight_rank(int tier_idx);
const char* max_cap_preset_label(int idx);
int         max_cap_preset_value(int idx);
const char* run_speed_preset_label(int idx);
float       run_speed_preset_value(int idx);
const char* super_jump_preset_label(int idx);
float       super_jump_preset_value(int idx);
const char* criminal_profile_label(int profile_idx);
const char* relationship_tier_label(int points);

PlayerStatus read_status();
PlayerResult refresh_health();
PlayerResult refresh_focus();
PlayerResult refill_armour();
PlayerResult fill_consumables();
PlayerResult clean_up_ped();

bool is_always_max_health();
PlayerResult set_always_max_health(bool enabled);

bool is_infinite_focus_stamina();
PlayerResult set_infinite_focus_stamina(bool enabled);

bool is_no_reload();
PlayerResult set_no_reload(bool enabled);

bool is_no_ragdoll();
PlayerResult set_no_ragdoll(bool enabled);

bool is_no_bike_ejection();
PlayerResult set_no_bike_ejection(bool enabled);

bool is_never_wanted();
PlayerResult set_never_wanted(bool enabled);
PlayerResult clear_wanted_level();
PlayerResult set_wanted_level(int stars);

bool is_police_ignore();
PlayerResult set_police_ignore(bool enabled);

bool is_everyone_ignore();
PlayerResult set_everyone_ignore(bool enabled);

int get_run_speed_idx();
PlayerResult set_run_speed_idx(int idx);

int get_super_jump_idx();
PlayerResult set_super_jump_idx(int idx);

// Per-weapon Infinite Ammo toggle for the particular weapon currently in the player's hands
PlayerResult toggle_current_weapon_infinite_ammo();
int          get_inf_ammo_weapon_count();
PlayerResult clear_all_infinite_ammo();
bool         has_any_fitness_undo();

// Fatness / Weight Tier (independent of muscle/strength)
PlayerResult apply_fatness_tier(int tier_idx);

// Individual Training Levels (skill_idx: 0 = Strength, 1 = Cardio, 2 = Focus)
PlayerResult apply_training_stat(int skill_idx, int level);

// Max Health & Max Stamina capacity tier
PlayerResult apply_max_capacity(int tier_idx);

// Criminal Profile (Professional -> Irredeemable) for the active character
PlayerResult apply_criminal_profile(int profile_idx);

// Relationship Status with Lucia (0..100, safely bypassing story bounds + updating grade)
PlayerResult apply_relationship(int points);

// Story character helpers
PlayerResult bring_other_protagonist();
PlayerResult swap_character();

// Tick coordination (called from combined script_dispatch callback)
bool needs_script_tick();
bool needs_fast_tick();
void on_script_tick();

PlayerResult apply_fitness_preset(int preset_idx);
PlayerResult undo_last_fitness();
PlayerResult wear_random_saved_outfit();
PlayerResult change_appearance();
PlayerResult open_wardrobe_anywhere();

// Pure logic helpers (unit-tested in tests/test_mod_menu.cpp)
bool is_listed_saved_outfit_slot(uint32_t slot_hash);
uint32_t pick_random_saved_slot(const std::vector<uint32_t>& populated_slots,
                                uint32_t active_slot,
                                uint32_t last_picked_slot,
                                uint64_t rng_val);
FitnessSpec fitness_spec_for_preset(int who, int preset_idx);
int relationship_grade_for_points(int points);
bool save_state_file(const std::filesystem::path& path,
                     bool always_max_hp,
                     bool inf_focus_stamina,
                     bool no_reload,
                     bool never_wanted,
                     bool no_ragdoll,
                     bool no_bike_ejection,
                     int fitness_preset,
                     int fatness_tier,
                     const FitnessSnapshot undo[2]);
bool load_state_file(const std::filesystem::path& path,
                     bool& always_max_hp,
                     bool& inf_focus_stamina,
                     bool& no_reload,
                     bool& never_wanted,
                     bool& no_ragdoll,
                     bool& no_bike_ejection,
                     int& fitness_preset,
                     int& fatness_tier,
                     FitnessSnapshot undo[2]);

} // namespace mm::player
