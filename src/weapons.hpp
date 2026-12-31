#pragma once

#include "common.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mm::weapons {

struct WeaponEntry {
    uint32_t    hash = 0;
    std::string category;
    std::string name;
    std::string cls;
    bool        is_custom = false;
    std::string search_blob;
};

struct WeaponResult {
    bool ok = false;
    std::string message;
};

constexpr int kPresetLoadoutCount = 4;

class Catalog {
public:
    void load();
    const std::vector<WeaponEntry>& all() const { return entries_; }
    const std::vector<std::string>& categories() const { return categories_; }
    std::vector<WeaponEntry> filter(int category_index, const std::string& query) const;

private:
    std::vector<WeaponEntry> entries_;
    std::vector<std::string> categories_;
};

bool bind(uintptr_t image_base, std::string* err = nullptr);
bool is_bound();
bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report = nullptr);

const char* preset_loadout_label(int idx);

// Equip any weapon directly into the player's hands with full ammo (never drops old weapons)
WeaponResult equip_weapon(uint32_t weapon_hash, const std::string& display_name);

// Store ALL valid GTA VI weapons directly into the character's Weapon Locker / Vehicle Trunk / Ammu-Nation locker
WeaponResult store_all_weapons_in_locker();

// Equip a curated 6-slot loadout (Assault, Close Quarters, Marksman, Heavy) with full ammo
WeaponResult equip_preset_loadout(int preset_idx);

// Refill ammo to max for all carried weapons and active magazine
WeaponResult refill_all_ammo();

// Live async job progress (for status banner updates)
bool        poll_job_completion(std::string& out_msg, bool& out_ok);
bool        is_job_active();

bool needs_script_tick();
bool needs_fast_tick();
void on_script_tick();

} // namespace mm::weapons
