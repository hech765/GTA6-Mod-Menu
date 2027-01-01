#pragma once

#include "common.hpp"
#include "player.hpp"
#include "vehicles.hpp"
#include "wallet.hpp"
#include "weapons.hpp"
#include "weather.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace mm {

enum class MainTab : int {
    Vehicles = 0,
    CarMods  = 1,
    Weapons  = 2,
    Player   = 3,
    World    = 4,
    Money    = 5,
    Active   = 6,
};

enum class MoneyInputMode {
    None = 0,
    SetCustom,
    AddCustom,
};

struct MenuRow {
    std::string label;
    std::string sub;
    std::string badge;
    bool is_slider = false;
    int slider_steps = 0;       // >0 draws segmented pips; 0 draws continuous progress bar
    int slider_val = 0;         // current pip index (0..slider_steps-1)
    float slider_frac = -1.0f;  // 0..1 continuous bar fill when slider_steps == 0
    bool slider_warm = false;   // pink/crimson highlight accent
};

struct MenuState {
    uint64_t render_seq = 0;        // Monotonic counter bumped on every UI state change
    bool open = false;
    bool busy = false;
    MainTab tab = MainTab::Vehicles;
    std::string toggle_key = "F4";

    // Vehicles tab state
    bool searching_vehicles = false;
    std::string vehicle_query;
    std::string category_label = "All";
    int total_vehicles = 0;
    int filtered_vehicles = 0;
    int vehicle_cursor = -2;        // -2 = Search bar, -1 = Category bar, >=0 = filtered index
    int vehicle_scroll = 0;
    std::vector<MenuRow> visible_vehicles;

    // Car Mods tab state (applies to current / nearest vehicle, scrollable)
    int car_mods_cursor = 0;
    int car_mods_scroll = 0;
    std::vector<MenuRow> car_mods_rows;

    // Weapons tab state (quick actions + searchable catalog of all 117 GTA VI weapons)
    bool searching_weapons = false;
    std::string weapon_query;
    std::string weapon_category_label = "All";
    int total_weapons = 0;
    int filtered_weapons = 0;
    int weapon_cursor = -6;         // -6..-3 = quick actions, -2 = Search, -1 = Category, >=0 = filtered weapon
    int weapon_scroll = 0;
    std::vector<MenuRow> weapon_action_rows; // 4 rows corresponding to cursor -6..-3
    std::vector<MenuRow> visible_weapons;

    // Player tab state (scrollable)
    int player_cursor = 0;
    int player_scroll = 0;
    int fitness_preset = player::kDefaultFitnessPreset;
    int criminal_pick = 0;          // 0..4 (Professional..Irredeemable)
    int relationship_target = 75;   // 0..100
    player::PlayerStatus player_status{};
    std::vector<MenuRow> player_rows;

    // World tab state (Weather & Time of Day)
    int world_cursor = 0;
    int world_scroll = 0;
    weather::WorldStatus world_status{};
    std::vector<MenuRow> world_rows;

    // Money tab state
    wallet::Bucket money_bucket = wallet::Bucket::Wallet;
    wallet::Balances balances{};
    int money_cursor = 0;
    MoneyInputMode money_input_mode = MoneyInputMode::None;
    std::string money_digits;
    std::vector<MenuRow> money_rows;

    // Active Mods tab state (lists all currently active mods with per-item Undo + Disable All)
    int active_cursor = 0;
    int active_scroll = 0;
    int active_count = 0;
    std::vector<MenuRow> active_rows;

    // Shared status banner
    std::string status_msg;
    bool status_ok = true;
    uint64_t status_seq = 0;
};

constexpr int kVisibleVehRows    = 9;
constexpr int kVisibleCarRows    = 10;
constexpr int kVisibleWeapRows   = 7;
constexpr int kVisiblePlayerRows = 10;
constexpr int kVisibleWorldRows  = 10;
constexpr int kVisibleActiveRows = 10;

class MenuOverlay {
public:
    MenuOverlay() = default;
    ~MenuOverlay();

    bool start();
    void stop();
    void set_state(const MenuState& st);

private:
    static DWORD WINAPI thread_proc(LPVOID param);
    void ui_loop();

    std::atomic<bool> running_{false};
    HANDLE thread_ = nullptr;
    HANDLE wake_event_ = nullptr;
    std::mutex mu_;
    MenuState state_{};
    uint64_t next_seq_ = 1;
};

} // namespace mm
