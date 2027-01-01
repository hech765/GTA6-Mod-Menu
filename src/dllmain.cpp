#include "common.hpp"
#include "input_blocker.hpp"
#include "menu_overlay.hpp"
#include "player.hpp"
#include "script_dispatch.hpp"
#include "seh_guard.hpp"
#include "vehicles.hpp"
#include "wallet.hpp"
#include "weapons.hpp"
#include "weather.hpp"

#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace {

HMODULE g_self = nullptr;
HANDLE g_mutex = nullptr;
HANDLE g_thread = nullptr;
std::atomic<bool> g_quit{false};

bool game_focused() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

struct KeyTracker {
    bool prev[256]{};
    ULONGLONG next_repeat[256]{};

    bool edge(int vk) {
        if (vk <= 0 || vk >= 256) return false;
        bool down = (mm::input::raw_async_key_state(vk) & 0x8000) != 0;
        bool fired = down && !prev[vk];
        prev[vk] = down;
        return fired;
    }

    bool repeat(int vk, ULONGLONG now_ms, ULONGLONG delay_ms = 280, ULONGLONG rate_ms = 75) {
        if (vk <= 0 || vk >= 256) return false;
        bool down = (mm::input::raw_async_key_state(vk) & 0x8000) != 0;
        if (!down) {
            prev[vk] = false;
            next_repeat[vk] = 0;
            return false;
        }
        if (!prev[vk]) {
            prev[vk] = true;
            next_repeat[vk] = now_ms + delay_ms;
            return true;
        }
        if (now_ms >= next_repeat[vk]) {
            next_repeat[vk] = now_ms + rate_ms;
            return true;
        }
        return false;
    }

    bool held(int vk) const {
        if (vk <= 0 || vk >= 256) return false;
        return (mm::input::raw_async_key_state(vk) & 0x8000) != 0;
    }

    void clear() {
        std::memset(prev, 0, sizeof(prev));
        std::memset(next_repeat, 0, sizeof(next_repeat));
    }
};

struct MoneyAction {
    enum class Kind { Add, Sub, FillWallet, SetCustom, AddCustom, Refresh };
    Kind kind;
    int64_t amount;
    std::string label;
    std::string badge;
};

std::vector<MoneyAction> build_money_actions(mm::wallet::Bucket b, const mm::Config& cfg) {
    using K = MoneyAction::Kind;
    std::vector<MoneyAction> items;
    items.push_back({K::Add, cfg.quick_add_1, "Add " + mm::format_money(cfg.quick_add_1), ""});
    items.push_back({K::Add, cfg.quick_add_2, "Add " + mm::format_money(cfg.quick_add_2), ""});
    items.push_back({K::Add, cfg.quick_add_3, "Add " + mm::format_money(cfg.quick_add_3), ""});

    if (b == mm::wallet::Bucket::Wallet) {
        int64_t cap = cfg.allow_over_wallet_cap ? mm::wallet::kBankCap : mm::wallet::kWalletCap;
        items.push_back({K::FillWallet, cap, "Fill Wallet (" + mm::format_money(cap) + ")", "Max safe"});
        items.push_back({K::Sub, 5000, "Subtract $5,000", ""});
        items.push_back({K::Sub, 1000, "Subtract $1,000", ""});
    } else {
        items.push_back({K::Add, cfg.quick_add_4, "Add " + mm::format_money(cfg.quick_add_4),
                         b == mm::wallet::Bucket::Bank ? "Deposit" : ""});
        items.push_back({K::Add, cfg.quick_add_5, "Add " + mm::format_money(cfg.quick_add_5),
                         b == mm::wallet::Bucket::Bank ? "Deposit" : ""});
        items.push_back({K::Sub, 10000, "Subtract $10,000",
                         b == mm::wallet::Bucket::Bank ? "Direct" : ""});
    }

    items.push_back({K::SetCustom, 0, "Set Exact Amount...", "Type $"});
    items.push_back({K::AddCustom, 0, "Add Custom Amount...", "Type $"});
    items.push_back({K::Refresh, 0, "Refresh Balances", "Sync"});
    return items;
}

void combined_script_tick() {
    mm::player::on_script_tick();
    mm::vehicles::on_script_tick();
    mm::weapons::on_script_tick();
}

mm::MenuRow make_row(std::string label, std::string badge) {
    mm::MenuRow r{};
    r.label = std::move(label);
    r.badge = std::move(badge);
    return r;
}

mm::MenuRow make_slider_row(std::string label, std::string badge, int steps, int val,
                            float frac = -1.0f, bool warm = false) {
    mm::MenuRow r{};
    r.label = std::move(label);
    r.badge = std::move(badge);
    r.is_slider = true;
    r.slider_steps = steps;
    r.slider_val = val;
    r.slider_frac = frac;
    r.slider_warm = warm;
    return r;
}

std::vector<mm::MenuRow> build_car_mods_rows(const mm::vehicles::CarModStatus& cs,
                                             int power_pick,
                                             int speed_pick,
                                             int dirt_pick) {
    return {
        make_row("Apply Max Engine Upgrade",            "Perf Only"),
        make_row("Cycle Real Game Body Kit",            "Shop Kit"),
        make_row("Apply Max Engine + Game Body Kit",    "MAXED"),
        make_row("Reset Vehicle to Stock",              "Stock"),
        make_row("Repair & Wash Vehicle",               "Repair"),
        make_row("Flip Vehicle Upright",                "Upright"),
        make_row("Add & Refill Nitrous",                "NOS 100%"),
        make_row("Infinite Nitrous",                    cs.infinite_nitrous ? "ON" : "OFF"),
        make_row("Vehicle God Mode",                    cs.vehicle_god_mode ? "ON" : "OFF"),
        make_row("Auto-Repair Vehicle",                 cs.auto_repair ? "ON" : "OFF"),
        make_row("Bulletproof Tires",                   cs.bulletproof_tires ? "ON" : "OFF"),
        make_row("Seatbelt (No Eject / Bike Fall)",     cs.seatbelt ? "ON" : "OFF"),
        make_slider_row("Engine Power Boost (Apply)",
                        std::string("< ") + mm::vehicles::power_boost_label(power_pick) + " >",
                        mm::vehicles::kPowerBoostPresetCount, power_pick),
        make_slider_row("Top Speed Boost (Apply)",
                        std::string("< ") + mm::vehicles::top_speed_label(speed_pick) + " >",
                        mm::vehicles::kTopSpeedPresetCount, speed_pick),
        make_slider_row("Vehicle Dirt Level (Apply)",
                        std::string("< ") + mm::vehicles::dirt_level_label(dirt_pick) + " >",
                        mm::vehicles::kDirtPresetCount, dirt_pick),
        make_row("Zero Gravity (Floaty Car)",           cs.zero_gravity ? "ON" : "OFF"),
        make_row("Remove All Trackers",                 "Clean"),
    };
}

std::vector<mm::MenuRow> build_weapon_action_rows(int preset_idx) {
    return {
        make_row("Add All Weapons to Locker / Trunk",   "Trunk/Lock"),
        make_slider_row("Equip Preset Loadout (Apply)",
                        std::string("< ") + mm::weapons::preset_loadout_label(preset_idx) + " >",
                        mm::weapons::kPresetLoadoutCount, preset_idx),
        make_row("Refill All Weapon Ammo",              "Max Ammo"),
        make_row("Open Wardrobe & Trunk Storage",       "Trunk UI"),
    };
}

struct WorldSliderState {
    int weather_pick = 0;
    int rain_pick    = 0;
    int wind_pick    = 0;
    int wet_pick     = 0;
    int snow_pick    = 0;
    int time_pick    = 1;
};

std::vector<mm::MenuRow> build_world_rows(const mm::weather::WorldStatus& ws,
                                          const WorldSliderState& sl) {
    float w_frac = static_cast<float>(sl.weather_pick) / static_cast<float>(mm::weather::kWeatherTypeCount - 1);
    return {
        make_slider_row("Weather Type (Apply)",
                        std::string("< ") + mm::weather::weather_type_label(sl.weather_pick) + " >",
                        0, 0, w_frac),
        make_row("Freeze Current Weather",              ws.weather_frozen ? "ON" : "OFF"),
        make_row("Release Weather to Game Cycle",       "Auto"),
        make_slider_row("Rain Intensity (Apply)",
                        std::string("< ") + mm::weather::rain_preset_label(sl.rain_pick) + " >",
                        mm::weather::kRainPresetCount, sl.rain_pick),
        make_slider_row("Wind Speed (Apply)",
                        std::string("< ") + mm::weather::wind_preset_label(sl.wind_pick) + " >",
                        mm::weather::kWindPresetCount, sl.wind_pick),
        make_slider_row("Ground Wetness / Puddles",
                        std::string("< ") + mm::weather::wetness_preset_label(sl.wet_pick) + " >",
                        mm::weather::kWetnessPresetCount, sl.wet_pick),
        make_slider_row("Snow / Frost Level (Apply)",
                        std::string("< ") + mm::weather::snow_preset_label(sl.snow_pick) + " >",
                        mm::weather::kSnowPresetCount, sl.snow_pick),
        make_row("Trigger Lightning Flash",             "Bolt"),
        make_slider_row("Time of Day (Apply)",
                        std::string("< ") + mm::weather::time_preset_label(sl.time_pick) + " >",
                        mm::weather::kTimePresetCount, sl.time_pick),
        make_row("Freeze Time of Day",                  ws.time_frozen ? "ON" : "OFF"),
    };
}

enum class ActiveModKind {
    DisableAll = 0,
    AlwaysMaxHealth,
    InfFocusStamina,
    InfAmmo,
    NoReload,
    NoRagdoll,
    NoBikeEjection,
    NeverWanted,
    PoliceIgnore,
    EveryoneIgnore,
    RunSpeed,
    SuperJump,
    FitnessUndo,
    InfNitrous,
    VehGodMode,
    AutoRepair,
    BulletproofTires,
    Seatbelt,
    PowerBoost,
    TopSpeedBoost,
    DirtLevel,
    ZeroGravity,
    WeatherOverride,
    RainOverride,
    WindOverride,
    WetnessOverride,
    SnowOverride,
    TimeFrozen,
};

struct ActiveModItem {
    ActiveModKind kind;
    std::string label;
    std::string category;
    std::string badge;
};

std::vector<ActiveModItem> collect_active_mods() {
    std::vector<ActiveModItem> out;
    auto push = [&](ActiveModKind k, std::string lbl, std::string cat, std::string badge = "Undo") {
        out.push_back({k, std::move(lbl), std::move(cat), std::move(badge)});
    };

    if (mm::player::is_always_max_health())      push(ActiveModKind::AlwaysMaxHealth, "Always Max Health (Invincible)", "Player");
    if (mm::player::is_infinite_focus_stamina()) push(ActiveModKind::InfFocusStamina, "Infinite Focus & Stamina", "Player");
    int inf_w = mm::player::get_inf_ammo_weapon_count();
    if (inf_w > 0)                               push(ActiveModKind::InfAmmo, "Infinite Ammo (" + std::to_string(inf_w) + (inf_w == 1 ? " Weapon)" : " Weapons)"), "Player");
    if (mm::player::is_no_reload())              push(ActiveModKind::NoReload, "No Reload (Infinite Clip)", "Player");
    if (mm::player::is_no_ragdoll())             push(ActiveModKind::NoRagdoll, "No Ragdoll", "Player");
    if (mm::player::is_no_bike_ejection())       push(ActiveModKind::NoBikeEjection, "No Bike Ejection", "Player");
    if (mm::player::is_never_wanted())           push(ActiveModKind::NeverWanted, "Never Wanted", "Player");
    if (mm::player::is_police_ignore())          push(ActiveModKind::PoliceIgnore, "Police Ignore Player", "Player");
    if (mm::player::is_everyone_ignore())        push(ActiveModKind::EveryoneIgnore, "Everyone Ignore Player", "Player");
    int rs = mm::player::get_run_speed_idx();
    if (rs > 0)                                  push(ActiveModKind::RunSpeed, std::string("Run / Sprint Speed (") + mm::player::run_speed_preset_label(rs) + ")", "Player");
    int sj = mm::player::get_super_jump_idx();
    if (sj > 0)                                  push(ActiveModKind::SuperJump, std::string("Super Jump (") + mm::player::super_jump_preset_label(sj) + ")", "Player");

    auto cs = mm::vehicles::get_car_mod_status();
    if (cs.infinite_nitrous)                     push(ActiveModKind::InfNitrous, "Infinite Nitrous", "Car Mods");
    if (cs.vehicle_god_mode)                     push(ActiveModKind::VehGodMode, "Vehicle God Mode", "Car Mods");
    if (cs.auto_repair)                          push(ActiveModKind::AutoRepair, "Auto-Repair Vehicle", "Car Mods");
    if (cs.bulletproof_tires)                    push(ActiveModKind::BulletproofTires, "Bulletproof Tires", "Car Mods");
    if (cs.seatbelt)                             push(ActiveModKind::Seatbelt, "Seatbelt (No Eject / Bike Fall)", "Car Mods");
    if (cs.power_boost_idx > 0)                  push(ActiveModKind::PowerBoost, std::string("Engine Power Boost (") + mm::vehicles::power_boost_label(cs.power_boost_idx) + ")", "Car Mods");
    if (cs.top_speed_idx > 0)                    push(ActiveModKind::TopSpeedBoost, std::string("Top Speed Boost (") + mm::vehicles::top_speed_label(cs.top_speed_idx) + ")", "Car Mods");
    if (cs.dirt_level_idx > 0)                   push(ActiveModKind::DirtLevel, std::string("Vehicle Dirt Level (") + mm::vehicles::dirt_level_label(cs.dirt_level_idx) + ")", "Car Mods");
    if (cs.zero_gravity)                         push(ActiveModKind::ZeroGravity, "Zero Gravity (Floaty Car)", "Car Mods");

    auto ws = mm::weather::get_cached_status();
    if (ws.weather_forced || ws.weather_frozen) {
        std::string wlbl = ws.weather_forced
            ? (std::string("Weather: ") + mm::weather::weather_type_label(ws.weather_idx) + (ws.weather_frozen ? " (Frozen)" : ""))
            : "Weather Frozen";
        push(ActiveModKind::WeatherOverride, wlbl, "World");
    }
    if (ws.rain_idx > 0)                         push(ActiveModKind::RainOverride, std::string("Rain Override (") + mm::weather::rain_preset_label(ws.rain_idx) + ")", "World");
    if (ws.wind_idx > 0)                         push(ActiveModKind::WindOverride, std::string("Wind Override (") + mm::weather::wind_preset_label(ws.wind_idx) + ")", "World");
    if (ws.wetness_idx > 0)                      push(ActiveModKind::WetnessOverride, std::string("Ground Wetness (") + mm::weather::wetness_preset_label(ws.wetness_idx) + ")", "World");
    if (ws.snow_idx > 0)                         push(ActiveModKind::SnowOverride, std::string("Snow / Frost (") + mm::weather::snow_preset_label(ws.snow_idx) + ")", "World");
    if (ws.time_frozen)                          push(ActiveModKind::TimeFrozen, "Freeze Time of Day", "World");

    if (mm::player::has_any_fitness_undo())      push(ActiveModKind::FitnessUndo, "Fitness / Physique Edit", "Player", "Revert");

    return out;
}

struct PlayerSliderState {
    int fitness_preset = mm::player::kDefaultFitnessPreset;
    int fatness_tier = 0;
    int str_level = 3;
    int crd_level = 3;
    int foc_level = 3;
    int max_cap_idx = 2;    // 200
    int wanted_pick = 0;    // 0..6
    int run_speed_idx = 0;  // 0..5
    int super_jump_idx = 0; // 0..5
    int criminal_pick = 0;  // 0..4
    int rel_target = 75;    // 0..100
};

std::vector<mm::MenuRow> build_player_rows(const mm::player::PlayerStatus& ps,
                                           const PlayerSliderState& sl) {
    std::string outfit_badge = ps.valid
        ? (std::to_string(ps.saved_outfits) + " Saved")
        : "Saved Only";
    std::string ammo_badge = !ps.valid ? "Hold Gun"
        : (ps.current_weapon == 0 ? "Unarmed" : (ps.current_weapon_inf_ammo ? "ON" : "OFF"));
    int max_str_steps = (ps.character == "Lucia") ? 5 : 4;
    int str_clamped = std::clamp(sl.str_level, 0, max_str_steps - 1);

    return {
        make_row("Refresh Health to Max",           "HP + Vitals"),
        make_row("Refresh Focus to Max",            "Full Focus"),
        make_row("Refill Body Armour",              "Max Armour"),
        make_row("Fill Consumables (Food & Meds)",  "Max Pack"),
        make_row("Clean Up Ped (Blood & Dirt)",     "Clean"),
        make_row("Always Max Health (Invincible)",  ps.always_max_health ? "ON" : "OFF"),
        make_row("Infinite Focus & Stamina",        ps.infinite_focus_stamina ? "ON" : "OFF"),
        make_row("Infinite Ammo (Current Weapon)",  ammo_badge),
        make_row("No Reload (Infinite Clip)",       ps.no_reload ? "ON" : "OFF"),
        make_row("No Ragdoll",                      ps.no_ragdoll ? "ON" : "OFF"),
        make_row("No Bike Ejection",                ps.no_bike_ejection ? "ON" : "OFF"),
        make_slider_row("Fitness Shape (Apply)",
                        std::string("< ") + mm::player::fitness_preset_label(sl.fitness_preset) + " >",
                        mm::player::kFitnessPresetCount, sl.fitness_preset),
        make_slider_row("Fatness / Weight Tier (Apply)",
                        std::string("< ") + mm::player::fatness_tier_label(sl.fatness_tier) + " >",
                        mm::player::kFatnessTierCount, sl.fatness_tier),
        make_slider_row("Strength Level (Apply)",
                        "< Lv " + std::to_string(str_clamped) + " / " + std::to_string(max_str_steps - 1) + " >",
                        max_str_steps, str_clamped),
        make_slider_row("Cardio Level (Apply)",
                        "< Lv " + std::to_string(sl.crd_level) + " / 3 >",
                        4, sl.crd_level),
        make_slider_row("Focus Skill Level (Apply)",
                        "< Lv " + std::to_string(sl.foc_level) + " / 3 >",
                        4, sl.foc_level),
        make_slider_row("Max Health & Stamina Cap",
                        std::string("< ") + mm::player::max_cap_preset_label(sl.max_cap_idx) + " >",
                        mm::player::kMaxCapPresetCount, sl.max_cap_idx),
        make_row("Undo Last Fitness Edit",          ps.has_fitness_undo ? "Ready" : "None"),
        make_row("Never Wanted",                    ps.never_wanted ? "ON" : "OFF"),
        make_row("Clear Wanted Level",              "Clear"),
        make_slider_row("Set Wanted Level (Apply)",
                        "< " + std::to_string(sl.wanted_pick) + (sl.wanted_pick == 1 ? " Star >" : " Stars >"),
                        7, sl.wanted_pick, -1.0f, sl.wanted_pick >= 3),
        make_row("Police Ignore Player",            ps.police_ignore ? "ON" : "OFF"),
        make_row("Everyone Ignore Player",          ps.everyone_ignore ? "ON" : "OFF"),
        make_slider_row("Run / Sprint Speed (Apply)",
                        std::string("< ") + mm::player::run_speed_preset_label(sl.run_speed_idx) + " >",
                        mm::player::kRunSpeedPresetCount, sl.run_speed_idx),
        make_slider_row("Super Jump Height (Apply)",
                        std::string("< ") + mm::player::super_jump_preset_label(sl.super_jump_idx) + " >",
                        mm::player::kSuperJumpPresetCount, sl.super_jump_idx),
        make_slider_row("Criminal Profile (Apply)",
                        std::string("< ") + mm::player::criminal_profile_label(sl.criminal_pick) + " >",
                        mm::player::kCriminalProfileCount, sl.criminal_pick, -1.0f, sl.criminal_pick >= 3),
        make_slider_row("Lucia Relationship (Apply)",
                        "< " + std::to_string(sl.rel_target) + "% " + mm::player::relationship_tier_label(sl.rel_target) + " >",
                        0, 0, static_cast<float>(sl.rel_target) / 100.0f, true),
        make_row("Change Clothes (Random Saved)",   outfit_badge),
        make_row("Change Appearance (Random Style)","Random Look"),
        make_row("Open Wardrobe & Trunk (Anywhere)","Wardrobe"),
        make_row("Bring Other Protagonist",         "Teleport"),
        make_row("Swap Character (Jason <-> Lucia)","Switch"),
    };
}

bool sleep_check(int ms) {
    for (int i = 0; i < ms; i += 50) {
        if (g_quit.load(std::memory_order_relaxed)) return false;
        Sleep(50);
    }
    return !g_quit.load(std::memory_order_relaxed);
}

DWORD WINAPI main_thread_proc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    auto dir = mm::module_dir(g_self);
    mm::Logger::init(dir / "gta6_mod_menu.log");
    mm::Logger::write("GTA VI Mod Menu v1.10.0 starting...");

    wchar_t mname[64];
    swprintf(mname, 64, L"Local\\GTA6ModMenu_%lu", GetCurrentProcessId());
    g_mutex = CreateMutexW(nullptr, FALSE, mname);
    if (!g_mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        mm::Logger::write("boot: another instance is already running; exiting");
        if (g_mutex) { CloseHandle(g_mutex); g_mutex = nullptr; }
        return 0;
    }

    mm::seh::install_handler();
    mm::input::install();
    mm::Config cfg = mm::load_or_create_config(dir / "gta6_mod_menu.ini");

    mm::vehicles::Catalog catalog;
    catalog.load(dir / "vehicles.txt");
    mm::weapons::Catalog weap_catalog;
    weap_catalog.load();
    mm::Logger::write("boot: loaded %zu vehicles & %zu weapons (toggle=%s)",
                      catalog.all().size(), weap_catalog.all().size(),
                      cfg.toggle_key_label.c_str());

    uintptr_t image = 0;
    std::string img_name;
    while (!g_quit.load(std::memory_order_relaxed)) {
        image = mm::wallet::find_game_image(&img_name);
        if (image) break;
        if (!sleep_check(1000)) return 0;
    }
    if (!image) return 0;
    mm::Logger::write("boot: found GTA VI 1.0.2.1 image '%s' at 0x%llX",
                      img_name.c_str(), static_cast<unsigned long long>(image));

    std::string err_w, err_v, err_p, err_wea, err_wpn, disp_msg;
    bool ok_w = mm::wallet::bind(image, &err_w);
    bool ok_v = mm::vehicles::bind(image, &err_v);
    bool ok_p = mm::player::bind(image, &err_p);
    bool ok_wea = mm::weather::bind(image, &err_wea);
    bool ok_wpn = mm::weapons::bind(image, &err_wpn);
    if (!ok_w && !ok_v && !ok_p && !ok_wea && !ok_wpn) {
        mm::Logger::write("boot: failed to bind all modules (%s / %s / %s / %s / %s)",
                          err_w.c_str(), err_v.c_str(), err_p.c_str(), err_wea.c_str(), err_wpn.c_str());
        return 1;
    }
    mm::dispatch::install(image, &disp_msg);
    mm::dispatch::set_tick_callback(&combined_script_tick);
    mm::player::init_persistence(dir / "gta6_mod_menu_state.ini");

    auto overlay = std::make_unique<mm::MenuOverlay>();
    overlay->start();

    PlayerSliderState psl{};
    psl.fitness_preset = mm::player::get_fitness_preset();
    psl.fatness_tier   = mm::player::get_fatness_tier();
    psl.run_speed_idx  = mm::player::get_run_speed_idx();
    psl.super_jump_idx = mm::player::get_super_jump_idx();
    bool criminal_synced = false;
    bool rel_synced = false;

    int power_pick = 0;
    int speed_pick = 0;
    int dirt_pick  = 0;
    int weap_preset_pick = 0;
    int weap_cat_idx = 0;
    std::vector<mm::weapons::WeaponEntry> filtered_weaps;
    std::vector<ActiveModItem> active_items;
    WorldSliderState wsl{};

    mm::MenuState ui{};
    ui.toggle_key = cfg.toggle_key_label;
    ui.total_vehicles = static_cast<int>(catalog.all().size());
    ui.vehicle_cursor = -2;
    ui.car_mods_rows = build_car_mods_rows(mm::vehicles::get_car_mod_status(), power_pick, speed_pick, dirt_pick);
    ui.total_weapons = static_cast<int>(weap_catalog.all().size());
    ui.weapon_cursor = -6;
    ui.weapon_action_rows = build_weapon_action_rows(weap_preset_pick);
    ui.fitness_preset = psl.fitness_preset;
    ui.criminal_pick = psl.criminal_pick;
    ui.relationship_target = psl.rel_target;
    ui.player_status.always_max_health      = mm::player::is_always_max_health();
    ui.player_status.infinite_focus_stamina = mm::player::is_infinite_focus_stamina();
    ui.player_status.no_reload              = mm::player::is_no_reload();
    ui.player_status.no_ragdoll             = mm::player::is_no_ragdoll();
    ui.player_status.no_bike_ejection       = mm::player::is_no_bike_ejection();
    ui.player_status.never_wanted           = mm::player::is_never_wanted();
    ui.player_status.police_ignore          = mm::player::is_police_ignore();
    ui.player_status.everyone_ignore        = mm::player::is_everyone_ignore();
    ui.player_rows = build_player_rows(ui.player_status, psl);
    ui.world_rows = build_world_rows(ui.world_status, wsl);
    ui.status_msg = "Ready — press / to search or Tab / Shift+Tab to switch tabs";
    ui.status_ok = true;

    int cat_idx = 0;
    std::vector<mm::vehicles::VehicleEntry> filtered;

    auto sync_vehicle_window = [&] {
        ui.category_label = (cat_idx >= 0 && cat_idx < static_cast<int>(catalog.categories().size()))
            ? catalog.categories()[cat_idx] : "All";
        ui.filtered_vehicles = static_cast<int>(filtered.size());

        if (ui.vehicle_cursor >= static_cast<int>(filtered.size())) {
            ui.vehicle_cursor = filtered.empty() ? -2 : static_cast<int>(filtered.size()) - 1;
        }
        if (ui.vehicle_cursor >= 0) {
            if (ui.vehicle_cursor < ui.vehicle_scroll) ui.vehicle_scroll = ui.vehicle_cursor;
            if (ui.vehicle_cursor >= ui.vehicle_scroll + mm::kVisibleVehRows) {
                ui.vehicle_scroll = ui.vehicle_cursor - mm::kVisibleVehRows + 1;
            }
        }
        int max_scroll = std::max(0, static_cast<int>(filtered.size()) - mm::kVisibleVehRows);
        ui.vehicle_scroll = std::clamp(ui.vehicle_scroll, 0, max_scroll);

        ui.visible_vehicles.clear();
        for (int i = 0; i < mm::kVisibleVehRows; ++i) {
            int idx = ui.vehicle_scroll + i;
            if (idx >= static_cast<int>(filtered.size())) break;
            const auto& v = filtered[idx];
            ui.visible_vehicles.push_back({v.display, v.model, v.category});
        }
    };

    auto rebuild_vehicle_filter = [&](bool reset_scroll) {
        filtered = catalog.filter(cat_idx, ui.vehicle_query);
        if (reset_scroll) {
            ui.vehicle_scroll = 0;
            if (ui.searching_vehicles) {
                ui.vehicle_cursor = filtered.empty() ? -2 : 0;
            } else if (ui.vehicle_cursor >= 0) {
                ui.vehicle_cursor = filtered.empty() ? -2 : 0;
            }
        }
        sync_vehicle_window();
    };
    rebuild_vehicle_filter(false);

    auto sync_weapon_window = [&] {
        ui.weapon_category_label = (weap_cat_idx >= 0 && weap_cat_idx < static_cast<int>(weap_catalog.categories().size()))
            ? weap_catalog.categories()[weap_cat_idx] : "All";
        ui.filtered_weapons = static_cast<int>(filtered_weaps.size());
        if (ui.weapon_cursor >= static_cast<int>(filtered_weaps.size())) {
            ui.weapon_cursor = filtered_weaps.empty() ? -2 : static_cast<int>(filtered_weaps.size()) - 1;
        }
        if (ui.weapon_cursor >= 0) {
            if (ui.weapon_cursor < ui.weapon_scroll) ui.weapon_scroll = ui.weapon_cursor;
            if (ui.weapon_cursor >= ui.weapon_scroll + mm::kVisibleWeapRows) {
                ui.weapon_scroll = ui.weapon_cursor - mm::kVisibleWeapRows + 1;
            }
        }
        int max_s = std::max(0, static_cast<int>(filtered_weaps.size()) - mm::kVisibleWeapRows);
        ui.weapon_scroll = std::clamp(ui.weapon_scroll, 0, max_s);
        ui.visible_weapons.clear();
        for (int i = 0; i < mm::kVisibleWeapRows; ++i) {
            int idx = ui.weapon_scroll + i;
            if (idx >= static_cast<int>(filtered_weaps.size())) break;
            const auto& w = filtered_weaps[idx];
            ui.visible_weapons.push_back({w.name, "", w.category});
        }
    };

    auto rebuild_weapon_filter = [&](bool reset_scroll) {
        filtered_weaps = weap_catalog.filter(weap_cat_idx, ui.weapon_query);
        if (reset_scroll) {
            ui.weapon_scroll = 0;
            if (ui.searching_weapons) {
                ui.weapon_cursor = filtered_weaps.empty() ? -2 : 0;
            } else if (ui.weapon_cursor >= 0) {
                ui.weapon_cursor = filtered_weaps.empty() ? -2 : 0;
            }
        }
        sync_weapon_window();
    };
    rebuild_weapon_filter(false);

    auto sync_world_scroll = [&] {
        int total = static_cast<int>(ui.world_rows.size());
        if (total <= 0) { ui.world_cursor = ui.world_scroll = 0; return; }
        ui.world_cursor = std::clamp(ui.world_cursor, 0, total - 1);
        if (ui.world_cursor < ui.world_scroll) ui.world_scroll = ui.world_cursor;
        if (ui.world_cursor >= ui.world_scroll + mm::kVisibleWorldRows) {
            ui.world_scroll = ui.world_cursor - mm::kVisibleWorldRows + 1;
        }
        int max_s = std::max(0, total - mm::kVisibleWorldRows);
        ui.world_scroll = std::clamp(ui.world_scroll, 0, max_s);
    };

    auto refresh_world_status = [&](bool sync_sliders = false) {
        ui.world_status = mm::weather::read_status();
        if (sync_sliders) {
            wsl.weather_pick = ui.world_status.weather_idx;
            wsl.rain_pick    = ui.world_status.rain_idx;
            wsl.wind_pick    = ui.world_status.wind_idx;
            wsl.wet_pick     = ui.world_status.wetness_idx;
            wsl.snow_pick    = ui.world_status.snow_idx;
            wsl.time_pick    = ui.world_status.time_preset_idx;
        }
        ui.world_rows = build_world_rows(ui.world_status, wsl);
        sync_world_scroll();
    };

    auto sync_active_scroll = [&] {
        int total = static_cast<int>(ui.active_rows.size());
        if (total <= 0) { ui.active_cursor = ui.active_scroll = 0; return; }
        ui.active_cursor = std::clamp(ui.active_cursor, 0, total - 1);
        if (ui.active_cursor < ui.active_scroll) ui.active_scroll = ui.active_cursor;
        if (ui.active_cursor >= ui.active_scroll + mm::kVisibleActiveRows) {
            ui.active_scroll = ui.active_cursor - mm::kVisibleActiveRows + 1;
        }
        int max_s = std::max(0, total - mm::kVisibleActiveRows);
        ui.active_scroll = std::clamp(ui.active_scroll, 0, max_s);
    };

    auto refresh_active_mods = [&] {
        auto list = collect_active_mods();
        ui.active_count = static_cast<int>(list.size());
        active_items.clear();
        ui.active_rows.clear();
        active_items.push_back({ActiveModKind::DisableAll, "Turn Off All Active Mods", "",
                                list.empty() ? "None" : "Off All"});
        ui.active_rows.push_back(make_row("Turn Off All Active Mods", list.empty() ? "None" : "Off All"));
        for (auto& it : list) {
            mm::MenuRow r{};
            r.label = it.label;
            r.sub   = it.category;
            r.badge = it.badge;
            ui.active_rows.push_back(std::move(r));
            active_items.push_back(std::move(it));
        }
        sync_active_scroll();
    };
    refresh_active_mods();

    auto sync_money_rows = [&] {
        auto acts = build_money_actions(ui.money_bucket, cfg);
        ui.money_rows.clear();
        for (const auto& a : acts) ui.money_rows.push_back({a.label, "", a.badge});
        if (ui.money_cursor >= static_cast<int>(ui.money_rows.size())) {
            ui.money_cursor = std::max(0, static_cast<int>(ui.money_rows.size()) - 1);
        }
    };
    sync_money_rows();

    auto refresh_balances = [&] {
        mm::wallet::Balances b{};
        if (mm::wallet::read_balances(b) == mm::wallet::Status::Ok) {
            ui.balances = b;
        } else {
            ui.balances.valid = false;
        }
    };

    auto sync_car_mods_scroll = [&] {
        int total = static_cast<int>(ui.car_mods_rows.size());
        if (total <= 0) { ui.car_mods_cursor = ui.car_mods_scroll = 0; return; }
        ui.car_mods_cursor = std::clamp(ui.car_mods_cursor, 0, total - 1);
        if (ui.car_mods_cursor < ui.car_mods_scroll) ui.car_mods_scroll = ui.car_mods_cursor;
        if (ui.car_mods_cursor >= ui.car_mods_scroll + mm::kVisibleCarRows) {
            ui.car_mods_scroll = ui.car_mods_cursor - mm::kVisibleCarRows + 1;
        }
        int max_s = std::max(0, total - mm::kVisibleCarRows);
        ui.car_mods_scroll = std::clamp(ui.car_mods_scroll, 0, max_s);
    };

    auto sync_player_scroll = [&] {
        int total = static_cast<int>(ui.player_rows.size());
        if (total <= 0) { ui.player_cursor = ui.player_scroll = 0; return; }
        ui.player_cursor = std::clamp(ui.player_cursor, 0, total - 1);
        if (ui.player_cursor < ui.player_scroll) ui.player_scroll = ui.player_cursor;
        if (ui.player_cursor >= ui.player_scroll + mm::kVisiblePlayerRows) {
            ui.player_scroll = ui.player_cursor - mm::kVisiblePlayerRows + 1;
        }
        int max_s = std::max(0, total - mm::kVisiblePlayerRows);
        ui.player_scroll = std::clamp(ui.player_scroll, 0, max_s);
    };

    auto refresh_car_mods_rows = [&] {
        ui.car_mods_rows = build_car_mods_rows(mm::vehicles::get_car_mod_status(), power_pick, speed_pick, dirt_pick);
        sync_car_mods_scroll();
    };

    auto refresh_player_status = [&](bool sync_sliders = false) {
        ui.player_status = mm::player::read_status();
        if ((sync_sliders || !criminal_synced) && ui.player_status.criminal_profile >= 0) {
            psl.criminal_pick = ui.player_status.criminal_profile;
            ui.criminal_pick = psl.criminal_pick;
            criminal_synced = true;
        }
        if ((sync_sliders || !rel_synced) && ui.player_status.relationship >= 0) {
            psl.rel_target = ui.player_status.relationship;
            ui.relationship_target = psl.rel_target;
            rel_synced = true;
        }
        if (sync_sliders) {
            psl.wanted_pick = std::clamp(ui.player_status.wanted_level, 0, 6);
            psl.run_speed_idx = mm::player::get_run_speed_idx();
            psl.super_jump_idx = mm::player::get_super_jump_idx();
            if (ui.player_status.str_level >= 0) psl.str_level = ui.player_status.str_level;
            if (ui.player_status.crd_level >= 0) psl.crd_level = ui.player_status.crd_level;
            if (ui.player_status.foc_level >= 0) psl.foc_level = ui.player_status.foc_level;
        }
        ui.player_rows = build_player_rows(ui.player_status, psl);
        sync_player_scroll();
    };

    auto spawn_selected = [&](const mm::vehicles::VehicleEntry& veh) {
        ui.busy = true;
        overlay->set_state(ui);
        auto rep = mm::vehicles::spawn_in_front_of_player(veh, cfg);
        ui.busy = false;
        ui.status_ok = rep.ok;
        ui.status_msg = rep.message;
        ++ui.status_seq;
    };

    auto close_menu_cleanly = [&] {
        ui.open = false;
        ui.searching_vehicles = false;
        ui.searching_weapons = false;
        ui.money_input_mode = mm::MoneyInputMode::None;
        ui.money_digits.clear();
        overlay->set_state(ui);
        // Keep game input blocked until F4/Esc is released so closing never triggers GTA's pause menu
        for (int i = 0; i < 12; ++i) {
            bool any_held = ((mm::input::raw_async_key_state(cfg.toggle_vk) & 0x8000) != 0) ||
                            ((mm::input::raw_async_key_state(VK_ESCAPE) & 0x8000) != 0);
            if (!any_held) break;
            Sleep(25);
        }
        mm::input::set_blocked(false);
    };

    KeyTracker keys{};
    bool prev_pad_toggle = false, prev_pad_lb = false, prev_pad_rb = false;
    bool prev_pad_up = false, prev_pad_down = false, prev_pad_left = false, prev_pad_right = false, prev_pad_a = false, prev_pad_b = false;
    ULONGLONG last_bal_ms = 0;
    ULONGLONG last_player_ms = 0;
    ULONGLONG last_world_ms = 0;
    ULONGLONG last_invinc_ms = 0;
    ULONGLONG last_car_mod_ms = 0;
    ULONGLONG last_player_act_ms = 0;
    ULONGLONG last_world_act_ms = 0;
    ULONGLONG last_weap_act_ms = 0;
    ULONGLONG last_active_act_ms = 0;

    mm::Logger::write("boot: ready — press %s in-game to open GTA VI Mod Menu", cfg.toggle_key_label.c_str());

    while (!g_quit.load(std::memory_order_relaxed)) {
        ULONGLONG now_ms = GetTickCount64();

        // Fallback tick ONLY if script-thread hook wasn't installed (normally runs on script thread via dispatch)
        if (!mm::dispatch::is_hooked() &&
            (mm::player::needs_script_tick() || mm::vehicles::needs_script_tick() || mm::weapons::needs_script_tick()) &&
            (now_ms - last_invinc_ms >= 200)) {
            combined_script_tick();
            last_invinc_ms = now_ms;
        }

        if (!game_focused()) {
            if (mm::input::is_blocked()) mm::input::set_blocked(false);
            keys.clear();
            prev_pad_toggle = prev_pad_lb = prev_pad_rb = false;
            prev_pad_up = prev_pad_down = prev_pad_left = prev_pad_right = prev_pad_a = prev_pad_b = false;
            Sleep(120);
            continue;
        } else if (ui.open && !mm::input::is_blocked()) {
            mm::input::set_blocked(true);
        }

        bool dirty = false;
        std::string wpn_done_msg;
        bool wpn_done_ok = true;
        if (mm::weapons::poll_job_completion(wpn_done_msg, wpn_done_ok)) {
            ui.status_ok = wpn_done_ok;
            ui.status_msg = wpn_done_msg;
            ++ui.status_seq;
            if (ui.open) dirty = true;
        }

        bool pad_toggle = false, pad_lb = false, pad_rb = false;
        bool pad_up = false, pad_down = false, pad_left = false, pad_right = false, pad_a = false, pad_b = false;
        if (cfg.gamepad_toggle) {
            WORD btn = 0;
            if (mm::input::poll_active_gamepad(now_ms, btn)) {
                bool tg = (btn & XINPUT_GAMEPAD_RIGHT_SHOULDER) && (btn & XINPUT_GAMEPAD_DPAD_UP);
                if (tg) pad_toggle = true;
                if (ui.open && !ui.searching_vehicles && !ui.searching_weapons &&
                    ui.money_input_mode == mm::MoneyInputMode::None && !tg) {
                    if (btn & XINPUT_GAMEPAD_LEFT_SHOULDER)  pad_lb = true;
                    if (btn & XINPUT_GAMEPAD_RIGHT_SHOULDER) pad_rb = true;
                    if (btn & XINPUT_GAMEPAD_DPAD_UP)        pad_up = true;
                    if (btn & XINPUT_GAMEPAD_DPAD_DOWN)      pad_down = true;
                    if (btn & XINPUT_GAMEPAD_DPAD_LEFT)      pad_left = true;
                    if (btn & XINPUT_GAMEPAD_DPAD_RIGHT)     pad_right = true;
                    if (btn & XINPUT_GAMEPAD_A)              pad_a = true;
                    if (btn & XINPUT_GAMEPAD_B)              pad_b = true;
                }
            }
        }
        auto pad_edge = [](bool now, bool& prev) { bool f = now && !prev; prev = now; return f; };

        if (keys.edge(cfg.toggle_vk) || pad_edge(pad_toggle, prev_pad_toggle)) {
            if (!ui.open) {
                mm::input::ensure_window_hooked();
                mm::input::set_blocked(true);
                ui.open = true;
                ui.searching_vehicles = false;
                ui.searching_weapons = false;
                ui.money_input_mode = mm::MoneyInputMode::None;
                ui.money_digits.clear();
                if (ui.tab == mm::MainTab::Money) {
                    refresh_balances();
                    last_bal_ms = now_ms;
                } else if (ui.tab == mm::MainTab::Player) {
                    refresh_player_status(true);
                    last_player_ms = now_ms;
                } else if (ui.tab == mm::MainTab::World) {
                    refresh_world_status(true);
                    last_world_ms = now_ms;
                } else if (ui.tab == mm::MainTab::Active) {
                    refresh_active_mods();
                }
                dirty = true;
            } else {
                close_menu_cleanly();
                keys.clear();
                continue;
            }
        }

        if (ui.open) {
            if (ui.tab == mm::MainTab::Money && (now_ms - last_bal_ms >= 1000)) {
                auto old_b = ui.balances;
                refresh_balances();
                last_bal_ms = now_ms;
                if (old_b.valid != ui.balances.valid || old_b.cash != ui.balances.cash ||
                    old_b.bank != ui.balances.bank || old_b.stash != ui.balances.stash) {
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::Player && (now_ms - last_player_ms >= 1000)) {
                auto old_p = ui.player_status;
                refresh_player_status(false);
                last_player_ms = now_ms;
                if (old_p.valid != ui.player_status.valid ||
                    old_p.health != ui.player_status.health ||
                    old_p.max_health != ui.player_status.max_health ||
                    old_p.focus_enabled != ui.player_status.focus_enabled ||
                    static_cast<int>(old_p.focus) != static_cast<int>(ui.player_status.focus) ||
                    old_p.muscle != ui.player_status.muscle ||
                    old_p.weight != ui.player_status.weight ||
                    old_p.saved_outfits != ui.player_status.saved_outfits ||
                    old_p.always_max_health != ui.player_status.always_max_health ||
                    old_p.infinite_focus_stamina != ui.player_status.infinite_focus_stamina ||
                    old_p.current_weapon != ui.player_status.current_weapon ||
                    old_p.current_weapon_inf_ammo != ui.player_status.current_weapon_inf_ammo ||
                    old_p.wanted_level != ui.player_status.wanted_level ||
                    old_p.no_reload != ui.player_status.no_reload ||
                    old_p.never_wanted != ui.player_status.never_wanted ||
                    old_p.criminal_profile != ui.player_status.criminal_profile ||
                    old_p.relationship != ui.player_status.relationship ||
                    old_p.character != ui.player_status.character) {
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::World && (now_ms - last_world_ms >= 1000)) {
                auto old_w = ui.world_status;
                refresh_world_status(false);
                last_world_ms = now_ms;
                if (old_w.valid != ui.world_status.valid || old_w.hour != ui.world_status.hour ||
                    old_w.minute != ui.world_status.minute || old_w.weather_idx != ui.world_status.weather_idx ||
                    old_w.weather_frozen != ui.world_status.weather_frozen ||
                    old_w.time_frozen != ui.world_status.time_frozen) {
                    dirty = true;
                }
            }

            bool typing_text = (ui.tab == mm::MainTab::Vehicles && ui.searching_vehicles) ||
                               (ui.tab == mm::MainTab::Weapons && ui.searching_weapons) ||
                               (ui.tab == mm::MainTab::Money && ui.money_input_mode != mm::MoneyInputMode::None);

            // Switch top tabs with Tab / Shift+Tab (or LB/RB on controller):
            // VEHICLES -> CAR MODS -> WEAPONS -> PLAYER -> WORLD -> MONEY -> ACTIVE
            bool tab_pressed = keys.edge(VK_TAB);
            bool next_tab = (tab_pressed && !keys.held(VK_SHIFT)) || (!typing_text && pad_edge(pad_rb, prev_pad_rb));
            bool prev_tab = (tab_pressed && keys.held(VK_SHIFT))  || (!typing_text && pad_edge(pad_lb, prev_pad_lb));
            if (next_tab || prev_tab) {
                ui.searching_vehicles = false;
                ui.searching_weapons = false;
                ui.money_input_mode = mm::MoneyInputMode::None;
                ui.money_digits.clear();
                int t = static_cast<int>(ui.tab);
                t = (t + (next_tab ? 1 : 6)) % 7;
                ui.tab = static_cast<mm::MainTab>(t);
                if (ui.tab == mm::MainTab::Money) {
                    refresh_balances();
                    last_bal_ms = now_ms;
                } else if (ui.tab == mm::MainTab::Player) {
                    refresh_player_status(true);
                    last_player_ms = now_ms;
                } else if (ui.tab == mm::MainTab::CarMods) {
                    refresh_car_mods_rows();
                } else if (ui.tab == mm::MainTab::World) {
                    refresh_world_status(true);
                    last_world_ms = now_ms;
                } else if (ui.tab == mm::MainTab::Active) {
                    refresh_active_mods();
                }
                dirty = true;
            } else if (ui.tab == mm::MainTab::Active) {
                // ---- ACTIVE MODS TAB (Undo any active mod or Turn Off All) ----
                bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                bool go_pgup  = keys.repeat(VK_PRIOR, now_ms);
                bool go_pgdn  = keys.repeat(VK_NEXT, now_ms);
                bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                int n = static_cast<int>(active_items.size());
                if (go_close) {
                    close_menu_cleanly();
                    keys.clear();
                    continue;
                } else if (go_up && n > 0) {
                    ui.active_cursor = (ui.active_cursor + n - 1) % n;
                    sync_active_scroll();
                    dirty = true;
                } else if (go_down && n > 0) {
                    ui.active_cursor = (ui.active_cursor + 1) % n;
                    sync_active_scroll();
                    dirty = true;
                } else if (go_pgup && n > 0) {
                    ui.active_cursor = std::max(0, ui.active_cursor - mm::kVisibleActiveRows);
                    sync_active_scroll();
                    dirty = true;
                } else if (go_pgdn && n > 0) {
                    ui.active_cursor = std::min(n - 1, ui.active_cursor + mm::kVisibleActiveRows);
                    sync_active_scroll();
                    dirty = true;
                } else if (go_exec && ui.active_cursor >= 0 && ui.active_cursor < n && (now_ms - last_active_act_ms >= 220)) {
                    last_active_act_ms = now_ms;
                    ui.busy = true;
                    overlay->set_state(ui);

                    auto undo_one = [&](ActiveModKind k, std::string& out_msg, bool& out_ok) {
                        switch (k) {
                            case ActiveModKind::AlwaysMaxHealth:  { auto r = mm::player::set_always_max_health(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::InfFocusStamina:  { auto r = mm::player::set_infinite_focus_stamina(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::InfAmmo:          { auto r = mm::player::clear_all_infinite_ammo(); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::NoReload:         { auto r = mm::player::set_no_reload(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::NoRagdoll:        { auto r = mm::player::set_no_ragdoll(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::NoBikeEjection:   { auto r = mm::player::set_no_bike_ejection(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::NeverWanted:      { auto r = mm::player::set_never_wanted(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::PoliceIgnore:     { auto r = mm::player::set_police_ignore(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::EveryoneIgnore:   { auto r = mm::player::set_everyone_ignore(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::RunSpeed:         { psl.run_speed_idx = 0; auto r = mm::player::set_run_speed_idx(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::SuperJump:        { psl.super_jump_idx = 0; auto r = mm::player::set_super_jump_idx(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::FitnessUndo:      { auto r = mm::player::undo_last_fitness(); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::InfNitrous:       { auto r = mm::vehicles::set_infinite_nitrous(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::VehGodMode:       { auto r = mm::vehicles::set_vehicle_god_mode(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::AutoRepair:       { auto r = mm::vehicles::set_auto_repair(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::BulletproofTires: { auto r = mm::vehicles::set_bulletproof_tires(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::Seatbelt:         { auto r = mm::vehicles::set_seatbelt(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::PowerBoost:       { power_pick = 0; auto r = mm::vehicles::apply_power_boost(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::TopSpeedBoost:    { speed_pick = 0; auto r = mm::vehicles::apply_top_speed_boost(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::DirtLevel:        { dirt_pick = 0; auto r = mm::vehicles::apply_dirt_level(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::ZeroGravity:      { auto r = mm::vehicles::set_vehicle_gravity(false); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::WeatherOverride:  { auto r = mm::weather::release_weather(); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::RainOverride:     { wsl.rain_pick = 0; auto r = mm::weather::apply_rain_preset(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::WindOverride:     { wsl.wind_pick = 0; auto r = mm::weather::apply_wind_preset(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::WetnessOverride:  { wsl.wet_pick = 0; auto r = mm::weather::apply_wetness_preset(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::SnowOverride:     { wsl.snow_pick = 0; auto r = mm::weather::apply_snow_preset(0); out_ok = r.ok; out_msg = r.message; break; }
                            case ActiveModKind::TimeFrozen:       { auto r = mm::weather::set_time_frozen(false); out_ok = r.ok; out_msg = r.message; break; }
                            default: out_ok = true; out_msg = "Nothing to undo"; break;
                        }
                    };

                    const ActiveModKind chosen = active_items[ui.active_cursor].kind;
                    std::string msg;
                    bool ok = true;
                    if (chosen == ActiveModKind::DisableAll) {
                        int turned_off = 0;
                        auto snap = active_items;
                        for (const auto& item : snap) {
                            if (item.kind == ActiveModKind::DisableAll || item.kind == ActiveModKind::FitnessUndo) continue;
                            std::string tmp_m;
                            bool tmp_ok = false;
                            undo_one(item.kind, tmp_m, tmp_ok);
                            ++turned_off;
                        }
                        ok = true;
                        msg = (turned_off > 0)
                            ? ("Turned off all " + std::to_string(turned_off) + " active mods")
                            : "All mods are already OFF";
                    } else {
                        undo_one(chosen, msg, ok);
                    }

                    ui.busy = false;
                    ui.status_ok = ok;
                    ui.status_msg = msg;
                    ++ui.status_seq;
                    refresh_active_mods();
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::Weapons) {
                // ---- WEAPONS TAB ----
                if (ui.searching_weapons) {
                    bool query_changed = false;
                    bool shift = keys.held(VK_SHIFT);
                    bool ctrl = keys.held(VK_CONTROL);

                    for (int vk = 'A'; vk <= 'Z'; ++vk) {
                        if (keys.edge(vk) && ui.weapon_query.size() < 32) {
                            ui.weapon_query.push_back(static_cast<char>(vk - 'A' + 'a'));
                            query_changed = true;
                        }
                    }
                    for (int d = 0; d <= 9; ++d) {
                        if ((keys.edge('0' + d) || keys.edge(VK_NUMPAD0 + d)) && ui.weapon_query.size() < 32) {
                            ui.weapon_query.push_back(static_cast<char>('0' + d));
                            query_changed = true;
                        }
                    }
                    if (keys.edge(VK_SPACE) && !ui.weapon_query.empty() && ui.weapon_query.size() < 32) {
                        ui.weapon_query.push_back(' ');
                        query_changed = true;
                    }
                    if (keys.edge(VK_OEM_MINUS) && ui.weapon_query.size() < 32) {
                        ui.weapon_query.push_back(shift ? '_' : '-');
                        query_changed = true;
                    }
                    if (keys.repeat(VK_BACK, now_ms, 260, 55)) {
                        if (ctrl) {
                            if (!ui.weapon_query.empty()) { ui.weapon_query.clear(); query_changed = true; }
                        } else if (!ui.weapon_query.empty()) {
                            ui.weapon_query.pop_back();
                            query_changed = true;
                        }
                    }
                    if (query_changed) {
                        rebuild_weapon_filter(true);
                        dirty = true;
                    }

                    if (keys.repeat(VK_UP, now_ms) && !filtered_weaps.empty()) {
                        if (ui.weapon_cursor <= 0) ui.weapon_cursor = static_cast<int>(filtered_weaps.size()) - 1;
                        else --ui.weapon_cursor;
                        sync_weapon_window();
                        dirty = true;
                    } else if (keys.repeat(VK_DOWN, now_ms) && !filtered_weaps.empty()) {
                        if (ui.weapon_cursor < 0 || ui.weapon_cursor + 1 >= static_cast<int>(filtered_weaps.size())) ui.weapon_cursor = 0;
                        else ++ui.weapon_cursor;
                        sync_weapon_window();
                        dirty = true;
                    } else if (keys.edge(VK_ESCAPE)) {
                        ui.searching_weapons = false;
                        dirty = true;
                    } else if (keys.edge(VK_RETURN)) {
                        int pick = (ui.weapon_cursor >= 0 && ui.weapon_cursor < static_cast<int>(filtered_weaps.size()))
                            ? ui.weapon_cursor : (filtered_weaps.empty() ? -1 : 0);
                        if (pick >= 0) {
                            auto rep = mm::weapons::equip_weapon(filtered_weaps[pick].hash, filtered_weaps[pick].name);
                            ui.status_ok = rep.ok;
                            ui.status_msg = rep.message;
                            ++ui.status_seq;
                            dirty = true;
                        }
                    }
                } else {
                    bool start_search = keys.edge(VK_OEM_2) || keys.edge(VK_DIVIDE) ||
                                        (keys.held(VK_CONTROL) && keys.edge('F'));
                    bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                    bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                    bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                    bool go_pgup  = keys.repeat(VK_PRIOR, now_ms);
                    bool go_pgdn  = keys.repeat(VK_NEXT, now_ms);
                    bool go_left  = keys.edge(VK_LEFT) || keys.edge(VK_NUMPAD4) || pad_edge(pad_left, prev_pad_left);
                    bool go_right = keys.edge(VK_RIGHT) || keys.edge(VK_NUMPAD6) || pad_edge(pad_right, prev_pad_right);
                    bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                    if (start_search) {
                        ui.searching_weapons = true;
                        ui.weapon_cursor = filtered_weaps.empty() ? -2 : 0;
                        sync_weapon_window();
                        dirty = true;
                    } else if (go_close) {
                        if (!ui.weapon_query.empty()) {
                            ui.weapon_query.clear();
                            rebuild_weapon_filter(true);
                            dirty = true;
                        } else {
                            close_menu_cleanly();
                            keys.clear();
                            continue;
                        }
                    } else if (go_left || go_right) {
                        int delta = go_right ? 1 : -1;
                        if (ui.weapon_cursor == -5) {
                            int c = mm::weapons::kPresetLoadoutCount;
                            weap_preset_pick = (weap_preset_pick + delta + c) % c;
                            ui.weapon_action_rows = build_weapon_action_rows(weap_preset_pick);
                            ui.status_ok = true;
                            ui.status_msg = std::string("Preset Loadout: ") + mm::weapons::preset_loadout_label(weap_preset_pick) + " (Enter to equip)";
                            dirty = true;
                        } else {
                            int ncat = static_cast<int>(weap_catalog.categories().size());
                            if (ncat > 0) {
                                weap_cat_idx = (weap_cat_idx + (go_right ? 1 : ncat - 1)) % ncat;
                                rebuild_weapon_filter(true);
                                dirty = true;
                            }
                        }
                    } else if (go_up) {
                        int max_idx = static_cast<int>(filtered_weaps.size()) - 1;
                        if (ui.weapon_cursor <= -6) ui.weapon_cursor = (max_idx >= 0) ? max_idx : -1;
                        else --ui.weapon_cursor;
                        sync_weapon_window();
                        dirty = true;
                    } else if (go_down) {
                        int max_idx = static_cast<int>(filtered_weaps.size()) - 1;
                        if (ui.weapon_cursor >= max_idx) ui.weapon_cursor = -6;
                        else ++ui.weapon_cursor;
                        sync_weapon_window();
                        dirty = true;
                    } else if (go_pgup && !filtered_weaps.empty()) {
                        ui.weapon_cursor = std::max(0, ui.weapon_cursor - mm::kVisibleWeapRows);
                        sync_weapon_window();
                        dirty = true;
                    } else if (go_pgdn && !filtered_weaps.empty()) {
                        int max_idx = static_cast<int>(filtered_weaps.size()) - 1;
                        ui.weapon_cursor = std::min(max_idx, std::max(0, ui.weapon_cursor) + mm::kVisibleWeapRows);
                        sync_weapon_window();
                        dirty = true;
                    } else if (go_exec && (now_ms - last_weap_act_ms >= 220)) {
                        last_weap_act_ms = now_ms;
                        if (ui.weapon_cursor == -6) {
                            auto rep = mm::weapons::store_all_weapons_in_locker();
                            ui.status_ok = rep.ok; ui.status_msg = rep.message; ++ui.status_seq; dirty = true;
                        } else if (ui.weapon_cursor == -5) {
                            auto rep = mm::weapons::equip_preset_loadout(weap_preset_pick);
                            ui.status_ok = rep.ok; ui.status_msg = rep.message; ++ui.status_seq; dirty = true;
                        } else if (ui.weapon_cursor == -4) {
                            auto rep = mm::weapons::refill_all_ammo();
                            ui.status_ok = rep.ok; ui.status_msg = rep.message; ++ui.status_seq; dirty = true;
                        } else if (ui.weapon_cursor == -3) {
                            auto rep = mm::player::open_wardrobe_anywhere();
                            ui.status_ok = rep.ok; ui.status_msg = rep.message; ++ui.status_seq;
                            if (rep.ok) { close_menu_cleanly(); keys.clear(); continue; }
                            dirty = true;
                        } else if (ui.weapon_cursor == -2) {
                            ui.searching_weapons = true;
                            ui.weapon_cursor = filtered_weaps.empty() ? -2 : 0;
                            sync_weapon_window();
                            dirty = true;
                        } else if (ui.weapon_cursor == -1) {
                            int ncat = static_cast<int>(weap_catalog.categories().size());
                            if (ncat > 0) {
                                weap_cat_idx = (weap_cat_idx + 1) % ncat;
                                rebuild_weapon_filter(true);
                                dirty = true;
                            }
                        } else if (ui.weapon_cursor >= 0 && ui.weapon_cursor < static_cast<int>(filtered_weaps.size())) {
                            const auto& w = filtered_weaps[ui.weapon_cursor];
                            auto rep = mm::weapons::equip_weapon(w.hash, w.name);
                            ui.status_ok = rep.ok; ui.status_msg = rep.message; ++ui.status_seq; dirty = true;
                        }
                    }
                }
            } else if (ui.tab == mm::MainTab::World) {
                // ---- WORLD TAB (WEATHER & TIME) ----
                bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                bool go_left  = keys.repeat(VK_LEFT, now_ms, 260, 75) || keys.repeat(VK_NUMPAD4, now_ms, 260, 75) || pad_edge(pad_left, prev_pad_left);
                bool go_right = keys.repeat(VK_RIGHT, now_ms, 260, 75) || keys.repeat(VK_NUMPAD6, now_ms, 260, 75) || pad_edge(pad_right, prev_pad_right);
                bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                int n = static_cast<int>(ui.world_rows.size());
                if (go_close) {
                    close_menu_cleanly();
                    keys.clear();
                    continue;
                } else if (go_up && n > 0) {
                    ui.world_cursor = (ui.world_cursor + n - 1) % n;
                    sync_world_scroll();
                    dirty = true;
                } else if (go_down && n > 0) {
                    ui.world_cursor = (ui.world_cursor + 1) % n;
                    sync_world_scroll();
                    dirty = true;
                } else if (go_left || go_right) {
                    int delta = go_right ? 1 : -1;
                    bool handled = true;
                    switch (ui.world_cursor) {
                        case 0: {
                            int c = mm::weather::kWeatherTypeCount;
                            wsl.weather_pick = (wsl.weather_pick + delta + c) % c;
                            ui.status_msg = std::string("Weather: ") + mm::weather::weather_type_label(wsl.weather_pick) + " (Enter to apply)";
                            break;
                        }
                        case 3: {
                            int c = mm::weather::kRainPresetCount;
                            wsl.rain_pick = (wsl.rain_pick + delta + c) % c;
                            ui.status_msg = std::string("Rain Intensity: ") + mm::weather::rain_preset_label(wsl.rain_pick) + " (Enter to apply)";
                            break;
                        }
                        case 4: {
                            int c = mm::weather::kWindPresetCount;
                            wsl.wind_pick = (wsl.wind_pick + delta + c) % c;
                            ui.status_msg = std::string("Wind Speed: ") + mm::weather::wind_preset_label(wsl.wind_pick) + " (Enter to apply)";
                            break;
                        }
                        case 5: {
                            int c = mm::weather::kWetnessPresetCount;
                            wsl.wet_pick = (wsl.wet_pick + delta + c) % c;
                            ui.status_msg = std::string("Ground Wetness: ") + mm::weather::wetness_preset_label(wsl.wet_pick) + " (Enter to apply)";
                            break;
                        }
                        case 6: {
                            int c = mm::weather::kSnowPresetCount;
                            wsl.snow_pick = (wsl.snow_pick + delta + c) % c;
                            ui.status_msg = std::string("Snow Level: ") + mm::weather::snow_preset_label(wsl.snow_pick) + " (Enter to apply)";
                            break;
                        }
                        case 8: {
                            int c = mm::weather::kTimePresetCount;
                            wsl.time_pick = (wsl.time_pick + delta + c) % c;
                            ui.status_msg = std::string("Time of Day: ") + mm::weather::time_preset_label(wsl.time_pick) + " (Enter to apply)";
                            break;
                        }
                        default:
                            handled = false;
                            break;
                    }
                    if (handled) {
                        ui.status_ok = true;
                        ui.world_rows = build_world_rows(ui.world_status, wsl);
                        dirty = true;
                    }
                } else if (go_exec && (now_ms - last_world_act_ms >= 220)) {
                    last_world_act_ms = now_ms;
                    mm::weather::WeatherResult rep{};
                    switch (ui.world_cursor) {
                        case 0: rep = mm::weather::apply_weather(wsl.weather_pick); break;
                        case 1: rep = mm::weather::set_weather_frozen(!ui.world_status.weather_frozen); break;
                        case 2: rep = mm::weather::release_weather(); break;
                        case 3: rep = mm::weather::apply_rain_preset(wsl.rain_pick); break;
                        case 4: rep = mm::weather::apply_wind_preset(wsl.wind_pick); break;
                        case 5: rep = mm::weather::apply_wetness_preset(wsl.wet_pick); break;
                        case 6: rep = mm::weather::apply_snow_preset(wsl.snow_pick); break;
                        case 7: rep = mm::weather::trigger_lightning(); break;
                        case 8: rep = mm::weather::apply_time_preset(wsl.time_pick); break;
                        case 9: rep = mm::weather::set_time_frozen(!ui.world_status.time_frozen); break;
                        default: break;
                    }
                    ui.status_ok = rep.ok;
                    ui.status_msg = rep.message;
                    ++ui.status_seq;
                    refresh_world_status(false);
                    last_world_ms = now_ms;
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::Player) {
                // ---- PLAYER TAB (30 scrollable rows) ----
                bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                bool go_pgup  = keys.repeat(VK_PRIOR, now_ms);
                bool go_pgdn  = keys.repeat(VK_NEXT, now_ms);
                bool go_left  = keys.edge(VK_LEFT) || keys.edge(VK_NUMPAD4) || pad_edge(pad_left, prev_pad_left);
                bool go_right = keys.edge(VK_RIGHT) || keys.edge(VK_NUMPAD6) || pad_edge(pad_right, prev_pad_right);
                bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                int n = static_cast<int>(ui.player_rows.size());
                if (go_close) {
                    close_menu_cleanly();
                    keys.clear();
                    continue;
                } else if (go_up && n > 0) {
                    ui.player_cursor = (ui.player_cursor + n - 1) % n;
                    sync_player_scroll();
                    dirty = true;
                } else if (go_down && n > 0) {
                    ui.player_cursor = (ui.player_cursor + 1) % n;
                    sync_player_scroll();
                    dirty = true;
                } else if (go_pgup && n > 0) {
                    ui.player_cursor = std::max(0, ui.player_cursor - mm::kVisiblePlayerRows);
                    sync_player_scroll();
                    dirty = true;
                } else if (go_pgdn && n > 0) {
                    ui.player_cursor = std::min(n - 1, ui.player_cursor + mm::kVisiblePlayerRows);
                    sync_player_scroll();
                    dirty = true;
                } else if (go_left || go_right) {
                    int delta = go_right ? 1 : -1;
                    bool handled = true;
                    switch (ui.player_cursor) {
                        case 11: { // Fitness Shape
                            int c = mm::player::kFitnessPresetCount;
                            psl.fitness_preset = (psl.fitness_preset + delta + c) % c;
                            mm::player::set_fitness_preset(psl.fitness_preset);
                            ui.fitness_preset = psl.fitness_preset;
                            ui.status_msg = std::string("Fitness preset: ") + mm::player::fitness_preset_label(psl.fitness_preset) + " (Enter to apply)";
                            break;
                        }
                        case 12: { // Fatness Tier
                            int c = mm::player::kFatnessTierCount;
                            psl.fatness_tier = (psl.fatness_tier + delta + c) % c;
                            mm::player::set_fatness_tier(psl.fatness_tier);
                            ui.status_msg = std::string("Fatness tier: ") + mm::player::fatness_tier_label(psl.fatness_tier) + " (Enter to apply)";
                            break;
                        }
                        case 13: { // Strength Level
                            int c = (ui.player_status.character == "Lucia") ? 5 : 4;
                            psl.str_level = (psl.str_level + delta + c) % c;
                            ui.status_msg = "Strength level: Lv " + std::to_string(psl.str_level) + " (Enter to apply)";
                            break;
                        }
                        case 14: { // Cardio Level
                            psl.crd_level = (psl.crd_level + delta + 4) % 4;
                            ui.status_msg = "Cardio level: Lv " + std::to_string(psl.crd_level) + " (Enter to apply)";
                            break;
                        }
                        case 15: { // Focus Skill Level
                            psl.foc_level = (psl.foc_level + delta + 4) % 4;
                            ui.status_msg = "Focus skill level: Lv " + std::to_string(psl.foc_level) + " (Enter to apply)";
                            break;
                        }
                        case 16: { // Max Health & Stamina Cap
                            int c = mm::player::kMaxCapPresetCount;
                            psl.max_cap_idx = (psl.max_cap_idx + delta + c) % c;
                            ui.status_msg = std::string("Max HP/Stamina Cap: ") + mm::player::max_cap_preset_label(psl.max_cap_idx) + " (Enter to apply)";
                            break;
                        }
                        case 20: { // Wanted Level
                            psl.wanted_pick = (psl.wanted_pick + delta + 7) % 7;
                            ui.status_msg = "Wanted level: " + std::to_string(psl.wanted_pick) + " stars (Enter to apply)";
                            break;
                        }
                        case 23: { // Run / Sprint Speed
                            int c = mm::player::kRunSpeedPresetCount;
                            psl.run_speed_idx = (psl.run_speed_idx + delta + c) % c;
                            ui.status_msg = std::string("Run Speed: ") + mm::player::run_speed_preset_label(psl.run_speed_idx) + " (Enter to apply)";
                            break;
                        }
                        case 24: { // Super Jump
                            int c = mm::player::kSuperJumpPresetCount;
                            psl.super_jump_idx = (psl.super_jump_idx + delta + c) % c;
                            ui.status_msg = std::string("Super Jump: ") + mm::player::super_jump_preset_label(psl.super_jump_idx) + " (Enter to apply)";
                            break;
                        }
                        case 25: { // Criminal Profile
                            int c = mm::player::kCriminalProfileCount;
                            psl.criminal_pick = (psl.criminal_pick + delta + c) % c;
                            ui.criminal_pick = psl.criminal_pick;
                            ui.status_msg = std::string("Criminal Profile: ") + mm::player::criminal_profile_label(psl.criminal_pick) + " (Enter to apply)";
                            break;
                        }
                        case 26: { // Lucia Relationship
                            psl.rel_target = std::clamp(psl.rel_target + (go_right ? 5 : -5), 0, 100);
                            ui.relationship_target = psl.rel_target;
                            ui.status_msg = "Lucia Relationship: " + std::to_string(psl.rel_target) + "% (" +
                                            mm::player::relationship_tier_label(psl.rel_target) + ") — Enter to apply";
                            break;
                        }
                        default:
                            handled = false;
                            break;
                    }
                    if (handled) {
                        ui.status_ok = true;
                        ui.player_rows = build_player_rows(ui.player_status, psl);
                        dirty = true;
                    }
                } else if (go_exec && (now_ms - last_player_act_ms >= 250)) {
                    last_player_act_ms = now_ms;
                    ui.busy = true;
                    overlay->set_state(ui);
                    mm::player::PlayerResult rep{};
                    switch (ui.player_cursor) {
                        case 0:  rep = mm::player::refresh_health(); break;
                        case 1:  rep = mm::player::refresh_focus(); break;
                        case 2:  rep = mm::player::refill_armour(); break;
                        case 3:  rep = mm::player::fill_consumables(); break;
                        case 4:  rep = mm::player::clean_up_ped(); break;
                        case 5:  rep = mm::player::set_always_max_health(!mm::player::is_always_max_health()); break;
                        case 6:  rep = mm::player::set_infinite_focus_stamina(!mm::player::is_infinite_focus_stamina()); break;
                        case 7:  rep = mm::player::toggle_current_weapon_infinite_ammo(); break;
                        case 8:  rep = mm::player::set_no_reload(!mm::player::is_no_reload()); break;
                        case 9:  rep = mm::player::set_no_ragdoll(!mm::player::is_no_ragdoll()); break;
                        case 10: rep = mm::player::set_no_bike_ejection(!mm::player::is_no_bike_ejection()); break;
                        case 11: rep = mm::player::apply_fitness_preset(psl.fitness_preset); break;
                        case 12: rep = mm::player::apply_fatness_tier(psl.fatness_tier); break;
                        case 13: rep = mm::player::apply_training_stat(0, psl.str_level); break;
                        case 14: rep = mm::player::apply_training_stat(1, psl.crd_level); break;
                        case 15: rep = mm::player::apply_training_stat(2, psl.foc_level); break;
                        case 16: rep = mm::player::apply_max_capacity(psl.max_cap_idx); break;
                        case 17: rep = mm::player::undo_last_fitness(); break;
                        case 18: rep = mm::player::set_never_wanted(!mm::player::is_never_wanted()); break;
                        case 19: rep = mm::player::clear_wanted_level(); break;
                        case 20: rep = mm::player::set_wanted_level(psl.wanted_pick); break;
                        case 21: rep = mm::player::set_police_ignore(!mm::player::is_police_ignore()); break;
                        case 22: rep = mm::player::set_everyone_ignore(!mm::player::is_everyone_ignore()); break;
                        case 23: rep = mm::player::set_run_speed_idx(psl.run_speed_idx); break;
                        case 24: rep = mm::player::set_super_jump_idx(psl.super_jump_idx); break;
                        case 25: rep = mm::player::apply_criminal_profile(psl.criminal_pick); break;
                        case 26: rep = mm::player::apply_relationship(psl.rel_target); break;
                        case 27: rep = mm::player::wear_random_saved_outfit(); break;
                        case 28: rep = mm::player::change_appearance(); break;
                        case 29: rep = mm::player::open_wardrobe_anywhere(); break;
                        case 30: rep = mm::player::bring_other_protagonist(); break;
                        case 31: rep = mm::player::swap_character(); break;
                        default: break;
                    }
                    ui.busy = false;
                    ui.status_ok = rep.ok;
                    ui.status_msg = rep.message;
                    ++ui.status_seq;
                    if (ui.player_cursor == 29 && rep.ok) {
                        close_menu_cleanly();
                        keys.clear();
                        continue;
                    }
                    refresh_player_status(false);
                    last_player_ms = now_ms;
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::CarMods) {
                // ---- CAR MODS TAB (16 scrollable rows) ----
                bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                bool go_pgup  = keys.repeat(VK_PRIOR, now_ms);
                bool go_pgdn  = keys.repeat(VK_NEXT, now_ms);
                bool go_left  = keys.edge(VK_LEFT) || keys.edge(VK_NUMPAD4) || pad_edge(pad_left, prev_pad_left);
                bool go_right = keys.edge(VK_RIGHT) || keys.edge(VK_NUMPAD6) || pad_edge(pad_right, prev_pad_right);
                bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                int n = static_cast<int>(ui.car_mods_rows.size());
                if (go_close) {
                    close_menu_cleanly();
                    keys.clear();
                    continue;
                } else if (go_up && n > 0) {
                    ui.car_mods_cursor = (ui.car_mods_cursor + n - 1) % n;
                    sync_car_mods_scroll();
                    dirty = true;
                } else if (go_down && n > 0) {
                    ui.car_mods_cursor = (ui.car_mods_cursor + 1) % n;
                    sync_car_mods_scroll();
                    dirty = true;
                } else if (go_pgup && n > 0) {
                    ui.car_mods_cursor = std::max(0, ui.car_mods_cursor - mm::kVisibleCarRows);
                    sync_car_mods_scroll();
                    dirty = true;
                } else if (go_pgdn && n > 0) {
                    ui.car_mods_cursor = std::min(n - 1, ui.car_mods_cursor + mm::kVisibleCarRows);
                    sync_car_mods_scroll();
                    dirty = true;
                } else if (go_left || go_right) {
                    int delta = go_right ? 1 : -1;
                    bool handled = true;
                    if (ui.car_mods_cursor == 12) {
                        int c = mm::vehicles::kPowerBoostPresetCount;
                        power_pick = (power_pick + delta + c) % c;
                        ui.status_msg = std::string("Engine Power Boost: ") + mm::vehicles::power_boost_label(power_pick) + " (Enter to apply)";
                    } else if (ui.car_mods_cursor == 13) {
                        int c = mm::vehicles::kTopSpeedPresetCount;
                        speed_pick = (speed_pick + delta + c) % c;
                        ui.status_msg = std::string("Top Speed Boost: ") + mm::vehicles::top_speed_label(speed_pick) + " (Enter to apply)";
                    } else if (ui.car_mods_cursor == 14) {
                        int c = mm::vehicles::kDirtPresetCount;
                        dirt_pick = (dirt_pick + delta + c) % c;
                        ui.status_msg = std::string("Dirt Level: ") + mm::vehicles::dirt_level_label(dirt_pick) + " (Enter to apply)";
                    } else {
                        handled = false;
                    }
                    if (handled) {
                        ui.status_ok = true;
                        refresh_car_mods_rows();
                        dirty = true;
                    }
                } else if (go_exec && (now_ms - last_car_mod_ms >= 350)) {
                    last_car_mod_ms = now_ms;
                    ui.busy = true;
                    overlay->set_state(ui);
                    auto cs = mm::vehicles::get_car_mod_status();
                    mm::vehicles::ModResult rep{};
                    switch (ui.car_mods_cursor) {
                        case 0:  rep = mm::vehicles::modify_active_vehicle(true, false, false, false); break;
                        case 1:  rep = mm::vehicles::modify_active_vehicle(false, true, false, false); break;
                        case 2:  rep = mm::vehicles::modify_active_vehicle(true, true, false, false); break;
                        case 3:  rep = mm::vehicles::reset_active_vehicle_to_stock(); break;
                        case 4:  rep = mm::vehicles::repair_active_vehicle(); break;
                        case 5:  rep = mm::vehicles::flip_active_vehicle(); break;
                        case 6:  rep = mm::vehicles::modify_active_vehicle(false, false, false, true); break;
                        case 7:  rep = mm::vehicles::set_infinite_nitrous(!cs.infinite_nitrous); break;
                        case 8:  rep = mm::vehicles::set_vehicle_god_mode(!cs.vehicle_god_mode); break;
                        case 9:  rep = mm::vehicles::set_auto_repair(!cs.auto_repair); break;
                        case 10: rep = mm::vehicles::set_bulletproof_tires(!cs.bulletproof_tires); break;
                        case 11: rep = mm::vehicles::set_seatbelt(!cs.seatbelt); break;
                        case 12: rep = mm::vehicles::apply_power_boost(power_pick); break;
                        case 13: rep = mm::vehicles::apply_top_speed_boost(speed_pick); break;
                        case 14: rep = mm::vehicles::apply_dirt_level(dirt_pick); break;
                        case 15: rep = mm::vehicles::set_vehicle_gravity(!cs.zero_gravity); break;
                        case 16: rep = mm::vehicles::modify_active_vehicle(false, false, true, false); break;
                        default: break;
                    }
                    ui.busy = false;
                    ui.status_ok = rep.ok;
                    ui.status_msg = rep.message;
                    ++ui.status_seq;
                    refresh_car_mods_rows();
                    dirty = true;
                }
            } else if (ui.tab == mm::MainTab::Vehicles) {
                if (ui.searching_vehicles) {
                    bool query_changed = false;
                    bool shift = keys.held(VK_SHIFT);
                    bool ctrl = keys.held(VK_CONTROL);

                    for (int vk = 'A'; vk <= 'Z'; ++vk) {
                        if (keys.edge(vk) && ui.vehicle_query.size() < 32) {
                            ui.vehicle_query.push_back(static_cast<char>(vk - 'A' + 'a'));
                            query_changed = true;
                        }
                    }
                    for (int d = 0; d <= 9; ++d) {
                        if ((keys.edge('0' + d) || keys.edge(VK_NUMPAD0 + d)) && ui.vehicle_query.size() < 32) {
                            ui.vehicle_query.push_back(static_cast<char>('0' + d));
                            query_changed = true;
                        }
                    }
                    if (keys.edge(VK_SPACE) && !ui.vehicle_query.empty() && ui.vehicle_query.size() < 32) {
                        ui.vehicle_query.push_back(' ');
                        query_changed = true;
                    }
                    if (keys.edge(VK_OEM_MINUS) && ui.vehicle_query.size() < 32) {
                        ui.vehicle_query.push_back(shift ? '_' : '-');
                        query_changed = true;
                    }
                    if (keys.repeat(VK_BACK, now_ms, 260, 55)) {
                        if (ctrl) {
                            if (!ui.vehicle_query.empty()) { ui.vehicle_query.clear(); query_changed = true; }
                        } else if (!ui.vehicle_query.empty()) {
                            ui.vehicle_query.pop_back();
                            query_changed = true;
                        }
                    }
                    if (query_changed) {
                        rebuild_vehicle_filter(true);
                        dirty = true;
                    }

                    if (keys.repeat(VK_UP, now_ms) && !filtered.empty()) {
                        if (ui.vehicle_cursor <= 0) ui.vehicle_cursor = static_cast<int>(filtered.size()) - 1;
                        else --ui.vehicle_cursor;
                        sync_vehicle_window();
                        dirty = true;
                    } else if (keys.repeat(VK_DOWN, now_ms) && !filtered.empty()) {
                        if (ui.vehicle_cursor < 0 || ui.vehicle_cursor + 1 >= static_cast<int>(filtered.size())) ui.vehicle_cursor = 0;
                        else ++ui.vehicle_cursor;
                        sync_vehicle_window();
                        dirty = true;
                    } else if (keys.edge(VK_ESCAPE)) {
                        ui.searching_vehicles = false;
                        dirty = true;
                    } else if (keys.edge(VK_RETURN)) {
                        int pick = (ui.vehicle_cursor >= 0 && ui.vehicle_cursor < static_cast<int>(filtered.size()))
                            ? ui.vehicle_cursor : (filtered.empty() ? -1 : 0);
                        if (pick >= 0) {
                            spawn_selected(filtered[pick]);
                            dirty = true;
                        }
                    }
                } else {
                    bool start_search = keys.edge(VK_OEM_2) || keys.edge(VK_DIVIDE) ||
                                        (keys.held(VK_CONTROL) && keys.edge('F'));
                    bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                    bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                    bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                    bool go_pgup  = keys.repeat(VK_PRIOR, now_ms);
                    bool go_pgdn  = keys.repeat(VK_NEXT, now_ms);
                    bool go_left  = keys.edge(VK_LEFT) || keys.edge(VK_NUMPAD4) || pad_edge(pad_left, prev_pad_left);
                    bool go_right = keys.edge(VK_RIGHT) || keys.edge(VK_NUMPAD6) || pad_edge(pad_right, prev_pad_right);
                    bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                    if (start_search) {
                        ui.searching_vehicles = true;
                        ui.vehicle_cursor = filtered.empty() ? -2 : 0;
                        sync_vehicle_window();
                        dirty = true;
                    } else if (go_close) {
                        if (!ui.vehicle_query.empty()) {
                            ui.vehicle_query.clear();
                            rebuild_vehicle_filter(true);
                            dirty = true;
                        } else {
                            close_menu_cleanly();
                            keys.clear();
                            continue;
                        }
                    } else if (go_left || go_right) {
                        int ncat = static_cast<int>(catalog.categories().size());
                        if (ncat > 0) {
                            cat_idx = (cat_idx + (go_right ? 1 : ncat - 1)) % ncat;
                            rebuild_vehicle_filter(true);
                            dirty = true;
                        }
                    } else if (go_up) {
                        int max_idx = static_cast<int>(filtered.size()) - 1;
                        if (ui.vehicle_cursor <= -2) ui.vehicle_cursor = (max_idx >= 0) ? max_idx : -1;
                        else --ui.vehicle_cursor;
                        sync_vehicle_window();
                        dirty = true;
                    } else if (go_down) {
                        int max_idx = static_cast<int>(filtered.size()) - 1;
                        if (ui.vehicle_cursor >= max_idx) ui.vehicle_cursor = -2;
                        else ++ui.vehicle_cursor;
                        sync_vehicle_window();
                        dirty = true;
                    } else if (go_pgup && !filtered.empty()) {
                        ui.vehicle_cursor = std::max(0, ui.vehicle_cursor - mm::kVisibleVehRows);
                        sync_vehicle_window();
                        dirty = true;
                    } else if (go_pgdn && !filtered.empty()) {
                        int max_idx = static_cast<int>(filtered.size()) - 1;
                        ui.vehicle_cursor = std::min(max_idx, std::max(0, ui.vehicle_cursor) + mm::kVisibleVehRows);
                        sync_vehicle_window();
                        dirty = true;
                    } else if (go_exec) {
                        if (ui.vehicle_cursor == -2) {
                            ui.searching_vehicles = true;
                            ui.vehicle_cursor = filtered.empty() ? -2 : 0;
                            sync_vehicle_window();
                            dirty = true;
                        } else if (ui.vehicle_cursor == -1) {
                            int ncat = static_cast<int>(catalog.categories().size());
                            if (ncat > 0) {
                                cat_idx = (cat_idx + 1) % ncat;
                                rebuild_vehicle_filter(true);
                                dirty = true;
                            }
                        } else if (ui.vehicle_cursor >= 0 && ui.vehicle_cursor < static_cast<int>(filtered.size())) {
                            spawn_selected(filtered[ui.vehicle_cursor]);
                            dirty = true;
                        }
                    }
                }
            } else {
                // ---- MONEY TAB ----
                if (ui.money_input_mode != mm::MoneyInputMode::None) {
                    for (int d = 0; d <= 9; ++d) {
                        if ((keys.edge('0' + d) || keys.edge(VK_NUMPAD0 + d)) && ui.money_digits.size() < 9) {
                            if (!(ui.money_digits.empty() && d == 0)) {
                                ui.money_digits.push_back(static_cast<char>('0' + d));
                                dirty = true;
                            }
                        }
                    }
                    if (keys.repeat(VK_BACK, now_ms, 260, 60) && !ui.money_digits.empty()) {
                        ui.money_digits.pop_back();
                        dirty = true;
                    }
                    if (keys.edge(VK_ESCAPE)) {
                        ui.money_input_mode = mm::MoneyInputMode::None;
                        ui.money_digits.clear();
                        ui.status_msg = "Cancelled";
                        ui.status_ok = true;
                        dirty = true;
                    } else if (keys.edge(VK_RETURN)) {
                        int64_t val = 0;
                        if (!mm::parse_positive_amount(ui.money_digits, val)) {
                            ui.status_msg = "Enter a number >= 1";
                            ui.status_ok = false;
                        } else {
                            auto mode = ui.money_input_mode;
                            ui.money_input_mode = mm::MoneyInputMode::None;
                            ui.money_digits.clear();
                            ui.busy = true;
                            overlay->set_state(ui);

                            mm::wallet::ActionReport rep = (mode == mm::MoneyInputMode::SetCustom)
                                ? mm::wallet::set_exact(ui.money_bucket, val, cfg)
                                : mm::wallet::adjust(ui.money_bucket, val, cfg);

                            ui.busy = false;
                            ui.status_ok = (rep.status == mm::wallet::Status::Ok);
                            ui.status_msg = rep.message;
                            ++ui.status_seq;
                            refresh_balances();
                        }
                        dirty = true;
                    }
                } else {
                    bool go_close = keys.edge(VK_ESCAPE) || pad_edge(pad_b, prev_pad_b);
                    bool go_up    = keys.repeat(VK_UP, now_ms) || keys.repeat(VK_NUMPAD8, now_ms) || pad_edge(pad_up, prev_pad_up);
                    bool go_down  = keys.repeat(VK_DOWN, now_ms) || keys.repeat(VK_NUMPAD2, now_ms) || pad_edge(pad_down, prev_pad_down);
                    bool go_left  = keys.edge(VK_LEFT) || keys.edge(VK_NUMPAD4) || pad_edge(pad_left, prev_pad_left);
                    bool go_right = keys.edge(VK_RIGHT) || keys.edge(VK_NUMPAD6) || pad_edge(pad_right, prev_pad_right);
                    bool go_exec  = keys.edge(VK_RETURN) || keys.edge(VK_SPACE) || keys.edge(VK_NUMPAD5) || pad_edge(pad_a, prev_pad_a);

                    if (go_close) {
                        close_menu_cleanly();
                        keys.clear();
                        continue;
                    } else if (go_left || go_right) {
                        int idx = static_cast<int>(ui.money_bucket);
                        idx = (idx + (go_right ? 1 : 2)) % 3;
                        ui.money_bucket = static_cast<mm::wallet::Bucket>(idx);
                        sync_money_rows();
                        dirty = true;
                    } else if (go_up && !ui.money_rows.empty()) {
                        ui.money_cursor = (ui.money_cursor + static_cast<int>(ui.money_rows.size()) - 1) % static_cast<int>(ui.money_rows.size());
                        dirty = true;
                    } else if (go_down && !ui.money_rows.empty()) {
                        ui.money_cursor = (ui.money_cursor + 1) % static_cast<int>(ui.money_rows.size());
                        dirty = true;
                    } else if (go_exec) {
                        auto acts = build_money_actions(ui.money_bucket, cfg);
                        if (ui.money_cursor >= 0 && ui.money_cursor < static_cast<int>(acts.size())) {
                            const auto& act = acts[ui.money_cursor];
                            if (act.kind == MoneyAction::Kind::SetCustom) {
                                ui.money_input_mode = mm::MoneyInputMode::SetCustom;
                                ui.money_digits.clear();
                                dirty = true;
                            } else if (act.kind == MoneyAction::Kind::AddCustom) {
                                ui.money_input_mode = mm::MoneyInputMode::AddCustom;
                                ui.money_digits.clear();
                                dirty = true;
                            } else if (act.kind == MoneyAction::Kind::Refresh) {
                                refresh_balances();
                                ui.status_ok = ui.balances.valid;
                                ui.status_msg = ui.balances.valid ? "Balances refreshed" : "No active story character";
                                ++ui.status_seq;
                                dirty = true;
                            } else {
                                ui.busy = true;
                                overlay->set_state(ui);

                                mm::wallet::ActionReport rep{};
                                if (act.kind == MoneyAction::Kind::Add) {
                                    rep = mm::wallet::adjust(ui.money_bucket, act.amount, cfg);
                                } else if (act.kind == MoneyAction::Kind::Sub) {
                                    rep = mm::wallet::adjust(ui.money_bucket, -act.amount, cfg);
                                } else if (act.kind == MoneyAction::Kind::FillWallet) {
                                    rep = mm::wallet::set_exact(mm::wallet::Bucket::Wallet, act.amount, cfg);
                                }

                                ui.busy = false;
                                ui.status_ok = (rep.status == mm::wallet::Status::Ok);
                                ui.status_msg = rep.message;
                                ++ui.status_seq;
                                refresh_balances();
                                dirty = true;
                            }
                        }
                    }
                }
            }
        }

        if (dirty) overlay->set_state(ui);
        // 20 Hz when closed (near-zero CPU, instant F4 wakeup); 60 Hz when open for snappy UI
        Sleep(ui.open ? 16 : 50);
    }

    mm::dispatch::uninstall();
    mm::input::uninstall();
    overlay->stop();
    overlay.reset();
    mm::seh::uninstall_handler();
    mm::Logger::write("shutdown complete");
    mm::Logger::close();
    if (g_mutex) { CloseHandle(g_mutex); g_mutex = nullptr; }
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);
        g_thread = CreateThread(nullptr, 0, main_thread_proc, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_quit.store(true, std::memory_order_seq_cst);
        if (reserved == nullptr && g_thread) {
            WaitForSingleObject(g_thread, 2500);
            CloseHandle(g_thread);
            g_thread = nullptr;
        }
    }
    return TRUE;
}
