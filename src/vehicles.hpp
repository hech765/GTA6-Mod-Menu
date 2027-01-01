#pragma once

#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mm::vehicles {

struct VehicleEntry {
    std::string category;
    std::string model;
    std::string display;
    uint64_t    key = 0;
    std::vector<uint32_t> presets;
    std::vector<uint32_t> extra_parts;
    bool        is_large = false;
    bool        is_custom = false;
    std::string search_blob;
};

struct SpawnReport {
    bool        ok = false;
    uint32_t    request_id = 0xFFFFFFFFu;
    int         status_code = -1;
    std::string message;
};

struct ModResult {
    bool        ok = false;
    std::string message;
};

struct CarModStatus {
    bool vehicle_god_mode  = false;
    bool bulletproof_tires = false;
    bool infinite_nitrous  = false;
    bool auto_repair       = false;
    bool seatbelt          = false;
    bool zero_gravity      = false;
    int  power_boost_idx   = 0; // 0..4 (1.0x, 1.5x, 2.0x, 3.0x, 5.0x)
    int  top_speed_idx     = 0; // 0..4 (Stock, +25%, +50%, +75%, +100%)
    int  dirt_level_idx    = 0; // 0..4 (Clean, Light, Dusty, Muddy, Filthy)
};

constexpr int kPowerBoostPresetCount = 5;
constexpr int kTopSpeedPresetCount   = 5;
constexpr int kDirtPresetCount       = 5;

class Catalog {
public:
    void load(const std::filesystem::path& optional_extra_txt = {});

    const std::vector<VehicleEntry>& all() const { return entries_; }
    const std::vector<std::string>& categories() const { return categories_; }

    std::vector<VehicleEntry> filter(int category_index, const std::string& query) const;

private:
    std::vector<VehicleEntry> entries_;
    std::vector<std::string>  categories_;
};

bool bind(uintptr_t image_base, std::string* out_error = nullptr);
bool is_bound();
bool mods_supported();
bool verify_pe_file(const std::filesystem::path& exe_path, std::string* out_report = nullptr);

SpawnReport spawn_in_front_of_player(const VehicleEntry& entry, const Config& cfg);

// Apply upgrades, real shop body kits, nitrous, and/or remove trackers on the vehicle
// the player is driving (or the closest vehicle within 15 m if on foot).
ModResult modify_active_vehicle(bool upgrade_engine, bool upgrade_body, bool strip_trackers, bool add_nitrous = false);

// Fully repair engine, body, deformation, tyres, and wash dirt off the current/nearest vehicle.
ModResult repair_active_vehicle();

// Reset the current/nearest vehicle back to stock factory parts, stock power/speed, and clean state.
ModResult reset_active_vehicle_to_stock();

// Vehicle stats, physics, durability, and maintenance toggles
CarModStatus get_car_mod_status();
const char*  power_boost_label(int idx);
float        power_boost_value(int idx);
const char*  top_speed_label(int idx);
float        top_speed_value(int idx);
const char*  dirt_level_label(int idx);
float        dirt_level_value(int idx);

ModResult set_vehicle_god_mode(bool enabled);
ModResult set_bulletproof_tires(bool enabled);
ModResult set_infinite_nitrous(bool enabled);
ModResult set_auto_repair(bool enabled);
ModResult set_seatbelt(bool enabled);
ModResult set_vehicle_gravity(bool zero_gravity);
ModResult apply_power_boost(int preset_idx);
ModResult apply_top_speed_boost(int preset_idx);
ModResult apply_dirt_level(int preset_idx);
ModResult flip_active_vehicle();

bool needs_script_tick();
void on_script_tick();

} // namespace mm::vehicles
