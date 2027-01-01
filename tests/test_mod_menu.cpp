#include "../src/common.hpp"
#include "../src/input_blocker.hpp"
#include "../src/player.hpp"
#include "../src/script_dispatch.hpp"
#include "../src/seh_guard.hpp"
#include "../src/vehicles.hpp"
#include "../src/wallet.hpp"
#include "../src/weapons.hpp"
#include "../src/weather.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
        return 1; \
    } \
} while (0)

int main() {
    // 1. Money formatting & parsing
    CHECK(mm::format_money(0) == "$0", "format 0");
    CHECK(mm::format_money(20000) == "$20,000", "format 20000");
    CHECK(mm::format_money(123456789) == "$123,456,789", "format 123456789");
    int64_t amt = 0;
    CHECK(mm::parse_positive_amount("$1,500,000", amt) && amt == 1500000, "parse formatted amount");
    CHECK(!mm::parse_positive_amount("0", amt), "zero rejected");
    std::printf("[PASS] money format & parse\n");

    // 2. MurmurHash3_x64_128 against verified GTA VI 1.0.2.1 model hashes
    CHECK(mm::model_key("coquette4") == 0x96F79E5E3405B7E9ULL, "coquette4 hash matches 1.0.2.1");
    CHECK(mm::model_key("COQUETTE4") == 0x96F79E5E3405B7E9ULL, "case-insensitive hash");
    CHECK(mm::model_key("tempesta") == 0xC5DFEB180225A12AULL, "tempesta hash matches 1.0.2.1");
    uint64_t hexv = 0;
    CHECK(mm::parse_hex_u64("0x96F79E5E3405B7E9", hexv) && hexv == 0x96F79E5E3405B7E9ULL, "parse hex u64");
    std::printf("[PASS] MurmurHash3_x64_128 model keys verified\n");

    // 3. Vehicle catalog loading & live search filtering
    mm::vehicles::Catalog cat;
    cat.load();
    CHECK(cat.all().size() == 523, "523 built-in GTA VI vehicles loaded (361 base + 162 Rare & Special)");
    CHECK(cat.categories().size() >= 19, "All + Rare & Special + 17 categories loaded");
    CHECK(cat.categories()[1] == "Rare & Special", "Rare & Special category appears first after All");

    auto super_hits = cat.filter(0, "emerus");
    CHECK(!super_hits.empty() && super_hits[0].model == "emerus", "search 'emerus' finds Emerus first");

    auto dre_hits = cat.filter(0, "dre'quan");
    CHECK(!dre_hits.empty() && dre_hits[0].model == "dubsta" && !dre_hits[0].extra_parts.empty(),
          "Dre'Quan's Dubsta searchable with widebody/Dre Hood parts");

    auto rsx_hits = cat.filter(0, "status rsx");
    CHECK(!rsx_hits.empty() && rsx_hits[0].model == "italirsx" && rsx_hits[0].extra_parts.size() == 1,
          "Status RSX rare build loaded");

    auto raul_hits = cat.filter(0, "raul");
    CHECK(!raul_hits.empty() && raul_hits[0].model == "tempesta", "Raul's Tempesta loaded");

    auto comet_hits = cat.filter(0, "comet");
    CHECK(comet_hits.size() >= 2, "search 'comet' matches multiple Comet variants");

    auto hex_hits = cat.filter(0, "0x96F79E5E3405B7E9");
    CHECK(!hex_hits.empty() && hex_hits[0].key == 0x96F79E5E3405B7E9ULL, "search by hex key works");

    auto police_hits = cat.filter(0, "police buffalo");
    CHECK(!police_hits.empty() && police_hits[0].model == "buffalo6" &&
          police_hits[0].presets.size() == 3 && police_hits[0].extra_parts.size() == 2,
          "Police Buffalo has 3 police presets + 2 front bullbar parts");

    size_t preset_vehicles = 0;
    for (const auto& e : cat.all()) {
        if (!e.presets.empty()) {
            ++preset_vehicles;
            CHECK(e.key != 0 && e.presets[0] != 0, "preset vehicle has valid model key and preset hash");
        }
    }
    CHECK(preset_vehicles == 34, "all 34 Police/Service/Special preset vehicles loaded");

    auto custom_hits = cat.filter(0, "mycustomcar");
    CHECK(custom_hits.size() == 1 && custom_hits[0].is_custom && custom_hits[0].key == mm::model_key("mycustomcar"),
          "unknown model offers raw spawn fallback");
    std::printf("[PASS] vehicle catalog (%zu models) & live search\n", cat.all().size());

    // 4. Input blocker IAT hook install / toggle / uninstall
    mm::input::install();
    mm::input::set_blocked(true);
    CHECK(mm::input::is_blocked(), "input blocked state true");
    CHECK(GetAsyncKeyState(VK_RETURN) == 0, "hooked GetAsyncKeyState returns 0 while blocked");
    mm::input::set_blocked(false);
    CHECK(!mm::input::is_blocked(), "input blocked state false");
    mm::input::uninstall();
    std::printf("[PASS] input_blocker IAT hook & clean restore\n");

    // 5. Hardware VEH exception guard
    mm::seh::install_handler();
    DWORD code = 0;
    volatile int* bad = nullptr;
    int sink = 0;
    bool ok = mm::seh::run_guarded([&] { sink = *bad; }, &code);
    (void)sink;
    CHECK(!ok && code == EXCEPTION_ACCESS_VIOLATION, "VEH caught nullptr dereference");
    int normal = 0;
    CHECK(mm::seh::run_guarded([&] { normal = 99; }) && normal == 99, "VEH normal call after recovery");
    mm::seh::uninstall_handler();
    std::printf("[PASS] seh_guard (caught 0x%08lX cleanly)\n", code);

    // 6. Player module pure logic: listed saved-outfit slots, non-repeating random picker, peak fitness
    CHECK(mm::player::is_listed_saved_outfit_slot(0x563E915Au), "saved slot 1 listed");
    CHECK(mm::player::is_listed_saved_outfit_slot(0xFEFD631Du), "saved slot 10 listed");
    CHECK(!mm::player::is_listed_saved_outfit_slot(0xA1205245u), "hidden slot 6 excluded");
    CHECK(!mm::player::is_listed_saved_outfit_slot(0x3DB5F65Au), "internal story slot excluded");

    CHECK(mm::player::pick_random_saved_slot({}, 0, 0, 123) == 0, "empty saved outfits returns 0");
    CHECK(mm::player::pick_random_saved_slot({0x563E915Au}, 0x563E915Au, 0, 42) == 0x563E915Au, "single saved outfit returns it");
    std::vector<uint32_t> two_slots = {0x563E915Au, 0x6D89BEDCu};
    for (uint64_t seed = 0; seed < 50; ++seed) {
        CHECK(mm::player::pick_random_saved_slot(two_slots, 0x563E915Au, 0x563E915Au, seed) == 0x6D89BEDCu,
              "with 2 saved outfits, never re-picks active slot");
    }
    std::vector<uint32_t> five_slots = {0x563E915Au, 0x6D89BEDCu, 0x880274E1u, 0x9C0B9D3Bu, 0x9DC7A0B3u};
    for (uint64_t seed = 0; seed < 100; ++seed) {
        uint32_t p = mm::player::pick_random_saved_slot(five_slots, 0x880274E1u, 0x9C0B9D3Bu, seed);
        CHECK(p != 0x880274E1u && p != 0x9C0B9D3Bu, "avoids active and last picked when >= 3 saved outfits");
        CHECK(mm::player::is_listed_saved_outfit_slot(p), "picked slot is a real saved outfit slot");
    }

    auto jfit = mm::player::fitness_spec_for_preset(0, mm::player::kDefaultFitnessPreset);
    CHECK(jfit.strength_level == 3 && jfit.cardio_level == 3 && jfit.focus_level == 3 &&
          jfit.weight_tier == 0 && jfit.muscle_rank == 100 && jfit.weight_rank == 40 && jfit.body_type == 12,
          "Jason peak fitness spec (Muscle 100, Lean 40, body 12)");
    auto lfit = mm::player::fitness_spec_for_preset(1, mm::player::kDefaultFitnessPreset);
    CHECK(lfit.strength_level == 4 && lfit.cardio_level == 3 && lfit.focus_level == 3 &&
          lfit.weight_tier == 0 && lfit.muscle_rank == 100 && lfit.weight_rank == 40 && lfit.body_type == 16,
          "Lucia peak fitness spec (Muscle 100, Lean 40, body 16)");
    auto base_fit = mm::player::fitness_spec_for_preset(0, 0);
    CHECK(base_fit.muscle_rank == 40 && base_fit.weight_rank == 40 && base_fit.body_type == 0, "Base Lean preset");

    // Criminal Profile, Fatness, Capacities, Movement & Lucia Relationship helpers
    CHECK(std::string(mm::player::criminal_profile_label(0)) == "Professional", "profile 0 Professional");
    CHECK(std::string(mm::player::criminal_profile_label(4)) == "Irredeemable", "profile 4 Irredeemable");
    CHECK(mm::player::relationship_grade_for_points(0) == 0 && mm::player::relationship_grade_for_points(20) == 0, "rel grade 0");
    CHECK(mm::player::relationship_grade_for_points(21) == 1 && mm::player::relationship_grade_for_points(60) == 1, "rel grade 1");
    CHECK(mm::player::relationship_grade_for_points(61) == 2 && mm::player::relationship_grade_for_points(85) == 2, "rel grade 2");
    CHECK(mm::player::relationship_grade_for_points(86) == 3 && mm::player::relationship_grade_for_points(100) == 3, "rel grade 3");
    CHECK(std::string(mm::player::fatness_tier_label(0)) == "Lean" && mm::player::fatness_weight_rank(0) == 40, "fatness lean");
    CHECK(std::string(mm::player::fatness_tier_label(1)) == "Average" && mm::player::fatness_weight_rank(1) == 60, "fatness average");
    CHECK(std::string(mm::player::fatness_tier_label(2)) == "Overweight" && mm::player::fatness_weight_rank(2) == 80, "fatness overweight");
    CHECK(std::string(mm::player::fatness_tier_label(3)) == "Max Fat" && mm::player::fatness_weight_rank(3) == 100, "fatness max fat");
    CHECK(mm::player::max_cap_preset_value(0) == 100 && mm::player::max_cap_preset_value(5) == 1000, "max cap presets");
    CHECK(mm::player::run_speed_preset_value(0) == 1.0f && mm::player::run_speed_preset_value(5) == 5.0f, "run speed presets");
    CHECK(mm::player::super_jump_preset_value(0) == 0.0f && mm::player::super_jump_preset_value(5) == 50.0f, "super jump presets");

    // Vehicle stat preset helpers
    CHECK(mm::vehicles::power_boost_value(0) == 1.0f && mm::vehicles::power_boost_value(4) == 5.0f, "veh power boost presets");
    CHECK(mm::vehicles::top_speed_value(0) == 0.0f && mm::vehicles::top_speed_value(4) == 100.0f, "veh top speed presets");
    CHECK(mm::vehicles::dirt_level_value(0) == 0.0f && mm::vehicles::dirt_level_value(4) == 1.0f, "veh dirt presets (0..1)");

    // Persistence & Undo snapshot round-trip
    std::filesystem::path tmp_ini = std::filesystem::temp_directory_path() / "gta6mm_test_state.ini";
    mm::player::FitnessSnapshot snaps_in[2]{};
    snaps_in[0].valid = true;
    snaps_in[0].body = 5; snaps_in[0].weight = 1; snaps_in[0].str_level = 1; snaps_in[0].muscle_rank = 60; snaps_in[0].weight_rank = 60;
    CHECK(mm::player::save_state_file(tmp_ini, true, true, true, true, true, true, 2, 3, snaps_in), "save persisted state");
    bool loaded_hp = false, loaded_fs = false, loaded_nr = false, loaded_nw = false, loaded_nrag = false, loaded_nbe = false;
    int loaded_fp = 0, loaded_ft = 0;
    mm::player::FitnessSnapshot snaps_out[2]{};
    CHECK(mm::player::load_state_file(tmp_ini, loaded_hp, loaded_fs, loaded_nr, loaded_nw, loaded_nrag, loaded_nbe,
                                      loaded_fp, loaded_ft, snaps_out), "load persisted state");
    CHECK(loaded_hp && loaded_fs && loaded_nr && loaded_nw && loaded_nrag && loaded_nbe &&
          loaded_fp == 2 && loaded_ft == 3 && snaps_out[0].valid && snaps_out[0].body == 5 &&
          snaps_out[0].muscle_rank == 60 && !snaps_out[1].valid, "state & undo snapshot round-trip matches");
    std::error_code ec;
    std::filesystem::remove(tmp_ini, ec);
    std::printf("[PASS] player/vehicle stats, fatness, criminal profile, relationship & persistence\n");

    // 7. Weapons catalog & Weather preset helpers
    mm::weapons::Catalog wcat;
    wcat.load();
    CHECK(wcat.all().size() == 117, "117 GTA VI weapons loaded");
    CHECK(wcat.categories().size() >= 15, "All + weapon categories loaded");
    auto ak_hits = wcat.filter(0, "carbine");
    CHECK(!ak_hits.empty(), "weapon search 'carbine' finds rifles");
    auto hex_w = wcat.filter(0, "0x8003706B");
    CHECK(hex_w.size() == 1 && hex_w[0].hash == 0x8003706Bu, "weapon hex hash search works");
    CHECK(std::string(mm::weapons::preset_loadout_label(0)) == "Assault", "loadout 0 Assault");
    CHECK(std::string(mm::weather::weather_type_label(0)) == "Sunny", "weather 0 Sunny");
    CHECK(std::string(mm::weather::weather_type_id(0)) == "am_sunny", "weather 0 id am_sunny");
    CHECK(std::string(mm::weather::rain_preset_label(5)) == "Heavy Rain", "rain 5 Heavy Rain");
    CHECK(std::string(mm::weather::time_preset_label(0)).find("Dawn") != std::string::npos, "time 0 Dawn");
    std::printf("[PASS] weapons catalog (%zu weapons) & weather presets (%d types)\n",
                wcat.all().size(), mm::weather::kWeatherTypeCount);

    // 8. Verify all 194/194 function signatures if GTA6_EXE env var points to game_scarlett_master.exe
    const char* exe_env = std::getenv("GTA6_EXE");
    std::filesystem::path exe = exe_env ? std::filesystem::path(exe_env) : std::filesystem::path("game_scarlett_master.exe");
    if (std::filesystem::exists(exe)) {
        std::string rep_w, rep_v, rep_p, rep_wea, rep_wpn, rep_d;
        bool w_ok   = mm::wallet::verify_pe_file(exe, &rep_w);
        bool v_ok   = mm::vehicles::verify_pe_file(exe, &rep_v);
        bool p_ok   = mm::player::verify_pe_file(exe, &rep_p);
        bool wea_ok = mm::weather::verify_pe_file(exe, &rep_wea);
        bool wpn_ok = mm::weapons::verify_pe_file(exe, &rep_wpn);
        bool d_ok   = mm::dispatch::verify_pe_file(exe, &rep_d);
        std::printf("[%s] %s\n", w_ok   ? "PASS" : "FAIL", rep_w.c_str());
        std::printf("[%s] %s\n", v_ok   ? "PASS" : "FAIL", rep_v.c_str());
        std::printf("[%s] %s\n", p_ok   ? "PASS" : "FAIL", rep_p.c_str());
        std::printf("[%s] %s\n", wea_ok ? "PASS" : "FAIL", rep_wea.c_str());
        std::printf("[%s] %s\n", wpn_ok ? "PASS" : "FAIL", rep_wpn.c_str());
        std::printf("[%s] %s\n", d_ok   ? "PASS" : "FAIL", rep_d.c_str());
        CHECK(w_ok && v_ok && p_ok && wea_ok && wpn_ok && d_ok, "all 194 GTA VI 1.0.2.1 function signatures match");
    } else {
        std::printf("[SKIP] local game_scarlett_master.exe not present\n");
    }

    std::printf("ALL TESTS PASSED!\n");
    return 0;
}
