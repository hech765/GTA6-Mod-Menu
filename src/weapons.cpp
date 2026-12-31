#include "weapons.hpp"
#include "native_call.hpp"
#include "player.hpp"
#include "script_dispatch.hpp"
#include "seh_guard.hpp"
#include "vehicles.hpp"
#include "weapons_data.inc"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

namespace mm::weapons {
namespace {

// Verified GTA VI Xbox 1.0.2.1 RVAs (PE timestamp 0x6AF783D4)
constexpr uintptr_t kInfoRva                   = 0x0AB56E38u; // local player CPed*
constexpr uintptr_t kGiveItemBuildReqRva       = 0x0192DA80u; // bool (const ScriptEntity*, const uint64_t block[6], uint8_t built[0xA0])
constexpr uintptr_t kGiveItemSubmitRva         = 0x0192D2A0u; // void (uint32_t* out_tx, const ScriptEntity*, uint32_t* out_inv, uint8_t sub[0xA0])
constexpr uintptr_t kPlayerPedIdInnerRva       = 0x05172940u; // void (ScriptEntity* out)
constexpr uintptr_t kGetPedAmmoTypeInnerRva    = 0x05A8C8D0u; // uint32_t (const ScriptEntity*, uint32_t weapon)
constexpr uintptr_t kGetMaxAmmoInnerRva        = 0x0149E3F0u; // uint8_t (uintptr_t ped, int* out_max, uint32_t weapon)
constexpr uintptr_t kSetPedAmmoByTypeInnerRva  = 0x05BEBE90u; // void (const ScriptEntity*, uint32_t ammo_type, int amt, uint32_t reason)
constexpr uintptr_t kNatIsWeaponValidRva       = 0x04A8BA90u; // IS_WEAPON_VALID(uint32) -> bool
constexpr uintptr_t kNatIsPedCarryingWeapRva   = 0x04A892B0u; // IS_PED_CARRYING_WEAPON(ped, uint32) -> bool
constexpr uintptr_t kNatHasPedGotWeapRva       = 0x04A881D0u; // HAS_PED_GOT_WEAPON(ped, uint32, 0, false) -> bool
constexpr uintptr_t kNatSetCurPedWeapRva       = 0x04A8ECA0u; // SET_CURRENT_PED_WEAPON(ped, uint32, true, 0, false, false, 0)
constexpr uintptr_t kNatRemovePedWeapsTypeRva  = 0x04A8C060u; // _REMOVE_PED_WEAPONS_OF_TYPE(ped, int carry_class, 0)
constexpr uintptr_t kNatRefillAmmoCurWeapRva   = 0x04A8CA20u; // _REFILL_AMMO_IN_CURRENT_PED_WEAPON(ped)
constexpr uintptr_t kNatInvGetIdFromPedRva     = 0x03E8A2D0u; // _INVENTORY_GET_INVENTORY_ID_FROM_PED(ped) -> int
constexpr uintptr_t kNatInvGetItemCountRva     = 0x03E8A820u; // _INVENTORY_GET_INVENTORY_ITEM_COUNT_WITH_ITEMID(inv, uint32, bool) -> int

constexpr uint32_t kUnarmedWeapon = 0x5595784Fu;
constexpr uint64_t kGiveCount1    = 1ULL | (0xFFFFFFFFULL << 32);
constexpr uint64_t kGiveReason    = 0xE4DF46D5ULL << 32; // joaat("default")

enum class Fit : uint64_t {
    Keep       = 0ULL,                      // equip if body slot has room
    SwapRemove = 1ULL | (2ULL << 32),       // equip, removing replaced weapon cleanly (no drop)
    Store      = 2ULL,                      // skip room check & don't equip -> Weapon Locker / Trunk
};

struct Sig {
    const char* name;
    uint32_t rva;
    uint8_t bytes[12];
};

constexpr Sig kWeaponSigs[] = {
    {"kGiveItemBuildReqRva",      uint32_t(kGiveItemBuildReqRva),      {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}},
    {"kGiveItemSubmitRva",        uint32_t(kGiveItemSubmitRva),        {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA8, 0x01, 0x00, 0x00}},
    {"kNatIsWeaponValidRva",      uint32_t(kNatIsWeaponValidRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatIsPedCarryingWeapRva",  uint32_t(kNatIsPedCarryingWeapRva),  {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatHasPedGotWeapRva",      uint32_t(kNatHasPedGotWeapRva),      {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatSetCurPedWeapRva",      uint32_t(kNatSetCurPedWeapRva),      {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x48}},
    {"kNatRemovePedWeapsTypeRva", uint32_t(kNatRemovePedWeapsTypeRva), {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatRefillAmmoCurWeapRva",  uint32_t(kNatRefillAmmoCurWeapRva),  {0x56, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE}},
    {"kNatInvGetIdFromPedRva",    uint32_t(kNatInvGetIdFromPedRva),    {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
    {"kNatInvGetItemCountRva",    uint32_t(kNatInvGetItemCountRva),    {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89}},
};

using GiveItemBuildReqFn = uint8_t(__fastcall*)(const nat::ScriptEntity*, const uint64_t*, uint8_t*);
using GiveItemSubmitFn   = void(__fastcall*)(uint32_t*, const nat::ScriptEntity*, uint32_t*, uint8_t*);
using PlayerPedIdFn      = void(__fastcall*)(nat::ScriptEntity*);
using GetPedAmmoTypeFn   = uint32_t(__fastcall*)(const nat::ScriptEntity*, uint32_t);
using GetMaxAmmoFn       = uint8_t(__fastcall*)(uintptr_t, int*, uint32_t);
using SetPedAmmoByTypeFn = void(__fastcall*)(const nat::ScriptEntity*, uint32_t, int, uint32_t);

struct PresetDef {
    const char* name;
    uint32_t weapons[6];
};

constexpr PresetDef kPresets[kPresetLoadoutCount] = {
    {"Assault",        {0x5DD5E66Du, 0x298D4E30u, 0x5875B5DCu, 0xA96D4140u, 0x4969611Cu, 0xC24E18BFu}},
    {"Close Quarters", {0x2E40179Cu, 0x9B877501u, 0x5875B5DCu, 0xED6E6008u, 0x517AB3F0u, 0x00000000u}},
    {"Marksman",       {0xF6F083A9u, 0xACBF3E81u, 0x5875B5DCu, 0xA96D4140u, 0x6B992EEEu, 0x82ACE2D4u}},
    {"Heavy",          {0xD1882243u, 0x1FEF3CBDu, 0x5875B5DCu, 0x40C2BFB8u, 0x027DF103u, 0x25EAE03Cu}},
};

enum class JobKind { None = 0, EquipSingle, StoreAllLocker, EquipLoadout };

struct ActiveJob {
    JobKind kind = JobKind::None;
    std::string label;
    std::vector<uint32_t> queue;
    size_t idx = 0;
    int phase = 0;
    int added = 0;
    int already = 0;
    int failed = 0;
    uint32_t hand_weapon = 0;
    ULONGLONG step_ms = 0;
};

std::atomic<uintptr_t> g_base{0};
std::atomic<bool> g_bound{false};
std::atomic<bool> g_job_active{false};
ActiveJob g_job{};

std::mutex g_done_mu;
bool g_done_ready = false;
bool g_done_ok = true;
std::string g_done_msg;

void refresh_tick_need() {
    bool need_any = player::needs_script_tick() || vehicles::needs_script_tick() || needs_script_tick();
    bool need_fast = player::needs_fast_tick() || needs_fast_tick();
    dispatch::set_fast_tick(need_fast);
    dispatch::set_tick_active(need_any);
}

void finish_job(bool ok, const std::string& msg) {
    g_job = {};
    g_job_active.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(g_done_mu);
        g_done_ok = ok;
        g_done_msg = msg;
        g_done_ready = true;
    }
    refresh_tick_need();
    Logger::write("weapons: job done (%s): %s", ok ? "ok" : "fail", msg.c_str());
}

bool rpm_copy(uintptr_t addr, void* dst, size_t n) {
    if (addr < 0x10000u || !n) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(addr), dst, n, &got) && got == n;
}

uintptr_t get_local_ped(uintptr_t base) {
    uintptr_t ped = 0;
    if (!rpm_copy(base + kInfoRva, &ped, sizeof(ped)) || ped < 0x10000u) return 0;
    uint8_t etype = 0;
    if (!rpm_copy(ped + 0x30, &etype, 1) || etype != 3) return 0;
    return ped;
}

nat::ScriptEntity get_player_entity(uintptr_t base) {
    nat::ScriptEntity se{};
    seh::run_guarded([&] { reinterpret_cast<PlayerPedIdFn>(base + kPlayerPedIdInnerRva)(&se); });
    return se;
}

bool is_weapon_valid(uintptr_t base, uint32_t w) {
    if (!w || w == kUnarmedWeapon) return false;
    nat::NativeArgs a; a.push_u32(w);
    return nat::invoke_bool(base, kNatIsWeaponValidRva, a, false);
}

bool is_ped_carrying(uintptr_t base, const nat::ScriptEntity& se, uint32_t w) {
    nat::NativeArgs a; a.push_entity(se); a.push_u32(w);
    return nat::invoke_bool(base, kNatIsPedCarryingWeapRva, a, false);
}

bool has_ped_got(uintptr_t base, const nat::ScriptEntity& se, uint32_t w) {
    nat::NativeArgs a; a.push_entity(se); a.push_u32(w); a.push_i32(0); a.push_bool(false);
    return nat::invoke_bool(base, kNatHasPedGotWeapRva, a, false);
}

int get_ped_inv_id(uintptr_t base, const nat::ScriptEntity& se) {
    nat::NativeArgs a; a.push_entity(se);
    return nat::invoke_i32(base, kNatInvGetIdFromPedRva, a, -1);
}

int get_inv_item_count(uintptr_t base, int inv, uint32_t w) {
    if (inv == 0 || inv == -1) return 0;
    nat::NativeArgs a; a.push_i32(inv); a.push_u32(w); a.push_bool(false);
    return nat::invoke_i32(base, kNatInvGetItemCountRva, a, 0);
}

void set_current_weapon(uintptr_t base, const nat::ScriptEntity& se, uint32_t w) {
    nat::NativeArgs a;
    a.push_entity(se);
    a.push_u32(w);
    a.push_bool(true);
    a.push_i32(0);
    a.push_bool(false);
    a.push_bool(false);
    a.push_i32(0);
    nat::invoke_void(base, kNatSetCurPedWeapRva, a);
}

void top_up_ammo(uintptr_t base, uintptr_t ped, const nat::ScriptEntity& se, uint32_t w) {
    if (!ped || !w || w == kUnarmedWeapon) return;
    uint32_t ammo_type = 0;
    seh::run_guarded([&] { ammo_type = reinterpret_cast<GetPedAmmoTypeFn>(base + kGetPedAmmoTypeInnerRva)(&se, w); });
    if (!ammo_type) return;
    int max_ammo = 0;
    seh::run_guarded([&] { reinterpret_cast<GetMaxAmmoFn>(base + kGetMaxAmmoInnerRva)(ped, &max_ammo, w); });
    if (max_ammo <= 0) max_ammo = 9999;
    seh::run_guarded([&] { reinterpret_cast<SetPedAmmoByTypeFn>(base + kSetPedAmmoByTypeInnerRva)(&se, ammo_type, max_ammo, 0u); });
}

// Direct verified GTA VI 1.0.2.1 item give (exact mirror of 0x14192CE10 -> 0x14192DA80 + 0x14192D2A0, zero script token needed!)
bool submit_give_weapon(uintptr_t base, const nat::ScriptEntity& se, uint32_t weapon_hash, Fit fit) {
    if (!se.valid() || !weapon_hash) return false;
    alignas(16) uint64_t block[6] = {
        0ULL,
        0ULL,
        static_cast<uint64_t>(weapon_hash),
        kGiveCount1,
        kGiveReason,
        static_cast<uint64_t>(fit),
    };
    alignas(16) uint8_t built[0xA0]{};
    const uint64_t magic = 0x00000000A1212100ULL;
    std::memcpy(built + 0x78, &magic, sizeof(magic));

    uint8_t built_ok = 0;
    if (!seh::run_guarded([&] {
        built_ok = reinterpret_cast<GiveItemBuildReqFn>(base + kGiveItemBuildReqRva)(&se, block, built);
    }) || !built_ok) {
        return false;
    }
    if (built[0] == 1) return false; // special non-standard path

    alignas(16) uint8_t sub[0xA0]{};
    sub[0] = built[0];
    std::memcpy(sub + 0x28, built + 0x28, 0x5B);

    uint32_t out_tx = 0xFFFFFFFFu;
    uint32_t out_inv = 0xFFFFFFFFu;
    bool ok = seh::run_guarded([&] {
        reinterpret_cast<GiveItemSubmitFn>(base + kGiveItemSubmitRva)(&out_tx, &se, &out_inv, sub);
    });
    return ok && out_tx != 0xFFFFFFFFu;
}

} // namespace

void Catalog::load() {
    entries_.clear();
    categories_.clear();
    categories_.push_back("All");

    std::set<std::string> cat_set;
    for (const auto& b : kBuiltinWeapons) {
        WeaponEntry e{};
        e.hash = b.hash;
        e.category = b.category;
        e.name = b.name;
        e.cls = b.cls;
        e.search_blob = to_lower_ascii(e.name + " " + e.category + " " + e.cls);
        entries_.push_back(std::move(e));
        cat_set.insert(b.category);
    }

    static constexpr const char* kOrder[] = {
        "Pistols", "Revolvers", "SMGs", "Assault Rifles", "Rifles",
        "Shotguns", "Sniper Rifles", "Machine Guns", "Launchers",
        "Special Guns", "Throwables", "Knives & Blades",
        "Bats, Clubs & Tools", "Sports & Toys", "Gadgets",
        "Story & NPC Versions"
    };
    for (const char* c : kOrder) {
        if (cat_set.erase(c) > 0) categories_.push_back(c);
    }
    for (const auto& rem : cat_set) categories_.push_back(rem);
}

std::vector<WeaponEntry> Catalog::filter(int category_index, const std::string& query) const {
    std::string want_cat;
    if (category_index > 0 && category_index < static_cast<int>(categories_.size())) {
        want_cat = categories_[category_index];
    }

    std::vector<std::string> tokens;
    {
        std::istringstream iss(to_lower_ascii(trim_ascii(query)));
        std::string tok;
        while (iss >> tok) tokens.push_back(tok);
    }

    uint64_t hex_q = 0;
    bool is_hex = parse_hex_u64(query, hex_q);

    std::vector<WeaponEntry> prefix_hits, sub_hits;
    for (const auto& e : entries_) {
        if (!want_cat.empty() && e.category != want_cat) continue;
        if (tokens.empty()) { prefix_hits.push_back(e); continue; }
        if (is_hex && e.hash == static_cast<uint32_t>(hex_q)) { prefix_hits.push_back(e); continue; }
        bool all = true;
        for (const auto& t : tokens) {
            if (e.search_blob.find(t) == std::string::npos) { all = false; break; }
        }
        if (!all) continue;
        if (to_lower_ascii(e.name).rfind(tokens[0], 0) == 0) prefix_hits.push_back(e);
        else sub_hits.push_back(e);
    }

    std::vector<WeaponEntry> out;
    out.reserve(prefix_hits.size() + sub_hits.size() + 1);
    out.insert(out.end(), prefix_hits.begin(), prefix_hits.end());
    out.insert(out.end(), sub_hits.begin(), sub_hits.end());

    if (is_hex && hex_q != 0 && hex_q <= 0xFFFFFFFFULL && out.empty()) {
        WeaponEntry custom{};
        custom.hash = static_cast<uint32_t>(hex_q);
        custom.category = "Custom";
        custom.name = "Equip raw hash: " + trim_ascii(query);
        custom.cls = "Custom Hash";
        custom.is_custom = true;
        out.push_back(std::move(custom));
    }
    return out;
}

const char* preset_loadout_label(int idx) {
    return kPresets[std::clamp(idx, 0, kPresetLoadoutCount - 1)].name;
}

bool bind(uintptr_t image_base, std::string* err) {
    g_bound.store(false, std::memory_order_release);
    if (!image_base) { if (err) *err = "null image base"; return false; }
    for (const auto& s : kWeaponSigs) {
        uint8_t got[12]{};
        if (!rpm_copy(image_base + s.rva, got, 12) || std::memcmp(got, s.bytes, 12) != 0) {
            if (err) *err = std::string("weapons signature mismatch at ") + s.name;
            Logger::write("weapons: signature mismatch at %s (0x%08X)", s.name, s.rva);
            return false;
        }
    }
    g_base.store(image_base, std::memory_order_release);
    g_bound.store(true, std::memory_order_release);
    Logger::write("weapons: bound cleanly (%zu/%zu signatures verified)", std::size(kWeaponSigs), std::size(kWeaponSigs));
    return true;
}

bool is_bound() { return g_bound.load(std::memory_order_acquire); }

bool verify_pe_file(const std::filesystem::path& exe_path, std::string* report) {
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) { if (report) *report = "cannot open executable"; return false; }
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    f.seekg(dos.e_lfanew);
    uint32_t sig_pe = 0;
    IMAGE_FILE_HEADER fh{};
    f.read(reinterpret_cast<char*>(&sig_pe), sizeof(sig_pe));
    f.read(reinterpret_cast<char*>(&fh), sizeof(fh));
    if (sig_pe != IMAGE_NT_SIGNATURE) return false;
    f.seekg(fh.SizeOfOptionalHeader, std::ios::cur);
    std::vector<IMAGE_SECTION_HEADER> secs(fh.NumberOfSections);
    f.read(reinterpret_cast<char*>(secs.data()), static_cast<std::streamsize>(secs.size() * sizeof(IMAGE_SECTION_HEADER)));

    auto rva_to_file = [&](uint32_t rva, uint32_t& out_off) -> bool {
        for (const auto& s : secs) {
            uint32_t span = std::max(s.Misc.VirtualSize, s.SizeOfRawData);
            if (rva >= s.VirtualAddress && rva < s.VirtualAddress + span) {
                out_off = s.PointerToRawData + (rva - s.VirtualAddress);
                return true;
            }
        }
        return false;
    };

    size_t matched = 0;
    for (const auto& s : kWeaponSigs) {
        uint32_t foff = 0;
        if (!rva_to_file(s.rva, foff)) { if (report) *report = std::string("unmapped RVA ") + s.name; return false; }
        uint8_t buf[12]{};
        f.seekg(foff);
        f.read(reinterpret_cast<char*>(buf), 12);
        if (std::memcmp(buf, s.bytes, 12) != 0) { if (report) *report = std::string("mismatch at ") + s.name; return false; }
        ++matched;
    }
    if (report) *report = "weapons: " + std::to_string(matched) + "/" + std::to_string(std::size(kWeaponSigs)) + " signatures match 1.0.2.1";
    return true;
}

bool needs_script_tick() { return g_job_active.load(std::memory_order_relaxed); }
bool needs_fast_tick()   { return g_job_active.load(std::memory_order_relaxed); }
bool is_job_active()     { return g_job_active.load(std::memory_order_relaxed); }

bool poll_job_completion(std::string& out_msg, bool& out_ok) {
    std::lock_guard<std::mutex> lk(g_done_mu);
    if (!g_done_ready) return false;
    out_msg = g_done_msg;
    out_ok = g_done_ok;
    g_done_ready = false;
    return true;
}

WeaponResult equip_weapon(uint32_t weapon_hash, const std::string& display_name) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weapons module not bound"};
    if (g_job_active.load(std::memory_order_relaxed)) return {false, "Weapon job already running — wait a moment"};

    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeaponResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped(base);
        auto se = get_player_entity(base);
        if (!ped || !se.valid()) { res = {false, "No active player character"}; return; }
        if (!is_weapon_valid(base, weapon_hash)) {
            res = {false, display_name + " isn't a valid weapon in this build"};
            return;
        }
        if (is_ped_carrying(base, se, weapon_hash)) {
            top_up_ammo(base, ped, se, weapon_hash);
            set_current_weapon(base, se, weapon_hash);
            Logger::write("weapons: already carrying %s (0x%08X) -> equipped + max ammo", display_name.c_str(), weapon_hash);
            res = {true, "Equipped " + display_name + " (Max Ammo)"};
            return;
        }
        // Submit Fit::Keep first; on_script_tick handles SwapRemove fallback + ammo + equip cleanly (zero Sleep!)
        bool sub = submit_give_weapon(base, se, weapon_hash, Fit::Keep);
        g_job = {};
        g_job.kind = JobKind::EquipSingle;
        g_job.label = display_name;
        g_job.queue = {weapon_hash};
        g_job.phase = sub ? 1 : 2;
        g_job.step_ms = GetTickCount64() + (sub ? 220 : 20);
        g_job_active.store(true, std::memory_order_release);
        refresh_tick_need();
        Logger::write("weapons: equipping %s (0x%08X, keep_sub=%d)", display_name.c_str(), weapon_hash, sub ? 1 : 0);
        res = {true, "Equipping " + display_name + "..."};
    }, 300);
    return res;
}

WeaponResult store_all_weapons_in_locker() {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weapons module not bound"};
    if (g_job_active.load(std::memory_order_relaxed)) return {false, "Weapon job already running — wait a moment"};

    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeaponResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped(base);
        auto se = get_player_entity(base);
        if (!ped || !se.valid()) { res = {false, "No active player character"}; return; }

        std::vector<uint32_t> q;
        q.reserve(std::size(kBuiltinWeapons));
        for (const auto& b : kBuiltinWeapons) {
            if (is_weapon_valid(base, b.hash)) q.push_back(b.hash);
        }
        if (q.empty()) { res = {false, "No valid weapons found"}; return; }

        g_job = {};
        g_job.kind = JobKind::StoreAllLocker;
        g_job.label = "Weapon Locker / Trunk";
        g_job.queue = std::move(q);
        g_job.idx = 0;
        g_job.step_ms = GetTickCount64();
        g_job_active.store(true, std::memory_order_release);
        refresh_tick_need();

        char buf[96];
        std::snprintf(buf, sizeof(buf), "Storing %zu weapons into Locker / Trunk...", g_job.queue.size());
        Logger::write("weapons: %s", buf);
        res = {true, buf};
    }, 350);
    return res;
}

WeaponResult equip_preset_loadout(int preset_idx) {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weapons module not bound"};
    if (g_job_active.load(std::memory_order_relaxed)) return {false, "Weapon job already running — wait a moment"};
    preset_idx = std::clamp(preset_idx, 0, kPresetLoadoutCount - 1);
    const auto& p = kPresets[preset_idx];

    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeaponResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped(base);
        auto se = get_player_entity(base);
        if (!ped || !se.valid()) { res = {false, "No active player character"}; return; }

        g_job = {};
        g_job.kind = JobKind::EquipLoadout;
        g_job.label = p.name;
        for (uint32_t h : p.weapons) {
            if (h && is_weapon_valid(base, h)) g_job.queue.push_back(h);
        }
        if (g_job.queue.empty()) { res = {false, "No valid weapons in preset"}; return; }
        g_job.hand_weapon = g_job.queue[0];
        g_job.phase = 0; // phase 0: clear existing carried long/hand/melee cleanly
        g_job.idx = 0;
        g_job.step_ms = GetTickCount64();
        g_job_active.store(true, std::memory_order_release);
        refresh_tick_need();
        Logger::write("weapons: equipping loadout '%s' (%zu weapons)", p.name, g_job.queue.size());
        res = {true, std::string("Equipping ") + p.name + " loadout..."};
    }, 300);
    return res;
}

WeaponResult refill_all_ammo() {
    if (!g_bound.load(std::memory_order_acquire)) return {false, "Weapons module not bound"};
    uintptr_t base = g_base.load(std::memory_order_acquire);
    WeaponResult res{false, "Game world not active — unpause first"};
    dispatch::run_sync([&] {
        uintptr_t ped = get_local_ped(base);
        auto se = get_player_entity(base);
        if (!ped || !se.valid()) { res = {false, "No active player character"}; return; }
        int filled = 0;
        for (const auto& b : kBuiltinWeapons) {
            if (is_ped_carrying(base, se, b.hash)) {
                top_up_ammo(base, ped, se, b.hash);
                ++filled;
            }
        }
        nat::NativeArgs a; a.push_entity(se);
        nat::invoke_void(base, kNatRefillAmmoCurWeapRva, a);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Refilled max ammo for %d carried weapon%s", filled, filled == 1 ? "" : "s");
        Logger::write("weapons: %s", buf);
        res = {true, buf};
    }, 350);
    return res;
}

void on_script_tick() {
    if (!g_bound.load(std::memory_order_acquire) || !g_job_active.load(std::memory_order_relaxed)) return;
    uintptr_t base = g_base.load(std::memory_order_acquire);
    ULONGLONG now = GetTickCount64();
    if (now < g_job.step_ms) return;

    uintptr_t ped = get_local_ped(base);
    auto se = get_player_entity(base);
    if (!ped || !se.valid()) {
        finish_job(false, "Player unavailable — weapon action cancelled");
        return;
    }

    if (g_job.kind == JobKind::EquipSingle) {
        uint32_t w = g_job.queue[0];
        if (is_ped_carrying(base, se, w)) {
            top_up_ammo(base, ped, se, w);
            set_current_weapon(base, se, w);
            finish_job(true, "Equipped " + g_job.label + " (Max Ammo)");
            return;
        }
        if (g_job.phase == 1 || g_job.phase == 2) {
            // Body slot was full -> SwapRemove cleanly replaces one weapon of that kind without dropping it!
            submit_give_weapon(base, se, w, Fit::SwapRemove);
            g_job.phase = 3;
            g_job.step_ms = now + 350;
        } else if (g_job.phase == 3) {
            // Check once more after 350 ms
            if (is_ped_carrying(base, se, w) || has_ped_got(base, se, w)) {
                top_up_ammo(base, ped, se, w);
                set_current_weapon(base, se, w);
                finish_job(true, "Equipped " + g_job.label + " (Max Ammo)");
            } else {
                // One final try with Store (for gadgets/tools)
                submit_give_weapon(base, se, w, Fit::Store);
                g_job.phase = 4;
                g_job.step_ms = now + 250;
            }
        } else {
            bool ok = is_ped_carrying(base, se, w) || has_ped_got(base, se, w);
            if (ok) {
                top_up_ammo(base, ped, se, w);
                set_current_weapon(base, se, w);
                finish_job(true, "Added " + g_job.label + " (check Weapon Wheel / Locker)");
            } else {
                finish_job(false, "Game declined " + g_job.label + " (try in free roam)");
            }
        }
        return;
    }

    if (g_job.kind == JobKind::StoreAllLocker) {
        // Batch 4 weapons per tick with Fit::Store (skips carry-limit room check & equip animation -> Weapon Locker / Trunk!)
        int inv = get_ped_inv_id(base, se);
        int batch = 0;
        while (g_job.idx < g_job.queue.size() && batch < 4) {
            uint32_t w = g_job.queue[g_job.idx++];
            if (is_ped_carrying(base, se, w) || has_ped_got(base, se, w) || get_inv_item_count(base, inv, w) > 0) {
                ++g_job.already;
                continue;
            }
            if (submit_give_weapon(base, se, w, Fit::Store)) {
                ++g_job.added;
            } else {
                ++g_job.failed;
            }
            ++batch;
        }
        if (g_job.idx >= g_job.queue.size()) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "Locker/Trunk stocked: +%d added (%d already owned)",
                          g_job.added, g_job.already);
            finish_job(true, buf);
        } else {
            g_job.step_ms = now + 35; // gentle pacing so the inventory transaction queue never stalls
        }
        return;
    }

    if (g_job.kind == JobKind::EquipLoadout) {
        if (g_job.phase < 5) {
            // Clear carried classes: 2 long guns (class 3), 2 handguns (class 2), 1 melee (class 1)
            static constexpr int kClasses[5] = {3, 3, 2, 2, 1};
            nat::NativeArgs rm;
            rm.push_entity(se);
            rm.push_i32(kClasses[g_job.phase]);
            rm.push_i32(0);
            nat::invoke_void(base, kNatRemovePedWeapsTypeRva, rm);
            ++g_job.phase;
            g_job.step_ms = now + 90;
            return;
        }
        if (g_job.idx < g_job.queue.size()) {
            uint32_t w = g_job.queue[g_job.idx++];
            if (!is_ped_carrying(base, se, w)) {
                if (!submit_give_weapon(base, se, w, Fit::Keep)) {
                    submit_give_weapon(base, se, w, Fit::SwapRemove);
                }
            }
            g_job.step_ms = now + 130;
            return;
        }
        if (g_job.phase == 5) {
            // Wait 250 ms for last async give, then top up ammo & put primary weapon in hand
            g_job.phase = 6;
            g_job.step_ms = now + 250;
            return;
        }
        for (uint32_t w : g_job.queue) {
            if (!is_ped_carrying(base, se, w)) {
                submit_give_weapon(base, se, w, Fit::SwapRemove);
            }
            top_up_ammo(base, ped, se, w);
        }
        if (g_job.hand_weapon) set_current_weapon(base, se, g_job.hand_weapon);
        finish_job(true, "Loadout equipped: " + g_job.label + " (Max Ammo)");
    }
}

} // namespace mm::weapons
